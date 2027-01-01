# Display and controls

Use `--window` for the GPU renderer or `--window --renderer soft` for the CPU renderer. Both window modes need SDL 3.
Escape opens the [settings](PLATFORM.md#escape-menu). F2 cycles through GPU, software and blank output. F11 toggles fullscreen. Hold Tab to run as fast as possible.

The arrow keys are the directional pad. X, C, Z and V are Cross, Circle, Square and Triangle. Return is Start and Backspace
is Select. Q and E are L1 and R1, 1 and 3 are L2 and R2. WASD and IJKL move the two sticks, F and G press them.
A connected controller and a pad script can also supply input. The settings can change the keys and buttons.

## Wide screens

16:10, 16:9 and 21:9 (64:27) show more of a scene at the sides. The frame buffer keeps its 512 pixels per row: the projections make
everything narrower by `ffxWide`, and the window shows the frame wider. So a wide picture has coarser pixels, most of all in 21:9; a higher
[internal resolution](#internal-resolution) makes up for it.
At 4:3 `ffxWide` is 1 and nothing changes.

- `MsScreenMatrix`, `rcbgSetProjectionMatrixSub` and the calls of `sceVu0ViewScreenMatrix` for scenes use the factor, as do the
  clip matrices and `yiRender_setfrustum`, which decides what part of a map is drawn.
- Painted backgrounds (`rcbgLayerPackQuad`, `rcbgLayerPackGrid`) keep their shape and fit the characters in front of them. Most are
  512 pixels wide, so the sides stay black until somebody adds more picture there.
- So do the pictures that event scripts lay over the scene (`AtelExecDrawShape`): logos, title, names in the credits. A frame with
  a painted background or such a picture counts as a scene (`ffxWidePainted`), even with nothing in 3D.
- Windows and texts have fixed places. `Sg_MainLoop` tells where they begin (`ffxWidePart`), and `gif.c` makes them narrower
  around the middle, except for what covers the whole width, such as fades. At 1x they take two samples per pixel (`GS_NARROW`).
- `MsRotTransPers` gives places for windows and cursors over characters, so it undoes the factor.
- Movies, the full-screen menus and frames with nothing of a scene stay 4:3 with black bars.

PNG files hold the frame buffer: stretch those of wide scenes to the shape. The game never meant the sides to be seen. Of 33 events
looked at in 16:9, one (60) has a gap in a wall there; people may also stand still or appear at the edge.

## Internal resolution

`--scale N` or "Resolution" in the menu: the GPU renderer draws N x N samples of every pixel, N from 1 to 5. The game does not
know. 1 is the original picture, byte for byte. The software renderer always draws at 1.

- The GPU buffer holds N x N copies of the GS memory (4 MB each). Copy `sy * N + sx` has sample (sx, sy) of each pixel, all in the
  GS's own order, so every format and every overlap of buffers works as before. Copy 0 is what the PS2 would have (almost: textures
  may come from a finer mipmap); it goes back to main memory when the game reads. A write to a drawn page updates all copies.
- `gsSetup` multiplies the vertices by N; from there on x and y count samples. Points become N x N samples, lines N wide.
- For a texture read from a render target, use copy 0 except in a one-to-one copy (`exact`). Then each sample
  is copied from its own copy, so passes over the whole screen stay sharp. Pictures copied larger, smaller or turned are read at 1x.
- Sprites and straight rectangles do not sample past the middle of their last texel (`tx0` to `ty1`): the neighbour in the texture
  would show there. `bias` keeps the choice of the mipmap that fits the finer grid.
- The game shows the mean of each line and the next against flicker on a television (two circuits, one line apart). With N above 1
  they are one sample apart, or every edge would be drawn twice.

Movies, painted backgrounds, letters and textures have no more detail than on the disc. PNG files have the higher resolution too.

## Display pass

With `--renderer gs --native-display`, a full-screen triangle and a fragment shader combine
the two display circuits in an RGBA8 colour target. The window and captures at every scale
use this pass. Without the switch, the window and enlarged captures use the compute shader
and 1x captures combine the circuits on the CPU. Both GPU paths share `display.glsl`.

## GPU memory on macOS

Run `FFX_DISC=/path/to/disc.iso ctest --test-dir build_opt -V -R '^gpu_memory$'` on an SDL build.
The test draws New Game continuously for 24,000 vertical blanks at 1x without a window or sound.
It checks the peak memory footprint from `/usr/bin/time -l` against 1 GiB. Maximum resident size
can stay low even when Metal has allocated several GiB for buffers.

The renderer waits for the oldest of two outstanding submissions before submitting another.
It releases that fence **after** submitting, including on readback. With SDL 3.4.16 on Metal
a submit can reuse a released fence before checking which older commands have finished.
That can leave their buffers marked as busy and force fresh allocations on every frame.

## Captures

    build/ffx --disc PATH --renderer soft --pad tests/new_game.pad --clock 20260101120000 --render-from 34500 --screenshot 35000 frame.png --vsyncs 35001

Use `--renderer gs` on an SDL build to compare. For periodic captures create the destination directory first, then use
`--screenshots N DIR`. With `--sparse` the renderer starts eight vertical blanks before each capture. Earlier frame buffer
contents can matter for fades and other effects. Compare pictures from runs with identical sound settings and input.

The front end keeps the GS state and memory, receives packets and sets up primitives. The software renderer compiles
`gs_pixel.h` as C. The GPU renderer uses the same file in a compute shader. After changing it or `gs_state.h`, run
`python3 port/graphics/shaders/generate.py` with glslc and spirv-cross available.

With `--trace-gs N PATH`, image uploads include the disc group, file number within the group
and byte offset in the decoded file. The loader records the range before its completion callback.
Heap compaction moves that range. Freeing or overwriting any part of the decoded file discards it.
The map loader records each image in its staging buffer separately. Reordered data names the
start of the original image. Palette rows keep their own origins in both the original and the
colour-adjusted packets. Replacing 16 colours changes two strips of a row. A transfer can
therefore have several sources. Unknown buffers are reported explicitly.

### Material inventory

Use a copy of the lodge card and a pad that starts the game and loads slot 1.
For example, the following lists the materials of a battle after both frame buffers have
had time to fill. The program opens the list once. It records uploads before the selected
blank as well, so a texture loaded earlier still has a name.

    build_opt/ffx --disc build/disc.iso --card COPY --pad tests/pilgrimage.pad --clock 20260101120000 \
        --renderer soft --sound null --probe battle:38207488 --render-from 2688 --vsyncs 2700 \
        --list-textures 2696 battle.tsv

Each row names the first use of a distinct binding. Width and height are the declared size
at that mip level. PSM is the numeric pixel format. Image and palette use
`group/file@byte-offset` in the decoded file, or `SCES_504.90@byte-offset` in the executable.
The offset for a generated gradient names its key in the effect file. CSA selects a bank
in the palette memory. A new palette upload takes effect only when the game loads that bank.
The menu can save and restore texture strips. Reuse their origins only when the bytes match.

The list describes bindings at submission. The source is the one at the base of the level
and the first colour in the selected palette bank. A rectangle changed inside an atlas
can have a different source. Use `--trace-gs` for the individual transfers.
`-` means no palette. `target` marks a render target touched by a primitive's bounds.
`frame-copy-unwritten` means the game requested the dedicated 16-bit screen copy and no
write at its origin was observed. In sparse probes 245, 270, 289 and 386, rendering starts
too late to capture the preceding shot. At blank 2700, events 270, 289 and 386 then show
stray colours at the top and lose the other half of the cross-fade.
`unknown` means there is no known source for that binding.

### Texture uploads

The host keeps up to 256 complete images (32 MiB including the temporary renderer layout).
Each records a file and byte offset where known, dimensions and format. The same image
can move to a new destination. Check the actual bytes on every reuse, since images can change
in place. The GPU samples linear pixels directly. For 32-bit transfers containing indexed
images it can also decode an aligned rectangle of pages into 4-bit or 8-bit indices.
Up to 64 views of up to 256 KiB each are cached. Their identity includes the original
transfer, offset, format and dimensions.

A smaller edit, such as an eye, changes individual blocks. A material that spans several
uploads uses a grid of tiles per mip level. Each tile holds one page in the sampled format.
Keep the top byte of a page separate from draws into its lower 24 bits. The host can retain
1024 decoded tiles. When a complete image leaves the cache, blocks still bound to a material
survive as patches. Palette loads read the active colours directly from the upload when
possible. An animated palette can therefore change without another upload of the indices.

One material can read both tiles and the result of earlier drawing. In event 121 the first
part of the frame copy holds an upload from `12/2178@28544` when the game samples it as
16-bit colour. The full declared extent overlaps the destination. A single primitive can
use the uploaded tiles alongside a snapshot. Successive draws sharing a feedback state still
need their separate snapshots. Movies also draw subtitles to their own target.

The GPU keeps images across submissions until the shared image and palette buffer reaches
16 MiB. The packed layout remains for software drawing, readback, display and render targets.
The renderer report counts images, bytes that skipped conversion, direct bindings and
deferred pages. To compare the two paths on the same revision, build `4ae829d5` and run
the same input with and without `--texture-cache`.

### Geometry

Models and maps go directly from game data to the C geometry routines in `port/graphics`.
The character model loop
calls `drawMesh` with expanded vertices, material, matrices and lights. It waits for the preceding
texture upload before submitting the first part. The pass setup controls palette changes between
surfaces and highlights. The map loop calls `drawMapMesh` with the original compressed groups,
matrices and animation parameters. The front end records both kinds of mesh for wide windows.
The report counts map triangles, clipped polygons and vertices per character pass.

Some rooms end where a 4:3 screen ends. On a wider screen `port/graphics/map_extra.c` draws chosen nodes of such a map a
second time, moved or turned, so that the room goes on with its own textures. It also leaves out a node that the camera of a
scene cuts through, where only a wider screen shows the cut. A 4:3 picture and the game files stay as they are.

For the original packet layouts see [Geometry](GEOMETRY.md). Commit `3c0b2662` is the last
version with both interpreters. There, `--vu1 check` compares them and checks C matrices, state,
tags and vertex attributes against the instruction interpreter. Each pass is checked before the
next can reuse its buffer. Use `--vu1 native` on that commit for direct submission.

### Comparing pictures

    python3 tests/pictures.py REFERENCE build/ffx --disc PATH --card HIGHWAY --menu-card LODGE --out REPORT

Needs Pillow and an empty or new output directory. Either side can be an executable or a directory of saved
groups. For a missing group the directory must contain an executable named `ffx`. To compare renderers, give the
same executable twice and select e.g. `--left gs --right soft`. Captures use eight workers by default, copies of
the input card, a fixed clock and silent sound. The field menus and battle survey use the lodge save. Omit `--menu-card`
when the main card already has it. Two complete sets of saved pictures need neither disc nor card.

The default groups cover 679 frames. Use `--groups` to select one or more by name. For a quick comparison
of three field events, add `--events 1 16 17`. This selects only `events-1x` unless groups are given explicitly.

- `events-1x` contains 320 PAL events at blank 2700, including the movies in 194 and 309. The optional
  `events-16x9` and `events-3x` repeat the survey at wide aspect and triple resolution respectively.
  In all three groups, events 245, 270, 289 and 386 render continuously from blank 1900.
  Regenerate these four pictures in older saved surveys with `--events 245 270 289 386`
  and the desired groups. A comparison between two executables applies the same window to both.
- `battles` samples 30 encounters at blank 2700. These include the shadow passes in 38207488 and the
  encounters that used map entry 2 in the PAL survey.
- `events-full` and `battles-full` repeat the 1x probes with continuous rendering from blank
  1900 to preserve the preceding frames for motion blur, fades and other screen effects.
  These groups are slower. They use the same event numbers, battle labels and cards.
  For example, try `--groups events-full --events 54 70 130` for three scenes where the
  short capture changes the colour across most of the picture.
- `newgame-1x` follows the opening through blank 36000 at intervals of 1500.
- `effects-1x/a` through `d` sample encounter 39387315 every 50 blanks from 3300. These are the original
  capture windows, including the timeouts on effects 304 and 511. Use `tests/effects.py` to test completion.
- `menus` covers the field menus and all seven Sphere Grids. `blitz` covers four menus and a league match.

Saved events use three-digit numbers, menus use the case names from `tests/menus.py` and sequences use six-digit
blank numbers (including `blitz/match/000500.png`). Use the generated `left` or `right` directory as a future input.
`report.tsv` gives the number of differing pixels, maximum channel error and mean absolute error over all RGB
samples. Even one changed sample fails the comparison. Inspect the originals linked by the report. The optional
`worst.png` previews up to twelve pairs and their differences amplified eight times.

For a regression run use `--differences-only`. After each case the test removes matching PNGs
captured in that run. It keeps existing surveys, changed pictures, logs and the full report.
Paths to discarded pictures remain in the report. Omit the option when recording a new reference.

### Earlier frames at 1x

At blank 2700 on the PAL disc, changing only the start of rendering from the sparse window
to blank 1900 on `1e10ecca` changed 27 of 320 events and 17 of 30 battles. The comparison
includes the three cross-fades which the default survey now renders continuously.
Run the affected events and all 30 battles together by adding these arguments to the survey.

    --groups battles-full events-full --events 54 64 70 74 82 113 129 130 218 219 224 247 249 270 275 276 280 284 289 303 308 311 324 341 377 381 386

The battles were 3276800, 3276801, 3342336, 3342337, 25886790, 26607626, 37027840, 37093376,
38207488, 38469632 through 38469637, 38469639 and 38469642. Some differences cover only two
rows near the bottom of the display. Others affect most of the picture, including the trails
in 38469634. These observations refer to one instant in each scene.

### Frames that nobody sees

With a window, the `hw` renderer sends its draws with the picture, at most 60 times a second. When the game runs faster, the
draws of several frames wait together. Going backwards through them, `findDead` in `port/sdl/hw_gpu.c` leaves out what a later
clear of the same buffer replaces completely, unless something reads the buffer in between as a texture or by blending. The
picture is therefore the same as with every draw. The report at the end counts these draws as "hidden".

The game's own drawing work still runs for each frame: whether a later frame needs this one is known only afterwards, and the
list above shows how many scenes do. The `gs` and `soft` renderers draw everything.

## Coverage and transfers

With AA1, the rasterizer estimates edge coverage on the short axis of a line or triangle edge. Edge pixels blend
without writing depth. See the [GS manual supplement](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual_Supplement.md).
Coverage and shading have not been compared against a console. Small GPU and CPU differences remain on textured geometry.

The DMA decoder keeps VIF0 and VIF1 commands separate. VIF0 sends UNPACK data to the 4 KiB used by the game's
VU0 helpers and MPG instructions to the 4 KiB program memory. Launching those instructions is still a stub.
The disc-free `graphics` test exercises AA1, DMA and address wrapping.

## PAL movie fields

The disc uses a custom packet header in place of MPEG picture coding extensions. There is no
`picture_structure`, `progressive_frame` or `top_field_first` bit to copy. The IPU commands request frame
DCT, and the game predicts each macroblock with a single motion vector. Combs are present even in
the luma of independently decoded intra pictures.

During full-screen playback the game waits for the saved CSR field, swaps buffers and uses circuit 2
with SMODE2.INT set and FFMD clear. At Besaid, DISPFB2 alternates between pages 0 and 130 every two
vertical blanks. The first blank of each pair has CSR.FIELD clear. The next picture can already have
been decoded into the other buffer. We record the result of the luma test at upload by destination
page and look up the page actually on screen. The normal two-circuit game presentation is unaffected.

The PAL disc mixes different moments on alternating lines in 52 of 53 streams. The exception in the
visible-comb test is movie ID 50. Many sequences have two clean pictures followed by three combed
ones, but the phase can change at cuts. A field pair is selected when at least two macroblocks have
eight strong five-line alternations each. Comparing previous even rows with neighbouring current odd
rows and vice versa gives an estimate of field order. Most sequences start with the bottom field,
while movie 72 favours the top field. Fine patterns, cuts and very small movements can fool these
tests. Both renderers keep the selected lines intact and fill gaps from their nearest neighbours
at each 50 Hz blank. Pictures without detected combs retain every line.
