"""Runtime tests for cutscene skip, autosave, quicksave, and quickload (requires FFX_DISC)."""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SENTINEL = b"SENTINEL_PLAYER_AUTOSAVE_DO_NOT_OVERWRITE"


def find_disc():
    disc = os.environ.get("FFX_DISC")
    if not disc or not Path(disc).exists():
        print("FFX_DISC not set or missing; skipping features_runtime")
        sys.exit(77)
    return disc


def rpc(sock, obj):
    sock.sendall((json.dumps(obj) + "\n").encode())
    while True:
        buf = bytearray()
        while True:
            ch = sock.recv(1)
            if not ch:
                return {}
            if ch == b"\n":
                break
            buf += ch
        if not buf:
            continue
        msg = json.loads(buf.decode())
        if "event" in msg and "ok" not in msg:
            continue
        return msg


def test_boot_preserves_autosave(ffx, disc, tmp):
    """autosave.bin on the card must NOT be overwritten on boot/title screens (events 348/349)."""
    card = tmp / "card_boot"
    card.mkdir()
    autosave = card / "autosave.bin"
    autosave.write_bytes(SENTINEL)

    res = subprocess.run([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--autosave", "--vsyncs", "1600", "--hang", "30"
    ], capture_output=True, text=True)
    assert res.returncode == 0, f"boot run failed (rc={res.returncode}):\n{res.stderr[-1000:]}"
    assert autosave.read_bytes() == SENTINEL, "autosave.bin was overwritten on boot/title screens!"
    assert "autosave (" not in res.stderr, f"unexpected autosave on boot/title:\n{res.stderr}"
    print("PASS: boot/title screens preserve autosave.bin")


def test_new_game_cutscene_skip_and_autosave(ffx, disc, tmp):
    """Cutscene skip stays active across the post-Name-Entry cutscene & FMV and stops on player control;
    autosave keeps working after Name Entry (when g_TkMenuMainMode stays non-zero)."""
    card = tmp / "card_ng"
    card.mkdir()
    autosave = card / "autosave.bin"
    autosave.write_bytes(SENTINEL)

    pad = tmp / "new_game_skip.pad"
    base_pad = (HERE / "new_game.pad").read_text()
    # Hold Start+Select at 33500 (during Dream Zanarkand stadium cutscene & FMV -> highway)
    # and also check autosave after Name Entry (menu mode 0x80000 at ~15694).
    pad.write_text(base_pad + "\n33500 30 START SELECT\n")

    res = subprocess.run([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--cutscene-skip", "--autosave",
        "--pad", str(pad), "--vsyncs", "40000", "--hang", "60"
    ], capture_output=True, text=True)
    assert res.returncode == 0, f"new_game skip failed (rc={res.returncode}):\n{res.stderr[-1500:]}"
    log = res.stderr
    assert "cutscene skip: active" in log, f"cutscene skip never activated:\n{log[-1500:]}"
    assert "cutscene skip: finished" in log, f"cutscene skip never finished on player control:\n{log[-1500:]}"

    # Verify skip lasted > 500 vsyncs (not killed immediately by stale g_TkMenuMainMode)
    active_v = finished_v = None
    for line in log.splitlines():
        if "cutscene skip: active" in line and active_v is None:
            active_v = int(line.split("]")[0].split()[-1])
        elif "cutscene skip: finished" in line and active_v is not None and finished_v is None:
            finished_v = int(line.split("]")[0].split()[-1])
    assert active_v is not None and finished_v is not None, "could not parse skip timestamps"
    span = finished_v - active_v
    assert span >= 500, f"cutscene skip ended too early ({span} vsyncs: {active_v} -> {finished_v})"

    # Verify autosave ran AFTER Name Entry (menu mode: 524288) and replaced sentinel with real save
    assert "menu mode: 524288" in log, "expected Name Entry menu mode 524288 in log"
    after_name = log.split("menu mode: 524288", 1)[1]
    assert "autosave (" in after_name, f"autosave stopped working after Name Entry:\n{after_name[-1000:]}"
    assert autosave.stat().st_size > 20000, f"autosave.bin not written properly ({autosave.stat().st_size} B)"
    print(f"PASS: cutscene skip active {span} vsyncs ({active_v}->{finished_v}), autosave active after Name Entry")


def connect_dbg(port):
    for _ in range(100):
        try:
            return socket.create_connection(("127.0.0.1", port), timeout=5)
        except OSError:
            time.sleep(0.1)
    raise AssertionError(f"could not connect to atel-debug on port {port}")


def test_load_save_quicksave_quickload_autosave(ffx, disc, tmp):
    """After loading a real save (which sets g_TkMenuMainMode = 0x100000 permanently),
    autosave, quicksave, and quickload all continue working."""
    card = tmp / "card_qs"
    card.mkdir()

    # Step 1: create a real PS2 save in slot 1 via Save Sphere Anywhere on event 368.
    pad_save = tmp / "make_save.pad"
    pad_save.write_text(
        "1400 4 START\n1570 4 DOWN\n1610 4 CROSS EVERY=60 UNTIL=2020\n"
        "2250 4 CROSS EVERY=60 UNTIL=25000\n"
    )
    port1 = 19965
    p1 = subprocess.Popen([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--probe", "event:368", "--probe-at", "2050",
        "--pad", str(pad_save), "--atel-debug", "--atel-debug-port", str(port1), "--hang", "45"
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    s1 = connect_dbg(port1)
    for _ in range(250):
        st = rpc(s1, {"cmd": "status"})
        if st.get("event_id") == 368 and st.get("vsync", 0) >= 2180:
            break
        time.sleep(0.05)
    rpc(s1, {"cmd": "savesphere"})
    save_entries = []
    for _ in range(200):
        save_entries = [
            p for p in card.rglob("*")
            if p.is_file() and p.name != "autosave.bin" and p.stat().st_size > 20000
        ]
        if save_entries:
            time.sleep(0.3)
            break
        time.sleep(0.05)
    rpc(s1, {"cmd": "stop_game"})
    s1.close()
    _, err1 = p1.communicate(timeout=20)
    assert p1.returncode == 0, f"save creation failed (rc={p1.returncode}):\n{err1[-1000:]}"
    assert save_entries, f"no PS2 save created on card:\n{err1[-1000:]}"

    # Step 2: fresh launch, load slot 1 via the real Load Game menu (sets g_TkMenuMainMode = 0x100000),
    # then verify autosave, quicksave, and quickload all work.
    autosave = card / "autosave.bin"
    autosave.write_bytes(SENTINEL)
    pad_load = tmp / "load_save.pad"
    pad_load.write_text("1400 4 START\n1610 4 CROSS EVERY=60 UNTIL=2300\n")
    port2 = 19966
    p2 = subprocess.Popen([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--autosave",
        "--pad", str(pad_load), "--atel-debug", "--atel-debug-port", str(port2), "--hang", "45"
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    s2 = connect_dbg(port2)
    for _ in range(300):
        st = rpc(s2, {"cmd": "status"})
        if st.get("event_id") == 368 and st.get("vsync", 0) >= 2400:
            break
        time.sleep(0.05)
    assert st.get("event_id") == 368, f"Load Game did not reach event 368 (got {st})"

    # Trigger quicksave (F6)
    rpc(s2, {"cmd": "quicksave"})
    qs_path = card / "quicksave.bin"
    for _ in range(100):
        if qs_path.exists() and qs_path.stat().st_size > 20000:
            break
        time.sleep(0.05)
    assert qs_path.exists() and qs_path.stat().st_size > 20000, "quicksave.bin was not created after Load Game"

    # Trigger quickload (F9)
    rpc(s2, {"cmd": "quickload"})
    time.sleep(0.5)

    # Trigger event transition to verify autosave fires AFTER Load Game (menu mode 0x100000)
    rpc(s2, {"cmd": "jump", "event_id": 72})
    for _ in range(200):
        st = rpc(s2, {"cmd": "status"})
        if st.get("event_id") == 72:
            break
        time.sleep(0.05)
    time.sleep(0.3)
    rpc(s2, {"cmd": "stop_game"})
    s2.close()
    _, err2 = p2.communicate(timeout=20)
    assert p2.returncode == 0, f"load/quicksave/quickload run failed (rc={p2.returncode}):\n{err2[-1000:]}"
    assert "menu mode: 1048576" in err2, f"expected Load Game menu mode 1048576 (0x100000):\n{err2[-1000:]}"
    after_load = err2.split("menu mode: 1048576", 1)[1]
    assert "quicksave: event 368" in after_load, f"quicksave log missing after Load Game:\n{after_load[-1000:]}"
    assert "quickload: event 368" in after_load, f"quickload log missing after Load Game:\n{after_load[-1000:]}"
    assert "autosave (transition): event 368" in after_load, f"autosave log missing after Load Game:\n{after_load[-1000:]}"
    assert "autosave (transition): event 72" in after_load, f"autosave on transition missing after Load Game:\n{after_load[-1000:]}"
    assert autosave.stat().st_size > 20000, f"autosave.bin not written after Load Game ({autosave.stat().st_size} B)"
    print("PASS: after Load Game (g_TkMenuMainMode=0x100000), autosave, quicksave, and quickload work")


def test_soft_reset_with_cutscene_skip(ffx, disc, tmp):
    """Holding L1+R1+L2+R2+Start+Select with --cutscene-skip triggers PS2 soft reset
    without Start+Select being swallowed by cutscene skip."""
    card = tmp / "card_sr"
    card.mkdir()
    pad = tmp / "soft_reset.pad"
    pad.write_text(
        "1400 4 START\n1570 4 DOWN\n1610 4 CROSS EVERY=60 UNTIL=2020\n"
        "2180 40 L1 R1 L2 R2 START SELECT\n"
    )
    res = subprocess.run([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--cutscene-skip", "--probe", "event:72", "--probe-at", "2050",
        "--pad", str(pad), "--vsyncs", "2500", "--hang", "30"
    ], capture_output=True, text=True)
    assert res.returncode == 0, f"soft reset run failed (rc={res.returncode}):\n{res.stderr[-1000:]}"
    log = res.stderr
    assert "cutscene skip: active" not in log, f"soft reset combo erroneously triggered cutscene skip:\n{log[-1000:]}"
    after_probe = log.split("probe ready event:72", 1)[1]
    assert "event: 0" in after_probe or "event: 23" in after_probe or "event: 348" in after_probe, (
        f"PS2 soft reset did not trigger after L1+R1+L2+R2+Start+Select:\n{after_probe[-1000:]}"
    )
    print("PASS: L1+R1+L2+R2+Start+Select triggers PS2 soft reset with --cutscene-skip enabled")


def test_cutscene_skip_closes_subtitles(ffx, disc, tmp):
    """Skipping a voiced cutscene (Besaid Beach arrival, 'Whoa-ho!') must not leave any
    subtitle window stuck open after player regains control."""
    card = tmp / "card_sub"
    card.mkdir()
    pad = tmp / "besaid_skip.pad"
    pad.write_text(
        "1400 4 START\n1570 4 DOWN\n1610 4 CROSS EVERY=60 UNTIL=2020\n"
        "2400 30 START SELECT\n"
    )
    port = 19967
    p = subprocess.Popen([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--cutscene-skip", "--probe", "event:70", "--probe-at", "2050",
        "--pad", str(pad), "--atel-debug", "--atel-debug-port", str(port), "--hang", "30"
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    s = connect_dbg(port)
    # Pause deterministically at vsync 2200 (after event 70 has loaded, before START+SELECT at 2400).
    res = rpc(s, {"cmd": "bp_add", "kind": "vsync", "value": 2200})
    assert res.get("ok"), f"bp_add vsync 2200 failed: {res}"
    for _ in range(600):
        st = rpc(s, {"cmd": "status"})
        if st.get("paused") and st.get("vsync") == 2200:
            break
        time.sleep(0.01)
    assert st.get("paused") and st.get("event_id") == 70, f"did not pause in event 70 at vsync 2200 (got {st})"
    rpc(s, {"cmd": "setvar", "bank": "save", "index": 0, "width": 2, "value": 120})
    rpc(s, {"cmd": "jump", "event_id": 70})
    rpc(s, {"cmd": "bp_del", "id": "all"})
    res = rpc(s, {"cmd": "bp_add", "kind": "vsync", "value": 5800})
    assert res.get("ok"), f"bp_add vsync 5800 failed: {res}"
    rpc(s, {"cmd": "continue"})
    for _ in range(1000):
        st = rpc(s, {"cmd": "status"})
        if st.get("paused") and st.get("vsync") == 5800:
            break
        time.sleep(0.01)
    assert st.get("paused") and st.get("vsync") == 5800, f"Besaid skip did not pause at vsync 5800 (got {st})"
    open_wins = st.get("open_message_windows", -1)
    blur = st.get("blur", -1)
    filter_mask = st.get("filter_mask", -1)
    focus_enable = st.get("focus_enable", -1)
    rpc(s, {"cmd": "stop_game"})
    s.close()
    _, err = p.communicate(timeout=20)
    assert p.returncode == 0, f"Besaid skip failed (rc={p.returncode}):\n{err[-1000:]}"
    assert "Whoa-ho!" in err, f"expected Besaid 'Whoa-ho!' subtitle during skip:\n{err[-1000:]}"
    assert "cutscene skip: finished" in err, f"cutscene skip never finished:\n{err[-1000:]}"
    assert open_wins == 0, f"leftover message window(s) still open after cutscene skip: {open_wins}"
    assert blur == 0 and filter_mask == 0 and focus_enable == 0, (
        f"leftover screen effect after cutscene skip: blur={blur} filter_mask={filter_mask} focus={focus_enable}"
    )
    print("PASS: cutscene skip closes voice subtitles & clears screen effects (Besaid 'Whoa-ho!')")


def test_besaid_departure_cutscene_skip(ffx, disc, tmp):
    """Besaid departure (event 19, Yuna waving goodbye) keeps Sg_GetPlayer() non-null while
    disabling menu & minimap. Cutscene skip must stay active through the scene into S.S. Liki (event 301)."""
    card = tmp / "card_dep"
    card.mkdir()
    jetty = (HERE / "jetty.pad").read_text()
    lines = ["1400 4 START", "1570 4 DOWN", "1610 4 CROSS EVERY=60 UNTIL=2020"]
    for l in jetty.splitlines():
        if l.startswith("#") or not l.strip():
            continue
        v = int(l.split()[0])
        if 2300 <= v <= 5950:
            lines.append(l)
    lines.append("4400 30 START SELECT")
    pad = tmp / "besaid_dep_skip.pad"
    pad.write_text("\n".join(lines) + "\n")
    port = 19968
    p = subprocess.Popen([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--cutscene-skip", "--probe", "event:19", "--probe-at", "2050",
        "--pad", str(pad), "--atel-debug", "--atel-debug-port", str(port), "--hang", "30"
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    s = connect_dbg(port)
    for _ in range(2000):
        st = rpc(s, {"cmd": "status"})
        # While the event is still loading, the variable set below would be lost and the scene would end in event 19.
        if st.get("event_id") == 19 and st.get("vsync", 0) >= 2200:
            break
        time.sleep(0.005)
    assert st.get("event_id") == 19, f"did not reach event 19 (got {st})"
    rpc(s, {"cmd": "setvar", "bank": "save", "index": 0, "width": 2, "value": 245})
    rpc(s, {"cmd": "jump", "event_id": 19, "entry": 0})
    for _ in range(400):
        st = rpc(s, {"cmd": "status"})
        if st.get("event_id") == 301 and st.get("vsync", 0) >= 5200:
            break
        time.sleep(0.05)
    end_ev = st.get("event_id")
    rpc(s, {"cmd": "stop_game"})
    s.close()
    _, err = p.communicate(timeout=20)
    assert p.returncode == 0, f"Besaid departure skip failed (rc={p.returncode}):\n{err[-1000:]}"
    assert "Goodbye." in err, f"expected Besaid departure 'Goodbye.' line:\n{err[-1000:]}"
    assert end_ev == 301, f"cutscene skip did not advance past Besaid departure into event 301 (got {end_ev}):\n{err[-1000:]}"
    active_v = finished_v = None
    for line in err.splitlines():
        if "cutscene skip: active" in line and active_v is None:
            active_v = int(line.split("]")[0].split()[-1])
        elif "cutscene skip: finished" in line and active_v is not None and finished_v is None:
            finished_v = int(line.split("]")[0].split()[-1])
    assert active_v is not None, f"cutscene skip never activated:\n{err[-1000:]}"
    assert finished_v is None or (finished_v - active_v) >= 200, (
        f"cutscene skip stopped immediately during Besaid departure ({active_v} -> {finished_v})"
    )
    print(f"PASS: Besaid departure cutscene skip stays active ({active_v} -> {finished_v}, reached event {end_ev})")


def test_walkable_without_menu_stops_cutscene_skip(ffx, disc, tmp):
    """Event 381 (Yuna's sphere) lets the player walk while menu & minimap are disabled;
    cutscene skip must finish immediately instead of staying active during normal walking."""
    card = tmp / "card_381"
    card.mkdir()
    pad = tmp / "ev381_skip.pad"
    pad.write_text(
        "1400 4 START\n"
        "1570 4 DOWN\n"
        "1610 4 CROSS EVERY=60 UNTIL=1820\n"
        "2300 45 START SELECT\n"
    )
    r = subprocess.run([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--cutscene-skip", "--probe", "event:381", "--probe-at", "1850",
        "--pad", str(pad), "--vsyncs", "2560", "--hang", "30"
    ], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, f"event 381 skip run failed:\n{r.stderr[-1000:]}"
    skips = [l.split("cutscene skip: ")[1] for l in r.stderr.splitlines() if "cutscene skip: " in l]
    assert skips and skips[0].startswith("active"), f"expected skip activation in event 381, got {skips}"
    assert skips[-1].startswith("finished"), f"cutscene skip stayed active while walking in event 381: {skips}"
    print(f"PASS: event 381 walkable scene without menu/minimap finishes cutscene skip ({skips})")


def test_quickload_during_event_effect(ffx, disc, tmp):
    """Quick load while the effect of a scene is loaded (event 70 begins with one) must be refused: leaving the event then
    stops the game in MsEventEffectFree."""
    card = tmp / "card_effect"
    card.mkdir()
    pad = tmp / "effect.pad"
    pad.write_text("1400 4 START\n1570 4 DOWN\n1610 4 CROSS EVERY=60 UNTIL=2020\n")
    port = 19969
    p = subprocess.Popen([
        ffx, "--disc", disc, "--card", str(card), "--renderer", "null", "--sound", "null",
        "--clock", "20260101120000", "--probe", "event:70", "--probe-at", "2050",
        "--pad", str(pad), "--atel-debug", "--atel-debug-port", str(port), "--hang", "30"
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    s = connect_dbg(port)
    for _ in range(1000):
        st = rpc(s, {"cmd": "status"})
        if not st or st.get("event_id") == 70:
            break
        time.sleep(0.01)
    assert st.get("event_id") == 70, f"did not reach event 70 (got {st})"
    rpc(s, {"cmd": "quicksave"})
    # The effect comes and goes at its own time: ask for it instead of waiting for a fixed time.
    tries = 0
    end = time.monotonic() + 20
    while tries < 5 and time.monotonic() < end:
        st = rpc(s, {"cmd": "status"})
        assert st, "the game stopped after a quick load during an event effect"
        if st["event_effect"]:
            rpc(s, {"cmd": "quickload"})
            tries += 1
    assert tries == 5, "the effect of event 70 was not seen"
    assert rpc(s, {"cmd": "status"}), "the game stopped after a quick load during an event effect"
    rpc(s, {"cmd": "stop_game"})
    s.close()
    _, err = p.communicate(timeout=20)
    assert p.returncode == 0, f"quick load during an event effect failed (rc={p.returncode}):\n{err[-1000:]}"
    assert "quicksave: event 70" in err and "quickload: unavailable here" in err, err[-1000:]
    print("PASS: quick load is refused while an event effect is loaded")


def main():
    if len(sys.argv) < 2:
        print("usage: test_features_runtime.py <ffx_binary>", file=sys.stderr)
        sys.exit(2)
    ffx = sys.argv[1]
    disc = find_disc()
    with tempfile.TemporaryDirectory(prefix="ffx_feat_test_") as td:
        tmp = Path(td)
        test_boot_preserves_autosave(ffx, disc, tmp)
        test_soft_reset_with_cutscene_skip(ffx, disc, tmp)
        test_cutscene_skip_closes_subtitles(ffx, disc, tmp)
        test_quickload_during_event_effect(ffx, disc, tmp)
        test_besaid_departure_cutscene_skip(ffx, disc, tmp)
        test_walkable_without_menu_stops_cutscene_skip(ffx, disc, tmp)
        test_load_save_quicksave_quickload_autosave(ffx, disc, tmp)
        test_new_game_cutscene_skip_and_autosave(ffx, disc, tmp)


if __name__ == "__main__":
    main()
