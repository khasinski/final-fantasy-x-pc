"""Compare SPU2 Core 1 KON register lists (ssa/lsa, pitch, vol, adsr) between iop and native."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

KON_RE = re.compile(
    r"\[SPU KON\] c=1 v=\s*\d+ ssa=([0-9A-F]+) lsa=([0-9A-F]+) pitch=([0-9A-F]+) "
    r"vol=([0-9A-F]+)/([0-9A-F]+) adsr=([0-9A-F]+:[0-9A-F]+) rvon=(\d+) evol=([0-9A-F]+)/([0-9A-F]+)"
)
CMD29_RE = re.compile(r"command 0x29: ([0-9A-F]+) ([0-9A-F]+) ([0-9A-F]+)")


def find_disc():
    disc = os.environ.get("FFX_DISC")
    if not disc or not Path(disc).exists():
        print("FFX_DISC not set or missing; skipping native_sound_kon")
        sys.exit(77)
    return disc


def capture_kons(ffx, disc, tmp, label, drv, probe, pad_text, trace_at, vsyncs):
    card = tmp / f"card_{label}_{drv}"
    card.mkdir(exist_ok=True)
    pad = tmp / f"{label}.pad"
    pad.write_text(pad_text)
    env = os.environ.copy()
    env["FFX_TRACE_SPU"] = "1"
    cmd = [
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", drv,
        "--clock", "20260101120000", "--pad", str(pad), "--trace-sound", str(trace_at),
        "--vsyncs", str(vsyncs), "--hang", "30"
    ]
    if probe:
        cmd += ["--probe", probe, "--probe-at", "2050"]
    r = subprocess.run(cmd, env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"{label} {drv} failed (rc={r.returncode}):\n{r.stderr[-1000:]}"

    events = []
    cur = None
    for line in r.stderr.splitlines():
        m29 = CMD29_RE.search(line)
        if m29:
            cur = {"type": int(m29.group(1), 16), "se": int(m29.group(3), 16), "kons": []}
            events.append(cur)
            continue
        mk = KON_RE.search(line)
        if mk and cur is not None:
            ssa = int(mk.group(1), 16)
            lsa = int(mk.group(2), 16)
            cur["kons"].append({
                "ssa": ssa,
                "lsa_rel": lsa - ssa,
                "pitch": int(mk.group(3), 16),
                "volL": int(mk.group(4), 16),
                "volR": int(mk.group(5), 16),
                "adsr": mk.group(6),
            })
    return events


def compare_events(label, iop_ev, nat_ev, pitch_tol, vol_tol):
    assert len(iop_ev) == len(nat_ev) and len(iop_ev) > 0, (
        f"{label}: event count mismatch iop={len(iop_ev)} nat={len(nat_ev)}"
    )
    total_kons = 0
    for idx, (ie, ne) in enumerate(zip(iop_ev, nat_ev)):
        assert ie["type"] == ne["type"] and ie["se"] == ne["se"], (
            f"{label}[{idx}]: SE mismatch iop=({ie['type']},0x{ie['se']:X}) nat=({ne['type']},0x{ne['se']:X})"
        )
        assert len(ie["kons"]) == len(ne["kons"]) and len(ie["kons"]) > 0, (
            f"{label}[{idx}] SE 0x{ie['se']:X}: KON count mismatch iop={len(ie['kons'])} nat={len(ne['kons'])}"
        )
        # Sort voices within the same SE by ADSR + lsa_rel + pitch so track order differences don't false-fail
        ik = sorted(ie["kons"], key=lambda k: (k["adsr"], k["lsa_rel"], k["pitch"]))
        nk = sorted(ne["kons"], key=lambda k: (k["adsr"], k["lsa_rel"], k["pitch"]))
        for k0, k1 in zip(ik, nk):
            assert k0["ssa"] > 0 and k1["ssa"] > 0, f"{label}: zero SSA"
            assert k0["lsa_rel"] == k1["lsa_rel"], (
                f"{label} SE 0x{ie['se']:X}: LSA-SSA mismatch iop=0x{k0['lsa_rel']:X} nat=0x{k1['lsa_rel']:X}"
            )
            assert k0["adsr"] == k1["adsr"], (
                f"{label} SE 0x{ie['se']:X}: ADSR mismatch iop={k0['adsr']} nat={k1['adsr']}"
            )
            p_err = abs(k0["pitch"] - k1["pitch"]) / max(1, k0["pitch"])
            assert p_err <= pitch_tol, (
                f"{label} SE 0x{ie['se']:X}: pitch mismatch iop=0x{k0['pitch']:X} nat=0x{k1['pitch']:X} ({p_err:.3f})"
            )
            for ch in ("volL", "volR"):
                v_err = abs(k0[ch] - k1[ch]) / max(1, k0[ch])
                assert v_err <= vol_tol, (
                    f"{label} SE 0x{ie['se']:X}: {ch} mismatch iop=0x{k0[ch]:X} nat=0x{k1[ch]:X} ({v_err:.3f})"
                )
            total_kons += 1
    print(f"PASS: {label}: {len(iop_ev)} SEs, {total_kons} KON voices match iop vs native (lsa_rel, adsr, pitch, vol)")


def main():
    if len(sys.argv) < 2:
        print("usage: test_native_sound_kon.py <ffx_binary>", file=sys.stderr)
        sys.exit(2)
    ffx = sys.argv[1]
    disc = find_disc()
    with tempfile.TemporaryDirectory(prefix="ffx_kon_test_") as td:
        tmp = Path(td)
        cur_pad = (
            "1400 4 START\n1570 4 DOWN\n1610 4 CROSS\n1670 4 CROSS\n1750 4 CROSS\n"
            "1830 4 DOWN\n1870 4 UP\n1910 4 CROSS\n1960 4 CIRCLE\n2010 4 DOWN\n2050 4 CROSS\n"
        )
        iop_cur = capture_kons(ffx, disc, tmp, "cur", "iop", None, cur_pad, 1950, 2080)
        nat_cur = capture_kons(ffx, disc, tmp, "cur", "native", None, cur_pad, 1950, 2080)
        compare_events("cursor", iop_cur, nat_cur, pitch_tol=0.01, vol_tol=0.05)

        btl_pad = "1400 4 START\n1570 4 DOWN\n1610 4 CROSS EVERY=60 UNTIL=2020\n2250 4 CROSS EVERY=30 UNTIL=2360\n"
        iop_btl = capture_kons(ffx, disc, tmp, "btl", "iop", "battle:1", btl_pad, 2240, 2360)
        nat_btl = capture_kons(ffx, disc, tmp, "btl", "native", "battle:1", btl_pad, 2240, 2360)
        # Battle SFX use random pitch jitter opcode 0x78 (~5-7% spread), so allow 8% pitch tolerance
        compare_events("battle:1", iop_btl, nat_btl, pitch_tol=0.08, vol_tol=0.08)


if __name__ == "__main__":
    main()
