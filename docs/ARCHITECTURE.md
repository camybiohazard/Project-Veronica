# Architecture

How the PC port is put together. For building see [BUILDING.md](BUILDING.md); for the
feature-specific internals see [ACTORS.md](ACTORS.md), [ENEMIES.md](ENEMIES.md), [THIRDPERSON.md](THIRDPERSON.md) and
[modding/](modding/README.md).

## Overview

The game code (gameplay, AI, collision, menus) **and** the original PS2 platform layer are
compiled from the [recvx-decomp](https://github.com/AshfordFamily/recvx-decomp) decompilation.
The decomp's `ps2_*.c` files implement Sega's Ninja/Shinobi API on PS2 hardware: they build DMA
chains and VIF/GIF packets and run VU microcode. Instead of rewriting that layer (and risking
behavioural drift), the port keeps it and emulates what lies underneath, at the hardware and
library boundaries:

```
game logic (decomp)  ->  Ninja/Shinobi on PS2 (decomp ps2_*.c)
                           |-- inline EE/VU0 asm  -> translated C (asm2c) on a VU0 model
                           |-- vcallms            -> VU0 microcode (static C)
                           |-- sceDmaSend/CHCR    -> pc/src/ps2/dma.c (chain walker)
                                 |-- VIF1 -> vif.c -> VU1 microcode (static C) -> XGKICK
                                 |-- GIF  -> gs/gs.c (PATH1/2/3) -> gs_gl.c (OpenGL)
                           |-- libcdvd/libpad/libmc/SIF RPC -> host implementations
```

On top of that, native paths replace the hottest parts of the emulated pipeline (see
[Renderer](#renderer)), and the PC features (third person, model swaps, enemy options,
settings menus) hook into the game through small glue functions.

### Source layout

| Path | Contents |
|---|---|
| `decomp/` | the decomp as a submodule (fork, branch `pc-port`). PC changes are inside `#ifdef TARGET_PC` blocks: asm replacements, PS2-address idioms, hooks into the glue, and fixes of undefined behaviour, with the PS2 original kept under `#else` |
| `pc/include/` | `pc_prelude.h` (force-included into every decomp file: host headers, `long` as 64-bit, declarations of all PC hooks), `pc_rules.h` (pure decisions of the hooks, checked by the ctest `rules`) and replacement SDK headers (`sdk/`) |
| `pc/glue/` | PC code that needs the decomp's types: title menu, third person, model swaps, cheats, enemy options and spawner, native renderer hooks, ENHANCED SETTINGS menu, mouse in menus, quick knife, reload button, native saves |
| `pc/src/ps2/` | EE/IOP layer: kernel, DMA, VIF1, VU0/VU1 (static microcode and interpreter), libcdvd, libpad, libmc, SIF, the address window |
| `pc/src/gs/` | GS emulation (GIF parser, register file, local memory), the OpenGL rasterizer, the frame stream, native textures, in-between frames |
| `pc/src/audio/` | CRI ADX (ADXF/ADXT), SDL audio output, the TSNDDRV sound driver (high-level emulation) and its synthesizer |
| `pc/src/movie/` | PSS demuxer, MPEG-2 decoder, movie player |
| `pc/src/input/` | DualShock 2 emulation (`pad.c`), bindings, third-person input, mouse in menus |
| `pc/src/host/` | entry point (`host.c`), render loop, settings table and `recvx.ini`, native save files (`savestore.c`), F1/F2 overlay (Dear ImGui), logging, profilers, model catalogue |
| `pc/tests/` | ctest programs |
| `pc/tools/` | code generators (`asm2c.py`, `vsm2inc.py`), room and map tools, test and comparison scripts |

The build (`pc/CMakeLists.txt`) has three parts: `recvx_game` (the decomp's `prog/*.c` minus a
few excluded files, plus `pc/glue`), `recvx_platform` (`pc/src`) and the `recvx` executable.
The decomp is compiled with flags that keep the PS2's arithmetic and layout assumptions:
`-fsigned-char`, `-fwrapv`, `-fno-strict-aliasing`, `-msse2 -mfpmath=sse -ffp-contract=off`
(IEEE single precision, no FMA, PS2 operation order), `-ftrivial-auto-var-init=zero`, and on
Windows `-mno-ms-bitfields`.

## Data model and memory

- **32-bit build.** Disc data contains 32-bit pointers that are relocated in place, and the
  platform code stores host pointers in 32-bit DMA tag fields. A 64-bit build would need those
  structures to keep 32-bit pointer slots; it is not planned before the 32-bit port is complete.
- **EE `long` is 64-bit**: `pc_prelude.h` includes the host headers, then
  `#define long long long`.
- **Address window**: the executable is linked at `0x30000000` (Linux `-Ttext-segment`, Windows
  `--image-base` with ASLR off), so the EE's uncached/accelerated aliases (`addr | 0x20000000`,
  `addr | 0x30000000`) are identities and DMA tag addresses fit in 31 bits. The 16 KB scratchpad
  is mapped at its real address, `0x70000000`, because the platform code builds packets at
  literal scratchpad addresses.
- **The window is 256 MB**: all static game memory (room arena, texture heap, spawn pool, ...)
  is the image's `.bss` and must end below `0x40000000`; `ps2/memory.c` checks this at start.
  Host allocations (SDL, OpenGL, caches) can live anywhere. The PC raises several PS2 budgets
  within this window (see [ENEMIES.md](ENEMIES.md) and
  [modding/ROOM_FORMAT.md](modding/ROOM_FORMAT.md#limits-and-budgets)).
- String literals are writable (the game writes into them; the EE has no MMU protection).
- File paths are UTF-8 everywhere (`pc_fopen` in `host/fileio.c` uses `_wfopen` on Windows; the
  Windows build rebuilds `argv` from the UTF-16 command line). Settings are saved by writing a
  temporary file and renaming it over the old one.

## Threads and shared state

| Thread | Owns |
|---|---|
| main (`main()`, `render_loop`) | SDL window and events, OpenGL, GS emulation and presentation, the F1/F2 overlay, binding capture, the setting appliers (window, vsync, volumes) and **every `recvx.ini` write** |
| game (`game_thread`) | the decomp and `pc/glue` (ENHANCED SETTINGS menu, cheats applied at the frame hand-off), disc reads, memory card, creating and destroying audio streams |
| SDL audio | ADX decoding in the stream callbacks (own file handle per voice), the sound driver's 240 Hz tick, its queued commands and the synth mix |
| log (Linux, `--log`) | copies stdout/stderr into the log file |

The game runs single-threaded as on the PS2: interrupts are delivered synchronously at platform
entry points (vblank waits, sync calls), and timing follows NTSC rates.

How state crosses threads:

- **Settings** (`g_config`, `g_tps`, appearance options, cheat toggles, bindings) are aligned
  ints written by both menus; a reader sees the old or the new value. A change is handed over
  with `settings_set`/`settings_save_later` (release store of a dirty flag); `settings_poll` on
  the main thread takes it with acquire, runs the applier and writes `recvx.ini` 500 ms after
  the last change and at exit. Nobody else calls `config_save`.
- **Commands** from the overlay to the game are request words (`g_cheat.request`), taken by
  the game thread at its frame.
- **Audio**: one lock in `audio.c` covers a stream's publication, gain and removal. The sound
  driver (`snd_iop.c`, `snd_synth.c`) has its own lock over the driver state, the banks and the
  command queue the game thread fills and the mixer empties.

## Renderer

### Frame stream

The game thread runs the decomp's main loop, the VU code and the GIF parser, and only
**records** each frame's GS command stream (register writes, image uploads, display buffer
changes; `gs/stream.c`). At the buffer swap the frame is queued for the main thread, which
executes it against the GS emulation and OpenGL and presents it in step with the display
(`host/render.c`). At most one frame is in flight. A GS readback (`StoreImage`) is a sync
point: the partial frame is executed and the game waits for the pixels.

### GS emulation

- GS local memory is exact: all pixel-storage swizzles, CLUT buffer and CLD semantics,
  transfers.
- Rasterization is OpenGL 3.3 at `scale` times the native resolution, with one render target
  per framebuffer address. Colours are stored as RGBA16F (rgb = C/255, a = A/128), so GS blend
  factors up to ~2.0 map directly to GL blending. A texture whose base is a render target samples
  that target, so render-to-texture effects (for example `PS2_swap`'s frame blend) work
  unchanged.
- Textures are decoded from GS memory and cached per TEX0/CLUT, invalidated by page write
  generations.

### Widescreen (hor+)

Render targets get GS-pixel margins on both sides. The game's clip matrix
(`_Make_ClipMatrix`) and CPU culling cone (`Ps2CalcScreenCone`) are widened by `pc_hor_scale()`
while the projection is untouched, so 3D fills the margins and 2D drawn at x 0..639 stays 4:3 in
the middle. Full-screen 2D layers are stretched to the widened view as the DISPLAY settings say
(`host.c pc_overlay_begin`, `pc_overlay_x`): cutscene bars `PC_OVL_CINEMA`, fades `PC_OVL_FADE`
(always), and screen effects `PC_OVL_EFFECT`, including the B.O.W. gas round's green flash
(`effect.c bhDrawNtxEffect2D`) and the scope's lens tint (`screen.c bhDrawScope`; the scope's view
is hor+ and its reticle stays 4:3 in the middle). Model culling is widened the same way
(`fNaViwHalfW`, the joint window of
`bhCheckClipModel`/`bhCheckClipPoint`). The bounding-sphere test of every chunk model
(`njCnkDrawModelLocal`: room parts, objects, effects) is replaced in widescreen and in third
person (`view_glue.c pc_model_clip`): the original compares the sphere's on-axis screen radius
(`r * dist / z`) with the screen edge, which falls short away from the axis by
`sqrt(1 + tan^2)` of the angle, so at 21:9 and 32:9 large parts near the camera vanished at the
edges while they still reached into the picture. The sphere is tested against the view's
planes instead, widened by `PC_CULL_MARGIN` (1.5) of the half width and height, the same share
of the view in every aspect; the margin also covers models whose sphere does not hold all of
them (effects near the camera) and parts turning into view. A part only this test draws with a
fixed camera is cut to the margins as below, so the 4:3 picture stays the original (without
the native 3D renderer it stays culled); 4:3 with a fixed camera keeps the original test. Room cameras hide room parts they cannot see (`hidobj`
lists, authored for 4:3); third person draws them all, except a few unused copies listed one by one
in `view_glue.c unused_parts` (the pipe corridor's elevator door, 9/10, has a dark copy just behind
it that fought with it; leaving out every part no camera shows also took ceilings third person needs). In widescreen such a part is drawn anyway, but only in the margins
(`ps2_NinjaCnk.c pc_show_hidden` -> `view_glue.c pc_margin_part` -> `pc_margin_next`): its
triangles carry `NativeVertex.cull` bit 2 and `stream.c native_draw` cuts them to the parts
left and right of the 4:3 screen (GS x 1728..2368), so the 4:3 picture stays exactly the
original, also for parts that reach across its edge. Parts that would cover the player or end
in a straight edge at the 4:3 border are left out (`native_glue.c pc_margin_reaches_43`, checked
on the model's vertices after its vertex chunk): a part whose bounding sphere reaches the camera
or the line from the camera to the player (a wall the cut looks through, or one running past
the camera) unless all its vertices lie on one side of the 4:3 view widened to take in the
player, so that their hull misses it at every depth (the courtyard walls running from the
camera's corner, 0/3 and 0/10, were missing at 32:9), and other parts nearer than the player
with a vertex inside the 4:3 view. A part next to the camera can so cover some of a margin, as
a wider lens would show it. A part left out takes along the hidden parts below it in the room's
tree whose bounding sphere lies inside its box (of its vertices in view space; `ps2_NinjaCnk.c`
`njCnkEasy*DrawObject` -> `view_glue.c pc_margin_children`, `pc_rules.h pc_margin_inside`): what
it holds, so the dolls on the shelves of Alexia's cabinet (2/5, second cut) no longer stand in
the margin in front of an empty frame. The sphere may reach out of the box by a quarter of its
radius, as spheres are loose around their models: the ship in the niche of the Gold Luger
room's corner wall (1/5, first cut, the camera turned right) floated in the margin, as did a
painting over the void in 2/1 and a shelf piece in 1/8 (after aikatore/recvx-enhanced-port
09669fcb). Trees also group parts that only stand beside each other
(a flower pot under a terrace part in 1/0, pillars along a wall in 1/7); those stay. Without the native 3D renderer a hidden part is
only drawn when its bounding sphere lies entirely outside the 4:3 view and away from the
camera. "Cull off-screen models" (`model_cull`) is unrelated: it only skips actors and objects
whose test points are off the (widened) screen. Full-width scissors, fills and render-target
copies are extended into the margins. So 2D drawn outside x 0..639, which the PS2's display never showed, would appear there:
while the Itemselect and Map tasks run (status screen, item box, files, map; `main.c
njUserMain` -> `pc_menu_clip`), their 2D is clipped to the 4:3 screen (`native_glue.c`:
triangles by their clip distances, sprites on the CPU), except stretched overlays and full-width
fills. The OPTION screen's scroll plates are drawn again 1344 pixels to either side
(`adv.c DisplayOptionBg`) so the band reaches the edges.

### Native paths

The emulated pipeline (VU1 microprograms -> GIF -> GS -> OpenGL) is replaced by native paths
where it pays off. Each is switchable at run time (F1 -> Display, `RECVX_NATIVE3D`,
`RECVX_NATIVE_TEX`, `RECVX_NATIVE_RTEX`), and `pc/tools/compare_native.sh` diffs the paths
headless.

- **Native 3D** (`pc/glue/native_glue.c`, `gs/stream.c`, `gs_gl.c`): chunk-model strips
  (`njCnkCsUvh/Uvn`) no longer go to VU1. The per-vertex results of the VU1 programs (colour,
  ST/Q, fog, back-face culling of single-sided strips) are computed on the CPU; the position is
  passed homogeneously, exact to the VU0 `CALCPOINT` formulas, and the GPU projects. Triangles
  are clipped against near/far on the render thread, as the VU1 `SCISSOR` program does.
- **Ordering-table primitives**: the CPU strip functions (`ps2_Vu1Strip.c`) and the general
  builder `Ps2AddPrim` (2D polygons, effects, particles) produce native records too. Their GS
  packets keep the render state but carry, instead of vertices, a write of the record number to
  GS register 0x7F (`NATIVE_MARKER_REG`), so each record is drawn exactly where the GS would have
  drawn it in the sorted order. Sprites, lines, points and the full-screen operations of
  `ps2_dummy.c` (fades, copies) still take the GS path.
- **Native textures** (`pc/glue/texture_glue.c`, `gs/textures.c`): the game re-uploads the
  whole TIM2 to its single GS texture slot on every switch. Each TIM2 content is recorded once as
  a definition and bound on switches. CLUT uploads are executed for real; image uploads are
  deferred and written into GS memory only before something reads or overwrites them (CLUT
  loads, transfers, downloads, non-native TEX0s, render target loads, HD pack keys), earlier
  queued uploads overlapping them first. A queued upload is dropped when a later bind covers it:
  to the same slot and not larger, or anywhere within the whole pages the later image overwrites
  (an upload from (0, 0) as wide as its buffer to a page-aligned slot, not a 24-bit or high-bits
  format). Nothing read it in between, so uploads queued in between that overlap it end up under
  the later one either way. The queue stays short (about ten entries), the game's switches write
  nothing, and a forgotten definition writes only its own upload if it is still queued. Replays
  never write GS memory. Memory is
  capped (definitions 96 MB, decoded textures 256 MB). Texture identities are kept in an 8-way
  set-associative table.
- **Render textures on the GPU**: the game's only GS readback is `StoreRenderTex` (full-screen
  distortion, the stage-7 small screen, `Ps2TextureMalloc` textures). The game thread records a
  capture event instead; the render thread blits the render-target area into a texture that
  becomes a native texture definition, and the TIM2 only receives a 16-byte marker. A stale marker
  falls back to a plain upload. In widescreen the full-screen distortion captures the widened view
  (`pc_rtex_wide`) and draws it back over the whole view. Executed captures reuse up to eight
  texture and framebuffer pairs (`gs_gl.c`), with a fresh allocation if every slot is in use.
  The pool reclaims each pair at the next frame boundary after its texture definition releases
  it, once the preceding frame's replays have finished using it. Free pairs expire after
  120 frames or when internal resolution or widescreen margins change. The other small screen
  (the Palace monitor, `PS2_Render_Tex_Sub`) is a GS copy into FBP 476 sampled as a texture; a target's drawn
  area is its scissor cut to the vertices of 2D batches, so a CLUT upload in the pages below that
  copy does not make it stale.
- **HD texture packs** (`gs/hdpack.c`, [HD_PACK.md](HD_PACK.md)): every texture decode computes
  PCSX2's replacement key (XXH3 of the texture's GS memory and palette); a file of that name in
  `mods/textures` is checked against the original once and then bound in its place, in the same
  UV space. Three loader threads read and check the files; the render thread uploads a few ms of
  them per frame, and waits for them only under a screen fade (`Frame.fade`, a room's fade-in).
- Still emulated: the GS register/state model, GS memory (render-to-texture, CLUTs, non-native
  textures), render targets, VIF/DMA for the remaining packets.

### Enhanced mode: in-between frames

Game logic, physics, animation and audio stay at the original 30 Hz: they are frame-stepped
throughout the game code, so running them faster would change gameplay. Instead, the renderer
shows in-between images at the display rate:

- The engine tags every 3D mesh it draws (`njCnkDrawModelLocal[Mod]` -> `pc_mesh_begin/end` ->
  `stream_tag`) and every strip (`pc_mesh_strip`), which gives exact vertex correspondence
  between consecutive frames. Of several instances of one mesh, the one that moved least is
  matched. TEX0 is not part of the key (textures stream through rotating GS memory).
- The game's clip volume reaches into the GS guard band (`pc_clip_guard`), so geometry crossing a
  screen edge is not re-cut differently every frame.
- At each display refresh the executed frame's whole GS stream is **replayed** with matched
  vertices blended in homogeneous space (x*w, y*w, w = 1/Q; S/T/Q rescaled so textures keep their
  perspective). For a display rate n times the game's (60/120/240 Hz) t = k/n; otherwise
  the Optimized scheduler samples a smoothed game-frame timeline at the predicted next refresh and uses the completed frame within half a refresh of its endpoint. The Normal scheduler uses time since arrival divided by the frame period. Untagged output (2D, screen filters) is shown as is. A
  mesh is blended if at least half its vertices moved less than 128 px; single vertices moving
  more than 512 px are not. A native 3D mesh needs only some of its strips in both frames (half
  of those paired within 1024 px): one coming into view beside the third-person camera has most of
  its strips only in the newer frame, and left unblended it jumped against its neighbours and
  opened a crack along their shared edges for one image (the elevator door of 9/10).
- **Cuts**: a frame that changed scene or camera is shown at once, without in-between images
  (the previous frame's images end at that frame itself), so no image mixes two cameras. The
  frame's scene is taken when its first mesh is drawn (`view_glue.c pc_frame_view`), because
  `bhCheckCut` changes the cut after drawing: stage, room and, unless the third-person camera is
  on, the cut (`ncut`, `camver`), the event/fixed camera mode with its event camera, and first
  person. In addition the eye and view direction of `cam.mtx` are compared (`stream.c view_cut`):
  a move of more than 10 units or a turn of more than 30 degrees in one game frame is a cut (event
  cameras can switch a frame before their number does; the game's own smooth pans between cuts
  stay below 5 units and 6 degrees). The third-person camera is not compared: it turns fast under
  the mouse but never jumps.
- **Effects** (`effect.c` 3D lists: fire, the lighter flame, muzzle flashes, smoke, sparks, blood)
  are tagged per effect (`pc_effect_tag`): the tag is the effect's `eff[]` slot and that slot's
  life (it starts again when the slot holds another effect or was not drawn in the previous
  frame), and its polygons are numbered. Effect polygons drawn later from the ordering table get
  the tag after their vertices (`Ps2AddOT` writes it to GS register 0x7E, `STREAM_TAG_REG`). So an
  effect pairs only with itself; its position (and size on screen) is blended like a mesh's,
  its animation frame (texture coordinates) and colour are the current frame's. Effects use the
  128 px limit and do not count towards the "most meshes matched" test. Custom effect draw
  callbacks (`ef_fnc`) also tag their output, including sprites, lines and points.
  The fire manager tags individual fires, and particle and trail drawers use stable part
  numbers so a disappearing slot does not shift the matches of later slots. A polygon
  with fewer than half its vertices within 128 px uses its newest position, as when a
  raindrop respawns. Raw sprites, lines and points blend their screen position during
  replay and use the current frame's depth, clipping flags and texture coordinates.
  Full-screen overlays are drawn through the separate 2D effect lists.
- **New meshes move with the camera**: a mesh none of whose instances was drawn in the previous
  frame is placed in the previous frame's view as if it stood still in the world and blended
  from there (`stream.c cam_move`/`nv_camera`, with each frame's `cam.mtx` and projection from
  `view_glue.c take_cam`). Drawn as in the new frame, it stood still on screen while everything
  around it moved, so with a moving camera it jumped against the scene and sank into the wall or
  floor it lies on. Enemies that animate by switching models are such meshes in every switch
  frame: the bugs of 9/17 cycle four models (`en10.c`, `en71.c`) and all switch every third game
  frame. Strips new in a matched mesh move with the camera too when the rest of the mesh did
  (`inst_still`: within a pixel), so a wall's strips coming into view stay joined to it. Effects,
  new strips of moving meshes and meshes whose instances all moved too far to pair stay as in the
  new frame; so does everything when the camera did not change.
- **Frame blend**: `PS2_swap` mixes each new frame 75% over the previous display image (a
  motion trail). Replays start from the display image as the frame found it, so the trail stays
  correct. With frame blend off the swap copies the frame instead (as during movies).
- **Replay targets**: a replay draws into a second set of render targets swapped in for its
  duration, so the executed frame's targets are never drawn over. Only the parts a frame reads
  before overwriting are copied in. The display target's start image is the previous final
  image (the two swap roles instead of being copied).
- **Render textures in replays**: a replay takes its own `StoreRenderTex` capture where the
  executed frame took one (`gs_gl.c gs_replay_capture`, one kept texture, a blit) and its draws
  bind it in place of the executed frame's. The full-screen distortion (effect 110: the
  under-water views of the submarine dock 4/3 and 8/5, the type 0 wave) draws the whole picture
  back from that capture, so bound to the executed frame's every in-between image was a copy of
  the executed frame: 0 of 1050 in-between images in 4/3's under-water cuts showed motion of
  their own, 30 FPS motion with the fixed camera (third person turns the distortion off). The
  ripple grid is the executed frame's. Also redrawn: the command room's monitor (7/3, effect 111).
- **Static strips**: a matched native strip whose blended fields are bitwise identical in both
  frames is drawn unblended from a per-frame vertex buffer instead of being clipped, converted and
  uploaded again.
- **Shader variants** (`gs_gl.c` `V_ATEST`, `V_TEX`, `V_REGION`, `V_FOG`, `V_LIGHT`; after aikatore's
  recvx-enhanced-port): `fs_src` is compiled at start in 24 variants (the region only with a texture),
  `#if`s around its branches, and `gs_flush` takes per batch the one with only the branches it runs.
  The alpha test is compiled in only where it can discard (on and not ALWAYS), so other draws let
  the GPU test depth before shading; the light sets only for batches with native 3D triangles in a
  frame that has light sets (no other vertex refers to one). A taken branch is the same code in
  every variant, so the picture is bit-identical; each variant keeps its own uniform cache.
- Replays load no CLUT, skip unchanged batch state, set uniforms only when they change, and
  same-value register writes do not end a batch (except inside a two-pass alpha-test batch).
- **Indexed strips**: batches are drawn indexed (`gs_gl.c ibuf`, `glDrawElementsBaseVertex`). A
  replay's blended smooth-shaded strip goes in as its vertices once plus the indices of its
  triangles (`stream.c native_draw` -> `gs_draw_native_idx`; a clipped triangle's polygon after the
  strip's vertices), the same triangles in the same order as the triangle list, so the picture is
  bit-identical; the executed frame keeps triangle lists for its replays' static strips (`ncache`),
  and flat-shaded strips need their own vertices per triangle. A vertex is 68 bytes (colour, fog
  and light set as bytes and a short, normalised or converted by the vertex attributes). With the
  third-person camera nothing is static and every in-between image uploads all its vertices: the
  driver's copy of them was the render thread's largest single cost at 4K.

### Presentation and frame rate limit

With vsync on but a swap that returns at once (offscreen drivers, some compositors), the render
loop paces itself to the refresh: it measures the swap duration (averaged over 8 presents; below
1/8 of a refresh means the swap does not wait) and then presents on a fixed grid one refresh
apart. An in-between replay is skipped when the next game frame is already queued, and when the
GPU is still two executed frames or images behind most of a refresh later (`gs_gpu_ready`, a
fence after each): replays queued up behind each other would hold up the next game frame's execution,
and with one frame in flight the game thread would wait for it and drop below 30 updates a second
(Alexia's burning hall at 3x and 32:9 on an integrated GPU: 27.6 updates a second, frames up to
330 ms). Under GPU overload the in-between images thin out instead; the game frames are executed
and shown as before. The frame
rate limit (`fps_limit`: 30/60/90/120/144) caps presents per second below the display refresh
(`render.c present_hz`); the game itself stays at 30.

The game reads the pad at the start of its frame and draws the frame at once, but
`ps2_NaSystem.c Ps2SwapDBuff` hands it over (`PS2_swap`, `sceGsSwapDBuffDc` -> `stream_submit`)
only after waiting for the second VBLANK since the last swap, as the PS2 did: a picture appears a
whole game frame after the pad read that made it.

Picture calibration (`brightness`, `contrast`, `gamma`) is applied in the present shader
(`gs_gl.c draw_display`, uniform `u_pic`), so executed frames, in-between images and movies get it
and the overlay drawn afterwards does not. At the neutral values the shader skips it and the
output is bit-identical; `gs_picture` is the same formula on the CPU (F1's test pattern).

FSR upscaling (`fsr`; `gs_gl.c fsr_easu_fs`, `fsr_rcas_fs`, after AMD FidelityFX Super Resolution 1,
MIT): when the display area at the internal resolution is less tall than its place in the window,
`draw_display` runs the present shader (bloom, AO and grading sized to the internal resolution)
into `fsr_src`, EASU brings it to the viewport's size in `fsr_mid` (12 texels, the edge direction
from their luma, a stretched Lanczos-2 approximation clamped to the 4 nearest), and RCAS sharpens it
into the window (0.2 stops below the strongest; it dithers instead of the present shader). Both
intermediates are RGB10_A2: the picture is display-referred by then. With `fsr` on, Auto internal
resolution rounds down instead of to the nearest (`gs_wanted_scale`) where that leaves FSR at most 1.5x
(`FSR_MAX_UPSCALE`, AMD's Quality mode), so FSR upscales the rest; with
it off, or a picture as large as the window, the present path is unchanged and bit-identical.

SMAA (`smaa`; `gs_gl.c smaa_init`, `smaa_run`; Jimenez et al., MIT, fetched by CMake, the shader
embedded as bytes in a generated `smaa_hlsl.h`, its Latin-1 comment bytes and CRs dropped before
compiling): the present shader runs at the internal resolution into `smaa_in` (as for FSR), then
SMAA 1x: luma edges (`smaa_edge`), blending weights from the area and search tables (`smaa_wgt`; the
area table read linear, the search table point-sampled), neighbourhood blending (`smaa_out`); FSR's
EASU reads `smaa_out` instead of `fsr_src`, else a plain copy (`copy_fs`) scales it to the viewport.
Built as `SMAA_GLSL_3` with the Ultra preset: High's edge threshold (0.1 of the luma) missed most
edges in this game's dark rooms, Ultra's 0.05 finds the railings and roof lines against the sky.
OpenGL's bottom-up rows need no flip: the tables are read at the coordinates SMAA works out, so the
picture is simply anti-aliased upside down. Movies are not passed through it. The edge and weight
targets are cleared first, as SMAA discards where it finds nothing. Cost at 4K (Prison courtyard):
about 0.3 ms.

Post-processing (`bloom`, `color_grading`; each on is a fixed look, `gs_gl.c BLOOM_*`: strength 50%,
threshold 75% of white, warmth +10, saturation unchanged; `GRADE_*`: highlight rolloff 60%, shadow
depth 30%, split toning 20%) is applied in the same shader before the calibration, in linear light (the picture
taken as gamma 2.2): bloom added, then the tone curve (a toe on the luminance below 0.03 linear,
a cubic shoulder on the brightest channel above 0.5 reaching white at a point the rolloff sets;
hue kept), saturation around the luminance, warmth (red up, blue down) and split toning (a tint
from teal in the shadows to orange in the highlights by luminance).

Enhanced fog (`fog_style` 1; `pc/glue/fog_glue.c`, `gs_gl.c fs_src fog_power`). The game's fog power is
a function of view depth: `ps2_NaFog.c njCalcFogPower(Ex)` reads the 128-entry table
`njGenerateFogTable3` builds from the cut's range at density / z (Fog intensity scales the density,
`pc_fog_scale`), by the float's exponent and top four mantissa bits, linear between entries; the
vertex gets that value and the GS interpolates it. With Enhanced, `pc_native_strip` gives each
vertex the frame's fog set (`stream_fog_set`: the table and the scaled density, up to 15 per frame,
`NativeVertex.fogset`, the GL vertex's byte after the fog) while the fog is on, and the shader
repeats the lookup per pixel with `gl_FragCoord.w` (1 / view depth): the same value at the
vertices (checked on the CPU: 0 difference over 1.8 million vertices; with the shaping below
neutral the picture is within 2 levels of Original). It is then reshaped: the amount t (0 clear,
1 all fog) as t^`FOG_CURVE` (1.4), and near the viewer the fog colour keeps `FOG_SAT` (60%) of its
saturation and is scaled by the light the surface gets (its lit colour before the texture,
`FOG_LIGHT0` 0.55 unlit to `FOG_LIGHT1` 1.25), both returning to the original as t^2 nears 1, so
the far end, which hides the room's edge and meets the background colour, is unchanged. The
sets live in a uniform buffer (`gs_fog_sets`, binding point 1, `FogSets`, 33 vec4 each). The
CPU-built strips of the ordering table (`pc_native_prim3d`; Claire's hair among them, which
otherwise kept the heavier original fog and showed as a grey cap) take a fog set when each
vertex's fog is the table's at its depth (`fog_glue.c pc_fog_is_table`). Every other fogged draw
(GS-path draws, `Ps2AddPrim` effects, strips whose fog is not the table's: the stains on the shower
room's walls, herbs, hats) gets the same reshaping from its own vertex fog (FogSets row 0: Enhanced
on, set when the frame has fog sets), so nothing keeps the original fog among reshaped surfaces.

Light glow with Enhanced fog (`fog_glow`). The frame's point lights follow the fog sets in the
same block (`STREAM_FX`, `stream_fog_light`, filled by `fog_glue.c fog_lights` with every fogged
strip: up to 8 lights that light fogged strips, `light_glue.c pc_light_points`: view position, far
range^2, colour, near range^2). The pixel's view position is found from its place and depth, so every
fogged draw glows alike (a stain over a wall as the wall; at first it came from the native strips'
view positions only, and the stains showed as dark patches in the glow): depth 1 / `gl_FragCoord.w`
(w is the view depth for native draws), or -b / (Z + a) for GS-path draws (w 1); x and y through the
projection `fog_lights` streams (`fVu1Offset*`, kx, ky; `stream_fog_view`) and the draw's XYOFFSET
(`u_xyofs`), which the target's coordinates have taken off. Per light, the game's falloff near^2 / d^2 is integrated along the
ray from the eye to the pixel in closed form, near^2 (atan((L - s0) / h) + atan(s0 / h)) / h (s0 the
light's distance along the ray, h its distance from the ray, at least the near range: the game's
point lights are mostly fill lights without a visible lamp, and a sharper core showed as discs in
mid-air, the palace front courtyard's doorway), faded out towards the far range, divided by the
fog's distance (its density) and added after the fog, times `FOG_GLOW` (0.15) and 30% + 70% of the
pixel's fog; lights whose far range the ray misses are skipped. Cost at 4K (Prison courtyard and
graveyard, per image): Enhanced about 0.25 ms over Original, the glow 0.3-0.45 ms. (A drifting mist,
noise varying the fog amount, was tried and dropped: barely visible.)

Flashlight shadows (`flash_shadow`, screen space). The depth native 3D writes is tracked and copied
(`ao_src`, `ao_keep`: half size, the shown rows) for them as for the ambient occlusion, every image
(the AO's Low setting copies only executed frames). Each image takes the copy made last into its own
(`sh_take`, at `gs_frame_begin` and `gs_replay_begin`), so it reads one whole image's depth throughout:
read straight from the copies, the shadows flickered, as a replay's start marks its copy invalid and
the next replay remakes it from partial depth. The light variants read it on texture unit `SH_UNIT` (4) with the frame's projection (`ao_cam`: kx, ky, the centre, depth
a, b). Where the flashlight's beam lights a pixel, `fs_src flash_shadow` takes 16 points from it
towards the light (from a little off the surface, stopping `SH_NEAR` (10 units) short of the light,
the player's hand and gun), moved by a per-pixel fraction of a step; each is projected as the glow
finds a pixel's place, and the copy's depth there turned into view depth: in front of the point by
more than a unit and two steps of the depth (w^2 / |b|; the game's depth is 16-bit, 2.4 units at 400)
and less than `SH_THICK` (5 units, a character's depth) more blocks the beam, eased in and out at both
ends. The
depth is the last image's (a moving character's shadow trails by an image). Each point goes from
this image's view into the view that depth was drawn in (`u_shm`, `sh_matrix`: view = world * R + T,
so R_img^-1 R_sh and T_sh - T_img R_img^-1 R_sh) before it is projected: every image records its
camera (`gs_image_cam`: the executed frame's from `gs_ao_frame`, an in-between image's the blend of
the two frames' cameras at its t, as its native vertices blend linearly in view space), each depth
copy the camera it was drawn with. Read in the current view instead, the shadows jittered while the
third-person camera panned, by the camera's movement over one image, unevenly between executed and
in-between images. The thickness is what keeps the player from shadowing the
beam: in third person the player's back is in front of the beam's first stretch from the camera, a
few units nearer (at 12 units the whole spot went dark). The spill is not shadowed. Cost at 4K
(Prison shower room, third person, the beam over much of the picture): about 0.3-0.5 ms.

Flashlight beam with Enhanced fog (`fog_beam`). `fog_lights` also streams the frame's flashlight
(`light_glue.c pc_flash_light`, the light sets' 16 floats; `stream_fog_flash`, `STREAM_FX` from 76,
`FX(19..22)`; 0s while it is off, and the render thread clears its on flag without the option). The
shader cuts the view ray to the pixel down to where it is inside the beam: within its range (a sphere
about the light), ahead of the light, and inside the cone (the outer beam's cosine; a quadratic in the
ray's distance), so pixels whose ray misses the beam do nothing more. Over that stretch it takes
`BEAM_STEPS` (12) points, moved by a per-pixel fraction of a step (the dithering's noise) so the steps
do not band, and sums the beam's light there as `light_sum` lights a surface (the beam's edge, the
near range, the range's fade; no spill), brighter where the ray looks into the light (`BEAM_FWD`),
times `FOG_BEAM` (1.2) and 30% + 70% of the fog's share midway along the stretch, divided by the fog's
distance as the glow. Walls do not block the beam (no shadows): it ends at the pixel, so it shows
only in front of what is drawn. Cost at 4K (Prison graveyard, fixed camera, beam across the picture):
within the measuring noise (about 0.85 ms before the cone cut, when every pixel within the range
stepped).

Ambient occlusion (`ao`: 0 off, 1 High, 2 Low; `gs_gl.c AO_*`: 70% strength, radius 2% of the screen's height; `ao_pass`) is computed from the depth native 3D
wrote into a full-screen target. Full-screen 2D drawn later (the camera filter, fades) overwrites
that depth with a flat value, so `gs_flush` copies it (`ao_keep`: at half the size, of the 480
lines shown, as the AO pass reads it at a spacing of two depth samples anyway) just before a draw that is not
native 3D (its vertices have w = 1) writes the same depth, or at the frame's end; executed frames
and replays keep separate copies, as the replays draw into the same depth before the executed
frame's own image is shown. The view distance is w = -b / (Z + a) with the frame's depth a, b
(`STREAM_CAM`, `gs_ao_frame`). At half the display area's size, 12 samples on a rotated spiral
within a radius set as a share of the screen's height (the fixed cameras stand 100 to 500 units
off) are measured against the pixel's surface plane (1 / w is linear across it on screen; its
slope from the steadier neighbour), so flat floors seen at a slant do not shade themselves (the pixel and each sample are taken at the centre of the depth texel they read, as the AO pass and the depth copy differ in size: measured at the pixel's own position, distant floors showed horizontal stripes); a
sample in front of the plane by more than two steps of the 16-bit depth buffer occludes, less so
up to a tenth of the distance in front. The occlusion darkens the surface, not the fog in front of
it, so it fades with the fog at the pixel's depth: `fog_glue.c pc_fog_set` streams the frame's first
fog table and density with any fog style (`stream_fog_ao` -> `gs_ao_fog`), and `ao_fs fog_amount`
repeats the game's lookup (`fs_src fog_power`), with Enhanced fog's curve; the result is mixed
towards 1 by that amount (it showed boldly through distant fog: the chains and the statue base in
the Residence front garden). The result is blurred (3 x 3) and multiplies the picture
in `present_fs` before bloom, except where the frame differs from its copy before the first text
(`pretext_capture`, taken when bloom or AO is on). Not on movies and menu screens, nor on an image
drawn back warped by the full-screen distortion (the submarine dock's under-water views; its
`StoreRenderTex` capture with `pc_rtex_wide` sets `ao_src[k].warped`): the picture moves, the depth
does not, so the AO showed the character's outline beside them. Low (`AO_LOW`) computes it once per executed frame, from that frame's copy, and its in-between
images show that result as it is (`draw_display`: `ao_pass` only when `frame_no` or the size changed;
replays keep no depth copy of their own), about a quarter of High's cost at 144 Hz. Bloom (`gs_gl.c bloom_chain`,
run per presented image, in-between images included) takes from the display area what is
brighter than the threshold (soft knee; four taps per texel, each weighted by 1 / (1 + luminance)
so single bright texels of a high internal resolution do not flicker) into a target half the
display area's size, halves it down to six levels and adds them back up (dual filter). Only
frames of play get bloom (`pc_rules.h pc_post_bloom`: the game, event or door task runs and none
of the 2D screens: title, status screen, map, movie, ending, game over, typewriter, OPTION,
computer screens, ...; checked in `view_glue.c pc_frame_menu` at submit, recorded with the frame
and handed over by `stream_exec` -> `gs_post_frame`), as text, panels and title art would glow;
frames that show a movie (`gs_movie_bind`) get none either. Text drawn in play (subtitles,
messages, item names, the ammo counter) does not glow: the first draw of a frame from a font page
(`textures.c ntex_is_font`, the decodes of `NTEX_FONT` definitions, and by image hash the three
full-screen text pages of the new game's opening crawl, which runs under task 7 and so counts as
play) into a full-screen target starts a copy of it (`gs_gl.c pretext_capture`; one for the executed frame, one for
replays): from then on each draw into that target first copies the tiles under it (`pretext_track`:
its scissor cut to the vertices of a 2D batch, 32 x 16 tiles over the target, with a ring of one
tile more so a linear filter at a tile's edge stays inside the copy; a reload of the target from GS
memory copies all the rest, `pretext_whole`), and bloom and the AO test take the copy where its tile
mask (`pretext_mask_tex`) is set and the picture itself elsewhere, where nothing was drawn since. The
copy so covers a corner for the ammo counter instead of the whole picture every image. The game draws into one buffer and copies it to the
displayed one at the swap, so the copy is matched to the displayed image by size. What is drawn
after the first text in a frame gives no bloom either. The flashlight's battery icon
(`hud_glue.c`) is drawn from the ordering table ahead of the ammo counter's text, so its first
rectangle carries a marker entry with the same key, added just before it (`ps2_dummy.c
pc_ot_pretext`, the `NATIVE_MARKER_REG` value `NATIVE_PRETEXT`): `stream.c native_marker` records
`EV_PRETEXT`, and executing it (`gs_pretext_mark`) takes the copy there as at the first text (native
3D renderer only). At the neutral values the shader skips it and the
output is bit-identical.

Lighting options (`light_falloff`, `light_soft`; `pc/glue/light_glue.c`): the chunk models' light
is per vertex, summed on the CPU (`ps2_NinjaCnk.c njCnkCvVn`; `njCnkCvVnPs2` through VU0 CALCPOINT
and its fast path `vu.c vu0_calcpoint_n`, which sum the same for the first four lights): parallel
lights N.C x I, point lights N.L / |L| inside their far range, x near^2 / d^2 beyond the near
range. With an option on, the vertex chunk afterwards computes the light sum again
(`pc_light_relight` -> `pc_rules.h pc_light_vertex`) from the view position CALCPOINT wrote and the
normal by the model matrix: Soft shading as wrap lighting, (N.L + w) / (1 + w); Smooth falloff
as a smoothstep over the outer quarter of a point light's range instead of the step at its end;
Main light (the Lighting mode's, `host.c pc_light_main`: Original 100%, Balanced 75%, Horror 50%,
Nightmare 5%) scales the parallel lights. Ambient light (`pc_light_ambient`: 100, 75, 25, 5%; Nightmare
also takes the fog to 10% in `pc_fog_scale`, whose colour would light the dark scene) scales the ambient colour where the game sets
it (`ps2_Vu1Strip.c vu1SetAmbient` -> `pc_light_ambient_scale`), which the VU1 programs, the CPU
strips and native 3D all take from there.
Only the light sum changes (ambient, material colours and the colour modes of `native_glue.c
vertex_color` stay), for both the native 3D and the emulated VU1 path. At the original values
nothing is computed again and the VU emulation is untouched. The models' see-through parts the game draws through the CPU strip functions (`ps2_Vu1Strip.c`,
the ordering table: the legs of zombie model version 31, "prisoner 3", and the room's grates and wires) are lit
per pixel too: the strip's copy of each vertex keeps its vertex buffer entry in its pad words (`ps2_NinjaCnk.c
PC_STR_SRC`), each output vertex notes it (`PC_PRIM_SRC`, also in the asm2c blocks, which are what the PC build
runs), and `native_glue.c pc_native_prim3d` takes that entry's view position and normal and the strip's light set
(`prim_light`); before, they kept their vertex colour, and the flashlight did not light them.

Per-pixel lighting (`light_pixel`, native 3D only). The light sets below are made when it is on or
when the flashlight, wet surfaces or surface materials need them (`host.c pc_light_pixel`); with
it off, `fs_src` keeps the strip's vertex colour (`u_lopt.w` 0) and adds only those per pixel (the
flashlight as lit(sum + flashlight) - lit(sum), the highlights on top). The vertex chunks also keep each vertex's view
normal, by its vertex buffer index (`light_glue.c pc_light_relight`; `njCnkCvVMod`'s vertices have
none, `pc_light_forget`). `native_glue.c pc_native_strip` gives its vertices the view position,
that normal and a light set number (`pc_light_set`: colour mode, light count, ambient, diffuse,
specular and per light C, type, near^2, far^2, I and colour, `stream.h STREAM_LSET` floats; the
modes that take no light, flat strips and strips with a vertex without a normal get 0 and keep
their colours). The light sets are recorded with the frame (`stream_light_set`, consecutive equal
ones shared) and uploaded per executed frame into a uniform buffer, 26 vec4 per set (`gs_gl.c
gs_light_sets`, the `LightSets` block on binding point 0, sized by the driver's
`GL_MAX_UNIFORM_BLOCK_SIZE`, about 150 sets on NVIDIA; a frame with more is lit per vertex, which
has not happened: rooms use up to 12); `fs_src` evaluates `light_sum` (`pc_light_vertex` with the lighting
options) and `lit` (`vertex_color`'s colour modes) per pixel from the interpolated view position
and normal, the normal at the length the model matrix gives it. Fog stays per vertex. In-between
frames blend view position and normal with the position (`stream.c nv_blend_pos`) and light with
the executed frame's sets. The CPU strips (`pc_native_prim3d`), `Ps2AddPrim` and the GS path
draw as before.

The flashlight (`light_glue.c`, binding `B_FLASHLIGHT`, `pad.c pad_flashlight`): the button is
polled once per game frame at `stream_submit` (`pc_light_frame`) and toggles it in play
(`reload_glue.c pc_in_play`). While it shines (`pc_flashlight_lit`) the light sets are made
(`host.c pc_light_pixel`). At a frame's first light set `flash_make` places it: from the player's
gun height (`py + 12`, 4 units ahead, as `tps_glue.c` aims from), along the facing 20 degrees down,
or along the aim (`njRotateXYZ(wax, ay)`) while aiming, the world direction eased 45% of the way
there per game frame (`FLASH_EASE`; taken as it is when it comes on), both by `cam.mtx` into the
view space of the game's lights. Every light set carries it in texels 22..25 (position, direction and range,
colour and near range^2, cos of the inner and outer beam, spill share and range); `fs_src`
adds a spot (smoothstep across the beam's edge, x min(1, near^2 / d^2), the last quarter of the
range faded) plus a faint spill all round within 6 m, through the strip's colour mode as the
game's own lights. It touches no game state: the game's light table, its random numbers and
saves are unaffected.

Wet surfaces (`wet`): it rains while effect 100 runs (`effsub1.c bhEff100`, the rain round the
camera; checked per game frame in `pc_light_frame`), and then the light sets are made and every
light set carries the amount (texel 0.z) and the world's up in view space (texels 1..3.w, `cam.mtx`'s
second row). In `fs_src` an up-facing pixel (smoothstep of N.up from 0.55 to 0.85) gets from each
light, the flashlight's beam included, a Blinn-Phong highlight (exponent 140, rising towards
grazing angles) by the light's strength there without N.L, added on top of the textured colour,
which darkens by a fifth; darker texels count as wetter (puddles in the grime: 0.2 to 1 by the
texel's luminance), so the shine breaks up instead of a uniform sheen.

Anisotropic filtering (`anisotropic`, 0 off, else 2^n samples): textures have no mip levels as
the GS draws them, so `textures.c ntex_mips` gives the native decodes and the HD replacements
(PNG; a DDS keeps its own) a mip chain when they have no cut-outs (one alpha throughout; averaged
alpha would thin railings and fences out with distance), and `GL_TEXTURE_MAX_LEVEL` records it
(0: none). `gs_gl.c aniso_filter` samples such a texture through its mips with the anisotropy
when the game filters it bilinearly (TEX1), and as the game asks otherwise; render targets
never. `fs_src` takes the level from the texture coordinates before the GS's clamp and repeat
regions (`textureGrad`), so their seams do not pick the smallest level.

Dithering (`dither`): the GS's 8 bits are rounded down in `fs_src` (`floor`) as the GS does; with
Dithering the threshold is a fixed per-pixel value (interleaved gradient noise) instead, so
gradients from per-pixel and vertex lighting and fog keep their slope instead of steps (a whole
colour is unchanged). `present_fs` adds half an output step either way the same way, after the
post-processing and calibration, which stretch dark gradients.

Surface materials (`material_shine`, `mods/materials.ini`; `gs/materials.c`, docs/modding/MATERIALS.md):
a native texture definition's image data is hashed when it is defined (`textures.c`, FNV-1a), and
`gs_flush` looks up the class of the batch's texture by it (`ntex_hash_of(TEX0)`) and sets
`u_mat` (shininess, strength, metal, the picker's highlight); `fs_src` adds the class's highlight
from every light (the wet surfaces' lobe at the class's shininess, a metal's in the texture's
colour) on lit pixels. While the file has entries, the light sets are made. The F2 picker asks
`gs_pick_request` for a point; `gs_draw_native` tests the executed frame's textured native
triangles there (barycentric, the largest GS depth wins) and `gs_frame_executed` hands the
texture's hash to the overlay, which writes the class (`mat_set`, replace-on-rename) and asks
for the pulsing highlight (`gs_mat_highlight`). The flashlight (`flashlight`, 0/1; `host.c FLASH_*`: 45% brightness, range 150, beam 20 degrees,
battery 4 minutes, recharge 3) and its battery are advanced in
`pc_light_frame` per game frame in play (30 a second): drained while lit, recharged while off;
below a fifth the beam's strength (`batt_k`) dims and flickers from the glue's own random
numbers, empty it switches off. `hud_glue.c battery_draw` shows it above the ammo counter with
`title_glue.c pc_ui_rect` while it is in use (`pc_flashlight_battery`).

HDR output (`hdr`; `render/hdr.h`, `gs_gl.c hdr_compose`): OpenGL cannot mark a window as HDR, so
Direct3D 11 (Windows, `hdr_win.c`) or Vulkan (Linux, `hdr_vk.c`) presents. The window has no GL
surface; on Windows the GL context lives on a hidden window (`host.c`), on Linux it has none
(below), and it draws only into framebuffers. `draw_display` draws the SDR picture into `out_fbo`,
the overlay goes into `ui_fbo` (premultiplied, on transparent black), and `hdr_compose` writes both
as scRGB (linear BT.709, 1.0 = 80 nits) into an FP16 D3D11 texture registered with GL
(`WGL_NV_DX_interop2`, locked for GL while it draws), upside down for D3D. D3D copies it to an FP16
flip-model swapchain in `DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709` and presents (`hdr_present`,
which also returns the blocking time `render.c` paces by). The picture is taken as gamma 2.2; its
luminance above the knee (0.5 linear) follows a cubic that keeps slope 1 at the knee and reaches
peak / paper white at SDR white, the colour scaled with it (hue kept). Paper white and peak default
to SDL's window HDR properties (Windows' SDR white level, the monitor's peak); a display not in HDR
mode gets paper white = peak = 80 nits, i.e. the SDR picture. If any step fails at start (no
interop, no scRGB swapchain), the window is recreated as an OpenGL window and the same context made
current on it.

On Linux (`hdr_vk.c`) the window is an SDL Vulkan window (`host.c` asks SDL for Wayland first;
inside gamescope for X11, as gamescope's Wayland offers no colour management and its WSI layer
gives X11 windows HDR) and
the OpenGL context has no window: an EGL device-platform display, surfaceless, made current
(`hdr_gl_headless`; NVIDIA's 32-bit EGL cannot make Wayland window surfaces at all), GL entry
points through `hdr_gl_proc`. If HDR fails, SDL's video is restarted with its default driver and
the usual OpenGL window made; under Wayland a failing OpenGL window falls back to X11 (XWayland)
in any case.
The Vulkan device is the GL driver's (`GL_DEVICE_UUID_EXT` against `VkPhysicalDeviceIDProperties`).
An FP16 Vulkan image is exported as an opaque fd and imported as a GL texture
(`GL_EXT_memory_object_fd`); two exported binary semaphores (`GL_EXT_semaphore_fd`) order the
APIs: GL signals `gl_done` after composing, Vulkan waits, blits the image into the swapchain image
and signals `vk_done`, which GL waits for before drawing into it again. The image stays in GENERAL
layout and moves between `VK_QUEUE_FAMILY_EXTERNAL` and our queue family by barriers; a submit
happens every image (also when no swapchain image was acquired) so the semaphores stay paired.
The swapchain is HDR10 (`VK_COLOR_SPACE_HDR10_ST2084_EXT`, 10-bit preferred; `hdr_compose` then
converts to BT.2020 and PQ-encodes) or else scRGB; the Vulkan driver offers and announces these to
the compositor (color-management-v1). SDL reports on Wayland only the headroom over the
compositor's reference white, so Auto paper white there is BT.2408's 203 nits
(`hdr.h HDR_WHITE_NITS`), where a PQ compositor puts SDR white; an Auto peak beyond 4000 nits is
PQ's nominal range (GNOME reports 10000) and taken as 1000 (`hdr_auto_peak`). The Vulkan headers come from the
vendored SDL (`src/video/khronos`), the loader from SDL at run time.

`glGetError` is read only every 64th executed frame (reading it after every flush made the
render thread wait for the driver's GL thread).

## VU emulation

VU microcode is not rewritten by hand: the decomp's `vsm/*.vsm` listings are converted to
decoded tables (`pc/tools/vsm2inc.py`). The execution model handles FMAC latency, delayed
MAC/clip flags, Q latency and branch/[E] delay slots, because the original programs are
hand-scheduled around them. The programs are compiled statically: `vu_step()` (one instruction
pair) is inlined into a switch with one case per micro address (`vu_static.inc`), so the C
compiler folds every decoded field into straight-line code. Both paths share `vu_step()`.

Inline EE/VU0 assembly in the decomp is translated to C by `pc/tools/asm2c.py`.

The VU0 time is almost all `VU0_CALCPOINT` (one vertex of a chunk model per call, 97-99% of
the microcode time in every scene) and the macro-mode ops of the translated asm (skinning,
matrices, `Ps2AddPrim3DMod`). These run as native code with the same operations in the same
order, the same clamping (`vu_clampf`: Inf/NaN -> +-FLT_MAX, denormals -> +-0), flags and
resulting VU state:

- `VU0_CALCPOINT` (`vu.c calcpoint_fast`): every light setup, directional and point lights. The
  program has no loops and its stalls only delay, so its timing is resolved statically: which
  DIV/RSQRT result each `MULq` reads (and Q at the end), which FMAC's MAC flags each `FMAND`
  reads, the CLIP flags at `FCGET`. Work whose result the program overwrites is skipped.
- Whole vertex runs (`vu0_calcpoint_n`, called by `njCnkCvVnPs2` through a `TARGET_PC` hook in
  the decomp): four vertices per vector, one per lane, with the same operations per vertex;
  only the last vertex runs through `calcpoint_fast`, which leaves the VU state of the
  per-vertex calls (vi11 and the clip flags are folded over the run). On x86 this kernel is
  also compiled for AVX and chosen at run time (`RECVX_VU_AVX=0`: SSE2).
- Macro mode: `vu_upper` (`vu0.h`) is inline; at the asm2c call sites all its arguments are
  constants, so each COP2 op folds to a few vector instructions. The strip clip test of
  `njCnkCsUvh/Uvn` (`vu_strip_clip`) is the same ops in one loop.
- The four-lane layer (`vu_simd.h`) is SSE2, or plain C with the same results
  (`RECVX_VU_PORTABLE`, any non-x86 build).

The other VU0 programs (`CLIP_VIEW_VOLUME_ALL`, `CALC_COLOR`, `CALCPOINT_INIT/END`, ...) take
about 0.1 ms a frame and stay on the static path, as do the VU1 programs (unused while the
native 3D paths are on).

Exactness: `RECVX_VU_CHECK=1` runs every microprogram call and every CALCPOINT run both ways
and compares the whole VU state (and the run's outputs); `RECVX_VU_INTERP=1` runs all
microprograms (CALCPOINT runs too) through the interpreter. `pc/tests/test_vu.c` (ctest `vu`,
`vu_portable`) compares CALCPOINT, the runs and every macro op (op, field mask, broadcast,
overlapping registers) against the interpreter on random states with overflow, denormal,
zero, -0, Inf and NaN inputs, in SSE2, AVX and plain C. With two NaN operands of ADD or MUL,
which NaN (and so which clamped sign) survives depends on the compiler's operand order, in the
interpreter too; the PS2 has no NaN, and the tests use negative NaNs.

### Cost per frame

Game-thread time per game frame (`--profile`: logic + VU0 + VU1 + GIF recording, mean of game
frames 400-1500 of a headless run; the two builds alternately on an otherwise idle Ryzen 7
9800X3D, Linux, 32-bit build; run to run within about 20%). Before: the build without the
native VU0 paths (CALCPOINT native only without point lights).

| Scene | Before | After |
|---|---|---|
| `RM_0000`, new game, cutscene skipped | 6.0 ms (VU0 4.9) | 1.1 ms |
| `RM_0000`, the opening cutscene | 2.7 ms (VU0 1.9) | 0.6 ms |
| `RM_0060`, walking and shooting zombies (as `layout_check.sh`) | 4.5 ms (VU0 3.2) | 1.0 ms |
| `RM_0060`, standing while a zombie comes | 7.6 ms (VU0 5.9) | 1.3 ms |
| `RM_0030` (outdoors, rain) | 5.8 ms (VU0 4.3) | 1.1 ms |
| Title menu | 0.06 ms (no VU0) | 0.06 ms |
| RE4 village, whole map (`RM_1310` mod, ~200k vertices a frame) | 23.3 ms | 9.6 ms |

Retail rooms have point lights, so CALCPOINT ran through the static interpreter (~0.8 us a
vertex); every macro op was a call with register copies. The village has none: its CALCPOINT
was already native, at ~75 ns a vertex, now ~16 ns. The largest game-thread costs now: CALCPOINT
runs, `pc_native_strip`, `vu_strip_clip`, the other VU0 programs (~0.1 ms) and, in the
village, collision. The render thread (GS emulation, replays: `r_exec`, `r_interp`) is separate:
1.5 ms a game frame in a retail room, 7.7 ms in the village.

## Audio and movies

- **ADX** (`audio/adx.c`, `audio/audio.c`): CRI's ADXF file system (AFS partitions and plain
  files read from the disc image) and the ADXT stream player with the original status and time
  behaviour (the game waits on `ADXT_STAT_PLAYEND` for voice lines). Each stream is an
  `SDL_AudioStream` decoded on demand on SDL's audio thread.
- **Sound effects and MIDI** (`audio/snd_iop.c`, `audio/snd_synth.c`): Capcom's TSNDDRV IOP
  driver is emulated at the SIF RPC level. The TQ request layer follows the retail
  `TSNDDRV.IRX`; HD/BD banks are played on a model of Sony's hardware synthesizer on SPU2 voices,
  with SPU2 reverb presets read from the disc. SQ MIDI sequences (ambient, door, event sounds)
  run on a sequencer with the loop conventions of `MODMIDI.IRX`, on the EE's 10 MIDI ports
  (ports 0 and 1 carry the room's background ambience; the system sounds - typewriter, item box,
  computers, doors - rotate over ports 2, 8 and 9). MIDI bank 1 is the door's (`DOOR_xxx.SPQ`,
  loaded only with the door animation), 2 the common system sequences, 3 the room's ambience.
  - **Timing**: on the PS2 the driver runs on the IOP beside the game; the EE sends one command
    batch per frame (`sdSysServer`) and the IOP's 240 Hz timer ticks the TQ slots and the MIDI
    ports in between. Here the tick runs in the SDL audio callback, every 200 output samples, and
    the RPC handler queues the sound commands in order, stamped with the time they were sent. A
    mixed buffer stands for the time since the previous one, so each command runs at its share of
    the buffer: commands keep their spacing (one game frame) and the ticks fall between them, as
    on the PS2. Bank data commands (HD/BD/SQ uploads) run at once on the game thread, after what
    was queued before them, since the EE reuses the staging buffer and polls the checksum. The
    status block (`se_info`, `midi_info`) is filled from the driver state when the EE reads it
    (`sceSifGetOtherData`). Without an audio device the commands run at once and the ticks follow
    the vblank count.
  - Why: the computers print a letter per frame, each a system MIDI sound that the next letter's
    `sdMidiPlay` stops (`SdrBgmStop` of the previous port). When the ticks ran only at the next
    RPC, a sequence's first note was keyed on and stopped in the same instant and never sounded;
    short notes of other sequences were lost the same way.
- **Movies** (`movie/`, `pc/glue/movie_glue.c`): the disc's FMVs are PSS files (MPEG-2 program
  stream: MPEG-2 video, 320 pixels wide, progressive 29.97 fps, and 16-bit PCM in private
  stream 1), decoded by our own demuxer and MPEG-2 decoder (`pss.c`, `mpeg2.c`). The game's own
  movie code (Sofdec wrapper `mwwrap.c`, `ps2_sfd_mw.c`) runs unchanged: status PREP -> PLAYING
  -> PLAYEND, skip, pause, fades.
  - A **movie thread** (`player.c`) reads the file through its own handle, keeps half a second
    of sound queued on the output device ahead of what plays, and decodes into a ring of 8 YUV
    frames. Neither the game thread nor the render thread decodes.
  - The **game thread** (`readMpeg`) picks the frame for each game frame: one per two vblanks
    (the game runs at 29.97 Hz during movies, the movies' own rate), so the cadence is even; when
    the sound's position (samples handed to the device minus those still queued) is a whole
    frame or more away, the frame number follows it. The movie ends with its last video frame,
    as on the PS2.
  - **Sound level**: the game sets the SPU2's input volume (`changeInputVolume`, 0..0x7FFF
    full), the stream's gain; a skip with a fade (the start-up intro) lowers it to 0, and each
    movie starts at full as the PS2's `audioDecResume` does. The room's sound is the game's:
    `PlayStartMovieEx` stops the BGM and voice streams, and room scripts that want the background
    SE (MIDI) gone stop it themselves before the movie (`BGSeOff`); the graveyard's rain plays on
    under its movie, as on the PS2.
  - **Ending skip**: room 9/36's last event plays the ending (`MV_021`) and the credits (`MV_015`,
    a 4:3 movie), then `RankingCall`; both have no cancel bit in `MovieTypeDef`. `sdfunc.c
    PlayStartMovieEx` gives them cancel with a fade (the intro's), and a press counted by
    `pc_intro_pressed` since the movie began (not the pad's edge) is their cancel button. The fade
    starts from the picture (the room's black screen fade behind it is cleared first), and the play
    time, which counts on through these movies, gets the vblanks the movie had left
    (`pc_movie_vblanks_left`), so the results are those of the movie watched to its end.
  - The game's sprite (`vbrank_draw`, as on the PS2) draws the frame, so size, position and
    the screen fades drawn over it are the game's. Before it, `stream_movie` puts the frame
    number into the GS stream; the **render thread** (`gs_gl.c gs_movie_bind`) uploads the
    three planes once per new frame and converts them on the GPU (BT.601 video range, MPEG-2
    chroma siting, interpolated chroma) into the texture the sprite samples. The PS2 path's
    upload of the IPU's macroblock output into GS memory (`setImageTag`) is gone.
  - The streams have no letterbox bars of their own: the game draws them 640 x 320 (2:1) at
    Y 64 (`sdfunc.c MovieDef`), the 4:3 credits 640 x 448. **Movie zoom** (`movie_zoom`)
    scales that sprite evenly about the screen centre until it reaches the widened view's width
    or the 480 displayed lines, whichever comes first, so only black leaves the screen; at 4:3
    the factor is 1 and the sprite is the game's.
  - Movie frames have no tagged 3D, so the in-between path never blends or replays them: each
    display refresh shows the latest executed frame.

## Input

- `input/pad.c` emulates a DualShock 2 in pressure-sensitive mode on port 0, fed by the
  keyboard, mouse buttons and an SDL gamepad, with rumble through SDL.
- **Rumble**: the game finds a DualShock's motors (`ps2_sg_pdvib.c pdVibMxIsReady`: the pad's
  `InfoModeCurExID` is 7) only while the open gamepad has rumble (`SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN`);
  then OPTION's VIBRATION can be chosen, else the game greys it out and turns it off, as a PS2 pad
  without motors. `vibman.c` starts nothing while VIBRATION is off. Every pad read the game's
  `Ps2_pad_actuater` sends both motors (`scePadSetActDirect`: small on/off, large 0-255; this game only
  drives the large one, 170-255 for 4-9 frames); `pad.c` passes them to `SDL_RumbleGamepad` (large ->
  low frequency, small -> high frequency) at "Vibration strength" (`rumble_strength`), each for 100 ms,
  so a stalled or closed game stops by itself; zero without window focus (unless Gamepad only) and at
  exit. Game logic that reads it back: the OPTION row, the saved option, and the room load's wait for
  a running rumble to end (`system.c`, `Pad_act`), as on the PS2 with a DualShock. Without a gamepad
  with rumble (headless runs) nothing changes.
- **Bindings** (`input/bindings.c`) work at the layer that builds the DS2 pad report: a
  binding row is a **DS2 button**, and the game's own key type (OPTION -> KEY CONFIG) turns
  buttons into actions in `bhSetPad` as before, so nothing in the game is patched per action.
  The menus name each row by what the button does under the current key type. Keyboard/mouse and
  gamepad have one binding set each, two slots per row; extra rows are the quick turn, quick knife,
  reload, the third-person keys and the hotkeys. The ini format is in
  [USER_GUIDE.md](USER_GUIDE.md#rebinding). Game and third-person rows may share keys (third
  person takes over the keys it uses while `g_tps.kb_play`: in a game, no OPTION screen up; the
  title menus and OPTION read the DS2 buttons, so there Q/W/A/S are L1/R1/Square/Triangle); hotkeys
  share with neither. The gamepad set has its own
  third-person rows (modern scheme, [THIRDPERSON.md](THIRDPERSON.md#gamepad)): they read only
  while `g_tps.pad_play` (third-person play, the game not frozen) and then take their buttons over
  from the game rows; an input held when that changes counts for neither set until let go
  (`pad_row_reads`).
- **Input source** (`input_source`, `input_pad`): Gamepad only sets
  `SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS` at run time (`bind_apply_source`), so the pad keeps
  working without focus; an environment variable `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1` wins
  over it. There is no pause or mute on focus loss. Pad numbers come from
  `SDL_GetGamepadPlayerIndexForID` (XInput slot, PlayStation player LEDs, else the lowest free
  number).
- **Quick knife** (`pc/glue/knife_glue.c`, hooked in `bhSetPad` after the third-person input):
  while its key is held the Combat Knife is equipped through the inventory's own `WeaponSet` and
  raised (ready bit 0x10), so ammo, hit checks and aiming are the game's
  own. It waits until the player is back to a neutral state (not aiming, reloading, grabbed, in a
  menu, event or door; the idle animation after ten seconds of standing counts, as the game's own
  aim breaks it), and on release restores the previous weapon (or the same item in another slot)
  once the knife is lowered. Nothing is restored if the weapon was changed meanwhile, or if the
  game ended (`bhExitGame` -> `knife_game_exit`).
  With **Always have the knife** (`knife_always`) the drawn knife is not the bag's: it is put
  into inventory entry 15 for the draw (each character's 16 entries: 0 the equipped entry, 1 the
  lighter's slot, 2..11 the grid; pickups, the item box, events and the inventory screen only use
  2..11) and equipped from there, and removed again when it is put away (`hidden_tidy`, also
  for one left in the hand by an event, game over or a save). The bag's knife stays an ordinary
  item; it is used instead only when it is the one already in the hand. While the hidden knife
  is drawn the inventory, map and options buttons (virtual bits 0x4000, 0x2000, 0x8000; `bhCheckSubTask`) are held back: the inventory screen
  shifts the equipped entry when items move, which would lose one outside the grid.
  Every `WeaponSet` of the quick knife and the weapon shortcuts also holds those three back until the weapon
  file load it queues (`bhSysCallMonitor` mode 3) has ended (`pc_weapon_load_started`, at most 120
  frames): an inventory opened during it left the new weapon's number with the old weapon's model
  and motions (the knife firing bullets), and the options screen crashed (`AdvEasySetupTextureBasic`).
- **Weapon shortcuts** (`pc/glue/weapon_glue.c`, `wpn_pad` called from `knife_pad` after the quick
  knife): `B_WPN_PREV` / `B_WPN_NEXT` (keys 1 / 2, the d-pad's left / right) equip the equipable item
  (`itemdata[].type & 1`; not the lighter, item 55, nor the knife while the quick knife is on) before / after the equipped
  bag slot, wrapping round, through `WeaponSet`, as the quick knife, once at rest (`pc_weapon_at_rest`; a press waits up to 15 game frames). The rows may
  share codes with any game or third-person row (`may_share`): `build_report` (pad.c) sets
  `g_wpn_take` while `wpn_take_ok` (in play, `mode1` 0, no quick knife, no noclip) or while a
  shortcut input held since then is still down, and `code_down` then reads the shortcut rows' codes
  as up for every other row. Only presses made while they were taken count, so the d-pad's crosshair
  left / right never swaps a weapon.
- **Reload** (`pc/glue/reload_glue.c`, hooked in `bhControlPlayer` after the mode handler, where
  the game's own trigger-pull reload switches to it): on a press of a reload row (`pad_reload`: the
  game row, or in third person `tps_reload`) with the magazine not full, the game's
  `bhSearchBullet` combines the matching ammo into the weapon (`Combi_99`, as the inventory) and
  the player goes to mode 70 (`bhCPM2_act_rld`: motion 116, sounds). Raised (aim pose or scope) as
  the game does it; lowered, the weapon is first put up as `bhCPM0_action` raises it (straight aim),
  so after the motion the game's own lowering follows. `reload_at_rest` keeps the third-person
  camera out of its aim view for that. A press while the weapon is still coming up waits for it.
  **Aim + button**: a reload slot may share its code with another row of its group (`bind_combo`;
  `bind_set` shares instead of swapping, `bind_conflict` ignores it). `bind_combo_frame`, first in
  each pad report, latches each such press: with aim held (the DS2 rows of the key type's aim bit,
  or third-person aim) and `reload_combo_ok` (our player in play) it belongs to the reload until
  released, else to the other row; `bind_held` then gives the press to that one only, so the game
  never sees a frame of the other action, and letting go of aim first changes nothing. The
  gamepad's default `pad_reload` is such a combination (Triangle, which does nothing with the
  weapon raised: `system.c` opens map, inventory and options only without `st_flg` 0x4).
- **Modern controls for the fixed cameras** (`fixed_cam_controls`; `pc/glue/modern_glue.c`, the
  math in `input/modern.c`, ctest `modern`): `pad.c` keeps the frame's screen direction (left
  stick past a 25% dead zone, else the d-pad rows). `modern_pad` (`bhSetPad`, before the quick
  knife) replaces the direction bits by forward (`0x1`, plus run `0x400` when the stick is pushed
  70%) or, more than 100 degrees off, a turn bit; `modern_player` (`bhControlPlayer`, after the
  mode handler) turns `plp->ay` towards the target, 40% of the way per game frame, at most 30
  degrees. The target is the direction on the ground of the view matrix's right axis (`cam.mtx`
  column 0, so cameras with roll work) combined with the stick. While the direction is held across
  a cut (`cam.ncut`, `cam.camver`) the old cut's axis stays until the direction turns by more than
  35 degrees or is let go; not across a cut during a special move (below) or within 10 game frames
  after one (the stairs of 1/0 cut on the frame control returns): then the current camera. Untouched: aiming (`mode1` 1), the quick-turn row (back only), the game's
  own turns (`flg 0x100000`), third person, menus, events and doors; special moves (`mode2` 12 and
  above 13: stairs, steps, pushing) only get forward, when the direction is within 90 degrees of
  the facing. Only `plp == &ply`.
- **Mouse in menus** (`pc/glue/menu_glue.c`, hook at the end of `bhSetPad`;
  `input/menu_mouse.c` on the main thread): the mouse drives the screens' own cursor state, so
  keyboard and gamepad work unchanged. Window positions map to the game's 640x480 2D space through
  the display rectangle (pillarbox, stretch and hor+ margins included). Covered: inventory, item
  commands, combine, examine (drag rotates, wheel zooms), item box, files, map, title menu,
  OPTION and ENHANCED SETTINGS, a message's choices (`mes_sel`, e.g. the
  typewriter's ink ribbon question), the save and load screens (`pc_save_mouse` in
  `pc/glue/save_glue.c`, called by `ExecuteSaveScreen` / `ExecuteLoadScreen` before their state
  runs, for both save systems: hover sets the list's rows, YES / NO or the card, clicks, the wheel
  and the list's arrows become that frame's `sys->pad_ps` / `pad_on` bits; `menu_pad` leaves the
  mouse to it while the screen runs). The OS cursor is hidden unless such a screen or
  an overlay is open; third person releases the captured mouse while a screen is open.
- **Idle dimming**: the game's screen saver (`bhSysCallScreenSaver`, 50% black after 10800
  frames without pad input) only reads the PS2 pad. `pc_input_active` (`tps_glue.c`) also counts
  third-person mouse motion and PC-only input, so it no longer dims during mouse/keyboard play.

## Settings

One table, `g_settings[]` in `pc/src/host/settings.c`, drives both the F1 overlay and the
in-game ENHANCED SETTINGS pages. Each entry has a page, label, variable (or get/set), range and
step, value names or a printf format, flags, help text, an applier, a `locked()` reason, an
optional `shown()` (the row is left out of both menus while it returns 0, e.g. Fullscreen
resolution outside exclusive fullscreen) and an optional `.group` heading. Rows are in menu order; the pages (`SP_*`, `settings_pages[]`) are
DISPLAY, GRAPHICS, GAMEPLAY, CONTROLS, THIRD PERSON, AUDIO, APPEARANCE and ACHIEVEMENTS. `recvx.ini` keys live in `keys[]`
in `pc/src/host/config.c`.

ENHANCED SETTINGS is option level 4 of the game's OPTION screen (`pc/glue/options_glue.c`; hooks in
`adv.c`: `OptionDef[9]`, `DisplayOptionPlate` and the fades treat it like KEY CONFIG). Its entry
sits right of EXIT, lettered from the option texture's own glyphs: left/right move between EXIT
and it, up from it goes to the row above, down wraps to the top as from EXIT (`DisplayOptionPlateLevel0`,
`pc_options_mouse0` for the mouse). In a game (`tk_flg & 0x80`) a ninth item, RETURN TO TITLE,
sits right of DEFAULT above it, lettered the same way. Confirming it opens a YES / NO question
over the screen (`pc_options_quit`, NO preselected, cancel = NO); YES leaves the option screen as
EXIT does (system data saved if changed), then `system.c bhSysCallOption` resumes the game as
usual and returns to the title as the soft reset does (`PlayStopMovieEx`, `RequestAllStopSoundEx`,
`bhReturnTitle`, the path of game over "No"). The pages use the game's font, cursor sounds and highlight;
labels and value names must be plain ASCII the font has (no `&`, `*`, `#`, `@`).

**Adding a setting**: add the variable's ini key to `keys[]` in `config.c` and one entry to
`g_settings[]`, for example

```c
{ SP_GAMEPLAY, "Enemy difficulty", V(g_config.enemy_level), 0, 2, 1, levels,
  .help = "..." },
```

ENHANCED SETTINGS and F1 share the rows for these pages. F1 also shows the Extras section
in CMake Debug builds. The `settings` CTest
(`pc/tests/check_settings.cmake`) fails when an ini key in `config.c` has no row (by its variable),
unless the key is listed there with where it is set instead (the third-person key binding).

| Flag | Meaning |
|---|---|
| `SET_RESTART` | takes effect at the next start; both menus add "(next start)" |
| `SET_GAME_ONLY` | only while a game runs |
| `SET_ACTION` (+ `.apply`) | a command, not a value; the native menu runs it when it closes |
| `SET_NOW` | an action the native menu runs at once |
| `SET_CALIB` | picture calibration: while the row is chosen, both menus show the grey-step test pattern (`settings_calib`) |

## Save system

Two save systems, chosen by `save_system` (F1 / ENHANCED SETTINGS GAMEPLAY "Save system"):

- **Native files** (0, default): `<save dir>/saves/NNN_<label>.sav`, one file per save, no limit
  (`pc/src/host/savestore.c`, tested by `pc/tests/test_savestore.c`).
- **Memory card** (1): the PS2 card as before, `pc/src/ps2/mc.c` (libmc on a folder,
  `<save dir>/card0`, 15 save slots plus the system file).

**File format.** A 64-byte header followed by the game's save exactly as the card holds it
(`SAVEFILE`, 0x838 bytes: `sys->version .. save_end` and the game's byte-sum checksum), so a native
save and a card save convert into each other by adding or dropping the header. Header
(little-endian): `"RECVXSAV"`, version 1, data size 0x838, `"SLUS-20184"`, a reserved word, the
time written (64-bit seconds since 1970), play time, save count and difficulty (32-bit each),
character, stage and room (bytes), padding and the header's byte sum. A file counts as a save
only if the header, its sum, the size, the game's checksum and the header's copies of the data's
fields all agree; anything else in the folder is skipped (and logged). The **number** `NNN` is the
save's identity: three digits, more past 999 (`1000_...`), a new save takes the highest number in
the folder plus one (invalid files included, so nothing is ever overwritten by a new save). The
**label** (`Claire_Prison-front`: character and the save menu's room name, made safe for any file
system, UTF-8 kept, at most 64 bytes) is for people and never parsed. Writes go through
`pc_save_file` (temporary file, flush, rename); overwriting a save in another room writes the new
name first and then removes the old file. The system file (`CONFIGFILE`: options, clear flags, best
times; the card's `BASLUS-20184`) is `saves/system.dat`, byte for byte.

**The game's screens.** The typewriter's save screen and LOAD GAME (`ps2_SaveScreen.c`,
`ps2_LoadScreen.c`) keep their states, drawing and messages; `pc/glue/save_glue.c` changes only
where the rows come from and who does the I/O:

| Hook (decomp, `TARGET_PC`) | Native files |
|---|---|
| `ExecuteSaveScreen` / `ExecuteLoadScreen`: `ExecuteMemoryCard` | `pc_saves_native(state)` takes the setting while the screen is in its first state; then `pc_save_card` replaces `ExecuteMemoryCard`: no card polling, and a read or write the screen queued on `McState` (by `ReadMemoryCard` / `WriteMemoryCard` from `mcReadStartSaveFile` / `mcWriteStartSaveFile`, which keep the game's own save logic: save count, ink ribbon, checksum) is done on the chosen row's file, ending in the card's end states (9 read, 10 written) or its error codes |
| `ExecuteState*AwarenessCard` | `pc_save_list` fills the file window (`SELECTFILEWINDOW.pRecordTop`, `lRecordMax`) with the saves in number order, plus an empty row with the next number when saving; straight to the list (no card check, card selection or "checking memory card") |
| `ExecuteState*SelectFile` | `pc_save_move`: up/down through any number of rows, wrapping as the card's 15 do; cancel leaves the screen instead of going back to the card selection |
| `ExecuteState*Save` / `*Load` | the row index can be past the card's 15 file names: file name 0 is passed and `pc_save_card` uses the row |
| `mcDispFileNumber` | numbers past 99 are drawn narrower, ending where two digits end |
| `ExecuteSysLoadScreen` / `ExecuteSysSaveScreen` | `pc_sysload_native` / `pc_syssave_native`: `system.dat` read at boot, merged (`SysSaveHikaku`) and written by OPTION and the ranking, in one frame without the card screens |

**Sounds**: the native screens keep the card screens' own sound calls (cursor, confirm, cancel,
the typed-in row's keys and bell after a save); the card-only steps they skip (slot choice, card
check, the system file's "save?" question) have no screen and play nothing, as no button is
pressed there.

With the memory card these hooks call the original code; `pc/tools/layout_check.sh` with
`INI="save_system = 1"` and a scripted card save and load give byte-identical frames to the build
before the native system.

**Rows and cursor.** Saving: the cursor starts on the new row (last); loading: on the save written
last. An empty row looks like the card's empty slot ("NO_DATA"); loading with no saves shows one.

**Migration.** The first time native files are used (`save_native_dir()` finds no `saves` folder)
the card's saves are copied in (`savestore_import_card`): slot nn becomes save number nn + 1 when
free, and the card's system file as
`system.dat`; the card is never changed. "Import memory card saves" does the same later (saves
whose bytes are already there are skipped).

Game over "continue" and the retry points live in memory and never touch a save.

## Fidelity notes

- Game logic is compiled unchanged. Where the decomp relied on MWCC behaviour standard C does
  not have, the C was rewritten under `TARGET_PC` to the evidently intended semantics:
  `*mkaP->key++` read several times in one expression (`en03.c`, `en23.c`) becomes `key[0]`,
  `key[1]`, `key[2]`; implicit returns of asm functions through `v0`/`$f0` (`njSin`, `njCos`,
  `Ps2BitCount`, ...); functions without a `return` on some path were checked against the retail
  code and fixed where the value is used ([dev/missing-returns.txt](dev/missing-returns.txt)).
- PS2 FPU/VU arithmetic is not IEEE (no denormals, Inf or NaN; truncating rounding). Results
  are clamped like the VU (`vu_clampf`) and the build uses SSE single precision without FMA
  contraction, but bit-exactness with the EE FPU is not guaranteed.
- Uninitialized locals are zero (`-ftrivial-auto-var-init=zero`), a deterministic stand-in for
  MWCC's stale registers ([dev/uninitialized-locals.txt](dev/uninitialized-locals.txt)).
- MWCC compiles a signed division by a power of two as an arithmetic shift (rounding down; C
  rounds toward zero). Where it matters this is written as the shift under `TARGET_PC`:
  `sdfunc.c SE_BANK_NO`, the bank of a sound number (negative numbers are the system MIDI
  sounds: typewriter, item box, computers).
- Functions that were empty in the retail build stay empty (for example `ADXT_Pause`).
- `ps2_sg_sd.c Volume_Control`: retail's MIDI fade up writes the current volume into the fade's
  target and returns a stale register; the PC returns the current volume and leaves the target
  alone (otherwise a MIDI fade up ended silent).
- The reload state (`player.c bhCPM2_act_rld`) plays player motion 116 from the weapon file; the
  files of the knife, Gold Lugers, SMG, M-100P, linear and rocket launcher have none, and
  `dread.c bhReadWeaponData` skips an empty entry, so retail reads the previous weapon's motion out
  of the overwritten buffer. Of these only the SMG reloads (its ammo combines by itself); on the PC
  it crashed. The PC empties entry 116 before a weapon file's motions are set, and the reload
  state with an empty entry goes straight back to the aim (the ammo is already combined).
- `player.c bhCPM0_damage`: a damage level above 2 (possible when another enemy's hit takes over
  a grab) is clamped to 2; there are three levels.
- The Windows build gives the game glibc's `rand()` (`pc/src/ps2/stubs.c`): the game assumes
  `RAND_MAX` 0x7fffffff, UCRT's is 0x7fff. Both platforms get the same random sequence.
- Every function the decomp calls is declared on the PC: the original sources call 74
  functions without a prototype (harmless for MWCC on the EE), so `TARGET_PC` blocks include the
  headers (`ps2sdk_shim.h` for the SDK calls). Undeclared, i686 GCC passes a `float` argument as
  a `double` (`njSetScreenProjection`: the Palace monitor of Steve; `bhDispFontEx`) and reads a
  `char` result as the whole register: `bhCheckRoute`/`bhCheckRouteID` return 0xFF as -1 on some
  paths, so `en17.c bhEne17_Brain`'s `!= 255` took the route branch (it only sets Monster Steve's
  route target, which nothing reads; `en09`/`en30` mask with 0xFF, `en19` stores into an
  `unsigned char`). Enforced by the build (CONTRIBUTING.md).
- Translated from the retail ELF instead of the decomp's asm blocks (hand-written asm in the
  original): `bhObj005` (`objitm.c`), `njMirror`, `_ClipInter`, `ScissorTriangle`, `KazuSet`.
- **Fast loading** (`fast_loading`, default on): a room load (`bhSysCallMonitor` mode 4) sets one
  texture list per frame and the sound monitor (`bhSysCallSndMonitor`) uploads each sound pack in
  48 KB packets, one per VBLANK, with a checksum round trip per bank: the pace of the PS2's SIF DMA
  to the sound chip, about 30-60 frames of an Instant door. With the setting on, the texture lists
  are set in one frame and the sound monitor's steps run in one frame, each pack loaded on the game
  task at once (`sdfunc.c pc_load_sound_pack_now`: `LoadSoundPackFile` looped, its read completed
  by the file manager, each download done by `ps2_sg_sd.c pc_snd_download_now` as `sdDrvInit` does,
  re-reading the IOP status after each step so the checksum compares the new bank's sum). A VBLANK
  delivered inside (the disc read polls interrupts) leaves the downloads and the file manager to it.
  The room's effects run in every frame of the load (`ef_flg` bit 0, steps 10-16) and take random
  numbers; with the shorter load they are topped up to 30 frames at step 16, the shortest original
  load, so rain and smoke look settled. The load screen's "Now Loading..." (`bhSysCallMonitor`,
  message 491 while `NowLoadDisp` is set) is not drawn; only the text, the load's steps are
  unchanged. Not in the attract demo (it replays recorded input from
  `srand(1)` at the load). Off, frames are identical to a build without the setting; on, every load
  is shorter and the frames after it (and the random sequence) differ. The log line `room: RM_xxxx ready N frames after
  the door` (or `the game start`) gives the length of each load.

## Determinism

The same build run twice with the same input, and two builds of the same code with a different
binary layout, must give byte-identical frames, in vanilla and in enhanced mode. Game logic is
stepped per game frame, so wall-clock timing does not enter it. What can break it is retail code
reading memory it never wrote (stale stack, bytes past an array): on the PC such bytes are often
addresses, which change with the layout, with ASLR or with what ran before on the stack.

**Check**: `pc/tools/layout_check.sh BIN_A BIN_B OUT [ISO]` runs both binaries headless with the
same scripted input (new game, teleport to room 0/6 with the handgun, walking, shooting, idling
while zombies change motions) in vanilla and enhanced mode (in-between images at
`RECVX_INTERP_T=0.5`), dumps every 10th frame up to 1800 and compares them byte for byte; exit
status 1 on any difference. For a second layout configure another build tree with
`-DRECVX_LAYOUT_PAD=20500` (unused bytes before all code, data and bss). Run to run: pass the same
binary twice. `INI="key = value"` adds lines to the runs' `recvx.ini` (e.g. `save_system = 1`).
It needs the disc image and a GPU, so it is not a ctest.

Retail bugs fixed because they made frames depend on the layout:

| Where | What retail reads | Fix |
|---|---|---|
| `Motion.c` (`bhSetMotion`, `bhGetObjMotion`) | a motion change at `bhGetFrameNum(...) * 65536` starts one past the last key, so the blend reads one key past each array, and after the last array the motion's table of key pointers (heap addresses) | an array whose past-the-end read would hit the pointer table is swapped for the duration of the read for a copy ending in its first key; every other read stays as retail |
| `ps2_NaGraphics3D.c Ps2SetPlane` | copies a pointer parameter plus 12 stale stack bytes as the plane's point; the near-plane cone of `njDrawLine3D` (particle lines, search light, laser sight) went through stack addresses read as floats | the point is the camera point (0, 0, -dist) the planes are meant to pass through |

**Real time by design** (as on the PS2, which runs these off the display and sound hardware):
movies play by vblank count, pulled to the sound's position (`RECVX_SKIP_MOVIES` counts game
frames instead, so test runs repeat), ADX streams report their position from the audio stream, the play time counts vblanks,
and an in-between image's t follows the clock unless `RECVX_INTERP_T` fixes it. A run that waits
on these can shift by frames. The sound driver ticks with the audio output, so the sound status
the EE reads (which sounds still play) follows it too: from run to run a sound trace can differ in
the channel an enemy sound gets and in how many volume/pan updates are sent; the frames do not.

Not covered: other stale or out-of-range reads that the scenarios do not reach. `rand()` is only
called by the game thread.

### Update check

`pc/src/host/update.c` (setting `update_check`): at start, at most once a day (`update_last`, Unix
time), a detached thread asks GitHub for the project's latest release (`update_net.c`:
`/repos/camybiohazard/Project-Veronica/releases/latest`, which leaves out drafts and pre-releases,
so test builds published as pre-releases are not announced; WinHTTP on Windows, the system's
`curl` on Linux, as a 32-bit libcurl is rarely installed). Its tag is taken as up to three numbers
(`v` and anything after them ignored) and kept in `update_latest` (1.2.3 as 1002003), so the notice
also shows on the days it does not ask. It is compared with the CMake project version
(`RECVX_VERSION_MAJOR/MINOR/PATCH`), which release tags follow. A newer release shows at the top left
of the title screen (while `title_glue.c pc_title_mouse_active` runs, `update_title_up`) and at the top
of F1 with a button opening the release page. Failures are logged and ignored; headless runs (the
offscreen or dummy video driver: the tests) and `RECVX_NO_UPDATE_CHECK` skip it. Nothing is
downloaded.

## Profiling and logging

- `--log[=file]` copies all output (the game's own diagnostics and the port's messages) to a log
  file with a timestamp per line; a crash appends a backtrace (Windows: exception address and
  frame chain).
- Every crash, with or without `--log`, writes `recvx-crash.log` to the current directory (where
  `--log` puts `recvx.log`; the game's folder for the release builds): the version, the signal or
  exception with the backtrace or frame chain, and the last 48 `host_log` messages (kept in memory)
  - a few KB for bug reports (`host/log.c`). Addresses resolve with
  `addr2line -f -e recvx` (Windows: `i686-w64-mingw32-addr2line -f -e recvx.exe`): the image base is fixed.
  Linux: the signal, fault address, instruction pointer and thread go out first with `write()` alone,
  then the backtrace (primed at start) and the messages; the main, game, HD loader, update and movie
  threads each have an alternate signal stack (`crash_thread_init`), so a stack overflow is reported too.
- `--profile[=file]` writes one CSV line per game frame: total frame time and exclusive time in
  game logic, VU0, VU1, GS emulation + GL submission, interpolation, presentation and idle wait.
  F1 -> Performance shows the same live. The native `CALCPOINT` (single calls and runs) is not
  timed separately and counts as game logic; VU0 is the other microprograms.
- `--profile-samples=file` (Linux, same as `RECVX_PROFILE=file`) samples each thread at 1 kHz of
  its own CPU time; `pc/tools/profile.py build/pc/recvx file [top] [r|g]` summarises by function,
  optionally for the render (`r`) or game (`g`) thread only. `file.maps` lets it name libraries.
- Render-thread wall time in `r_exec`/`r_interp` with low CPU use is time spent waiting for the GL
  driver or GPU.
- `room: RM_xxxx texture table has N list(s) more/fewer than the room reads`: a mod room whose
  texture lists do not match what `bhSetRoom` takes in table order (every later effect would use
  its neighbour's atlas). `pc/tools/assets.py dependencies` applies the same rule.

## Achievement settings

The offline evaluator checks for a local RAIntegration cache at `save/achievements/1303.json`.
With Casual sync enabled, the sign-in worker instead requests the set for the verified US disc
and hands the response to the game thread for evaluation. The settings are read from `recvx.ini` at startup.

| Key | Default | Effect |
|---|---|---|
| `RECVX_ACHIEVEMENT_TEST` | `"achievements/1303.json"` | Cache path relative to the active save directory, including with `--save-dir`. Absolute paths work too. An empty quoted path disables cache loading. |
| `RECVX_ACHIEVEMENT_SYNC` | `1` | Casual sync requires a verified US disc and a signed-in account. Rules are fetched at sign-in and kept in memory. Set to `0` to use the local cache instead. |

RetroAchievements requests identify the port as `ProjectVeronica/<version> (<platform>)`.
The port evaluates the mapped rules from the original PS2 set and submits only Casual unlocks. See the
[RetroAchievements announcement for recomps and decomps](https://retroachievements.org/forums/topic/38675?comment=453458).

The cache contains trigger logic covered by the [RetroAchievements terms](https://retroachievements.org/terms).
Keep local caches in the save directory outside release archives.

## Environment variables

Test aids and diagnostics, read at start. Frame numbers are presented frames for input scripts
and game frames for game-state aids, as noted.

### General

| Variable | Effect |
|---|---|
| `RECVX_ISO=path` | the disc image (as on the command line) |
| `RECVX_MODS=dir` | mods folder (default `./mods`) |
| `SDL_VIDEO_DRIVER=offscreen` | headless run |
| `RECVX_SHOW_OVERLAY=1` / `=2` | open the F1 overlay / the cheats window (F2) at start |
| `RECVX_EXIT_FRAME=n` | exit at presented frame n |
| `RECVX_TEST_CRASH=stack\|null[:n]` | crash the game thread at frame hand-off n (default 100) with a stack overflow or a null write (the crash report) |
| `RECVX_WATCHDOG=sec` | Linux: print a backtrace after sec seconds and exit |
| `RECVX_FAST_DEMO=1` | start the attract demo right away |
| `RECVX_SKIP_MOVIES=1` | movies end after 30 game frames without decoding (repeatable test runs) |
| `RECVX_SKIP_CINE=n` | skip every cutscene after n game frames, as its skip button |
| `RECVX_MOVIE=n` | play `MV_n.PSS` in place of every movie (e.g. the intro at start-up with `skip_intro = 0`) |

### Scripted input

| Variable | Effect |
|---|---|
| `RECVX_INPUT="frame:buttons,..."` | scripted pad input by presented frame, e.g. `200:start,205:-` |
| `RECVX_KEYS="f:key+key,f:-,f:@x:y"` | hold keyboard keys (SDL names, `_` for a space) from presented frame f, sent as key events; `@x:y` left-clicks at a window pixel, `@x:y:r` right-clicks |
| `RECVX_VPAD="f:input+input,..."`, `RECVX_VPAD_TYPE=xbox\|ps5\|generic` | a virtual SDL gamepad holding inputs (ini spelling) from frame f; `axis=value` holds an axis at -1..1 (`leftx=0.5+lefty=-0.5`: the left stick half up-right) |
| `RECVX_MENU_MOUSE="f:x:y[:act],..."` | scripted mouse in menus (window pixels; act `l`/`r` click, `L`/`U` left down/up, `w`/`s` wheel) |
| `RECVX_TPS_MOUSE="frame:dx:dy,..."` | scripted third-person mouse motion |
| `RECVX_UNFOCUS="f:1,f:0"` | hide the window at frame f (focus loss), `0` shows it again |

### Game state

| Variable | Effect |
|---|---|
| `RECVX_TELEPORT="f:stg:rom:pos,..."` | teleport at game frame f |
| `RECVX_TP_NAME="f:entry:room name,..."` | the teleport lists' room of that name (as the menus show it, e.g. `60:1:Prison: Obs. R`), then their Teleport; frames as `RECVX_TELEPORT`. `RECVX_TP_LIST=1` logs every listed room with its entries (`pc/src/host/teleport.c`) |
| `RECVX_PLAYER=n` | the first teleport switches the played character to `ply_id` n (as the script op `bhPlayerChangeSet`) |
| `RECVX_WARP="stg:rom:f:x:z:angle,..."` | move the player to x/z f frames after entering that room |
| `RECVX_EQUIP="f:item:count[;f:item:count]"` | equip a weapon at game frame f (again later after `;`) |
| `RECVX_HP="f:hp,..."`, `RECVX_RETRY="f,..."` | set health / set a retry point (Continue resumes in that room) at game frame f |
| `RECVX_TEST_TYPEWRITER="f,..."` | open the typewriter's save screen at game frame f (as its ink ribbon question's "yes"; no ribbon needed) |
| `RECVX_TEST_COMPUTER="f:n,..."` | open computer terminal n at game frame f, as the room scripts' `EvtComSet n` (1 self-destruct lock, 2 security lock, 3 Albinoid file, 4-6 3D scanner, 7 password; rooms 9/31, 1/2, 3/12, 0/9, 1/9) |
| `RECVX_FLAGS="set:bit,..."` | set story flags at the first game frame (1 `ev_flg`, 2 `ky_flg`, 3 `ed_flg`, 7 `it_flg`, 8 `mp_flg`) |
| `RECVX_INF_AMMO=1`, `RECVX_INF_HEALTH=1`, `RECVX_UNLOCK=1` | infinite ammo / health / unlock all cheats on (unlock all logs each key it uses: `unlock: item N used in S/R, taken` or `nothing reacts`). `RECVX_UNLOCK="f:0/1,..."` switches unlock all at game frame f; a switch in a room logs each lock the entry script set up by the key: `unlock: S/R entry script block X now takes its then/else part` |
| `RECVX_NOCLIP="f:mode,..."` | noclip mode 0/1/2 from game frame f, logs position every 15 frames |
| `RECVX_APPEAR="f:chr,..."` | set "You appear as" (`appear_char` value) at game frame f |
| `RECVX_EFFECT="f:effno:type:mode1"` | spawn effect effno at the player (e.g. `60:110:0:1`: full-screen distortion) |
| `RECVX_EFF_MODE1="f:id:type:mode1,..."` | set mode1 of every live effect of that id and type at game frame f (`40:263:0:1` in 5/82: the fires laid out in Alexia's hall burn, as in her fight) |
| `RECVX_SPAWN="f:id[.mdlver][@dist],..."` | the F2 enemy spawner at game frame f, with traces ([ENEMIES.md](ENEMIES.md)) |
| `RECVX_SPAWN_SURVEY="stg:rom,..."`, `RECVX_SPAWN_SURVEY_ALL=1` | try every spawner entry in each room, log results and budgets, exit |
| `RECVX_ENEMY_EXTRA=0..3`, `RECVX_ENEMY_PLACE=0/1`, `RECVX_ENEMY_RANDOM=0/1`, `RECVX_ENEMY_SEED=n`, `RECVX_ENEMY_VARIETY=0/1`, `RECVX_ENEMY_EVENTS=0/1` | enemy options over the settings |
| `RECVX_ENEMY_KILL=n` | from n game frames into each room, the room's enemies take heavy hits until they die; logs deaths ([ENEMIES.md](ENEMIES.md#tools)) |
| `RECVX_HEADSHOT=n` | n game frames into each room, every walking zombie takes one head hit that bursts its head; logs its head state ([ENEMIES.md](ENEMIES.md#head-blow-offs)) |
| `RECVX_ENEMY_TRACE=dist` | one line per step of every enemy within dist units of a player |
| `RECVX_KNIFE_TRACE=1`, `RECVX_KNIFE_DROP=1` | quick knife: log its state; drawing the knife empties the previous weapon's slot |
| `RECVX_POSE_TRACE=file` | one line per game frame: the player's state (modes, weapon, motion, frame, `at_flg`, `ay`, `wax`) and every node of the body as drawn ("You appear as" included) in its base matrix's frame; twitches show as nodes moving back and forth (`pc/glue/pose_trace.c`) |
| `RECVX_STRESS_SETTINGS=1` | volumes change every frame (settings/audio thread test) |

### Rendering

| Variable | Effect |
|---|---|
| `RECVX_NATIVE3D=0/1`, `RECVX_NATIVE_TEX=0/1` | native 3D / native textures off/on |
| `RECVX_NATIVE_RTEX=0` | `StoreRenderTex` through the emulated readback instead of the GPU capture |
| `RECVX_NATIVE_DEBUG=1` | log the first native strips' vertices |
| `RECVX_NO_GUARD=1` | enhanced mode without the widened clip volume (diagnosis) |
| `RECVX_DBG_NOTEX=1` | draw everything untextured |
| `RECVX_DUMP_FRAMES=dir` | every 30th frame (and its in-between predecessor) and all render targets as BMP, with frame statistics |
| `RECVX_DUMP_EVERY=n`, `RECVX_DUMP_FROM=n`, `RECVX_DUMP_OVERLAY=1` | with `RECVX_DUMP_FRAMES`: also every n-th frame; nothing before frame n; also the window image with the overlay |
| `RECVX_DUMP_TEX=dir` | dump decoded textures |
| `RECVX_HD_TEXTURES=dir`, `RECVX_HD_CACHE_MB=n` | HD texture pack folder (instead of `mods/textures`), memory budget of loaded replacements (default 1024) |
| `RECVX_TRACE_HD=1`, `RECVX_HD_DUMP=dir` | log every HD texture lookup and check; write each looked-up original as PNG under its PCSX2 name |
| `RECVX_INTERP_T=t` | the first refresh after each game frame shows the in-between image at t (comparable dumps) |
| `RECVX_INTERP_STATS=1` | per-frame interpolation matching statistics |
| `RECVX_MATPICK="frame:x:y:class"` | the material picker at x, y (640 x 480 screen space) once that executed frame is reached: assigns the class and keeps the highlight ([modding/MATERIALS.md](modding/MATERIALS.md)) |
| `RECVX_REPLAY_CHECK=1` (or `=n`), `RECVX_REPLAY_CHECK_DIR=dir` | replay each interpolated frame at t = 1, which must reproduce it; log and save differing frames |
| `RECVX_REPLAY_RTSTART=0` | in-between images start from the executed frame's display image (old behaviour) |
| `RECVX_DISPLAY_HZ=n` | assume an n Hz display (e.g. 1000 with vsync off: present as fast as possible) |
| `RECVX_TRACE_PRESENT=file` | one line per present: frame, t, start time, swap duration |
| `RECVX_MOVIE_TRACE=file` | one line per game frame of a movie: time, vblanks, frame shown, game-thread time, sound position and queue, sound minus picture (ms); at the end decode times and frames shown before they were decoded; when the movie opens, starts and ends a `#` line with its sound (open, rate, seconds queued, paused, gain, RMS at that gain) and the room's (BGM, background SE, playing MIDI ports) |
| `RECVX_GPU_TIME=1` | every 2 s: frames and in-between images per second, render-thread CPU and GPU time; GL draws, GS-path sprites and other primitives, native triangles per frame and per in-between image |
| `RECVX_GPU_TIME_DETAIL=1` | also enables GPU timing and samples one in-between replay every 32 replays. Logs GPU ms per sampled replay for draw batches by blend and depth-write state, scene totals by GS framebuffer base pointer (FBP), and framebuffer blits during replay setup and drawing. Display post-processing stays in the coarse `display` timer. |
| `RECVX_TRACE_NTEX=1` | log native texture binds, misses and render-texture captures |
| `RECVX_TRACE_DMA=1` | log GIF DMA chain tags |
| `RECVX_VU_CHECK=1`, `RECVX_VU_INTERP=1` | compare the static and native VU code with the interpreter on every call / use the interpreter |
| `RECVX_VU_AVX=0` | the CALCPOINT run kernel in SSE2 instead of AVX |
| `RECVX_DUMP_CALCPOINT=n`, `RECVX_DUMP_VU1=n` | dump VU0/VU1 state at the n-th call |
| `RECVX_EFF_TRACE=1` | log live effects each frame |
| `RECVX_TPS_TRACE=1/2`, `RECVX_TPS_AIM_AT=f`, `RECVX_TPS_ORBIT=deg`, `RECVX_ATMOS_TRACE=1` | third person: log free aim (`=2`: aim at the locked enemy, `f` along its hit capsule); turn the view about the player; log light and fog ([THIRDPERSON.md](THIRDPERSON.md)) |

### Other traces

| Variable | Effect |
|---|---|
| `RECVX_TRACE_TASKS=1` | game task (`sys->tk_flg`) changes |
| `RECVX_TRACE_SND=1` | sound driver commands, key-ons, dropped requests (bank not loaded, no such program or block), stolen voices and notes released before they sounded (key-ons print from the audio thread) |
| `RECVX_TRACE_MC=1` | memory card commands and results |
| `RECVX_PAD_TRACE=1` | DS2 buttons of the pad report when they change |
| `RECVX_RUMBLE_TRACE=1` | the game's motor values and what goes to the gamepad (`rumble: frame N motors small S large L -> gamepad low X high Y`) when they change; `RECVX_VPAD`'s virtual gamepad has motors and logs what SDL sends them |
| `RECVX_MODERN_TRACE=1` | modern controls: each frame a direction is translated, the direction, cut (and whether the previous cut is held), target and facing angle, the player's place on screen and the camera |
| `RECVX_MENU_TRACE=1` | menu clicks with the menu state |
| `RECVX_MOUSE_TRACE=1` | who has the mouse, on each change: captured (third person), OS cursor shown, a menu screen up, the player in control, overlay, focus |
| `RECVX_ITEM_TRACE=1` | the bag (equipped slot, lighter slot, slots) and the metal detector's security boxes (`sys->itm[192]`, `[224]`) whenever a word changes, with the box screen's cursors, by presented frame; in 0/9 also the detector's floor zone (`sys->flr_idx`), its "metal carried" flag (`rm_flg` bit 2) and whether it went off (`ev_flg` bit 53) |
| `RECVX_PROFILE=file` | sampling profiler (as `--profile-samples`) |

## Tools

| Tool | Purpose |
|---|---|
| `pc/tools/asm2c.py`, `vsm2inc.py` | EE/VU0 inline asm to C; VU microcode listings to decoded tables |
| `pc/tools/layout_check.sh` | determinism check (above) |
| `pc/tools/compare_native.sh`, `compare_frames.py` | compare native and emulated rendering, frame dumps |
| `pc/tools/profile.py` | summarise sampling profiles |
| `pc/tools/decomp_warnings.py` | regenerate the lists in [dev/](dev/missing-returns.txt) |
| `pc/tools/enemies.py` | enemy census over the room files ([ENEMIES.md](ENEMIES.md)) |
| room and map tools | [modding/README.md](modding/README.md) |
