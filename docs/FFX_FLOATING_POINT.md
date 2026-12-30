# FFX floating-point bugs reported by PS2 emulators

Two collision errors reproduced in the PAL port on macOS arm64 with
SCES-50490, null sound and a fixed clock. The fixes apply with or without
`--fix-fpu`. Both failures involve finite coordinates. Neither requires
changing the global rounding mode. The comparison build was `ee54aa7c`,
with the earlier battle checks on `6f0b6924`. Visual checks used the
software renderer. No physical PS2 was used as a reference.

Run `ctest --test-dir build -R '^map_collision$'` for the
[coordinate tests](../tests/map_collision.c). They need no disc. The
scene checks below require a PAL disc and a copy of the lodge card.

## Omega Ruins lift

[PCSX2 #8228](https://github.com/PCSX2/pcsx2/issues/8228) reports Tidus
falling through the lift as he jumps. The [follow-up test](https://github.com/PCSX2/pcsx2/issues/8228#issuecomment-1897124053)
changed EE division rounding before loading the area. In the port, this
is a floor selection error at the end of the ascent. Tidus recovers and
continues across the upper level. The descent worked in this replay.

1. [Sg_IdSetPtr](../src/game/id/map_id.c#L30) computes the collision scale
   once on map load. For map 590, `282.6819153f / 10.0f` gives `28.26819229f`.
2. Between vertical blanks 3495 and 3496, [Sg_IdChrMove](../src/game/id/map_id.c#L542)
   converts world Y `230.471069336` to collision Y `6515.00048828125`.
   That is one binary32 step greater than the upper platform Y of `6515`.
3. In the baseline, [Sg_IdFindTriangle](../src/game/id/map_id.c#L144) skips candidates
   where `(float)y < pos[1]`. It rejects upper triangle 3459 and accepts
   lower triangle 1751 at `7485`. Y increases downwards.
4. [Gravity mode 1](../src/game/chr/ch_calc.c#L1050) sets Y to the selected
   ground height. At blank 3496 Tidus is at `264.785248` instead of about
   `230.471`. The erroneous drop is about 34.31 world units. Both
   `--fix-fpu` and `--bugfixes off` produced the same trajectory.

### Fix and alternatives

[Sg_IdCanLand](../include/ffx/id_map.h) allows a single binary32 step
past a flat floor only when all three vertices match the integer height.
This keeps the original threshold for slopes, where the integer height
has already been truncated. On the fixed build, blank 3496 gives
Y `230.471054` on triangle 3459 and blank 4394 gives Y `264.785248` on
triangle 1750, with either flag setting.

Each alternative below started with a fresh map load.

- Rounding only the positive map scale division toward zero gives
  `28.26819038f`. The same world Y maps to exactly `6515`. Tidus selects
  triangle 3459 going up and 1750 going down. This also moved the start
  of Baaj event 63 from blank 45530 to 45532 in `tests/load_game.pad`.
- Rounding only the final division in `Sg_IdGetHeight` downward still
  produced the drop. Keeping the candidate height as a float instead of
  converting it to an integer also failed. The platform height was already
  exactly `6515`.
- Letting the floor comparison accept the next representable float above
  the candidate also preserved both landings. Event, map, battle, fighter
  and menu logs matched the baseline in `load_game.pad`, `return.pad` and
  `besaid.pad`. The final fix limits this tolerance to flat triangles.

### Reproduction

Use a copy of the lodge card from [the scene tests](PLATFORM.md#disc-and-menu-probes).
The following temporary instrumentation goes in
[`ffxWatchGame`](../port/platform/report.c#L120), immediately before
`change("event", ...)`. It places Tidus on the approach once. Controller
input activates the lift, and the game runs both jumps. During scripted
movement the player handle can be null, so follow character ID 1.

```c
if (ffxVsyncCount == 3020 && save->location.map == 590 && Sg_GetPlayer()) {
    extern void Ch_SetPos3(Chr *, float, float, float);
    Ch_SetPos3(Sg_GetPlayer(), 366.0f, 263.0f, 681.056f);
}
if (ffxVsyncCount >= 3400 && ffxVsyncCount <= 4450) {
    for (int j = 0; j < g_ChrPoolCount; j++) {
        const Chr *p = &g_ChrPool[j];
        if (p->active && p->id == 1)
            ffxLog("lift %.9g %d", p->position.y, p->clothState.s.triangleIndex);
    }
}
```

Rebuild the diagnostic binary. With `FFX_DISC` pointing to the PAL image,
run from the project root using the paths to that binary and card copy.

```sh
cat > omega.pad <<'EOF'
1400 4 START
1610 4 CROSS EVERY=60 UNTIL=1800
3040 40 RIGHT
3740 95 DOWN
EOF
./build/ffx --disc "$FFX_DISC" --card /path/to/lodge-copy --sound null \
  --clock 20260101120000 --pad omega.pad --probe event:258 --probe-party \
  --encounters none --vsyncs 4750 --fix-fpu
```

Check for event 258, map 590. A successful ascent stays near Y 230.47
at blank 3496. The return trip should reach Y 264.79 at blank 4394.
Checking only the final position would miss the bug.

## Airship hymn

[PCSX2 #10885](https://github.com/PCSX2/pcsx2/issues/10885) describes
Yuna drifting out of frame as the hymn starts. In event 255, map 388,
the camera path changed very little between rounding experiments. At
blank 2115 the movable actor 102 and fixed actor 2 shared the same XZ
coordinates `(-235.327316, 346.810883)`. The zero separation vector in
[Sg_ChrPushApart](../src/game/id/map_id.c#L611) left actor 102 on triangle
1214. During the close-up her face went off the right edge.

Rounding just the XZ map-to-world divisions toward zero gave the fixed
actor, present for six extra updates, a slightly smaller Z. The normal
collision response then moved actor 102 along the edge to triangle 1274.
Applying this rounding to every conversion can also move idle characters.

The fix uses one and two such conversions to estimate the direction only
when two stationary actors with map collision coincide exactly and one
is fixed. The assumption is that the fixed actor was there first. Both
positions remain unchanged by the estimate. The existing push and slide
code places Yuna at XZ `(-232.555, 348.665)`. If both conversions agree,
the old zero direction is preserved. The result is a local approximation
of the observed path, without event IDs or hard-coded placement.

### Reproduction

In the same `ffxWatchGame` hook as above, set story progress just before
the probe request. Use a disposable card copy.

```c
if (ffxVsyncCount == 2049)
    TkGetSaveEventAddress()->eventVars.fields.storyProgress = 2990;
```

```sh
cat > hymn.pad <<'EOF'
1400 4 START
1610 4 CROSS EVERY=60 UNTIL=1800
2300 5 CROSS EVERY=48 UNTIL=4000
EOF
./build/ffx --disc "$FFX_DISC" --card /path/to/lodge-copy --sound null \
  --clock 20260101120000 --pad hymn.pad --probe event:255 --probe-party \
  --encounters none --vsyncs 4000 --renderer soft --sparse --fix-fpu \
  --screenshot 2950 a.png --screenshot 3230 b.png \
  --screenshot 3580 c.png --screenshot 3850 d.png
```

Yuna's face stays in frame in all four captures. Replacing `--fix-fpu`
with `--bugfixes off` produced identical captures.

## Facing and movement

[Play! for SLUS-20312](https://github.com/jpd002/Play-/blob/fcca0c4ad8dc6cbc4f182194a067247a9c564f7c/GameConfig.xml#L43-L46)
sets downward rounding for two blocks. Checking the US executable against
the decompilation identifies `0x00120F9C` inside
[`Sg_IdGetHeight`](../src/game/id/map_id.c#L88) and `0x001ABDDC` inside
[`MsVectorRect2Polar`](../src/game/battle/ms_vector.c#L247).
These addresses identify useful places to investigate. The scale division
above is in a separate function.

[PCSX2 #760](https://github.com/PCSX2/pcsx2/issues/760) describes Tidus
and Geosgaeno facing away from each other, and Klikk facing away after
Rikku joins. The port explicitly handles zero X and zero horizontal length
when calculating yaw and pitch. These branches work independently of
`--fix-fpu`. [Camera yaw](../src/game/battle/ms_camera.c#L1821) also calls
this function and feeds [player movement](../src/game/main/sg_player.c#L444).

Using the [save/load sequence](../tests/save_load.py), sample position
and rotation every four vertical blanks while battle status is 1. Exclude
samples with movement or turning in progress. Compare the actor's forward
vector `(cos(rot), sin(rot))` with the XZ direction to its opponent, or to
the party midpoint for Klikk. No negative dot products occurred in 101
paired Geosgaeno samples or 760 Klikk samples before defeat. The recorded
traces matched with the guard on and off.

For the reverse-controls report in #10885, press Up, Right, Down and
Left for 18 blanks each starting at 3080, 3150, 3220 and 3290. In 198
event probes, 10,710 samples reached `Ch_SetDir` with nonzero input,
no forced direction and zero direction offset. Compare the commanded
angle with `atan2(targetZ-eyeZ, targetX-eyeX) - atan2(fy, fx)`. No
negative dot products occurred. This checks input direction before
wall collisions and scripted movement.

## Other scene checks

- [Airship takeoff](https://github.com/PCSX2/pcsx2/issues/8228#issuecomment-1974910141).
  Run event 194 with the hymn pad extended to 9080, without the story
  override. Cid (8449) moved about 48.5 world units between blanks
  4604 and 4992, then 70.8 between 8316 and 8532. He crossed the deck
  in the rendered frames.
- [Yojimbo's cloak](https://github.com/PCSX2/pcsx2/issues/7424).
  Run event 308 with `--probe-max --encounters none --vsyncs 9600`
  and [the Zanmato input](../tests/yojimbo.pad). Summon overlay 430
  started at 4741 and Zanmato overlay 434 at 7443. The cloth vertex
  hashes after blank 4700 matched with `--fix-fpu` versus `--bugfixes off`.
  No non-finite coordinates were observed. Software captures matched
  at 6800, 7400, 7510, 7560, 7880, 8230, 8500, 8560 and 8680. Use the
  same capture list for both runs with `--sparse`, as earlier frames
  affect compositing. Sparse captures cannot exclude intermittent flicker.
- Running [scenes.py](../tests/scenes.py) for 320 events and 311 maps
  gave the same results before and after the fixes. Fourteen direct map
  loads crashed in both builds. All fourteen are listed among the
  [known exceptions](../tests/scenes_known.txt). Three other maps listed
  as crashes (5, 8, 398) loaded in both builds. These short startup tests
  do not cover every cutscene or story state.

## Emulator settings and remaining checks

[PCSX2's PAL profile](https://github.com/PCSX2/pcsx2/blob/7b97781fd682aee9052b3e70b9240ccf2e6adba5/bin/resources/GameIndex.yaml#L4895-L4910)
uses positive EE rounding, full EE clamping and extra VU0 clamping.
[PR #11958](https://github.com/PCSX2/pcsx2/pull/11958) documents the change
from negative rounding. The native port has separate [VU0 helpers](../include/vu0_math.h),
[renderer rounding](../port/graphics/geometry_math.h) and selected
[cloth guards](../src/game/chr/ch_physics.c). The emulator profile does
not specify a safe global rounding mode for native C.

- [Besaid](https://github.com/PCSX2/pcsx2/issues/8228#issuecomment-1975235411).
  Scripted runs reached event 67 with both scale variants. Beach animation
  still needs visual review.
- [Gagazet cave gaps](https://github.com/PCSX2/pcsx2/issues/10885).
  Rendered meshes and collision triangles follow different code paths.
  The collision replays do not test alignment of the rendered meshes.
- [Macalania audio sync](https://github.com/PCSX2/pcsx2/issues/11944)
  and [FMV flicker](https://github.com/PCSX2/pcsx2/issues/5244) warrant
  separate timing and renderer tests. Neither report establishes a
  floating-point cause.
