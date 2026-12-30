#!/usr/bin/env python3
"""Linux, as root: plays an Xbox 360 controller through uinput and checks what the save editor makes of it.

    sudo python3 virtual_pad.py path/to/examples/pad
"""
import subprocess, sys, time
from evdev import AbsInfo, UInput, ecodes as e

STICK, CROSS = AbsInfo(0, -32768, 32767, 16, 128, 0), AbsInfo(0, -1, 1, 0, 0, 0)
BUTTONS = [e.BTN_SOUTH, e.BTN_EAST, e.BTN_NORTH, e.BTN_WEST, e.BTN_TL, e.BTN_TR, e.BTN_SELECT, e.BTN_START, e.BTN_MODE,
           e.BTN_THUMBL, e.BTN_THUMBR]
AXES = [(a, STICK) for a in (e.ABS_X, e.ABS_Y, e.ABS_RX, e.ABS_RY)] + [(a, AbsInfo(0, 0, 255, 0, 0, 0)) for a in (e.ABS_Z, e.ABS_RZ)] \
    + [(a, CROSS) for a in (e.ABS_HAT0X, e.ABS_HAT0Y)]
KEY, ABS = e.EV_KEY, e.EV_ABS
# The driver of this controller reports X as BTN_X, which has the number of BTN_NORTH.
STEPS = [
    (KEY, e.BTN_SOUTH, 1, "enter"), (KEY, e.BTN_EAST, 1, "escape"), (KEY, e.BTN_X, 1, "undo"), (KEY, e.BTN_START, 1, "save"),
    (KEY, e.BTN_TL, 1, "previous page"), (KEY, e.BTN_TR, 1, "next page"),
    (ABS, e.ABS_HAT0Y, -1, "up"), (ABS, e.ABS_HAT0Y, 1, "down"), (ABS, e.ABS_HAT0X, -1, "left"), (ABS, e.ABS_HAT0X, 1, "right"),
    (ABS, e.ABS_Y, -32768, "up"), (ABS, e.ABS_Y, 32767, "down"), (ABS, e.ABS_X, -32768, "left"), (ABS, e.ABS_X, 32767, "right"),
]

with UInput({KEY: BUTTONS, ABS: AXES}, name="Microsoft X-Box 360 pad", vendor=0x45E, product=0x28E, version=0x110,
            bustype=e.BUS_USB) as pad:
    time.sleep(2)
    program = subprocess.Popen([sys.argv[1], "10"], stdout=subprocess.PIPE, text=True)
    assert program.stdout.readline() == "ready\n"
    time.sleep(1)

    def play(kind, code, value, seconds):
        for v in (value, 0):
            pad.write(kind, code, v)
            pad.syn()
            time.sleep(seconds)

    for kind, code, value, _ in STEPS:
        play(kind, code, value, 0.1)
    play(ABS, e.ABS_HAT0Y, 1, 0.8)      # held down: goes on by itself
    got = program.communicate()[0].split("\n")[:-1]

want = [name for *_, name in STEPS]
held = got[len(want):]
print("\n".join(got))
assert got[:len(want)] == want, f"expected {want}"
assert set(held) == {"down"} and 4 <= len(held) <= 9, f"held for 0.8 s: {held}"
print("virtual controller: passed")
