#!/usr/bin/env python3
"""Automated visual fidelity & regression suite: hw (Native GPU) vs gs (PS2 GS reference).

Runs representative scenes across the game with the user's post-processing stack
(--aniso 8x --sharpen medium --bloom subtle --color subtle) and verifies:
  1. Per-scene PSNR vs gs stays above regression floors (with 6x diff maps saved).
  2. Bloom alignment: quarter-res + 512px-capped bloom produces zero off-center ghosting.
  3. Temporal stability: Dream Zanarkand multi-frame motion MAE matches gs (no shimmer).

Exits with code 77 (CTest SKIP) when FFX_DISC is not set and --disc is omitted.
"""
import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import zlib


def read_png_rgb(path):
    """Pure-Python 8-bit RGB/RGBA PNG reader (no Pillow dependency)."""
    with open(path, "rb") as f:
        data = f.read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"not a PNG: {path}"
    pos = 8
    w = h = bd = ct = 0
    idat = bytearray()
    while pos < len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", chunk[:10])
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    assert bd == 8 and ct in (2, 6), f"unsupported PNG format bd={bd} ct={ct} in {path}"
    bpp = 3 if ct == 2 else 4
    stride = w * bpp
    raw = zlib.decompress(bytes(idat))
    out = bytearray(w * h * 3)
    prev = bytearray(stride)
    idx = 0
    for y in range(h):
        ftype = raw[idx]
        idx += 1
        row = bytearray(raw[idx:idx + stride])
        idx += stride
        if ftype == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 0xFF
        prev = row
        dst = y * w * 3
        if bpp == 3:
            out[dst:dst + w * 3] = row
        else:
            for x in range(w):
                out[dst + x * 3:dst + x * 3 + 3] = row[x * 4:x * 4 + 3]
    return w, h, bytes(out)


def write_png_rgb(path, w, h, rgb):
    def chunk(ctype, payload):
        c = ctype + payload
        return struct.pack(">I", len(payload)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    raw = bytearray()
    stride = w * 3
    for y in range(h):
        raw.append(0)
        raw.extend(rgb[y * stride:(y + 1) * stride])
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(raw), 6)))
        f.write(chunk(b"IEND", b""))


def compare_rgb(a, b, w, h, diff_path=None):
    """Compare two RGB buffers, returning (psnr_db, mae, pct_gt16, max_diff)."""
    n = w * h * 3
    sq = 0
    abs_sum = 0
    gt16 = 0
    max_d = 0
    diff_buf = bytearray(n) if diff_path else None
    for i in range(0, n, 3):
        dr = abs(a[i] - b[i])
        dg = abs(a[i + 1] - b[i + 1])
        db = abs(a[i + 2] - b[i + 2])
        sq += dr * dr + dg * dg + db * db
        abs_sum += dr + dg + db
        md = dr if dr >= dg and dr >= db else (dg if dg >= db else db)
        if md > max_d:
            max_d = md
        if md > 16:
            gt16 += 1
        if diff_buf is not None:
            diff_buf[i] = min(255, dr * 6)
            diff_buf[i + 1] = min(255, dg * 6)
            diff_buf[i + 2] = min(255, db * 6)
    if diff_path:
        write_png_rgb(diff_path, w, h, bytes(diff_buf))
    mse = sq / n
    psnr = 99.0 if mse == 0 else 10.0 * math.log10((255.0 * 255.0) / mse)
    mae = abs_sum / n
    pct_gt16 = 100.0 * gt16 / (w * h)
    return psnr, mae, pct_gt16, max_d


def verify_bloom_math():
    """Verify quarter-res + 512px-capped bloom_down coordinate mapping across all scales 1..5."""
    for scale in range(1, 6):
        tex_w, tex_h = 640 * scale, 512 * scale
        for base_w, base_h in [(512, 416), (512, 448), (640, 448)]:
            act_w, act_h = base_w * scale, base_h * scale
            bw, bh = (act_w + 3) // 4, (act_h + 3) // 4
            if bw > 512:
                bh = (bh * 512) // bw
                bw = 512
            param_x = act_w / (2.0 * bw * tex_w)
            param_y = act_h / (2.0 * bh * tex_h)
            # bloom_down.frag: center = gl_FragCoord.xy * 2.0 * params.xy
            # At center of bloom buffer (bw/2, bh/2), center must equal exact center of active area:
            cx = (bw * 0.5) * 2.0 * param_x
            cy = (bh * 0.5) * 2.0 * param_y
            exp_cx = (act_w * 0.5) / tex_w
            exp_cy = (act_h * 0.5) / tex_h
            assert abs(cx - exp_cx) < 1e-6 and abs(cy - exp_cy) < 1e-6, (
                f"bloom center mismatch at scale={scale} {base_w}x{base_h}: ({cx},{cy}) != ({exp_cx},{exp_cy})"
            )


def run_capture(ffx, disc, renderer, shots, extra_args, out_dir, prefix):
    cmd = [
        ffx, "--disc", disc, "--clock", "20260101120000", "--sound", "null",
        "--renderer", renderer,
    ] + extra_args
    max_v = 0
    paths = {}
    for label, vsync in shots:
        p = os.path.join(out_dir, f"{prefix}_{label}_{renderer}.png")
        cmd += ["--screenshot", str(vsync), p]
        paths[label] = p
        if vsync > max_v:
            max_v = vsync
    cmd += ["--vsyncs", str(max_v + 10)]
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"ffx failed ({renderer}, rc={res.returncode}):\n{res.stderr[-1500:]}")
    return paths


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ffx_pos", nargs="?", help="Optional positional path to ffx binary (for CTest)")
    ap.add_argument("--ffx", default=None, help="Path to ffx binary")
    ap.add_argument("--disc", default=None, help="Path to PAL ISO (defaults to FFX_DISC env var)")
    ap.add_argument("--repo", default=None, help="Repo root (for tests/*.pad)")
    ap.add_argument("--card", default=None, help="Optional Besaid save card dir for probe scenes")
    ap.add_argument("--out", default="/tmp/ffx-hw-fidelity", help="Output directory for shots & diffs")
    ap.add_argument("--scale", type=int, default=2, help="Internal resolution scale for hw vs gs")
    args = ap.parse_args()

    verify_bloom_math()

    ffx = args.ffx or args.ffx_pos
    if not ffx:
        ap.error("missing ffx binary path")
    disc = args.disc or os.environ.get("FFX_DISC")
    if not disc or not os.path.exists(disc):
        print("hw_fidelity: FFX_DISC not set, bloom math OK, skipping disc captures")
        return 77
    repo = args.repo or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    os.makedirs(args.out, exist_ok=True)
    post_flags = [
        "--scale", str(args.scale),
        "--aniso", "8x",
        "--sharpen", "medium",
        "--bloom", "subtle",
        "--color", "subtle",
        "--camera-smooth",
    ]
    new_game_pad = os.path.join(repo, "tests", "new_game.pad")
    besaid_pad = os.path.join(repo, "tests", "besaid.pad")

    # Per-scene PSNR regression floors (dB)
    floors = {
        "squaresoft": 37.0,
        "ffx_project": 37.0,
        "sphere_grid_font": 30.0,
        "intro_campfire": 28.0,
        "intro_hilltop": 26.0,
        "dz_t0": 27.5,
        "dz_t1": 27.5,
        "dz_t2": 27.5,
        "luca": 21.0,
        "thunder": 30.0,
        "calm_lands": 31.5,
        "airship_bridge": 23.0,
        "inside_sin": 31.0,
    }

    groups = [
        (
            "boot_intro",
            [
                ("squaresoft", 450),
                ("ffx_project", 760),
                ("sphere_grid_font", 1820),
                ("intro_campfire", 2500),
                ("intro_hilltop", 8730),
                ("dz_t0", 11496),
                ("dz_t1", 11498),
                ("dz_t2", 11500),
            ],
            ["--pad", new_game_pad, "--aspect", "16:9", "--render-from", "400"] + post_flags,
        ),
    ]

    if args.card and os.path.isdir(args.card):
        tmp_card = os.path.join(args.out, "card_copy")
        if os.path.exists(tmp_card):
            shutil.rmtree(tmp_card)
        shutil.copytree(args.card, tmp_card)
        for name, event_id in [
            ("luca", 104),
            ("thunder", 140),
            ("calm_lands", 223),
            ("airship_bridge", 194),
            ("inside_sin", 203),
        ]:
            groups.append((
                name,
                [(name, 2200)],
                [
                    "--card", tmp_card, "--pad", besaid_pad, "--aspect", "21:9",
                    "--probe", f"event:{event_id}", "--probe-at", "1900",
                    "--render-from", "2100",
                ] + post_flags,
            ))

    results = []
    failed = 0
    print(f"{'Scene':20s} {'PSNR(dB)':>9s} {'Floor':>6s} {'MAE':>7s} {'Diff>16%':>9s} {'MaxD':>5s}  Status")
    print("-" * 71)

    for gname, shots, extra in groups:
        hw_paths = run_capture(ffx, disc, "hw", shots, extra, args.out, gname)
        gs_paths = run_capture(ffx, disc, "gs", shots, extra, args.out, gname)
        imgs_hw = {}
        imgs_gs = {}
        for label, _ in shots:
            wh, hh, rgb_h = read_png_rgb(hw_paths[label])
            wg, hg, rgb_g = read_png_rgb(gs_paths[label])
            assert (wh, hh) == (wg, hg), f"size mismatch {label}: {(wh, hh)} vs {(wg, hg)}"
            imgs_hw[label] = (wh, hh, rgb_h)
            imgs_gs[label] = (wg, hg, rgb_g)
            diff_p = os.path.join(args.out, f"diff_{gname}_{label}.png")
            psnr, mae, pct16, maxd = compare_rgb(rgb_h, rgb_g, wh, hh, diff_p)
            floor = floors.get(label, 28.0)
            ok = psnr >= floor
            if not ok:
                failed += 1
            status = "PASS" if ok else "FAIL"
            print(f"{label:20s} {psnr:9.2f} {floor:6.1f} {mae:7.2f} {pct16:8.2f}% {maxd:5d}  {status}")
            results.append((label, psnr, mae, pct16, maxd, ok))

        # Bloom alignment check on ffx_project: bottom-right corner must remain pure black (no 2x ghost)
        if "ffx_project" in imgs_hw:
            w, h, rgb_h = imgs_hw["ffx_project"]
            br_sum = 0
            br_cnt = 0
            for y in range(int(h * 0.72), h):
                for x in range(int(w * 0.78), w):
                    i = (y * w + x) * 3
                    br_sum += rgb_h[i] + rgb_h[i + 1] + rgb_h[i + 2]
                    br_cnt += 3
            br_mean = br_sum / br_cnt
            bloom_ok = br_mean < 1.5
            if not bloom_ok:
                failed += 1
            print(f"  [bloom alignment] ffx_project bottom-right mean={br_mean:.3f} ({'PASS' if bloom_ok else 'FAIL'})")

        # Temporal stability check on Dream Zanarkand sequence
        if "dz_t0" in imgs_hw and "dz_t2" in imgs_hw:
            w, h, _ = imgs_hw["dz_t0"]
            _, mae_h01, _, _ = compare_rgb(imgs_hw["dz_t0"][2], imgs_hw["dz_t1"][2], w, h)
            _, mae_g01, _, _ = compare_rgb(imgs_gs["dz_t0"][2], imgs_gs["dz_t1"][2], w, h)
            _, mae_h12, _, _ = compare_rgb(imgs_hw["dz_t1"][2], imgs_hw["dz_t2"][2], w, h)
            _, mae_g12, _, _ = compare_rgb(imgs_gs["dz_t1"][2], imgs_gs["dz_t2"][2], w, h)
            temp_ok = (mae_h01 <= mae_g01 * 1.25 + 0.5) and (mae_h12 <= mae_g12 * 1.25 + 0.5)
            if not temp_ok:
                failed += 1
            print(
                f"  [temporal dz] hw MAE(t0->t1)={mae_h01:.2f} (gs={mae_g01:.2f}), "
                f"hw MAE(t1->t2)={mae_h12:.2f} (gs={mae_g12:.2f}) ({'PASS' if temp_ok else 'FAIL'})"
            )

    print("-" * 71)
    avg_psnr = sum(r[1] for r in results) / len(results) if results else 0.0
    print(f"Average PSNR: {avg_psnr:.2f} dB | Passed: {len(results) - failed}/{len(results)} | Diffs in: {args.out}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
