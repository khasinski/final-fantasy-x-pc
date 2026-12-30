#!/usr/bin/env python3
"""Compare the alignment that Clang assumes for the game's variables and accesses with reality.

    python3 tests/check_x64_align.py BUILD_FOLDER

1. Global variables lie where the PS2 had them (port/data/ee_symbols.S), often not on a multiple of 16. On x86-64
   Clang takes every array of 16 bytes or more to be aligned to 16 and may use movaps, which faults. Such a
   declaration needs FFX_EE_ALIGN(n).
2. Structured GEP pointer accesses (e.g. indexing a struct array whose LP64 stride is not a multiple of 16, or
   stepping an s16* pointer and casting to u_long128*) that feed an align-16 load or store will also emit movaps
   and fault on x86-64.

This compiles every unit of an x86-64 Clang build to LLVM IR, without optimization, and checks both from the IR,
so it does not depend on which instructions the optimizer happened to choose.
"""
import json, math, os, re, shlex, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GLOBAL = re.compile(r'^@"?([\w.]+)"? = external .*?global .*, align (\d+)', re.M)
TYPE_DEF = re.compile(r'^(%[\w."$-]+)\s*=\s*type\s+(.*)$', re.M)
FUNC_HDR = re.compile(r'^define\b.*?@"?([\w.$]+)"?\s*\(', re.M)
GEP_RE = re.compile(r'^\s*(%[\w.$]+)\s*=\s*getelementptr(?:\s+(?:inbounds|nuw|nusw))*\s+(.*),\s*ptr\s+(%[\w.$]+|@"?[\w.$]+"?),(.*)$')
STORE_PTR_RE = re.compile(r'^\s*store\s+ptr\s+(%[\w.$]+),\s*ptr\s+(%[\w.$]+),')
LOAD_PTR_RE = re.compile(r'^\s*(%[\w.$]+)\s*=\s*load\s+ptr,\s*ptr\s+(%[\w.$]+),')
LOAD_ALIGN_RE = re.compile(r'^\s*%[\w.$]+\s*=\s*load\s+.*,\s*ptr\s+(%[\w.$]+),\s*align\s+(\d+)')
STORE_ALIGN_RE = re.compile(r'^\s*store\s+.*,\s*ptr\s+(%[\w.$]+),\s*align\s+(\d+)')
MEM_INTRIN_RE = re.compile(r'^\s*call\s+void\s+@llvm\.(?:memcpy|memmove|memset)\b[^(]*\((.*)\)')
PTR_ALIGN_ARG_RE = re.compile(r'\bptr\s+(?:noundef\s+)?align\s+(\d+)\s+(%[\w.$]+)')


def _split_top(s):
    parts, depth, cur = [], 0, []
    for ch in s:
        if ch in '{[<(':
            depth += 1
        elif ch in '}]>)':
            depth -= 1
        elif ch == ',' and depth == 0:
            parts.append(''.join(cur).strip())
            cur = []
            continue
        cur.append(ch)
    if cur:
        parts.append(''.join(cur).strip())
    return [p for p in parts if p]


def _make_type_resolver(ir):
    typedefs = dict(TYPE_DEF.findall(ir))
    cache = {}

    def layout(ty):
        ty = ty.strip()
        if ty in cache:
            return cache[ty]
        if ty == 'ptr':
            res = (8, 8, None)
        elif ty in ('float', 'i32'):
            res = (4, 4, None)
        elif ty in ('double', 'i64'):
            res = (8, 8, None)
        elif ty == 'i8':
            res = (1, 1, None)
        elif ty == 'i16':
            res = (2, 2, None)
        elif ty == 'i128':
            res = (16, 16, None)
        elif ty == 'x86_fp80':
            res = (16, 16, None)
        elif ty.startswith('i') and ty[1:].isdigit():
            bits = int(ty[1:])
            nbytes = max(1, (bits + 7) // 8)
            align = min(16, 1 << (nbytes - 1).bit_length())
            res = (nbytes, align, None)
        elif ty.startswith('<') and ' x ' in ty and ty.endswith('>') and not ty.startswith('<{'):
            inner = ty[1:-1]
            cnt, elem = inner.split(' x ', 1)
            es, _, _ = layout(elem)
            sz = int(cnt) * es
            res = (sz, min(16, sz), None)
        elif ty.startswith('[') and ' x ' in ty and ty.endswith(']'):
            inner = ty[1:-1]
            cnt, elem = inner.split(' x ', 1)
            es, ea, _ = layout(elem)
            res = (int(cnt) * es, ea, ('array', elem.strip(), es))
        elif ty.startswith('<{') and ty.endswith('}>'):
            fields = _split_top(ty[2:-2])
            off, foffs = 0, []
            for f in fields:
                fs, _, _ = layout(f)
                foffs.append((off, f))
                off += fs
            res = (off, 1, ('struct', foffs))
        elif ty.startswith('{') and ty.endswith('}'):
            fields = _split_top(ty[1:-1])
            off, max_a, foffs = 0, 1, []
            for f in fields:
                fs, fa, _ = layout(f)
                off = (off + fa - 1) & ~(fa - 1)
                foffs.append((off, f))
                off += fs
                max_a = max(max_a, fa)
            off = (off + max_a - 1) & ~(max_a - 1)
            res = (off, max_a, ('struct', foffs))
        elif ty in typedefs:
            body = typedefs[ty].strip()
            if body == 'opaque':
                res = (1, 1, None)
            else:
                cache[ty] = (1, 1, None)
                res = layout(body)
        else:
            res = (1, 1, None)
        cache[ty] = res
        return res

    return layout


def _check_gep_accesses(ir):
    """Find align >= 16 loads/stores whose pointer comes from a structured GEP with < 16 stride/offset."""
    layout = _make_type_resolver(ir)
    issues = []

    def analyze_func(func_name, lines):
        # Monotonic fixpoint over SSA values and stack pointer slots so loop-carried
        # increments (e.g. `operand += 1` on an s16*) propagate back to the loop body.
        val_align = {}
        slot_align = {}

        def worsen(table, key, new_val):
            old = table.get(key)
            if old is None or new_val[0] < old[0]:
                table[key] = new_val
                return True
            return False

        changed = True
        while changed:
            changed = False
            for line in lines:
                m = GEP_RE.match(line)
                if m:
                    dst, base_ty, base_ptr, idx_str = m.groups()
                    base_ty = base_ty.strip()
                    if base_ty == 'i8':
                        # Raw byte-offset arithmetic (scratchpad/DMA/SLOT_WORK) is skipped to avoid false positives.
                        continue
                    indices = _split_top(idx_str)
                    cur_ty = base_ty
                    const_off = 0
                    dyn_gcd = 0
                    reason = None
                    for i, idx in enumerate(indices):
                        toks = idx.split()
                        val_tok = toks[-1] if toks else ''
                        is_const = bool(re.fullmatch(r'-?\d+', val_tok))
                        if i == 0:
                            sz, _, _ = layout(cur_ty)
                            if is_const:
                                const_off += int(val_tok) * sz
                            elif sz % 16 != 0:
                                dyn_gcd = math.gcd(dyn_gcd, sz)
                                reason = f"gep {base_ty} dynamic index (stride {sz:#x})"
                        else:
                            _, _, kind = layout(cur_ty)
                            if kind is None:
                                break
                            if kind[0] == 'array':
                                _, elem_ty, es = kind
                                if is_const:
                                    const_off += int(val_tok) * es
                                elif es % 16 != 0:
                                    dyn_gcd = math.gcd(dyn_gcd, es)
                                    reason = f"array {cur_ty} dynamic index (stride {es:#x})"
                                cur_ty = elem_ty
                            elif kind[0] == 'struct':
                                foffs = kind[1]
                                if is_const:
                                    fi = int(val_tok)
                                    if 0 <= fi < len(foffs):
                                        foff, fty = foffs[fi]
                                        const_off += foff
                                        cur_ty = fty
                                    else:
                                        break
                                else:
                                    break
                    if dyn_gcd and (dyn_gcd % 16) != 0:
                        max_a = dyn_gcd & -dyn_gcd
                        if worsen(val_align, dst, (max_a, reason)):
                            changed = True
                    elif (const_off % 16) != 0 and base_ptr not in val_align:
                        max_a = const_off & -const_off
                        if worsen(val_align, dst, (max_a, f"gep {base_ty} const offset {const_off:#x}")):
                            changed = True
                    elif base_ptr in val_align and (const_off % 16) == 0 and dyn_gcd == 0:
                        if worsen(val_align, dst, val_align[base_ptr]):
                            changed = True
                    continue

                m = STORE_PTR_RE.match(line)
                if m:
                    src, slot = m.groups()
                    if src in val_align:
                        if worsen(slot_align, slot, val_align[src]):
                            changed = True
                    continue

                m = LOAD_PTR_RE.match(line)
                if m:
                    dst, slot = m.groups()
                    if slot in slot_align:
                        if worsen(val_align, dst, slot_align[slot]):
                            changed = True
                    continue

        for line in lines:
            m = LOAD_ALIGN_RE.match(line) or STORE_ALIGN_RE.match(line)
            if m:
                ptr_v, align_s = m.groups()
                req = int(align_s)
                if req >= 16 and ptr_v in val_align:
                    max_a, desc = val_align[ptr_v]
                    if max_a < req:
                        issues.append((func_name, req, max_a, desc))
                continue

            m = MEM_INTRIN_RE.match(line)
            if m:
                for align_s, ptr_v in PTR_ALIGN_ARG_RE.findall(m.group(1)):
                    req = int(align_s)
                    if req >= 16 and ptr_v in val_align:
                        max_a, desc = val_align[ptr_v]
                        if max_a < req:
                            issues.append((func_name, req, max_a, desc))

    cur_func = None
    func_lines = []
    for line in ir.splitlines():
        if line.startswith('define '):
            m = FUNC_HDR.match(line)
            cur_func = m.group(1) if m else '<unknown>'
            func_lines = []
            continue
        if cur_func is None:
            continue
        if line == '}':
            analyze_func(cur_func, func_lines)
            cur_func = None
            func_lines = []
            continue
        func_lines.append(line)

    return issues


def assumed(entry):
    args = shlex.split(entry["command"])
    at = args.index("-o")
    del args[at:at + 2]
    args.remove("-c")
    args += ["-S", "-emit-llvm", "-Xclang", "-disable-llvm-passes", "-o", "-"]
    run = subprocess.run(args, cwd=entry["directory"], capture_output=True, text=True)
    ir = run.stdout
    return (
        entry["file"],
        run.returncode,
        run.stderr,
        [(n, int(a)) for n, a in GLOBAL.findall(ir)],
        _check_gep_accesses(ir),
        'target triple = "x86_64' in ir,
    )


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    text = (ROOT / "port/data/ee_symbols.S").read_text()
    address = {n: int(a, 16) for n, a in re.findall(r'^\s*at \w+, "([^"]+)", (0x[0-9a-fA-F]+)', text, re.M)}
    units = [e for e in json.loads((Path(sys.argv[1]) / "compile_commands.json").read_text()) if e["file"].endswith(".c")]
    seen, wrong, gep_wrong = set(), {}, []
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for file, code, errors, variables, gep_issues, x64 in pool.map(assumed, units):
            if code or not x64:
                sys.exit(f"check_x64_align: {file}: " + (errors if code else "not an x86-64 Clang build"))
            rel = os.path.relpath(file, ROOT)
            for name, align in variables:
                if name in address:
                    seen.add(name)
                    if address[name] % align:
                        wrong.setdefault(name, (align, rel))
            for func, req, max_a, desc in gep_issues:
                gep_wrong.append((rel, func, req, max_a, desc))
    for name, (align, file) in sorted(wrong.items()):
        real = address[name] & -address[name]
        print(f"  {name} at {address[name]:#x}: aligned to {real}, Clang assumes {align} ({file})")
    for rel, func, req, max_a, desc in sorted(set(gep_wrong)):
        print(f"  {rel}::{func}: align {req} access through {desc} (max align {max_a})")
    if not seen:
        sys.exit("check_x64_align: no variable of the game found")
    total_wrong = len(wrong) + len(set(gep_wrong))
    print(f"check_x64_align: {len(units)} units, {len(seen)} variables, {len(wrong)} wrong globals, {len(set(gep_wrong))} wrong GEP accesses")
    return bool(total_wrong)


if __name__ == "__main__":
    sys.exit(main())
