"""Save and reload at nineteen checkpoints from the highway to the S.S. Winno."""
import argparse
import hashlib
from itertools import zip_longest
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SAVE = """\
65100 372 UP
65472 180 RIGHT
65432 5 CROSS EVERY=24 UNTIL=65932
"""


# The voiced scene needs one more conversation to start the tutorial. Walk around
# the crew, select the sphere and confirm overwriting slot 1 on the temporary card.
SHIP_SAVE = {
    "null": """\
38300 500 UP LEFT
38300 6 CROSS EVERY=48 UNTIL=40200
39350 5 UP
""",
    "iop": """\
38300 500 UP LEFT
38300 6 CROSS EVERY=48 UNTIL=44300
45500 24 UP RIGHT
45524 500 UP LEFT
45572 6 CROSS EVERY=48 UNTIL=47400
46508 5 UP
""",
}


def beach_save(sound):
    # At the bridge, the voiced dialogue leaves Lulu ready one turn earlier.
    # Map 66 loads later with sound (and SPU Sort takes 14 more fields once
    # sample loop addresses are preserved). Keep walking into the beach.
    attack = ("36000 5 CROSS EVERY=48 UNTIL=38820" if sound == "iop" else
              "36000 5 CROSS EVERY=48 UNTIL=39070\n39610 5 CROSS\n39650 5 CROSS")
    down = 256 if sound == "iop" else 238
    return f"""{attack}
40110 5 DOWN
40150 5 CROSS
40190 5 RIGHT
40230 5 CROSS EVERY=48 UNTIL=42280
42300 899 RIGHT
43500 100 RIGHT
43705 166 DOWN RIGHT
43905 209 LEFT
44165 265 DOWN
44455 104 DOWN RIGHT
44584 41 LEFT
44625 84 DOWN
44725 {down} DOWN
45204 62 RIGHT
45248 5 CROSS EVERY=48 UNTIL=45545
45575 25 UP LEFT
45582 5 CROSS EVERY=48 UNTIL=45820
45860 5 UP
45900 5 CROSS
"""


def inn_save(sound):
    # The voiced conversation after the Sending ends later. Walk to the sphere
    # once the child in front of the counter has moved out of the way.
    delay = 1936 if sound == "iop" else 0
    return f"""16135 5 CROSS EVERY=48 UNTIL={18000 + delay}
{18725 + delay} 30 UP RIGHT
{18845 + delay} 17 RIGHT
{18870 + delay} 5 CROSS
{19130 + delay} 6 UP
{19145 + delay} 5 CROSS
{19375 + delay} 5 CROSS EVERY=48 UNTIL={19630 + delay}
{19690 + delay} 5 UP
{19735 + delay} 5 CROSS
"""


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def comparable(lines):
    # Raw EE includes relocated heap links. The Sphere Grid also puts native
    # stack references into scratchpad after reaching the ship.
    ship = False
    for line in lines:
        if line.endswith("] event: 71"):
            ship = True
        if "] state " in line:
            stable, _, raw = line.partition(" ee=")
            yield stable if ship else stable + " scratch=" + raw.split(" scratch=")[1]
        elif re.match(r"^\[ffx \d+\] (event:|map:|battle status:|fighter |menu mode:|movie mode:|message window )", line):
            yield line


def same_replay(traces, saves):
    for left, right in zip_longest(*(comparable(lines) for lines in traces)):
        if left != right:
            print("First difference in ruins replay", left, right, sep="\n")
            return False
    if saves[0] != saves[1]:
        print("Different ship saves at file offset", hex(next(
            i for i, pair in enumerate(zip_longest(*saves)) if pair[0] != pair[1])))
        return False
    return True


def play(args, card, pad, script, end, steps, trace=None, position=None):
    pad.write_text(script)
    command = [args.program, "--disc", args.disc, "--sound", args.sound, "--clock", "20260101120000",
               "--card", str(card), "--pad", str(pad), "--check-heap", "--vsyncs", str(end)]
    if trace is not None:
        command.extend(["--state-every", "500"])
        print("Replay", command)
    elif position:
        command.extend(["--state-every", str(end)])
    run = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=1800)
    lines = run.stdout.decode("utf-8", "replace").splitlines()
    if trace is not None:
        trace.extend(lines)
        samples = [int(line.split()[1][:-1]) for line in lines if "] state " in line]
        if samples != [1, *range(500, end + 1, 500)]:
            print("Missing replay samples", samples)
            return False
    if position:
        sample = next((line for line in lines if line.startswith(f"[ffx {end}] state ")), "")
        if f" player={position} " not in sample:
            print("Expected player position", position, "at", end, "got", sample)
            return False
    if args.sound == "iop":
        steps = ["sound: the driver runs"] + steps
    at = 0
    for step in steps:
        found = next((i for i in range(at, len(lines)) if re.sub(r"^\[ffx \d+\] ", "", lines[i]) == step), None)
        if found is None:
            print("Missing", step)
            break
        print(lines[found])
        # A dropped CD polling argument moved this transition by 96 fields on arm64.
        if step == "event: 384":
            expected = 15008 if args.sound == "iop" else 14886
            if lines[found] != f"[ffx {expected}] {step}":
                print("Expected event 384 at vertical blank", expected)
                return False
        at = found + 1
    else:
        if not run.returncode and not any("heap reports an error" in line for line in lines):
            return True
    print("Exit code", run.returncode)
    print("\n".join(lines[-40:]))
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program")
    parser.add_argument("--sound", choices=("null", "iop"), default="null")
    parser.add_argument("--disc", default=os.environ.get("FFX_DISC"))
    parser.add_argument("--save-card", type=Path, help="copy the verified lodge card to a new directory")
    args = parser.parse_args()
    if not args.disc or not Path(args.disc).is_file():
        print("skipped: no disc image (FFX_DISC)")
        return 77
    with tempfile.TemporaryDirectory() as folder:
        card, pad = Path(folder) / "card", Path(folder) / "input.pad"
        # Stop the highway script before its final walk. Let the second battle finish on every host.
        opening = "".join(line for line in (HERE / "new_game.pad").read_text().splitlines(keepends=True)
                          if not line[:1].isdigit() or int(line.split()[0]) < 63600)
        if not play(args, card, pad, opening + SAVE, 67000, ["event: 389", "fighter 20: 0 of 2400 HP",
                                                           "battle status: 0", "menu mode: 2097152"]):
            return 1
        slots = [d for d in card.iterdir() if d.is_dir() and (d / d.name).is_file()]
        if len(slots) != 1 or not (slots[0] / slots[0].name).stat().st_size:
            print("Expected one nonempty save on a new card")
            return 1
        slot = slots[0] / slots[0].name

        def replay(name, end, steps, extra="", *, overwrite=True, trace=None, position=None):
            previous = slot.read_bytes()
            script = (HERE / name).read_text() + extra
            if not play(args, card, pad, script, end, ["menu mode: 1048576", *steps], trace, position):
                return False
            if overwrite:
                current = slot.read_bytes() if slot.is_file() else b""
                if len(current) != len(previous) or current == previous:
                    print(name, "did not replace slot 1 with a new save of the same size")
                    return False
            return True

        steps = [
            "event: 389", "map: 18", "event: 367",
            "battle status: 1", "fighter 0: 520 of 520 HP", "fighter 2: 1030 of 1030 HP",
            "battle status: 0", "event: 384", "map: 586",
            "event: 385", "map: 226", "event: 48", "map: 30", "menu mode: 0", "event: 49", "map: 32",
            "battle status: 1", "battle status: 0", "battle status: 1", "battle status: 0",
            "event: 50", "map: 33", "event: 63", "map: 34", "menu mode: 2097152",
        ]
        script = "load_game_sound.pad" if args.sound == "iop" else "load_game.pad"
        if not replay(script, 49300, steps):
            return 1
        steps = [
            "event: 63", "map: 34", "event: 74", "map: 37",
            "message window 1: .0Obtained .0!", "event: 63", "map: 34", "event: 52", "map: 36",
            "message window 1: .0Obtained .0!", "event: 63", "map: 34", "event: 165", "map: 15",
            "event: 63", "map: 34", "battle status: 1", "battle status: 0", "battle status: 1",
            "fighter 20: 0 of 1500 HP", "battle status: 0", "event: 71", "map: 50",
            "menu mode: 8388609", "event: 0", "map: 1", "event: 71", "map: 50", "menu mode: 2097152",
        ]
        if args.sound == "iop":
            hall = Path(folder) / "hall"
            shutil.copytree(card, hall)
            inputs = [args.program, HERE / "ruins.pad", hall / slot.relative_to(card)]
            hashes = [digest(p) for p in inputs]
            print("SHA-256 of binary, ruins.pad and hall save", *hashes)
            traces, saves = [[], []], []
            passed = True
            for i, trace in enumerate(traces):
                if i:
                    shutil.rmtree(card)
                    shutil.copytree(hall, card)
                passed &= replay("ruins.pad", 48200, steps, SHIP_SAVE["iop"], trace=trace)
                saves.append(slot.read_bytes() if slot.exists() else b"")
                if [digest(p) for p in inputs] != hashes:
                    print("Replay inputs changed")
                    passed = False
            if not same_replay(traces, saves) or not passed:
                failure = Path(tempfile.mkdtemp(prefix="ffx-ruins-"))
                shutil.copytree(hall, failure / "hall")
                shutil.copy2(pad, failure / pad.name)
                for i, lines in enumerate(traces):
                    (failure / f"run{i}.log").write_text("\n".join(lines) + "\n")
                print("Ruins inputs and logs retained at", failure)
                return 1
            print("Matched two ruins replays, 97 memory samples and the ship save")
        elif not replay("ruins.pad", 41000, steps, SHIP_SAVE["null"]):
            return 1
        steps = ["event: 71", "map: 50", "event: 288", "map: 51",
                 "battle status: 1", "fighter 20: 0 of 50 HP", "battle status: 0",
                 "event: 64", "map: 57", "menu mode: 2097152"]
        if not replay("ship.pad", 12400, steps):
            return 1
        steps = [
            "event: 64", "map: 57", "battle status: 1", "battle status: 0",
            "battle status: 1", "fighter 20: 2200 of 2200 HP", "fighter 20: 0 of 2200 HP",
            "battle status: 0", "event: 380", "map: 58", "event: 71", "map: 50", "menu mode: 2097152",
        ]
        if not replay("underwater.pad", 49800, steps):
            return 1
        steps = ["event: 71", "map: 50", "event: 70", "map: 65", "menu mode: 2097152"]
        if not replay("return.pad", 15100, steps):
            return 1
        steps = ["event: 70", "map: 65", "movie mode: 1", "movie mode: 0",
                 "message window 0: .4/Okay! Back to the village./I'll get you somethin'!",
                 "event: 20", "map: 67", "event: 41", "map: 68",
                 "battle status: 1", "battle status: 0", "battle status: 1", "battle status: 0",
                 "battle status: 1", "battle status: 0", "event: 67", "map: 71", "event: 69", "map: 72",
                 "event: 67", "map: 71", "menu mode: 2097152"]
        if not replay("besaid.pad", 47500, steps):
            return 1
        steps = ["event: 67", "map: 71", "event: 69", "map: 72", "event: 133", "map: 75",
                 "message window 0: .4/Go ahead, you try.", "event: 60", "map: 77", "menu mode: 2097152"]
        if not replay("crossroads.pad", 14800, steps):
            return 1
        # Scene probes need the lodge before the temple visit.
        lodge = Path(folder) / "lodge"
        if args.save_card:
            shutil.copytree(card, lodge)
        steps = ["event: 60", "map: 77", "event: 17", "map: 75", "event: 84", "map: 85",
                 "message window 0: .0/What's a high summoner?", "message window 0: /So what he meant..."]
        steps += [
            "event: 145", "map: 82", "event: 191", "map: 14", "event: 145", "map: 82",
            "event: 17", "map: 75", "event: 42", "map: 85", "event: 122", "map: 86",
            "message window 0: /.0Removed .)Glyph Sphere.'.",
            "message window 0: /.0Inserted .)Glyph Sphere.'.",
            "message window 0: /.0Removed .)Besaid Sphere.'.",
            "message window 0: /.0Inserted .)Besaid Sphere.'.",
            "message window 0: /.0Removed .)Destruction Sphere.'.",
            "message window 0: /.0Inserted .)Destruction Sphere.'.",
            "message window 1: .0Obtained .0!", "message window 0: .4/Me? I'm a guardian.",
            "event: 103", "map: 89", "movie mode: 1",
            "message window 0: /I've done it./I have become a summoner!", "movie mode: 0",
            "event: 42", "map: 85", "event: 83", "map: 75",
            "message window 0: .4/Wait till you see this!", "effect overlay 208",
            "menu mode: 524296", "event: 100", "map: 76",
            "message window 0: .4/Hm? Ready for bed?", "event: 68", "map: 78",
            "event: 252", "map: 65", "message window 0: .0/Where's that boat?",
            "event: 68", "map: 78", "movie mode: 1", "movie mode: 0",
            "event: 60", "map: 77", "menu mode: 2097152",
        ]
        if not replay("lodge.pad", 104300, steps):
            return 1
        steps = ["event: 60", "map: 77", "event: 17", "map: 75",
                 "message window 0: .4/Hey! Sleepyhead!",
                 "message window 0: .4/Yeah, use it well!", "event: 69", "map: 72",
                 "battle status: 1", "fighter 20: 0 of 125 HP", "fighter 21: 0 of 95 HP",
                 "battle status: 0", "battle status: 1", "fighter 20: 320 of 320 HP",
                 "message window 0: .5/This one here is a/water fiend, which means...",
                 "fighter 20: 0 of 320 HP", "battle status: 0", "event: 67", "map: 71",
                 "message window 0: .0.0Pray./.1Just watch.", "message window 0: .4/That should do it!",
                 "menu mode: 2097152"]
        if not replay("dawn.pad", 30200, steps):
            return 1
        steps = ["event: 67", "map: 71", "event: 21", "map: 69", "battle status: 1",
                 "fighter 20: 750 of 750 HP", "fighter 20: 0 of 750 HP", "battle status: 0"]
        steps += ["event: 22", "map: 70", "battle status: 1", "fighter 20: 1400 of 1400 HP",
                  "fighter 8: command 3100", "fighter 20: 0 of 1400 HP", "battle status: 0",
                  "battle status: 1", "fighter 20: 1400 of 1400 HP", "fighter 20: 0 of 1400 HP",
                  "battle status: 0", "battle status: 1", "fighter 22: 320 of 320 HP",
                  "fighter 20: 0 of 95 HP", "fighter 21: 0 of 125 HP", "fighter 22: 0 of 320 HP",
                  "battle status: 0", "event: 20", "map: 67", "event: 19", "map: 66",
                  "menu mode: 2097152"]
        if not replay("promontory.pad", 46200, steps, beach_save(args.sound)):
            return 1
        steps = ["event: 19", "map: 66", "message window 0: .1/Goodbye.",
                 "event: 301", "map: 95", "message window 2: .%/Kilika Port",
                 "event: 148", "map: 99", "message window 0: /.3 XXIII, merchant extraordinaire!",
                 "menu mode: 2097152"]
        if not replay("jetty.pad", 21000, steps):
            return 1
        # Different attack sequences after the voiced tutorial change when Valefor leaves the fight.
        battle, end = ("sin_sound.pad", 95725) if args.sound == "iop" else ("sin.pad", 98225)
        steps = ["event: 148", "map: 99", "event: 301", "map: 95", "event: 61", "map: 97",
                 "battle status: 1", "fighter 23: 2000 of 2000 HP", "battle status: 0",
                 "movie mode: 1", "movie mode: 0", "event: 282", "map: 106",
                 "battle status: 1", "fighter 20: 2000 of 2000 HP", "fighter 20: 0 of 2000 HP",
                 "battle status: 0", "movie mode: 1", "movie mode: 0", "event: 220", "map: 105",
                 "event: 139", "map: 115", "event: 43", "map: 116", "menu mode: 2097152"]
        if not replay("corridor.pad", end, steps, (HERE / battle).read_text()):
            return 1
        steps = ["event: 43", "map: 116", "event: 53", "map: 125", "movie mode: 1", "movie mode: 0",
                 "event: 152", "map: 127", "menu mode: 2097152"]
        if not replay("dock.pad", 21961 if args.sound == "iop" else 20025, steps, inn_save(args.sound)):
            return 1
        steps = ["event: 152", "map: 127", "event: 46", "map: 126", "event: 16", "map: 117",
                 "message window 1: .4/Temple's beyond the/jungle there. Let's go!", "event: 46", "map: 126",
                 "event: 152", "map: 127", "event: 46", "map: 126", "event: 18", "map: 131", "menu mode: 2097152"]
        if not replay("inn.pad", 26103, steps):
            return 1
        if not replay("woods.pad", 2300, ["event: 18", "map: 131"], overwrite=False,
                      position="c28b1465,c1dc20ef,c3f652ac"):
            return 1
        walk, end = ("woods_walk_sound.pad", 33330) if args.sound == "iop" else ("woods_walk.pad", 29720)
        steps = ["event: 18", "map: 131", "battle status: 1", "fighter 20: 0 of 520 HP", "battle status: 0",
                 "battle status: 1", "fighter 20: 0 of 140 HP", "fighter 21: 0 of 300 HP", "battle status: 0",
                 "battle status: 1", "fighter 20: 0 of 140 HP", "fighter 21: 0 of 110 HP", "battle status: 0",
                 "battle status: 1", "fighter 20: 0 of 140 HP", "fighter 21: 0 of 300 HP", "fighter 22: 0 of 110 HP",
                 "battle status: 0", "event: 65", "map: 132", "menu mode: 2097152"]
        if not replay("woods.pad", end, steps, (HERE / walk).read_text()):
            return 1
        if not replay("pilgrimage.pad", 2300, ["event: 65", "map: 132"], overwrite=False,
                      position="c166d48f,c28bfd8a,4336a544"):
            return 1
        walk, end = ("geneaux_sound.pad", 48300) if args.sound == "iop" else ("geneaux.pad", 43900)
        steps = ["event: 65", "map: 132", "battle status: 1", "fighter 21: 0 of 450 HP", "fighter 22: 0 of 450 HP",
                 "fighter 8: command 3100", "fighter 20: 0 of 3000 HP", "battle status: 0",
                 "event: 78", "map: 134", "event: 96", "map: 135", "menu mode: 2097152"]
        if not replay("pilgrimage.pad", end, steps, (HERE / walk).read_text()):
            return 1
        if not replay("great_hall.pad", 2300, ["event: 96", "map: 135"], overwrite=False,
                      position="42391cd6,407f9ab1,41a0374d"):
            return 1
        # The approach to Wakka in the chamber differs with voices.
        # Both routes meet at the confirmation of Ifrit's name.
        chamber = "ifrit_sound.pad" if args.sound == "iop" else "ifrit.pad"
        walk = "".join((HERE / name).read_text() for name in ("cloister.pad", chamber, "lord_ochu.pad"))
        steps = ["event: 96", "map: 135", "event: 44", "map: 138", "event: 108", "map: 139",
                 "event: 45", "map: 140", "menu mode: 524297", "event: 78", "map: 134", "event: 297", "map: 10",
                 "event: 78", "map: 134", "event: 18", "map: 131", "battle status: 1", "fighter 20: 0 of 140 HP",
                 "fighter 9: command 3100", "fighter 21: 0 of 300 HP", "fighter 22: 0 of 110 HP", "battle status: 0",
                 "battle status: 1", "fighter 20: 4649 of 4649 HP", "fighter 9: command 3100", "fighter 8: command 3100",
                 "fighter 0: 0 of 520 HP", "fighter 0: 260 of 520 HP", "fighter 20: 0 of 4649 HP", "battle status: 0",
                 "menu mode: 2097152"]
        if not replay("great_hall.pad", 93560, steps, walk):
            return 1
        if not replay("woods.pad", 2300, ["event: 18", "map: 131"], overwrite=False,
                      position="c28b1465,c1dc20ef,c3f652ac"):
            return 1
        steps = ["event: 18", "map: 131", "event: 46", "map: 126", "event: 16", "map: 117",
                 "event: 94", "map: 147", "event: 167", "map: 152", "event: 237", "map: 149", "menu mode: 2097152"]
        if not replay("woods.pad", 13000, steps, (HERE / "embark.pad").read_text()):
            return 1
        if not replay("winno.pad", 2300, ["event: 237", "map: 149"], overwrite=False,
                      position="c14a9b2d,80000000,427dc031"):
            return 1
        if args.save_card:
            shutil.copytree(lodge, args.save_card)
    print("passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
