# New 3DS: is there room for the game?

To install and play, read the [player's manual](3ds-manual.md). This page is
for developers.

There is no 3DS port yet. This page records the measurements that decide
whether one can work. The target is the New 3DS and New 2DS XL. An app there
gets about 178 MB in the `.cia` memory mode, or 124 MB as a `.3dsx`. The
Old 3DS is out of reach.

## How it was measured

`tools/build.py host64-watermark` builds `build/host64-wm.exe` with
`-DRT_WATERMARK` (`runtime/portable/watermark.c`). Every 10 s it logs:

- how much guest memory is committed
- how much of it is really in memory ("resident", from `QueryWorkingSetEx`
  on Windows or `mincore` elsewhere)
- the stack high-water marks

Each time the resident peak grows by 8 MB, it also logs the largest sites
that hold guest memory. A site is one of:

- a part of the runtime (image, thread stacks, heap runs, textures, buffers,
  sound, file views)
- the game's own call chain, as return addresses read off the guest stack

Two more settings, read by this build only, tell the game it runs on a small
machine. `FFXI_WM_RAM_MB` caps the RAM that `GlobalMemoryStatus` reports.
`FFXI_WM_VIRT_MB` caps the free address space it reports.

The scenes ran with `tools/replay/replay.py run` on Windows. There were
eight to nine scenes in a run, among them Bastok Markets, the Mines, North
Gustaberg, the Garden of Ru'Hmet, Kazham, the player and mob crowds, and the
effects and mob-spells scenes. The client was build 2025-12-26.

## Results

| | Normal | Told 128 MB RAM, 120–160 MB address space |
| --- | --- | --- |
| Guest committed, peak | 388 MB | 259 MB |
| Guest resident, peak | 99 MB | 101 MB |
| The game's main pool: committed / resident | 218 / 34 MB | 90 / 37 MB |
| Frame rate | same | same, and no allocation failures |

Where the resident guest memory goes, at its peak in the effects scene:

| Site | Resident | Committed |
| --- | --- | --- |
| The game's main pool (one block, asked for at `10015939` → `1002910d`) | 37 MB | 90–218 MB |
| Runs for small heap blocks | 31 MB | 36 MB |
| Other game blocks (2.5 MB each, from `1024914b` → `1024855a`) | 10 MB | 10 MB |
| FFXiMain and FFXi.dll images | 7.5 MB | 12 MB |
| d3d8 textures in guest memory | 5.5 MB | 5.5 MB |
| d3d8 vertex and index buffers | 2.3 MB | 2.3 MB |
| Sound buffers | 1.1 MB | 1.1 MB |
| Guest thread stacks (4 MB each) | 0.1 MB | 28 MB |

What the table shows:

- **The pool.** The game sizes it from the free address space it is told
  about. It stops shrinking at 90 MB.
- **Stacks.** The guest stack never went past 15 KB. The deepest host stack
  under translated code was 349 KB with MSVC.

## What this means for a 3DS

Code for the game is about 30 MB. The wasm32 build is 32.8 MB.

**Guest memory fits only if pages are committed when first touched.**
Committed memory peaks at 259 MB even with the smaller pool. The 3DS has no
overcommit, so committing it all is impossible. Only about 100 MB is ever
touched.

**What the 3DS needs**
- Commit on first touch, or a lazy commit for the pool and the heap runs.
- Guest stacks of 64–256 KB.
- A main thread stack of 1 MB or more.

**The budget in the `.cia` mode**

| Item | Size |
| --- | --- |
| Guest memory in use | ~100 MB |
| Game code | ~30 MB |
| Left for everything else | ~48 MB |

Everything else means our own heap, textures for the GPU in linear memory,
audio, sockets and the frame buffers.

The `.3dsx` mode (124 MB) does not fit.

Not measured yet:

- **Host-side memory.** The Windows process figure (about 470 MB) includes
  the D3D12 driver and is no guide to a 3DS. Our own C heap must be measured
  apart from it.
- **CPU.** The game thread's cost on an 804 MHz ARM11 is the next go/no-go
  check (Phase 3 of the port plan).

Verdict: memory is a conditional go for the `.cia` mode.

## The translation on the ARM11

The game's translation compiles for the ARM11 with no source changes:

```
-march=armv6k -mtune=mpcore -mfloat-abi=hard -mfpu=vfp -marm -O2
-DRT_GUEST_WINDOW -DRT_LOCAL_BASE
```

Compared with the Switch's (`generated/switch-all` for the Cortex-A57):

| | ARM11 | A57 |
| --- | --- | --- |
| Code size | 20.0 MB (18.4 MB with `-Os`) | 19.2 MB |
| Instructions | 4.91 M | 4.44 M |
| Memory accesses | 55% | 47% |
| Of them, the stack (spills and the guest's locals) | 11% | 9.5% |
| Double-precision arithmetic | 1.2% | — |

What the table shows:

- **Register pressure.** The ARM11 has 14 registers against the A57's 31.
  It costs only a little more stack traffic.
- **x87 math.** Floating point is a small share of the code, so running
  the x87 code in `float` would gain little.
- **The compact window.** A guest window offset from the base costs
  nothing on a 32-bit host. The offset folds into the base, because the
  address arithmetic wraps.

Two things are slow on the ARM11 and have exact fast paths:

**Rounding.** Before ARMv8, ARM has no instruction that rounds a double, so
`trunc`, `floor`, `ceil` and `nearbyint` are library calls. VFPv2 has no
conversion to int64, so the 961 inlined `_ftol` calls each went through
`__aeabi_d2lz`.
- With `__ARM_ARCH < 8`, `frnd_cw` and `fist*_cw` (`runtime/guest.h`)
  round any value below 2³¹ through one int32 conversion (`frnd_small`).
- `tests/runtime/round_test.c` checks `frnd_small` bit for bit against the
  C library.

**Divides.** The ARM11 has no divide instruction. An x86 `div` or `idiv`
divides 64 bits by 32, which is a library call on a 32-bit host.
- With `XI_DIV32=1`, `recomp/x86c.py` divides in 32 bits when `edx` is only
  the zero or sign extension of `eax`. That covers 544 sites.
- `tests/tools/div32_test.py` checks it against the 64-bit form.
- `XI_DIV32` is not part of `XI_TRANSLATE_FAST`, so the Switch's
  translation is unchanged.

A 3DS translation is made with `XI_TRANSLATE_FAST=1 XI_DIV32=1`.

These fixes should gain 5–15%. The CPU is the real limit. An in-order ARM11
at 804 MHz does a third to a quarter of the work of the Switch's A57 at
1020 MHz.

| Place | Switch game thread | New 3DS, estimated |
| --- | --- | --- |
| World | 26 ms at 1020 MHz | 100–150 ms (7–10 fps) |
| Busy town | 39 ms at 1224 MHz | about 200 ms |

The estimates come from clock and per-clock speed. The next section
measures them on a console.

## Measured on a New 3DS

The replay benchmark (`tests/bench/README.md`) ran on a New 3DS at 804 MHz
with the L2 cache, on 2026-11-30.

**What was captured.** 108 calls to 18 hot game functions, recorded on a PC
during the Bastok Markets, player-crowd and Kazham scenes.

**What could run.**
- 21 of the 108 fit in the 3DS's address space (below). All of them ran.
- 19 of those ended byte for byte as on the PC. The other 2 are a CRT
  routine whose memory matched but whose ending registers differed, as
  they did on the PC.
- None crashed.

| Function | PC (Ryzen 7 5700X3D) | New 3DS | 3DS / PC |
| --- | --- | --- | --- |
| `10027b20` | 0.084 µs | 4.05 µs | 48× |
| `103101ec` (CRT) | 0.011 µs | 0.32 µs | 29× |
| `10028040` | 0.010 µs | 0.50 µs | 50× |
| `100280d0` | 0.009 µs | 0.63 µs | 70× (noisy) |

**What that means for a frame.** The game's code runs 30 to 50 times slower
than on this PC. That is about 4 to 5 times slower than a Switch, which
does about a tenth of this PC's work.
- On the PC, the game's own code takes about 3.7 ms of each frame in these
  scenes. The runtime and d3d8 take another 2.6 ms.
- At 40 times slower, that is about **250 ms a frame (4 fps) before
  anything is drawn**.
- The replay runs with warm caches, so the game would do worse.

**The address space is a second blocker.**
- A 3DS app has 96 MB of virtual space it can place memory in: the heap
  area, 0x08000000–0x0E000000. The 64 MB map area only holds aliases and
  does not join on.
- The game's guest memory needs at least about 170 MB of address range
  packed tightly: its images, its 90 MB pool, the heap runs and the rest.
- A single base-plus-address window cannot hold it.
- The hot calls captured here touch pages 210–340 MB apart, so 87 of the
  108 could not be placed at all.
- A full port would need a page table on every guest memory access, and
  more than half of all instructions are memory accesses.

**Verdict: a port of the PC client to the New 3DS is not viable.** The CPU
alone puts it near 4 fps before rendering. The address space would make it
slower still. A playable FFXI on a 3DS would need another design, such as
a client written for the 3DS, as WoW3DS is for WoW. A playable frame rate needs work outside the translator:

- a direct d3d8-to-citro3d path (d3d8 and its recording are 31% of the game
  thread on the Switch)
- the second full core for the d3d8 worker and audio
- lighter settings: a shorter draw distance and fewer characters drawn

## A client written for the 3DS: the first zone

A port is out, but a client written for the 3DS, as WoW3DS is for WoW, is
another matter. Its first question is whether the New 3DS can draw FFXI's
zones. The first zone answers it.

**Dump.** `host/zone_dump.c` writes the zone as the running game holds it.
- Set `FFXI_ZONE_DUMP=<folder>` in the Windows host.
- It finds the zone manager in the game's data by its vtable, so it needs
  no address for the build.
- Once a zone has stood still for ten seconds, it writes every instance's
  geometry, its world matrix and flags, the textures and the camera.

**Converter.** `tools/zone3ds.py` turns a dump into a pack.
- It puts the triangles in world space, decodes the textures, and tiles
  them for the PICA200.
- It groups the triangles into 32-unit cells.
- `py -3.12 tools/build_3ds.py zone <pack>` builds `build/3ds/xizone.3dsx`
  with the pack in its RomFS.
- A pack is made from your own game files. Keep it on your own console.

**Viewer.** `platforms/3ds/zone_main.c` draws the pack with citro3d at
804 MHz. Cells outside the view, or beyond the draw distance, are skipped.

**Measured.** Bastok Markets is 153,000 triangles in 298 cells, a 14 MB
pack. On a New 3DS, 2026-11-30, at a draw distance of 240 with most of the
zone in view:

| | |
| --- | --- |
| Frame rate | 21.9 fps |
| CPU | 6.4 ms a frame |
| GPU | 39.1 ms a frame |
| Drawn | 98,721 triangles in 840 draws |

**What it shows.** The GPU is the limit, at about 2.5 million triangles a
second, and the CPU has room to spare.

**The renderer since.** Four changes to the pack and the viewer:
- shared vertices, drawn with 16-bit indices
- 16-byte vertices: 16-bit positions and texture coordinates, scaled back
  per batch by uniforms
- mipmaps down to 8x8, the top level capped at 256
- the game's far models for cells past the far distance (this zone saves
  little: 128,000 far triangles against 153,000 near)

The pack's geometry fell from 10.8 MB to 7.5 MB, with both lists.

**Measured again**, on the same console and zone:

| View | Frame rate | CPU | GPU | Triangles |
| --- | --- | --- | --- | --- |
| Draw distance 240, most of the zone | 21.2 fps | 8.0 ms | 13.5 ms | 85,960 |
| Draw distance 120, near the street | 59.8 fps (vsync) | 2.5 ms | 5.0 ms | 29,657 |

- **Vertices.** The GPU's time on most of the zone fell from 39 ms to
  13.5 ms.
- **Pixels.** With most of the zone in view, the frame still took 47 ms.
  Looking up at the sky with the same triangles in range, it took 21 ms.
  So filling and texturing the screen is what is left at long range, and
  `C3D_GetDrawingTime` does not count it.
- **A normal view.** At a draw distance of 120, Bastok Markets holds the
  3DS's 60 fps with two-thirds of the frame to spare.

Verdict: a client written for the 3DS can draw FFXI's zones at full
speed at a normal view distance.

## Characters

FFXI skins its characters on the CPU, from bone-space vertices with two
bones each. A 3DS client would skin them in the PICA200's vertex shader.

**Dump.** `host/scene_chars_dump.inc` records one frame of characters.
- Set `FFXI_CHAR_DUMP=<folder>` with `FFXI_SCENE_CHARS=1`, so the scene
  renderer takes the character draws.
- `FFXI_CHAR_DUMP_AFTER` sets the seconds before the frame (default 20).
- Each draw item is kept with its mesh's vertices, the game's index buffer
  and texture, and its actor's bone palette.

**Converter.** `tools/chars3ds.py` turns the dump into a pack.
- It puts each actor's triangles of one texture in a batch, split past
  28 bones.
- It makes each mirrored copy as vertices of its own.

**Viewer.** `platforms/3ds/chars.c` uploads each batch's bones as
uniforms. `chars.v.pica` skins each vertex as A.a + B.b.

**Measured** on the player-crowd scene in Bastok Markets, New 3DS,
2026-12-01: about 40 characters, 28 distinct poses of about 100 bones
each.

| | |
| --- | --- |
| Frame rate | 47.2 fps (21.2 ms a frame) |
| CPU | 8.8 ms |
| GPU | 10.8 ms |
| Characters | 1,004 draws, 52,236 triangles |
| Zone in view | 61 draws, 4,198 triangles |

What the numbers show:

- **The CPU's time.** Most of it is issuing the characters' 1,004 draws.
  An actor makes 18–70 draws but uses about 5.5 textures.
- **The frame.** It is the CPU's time and the GPU's one after the other.

**After two fixes.** One batch for each actor and texture took the draws
from 1,004 to 157. The frame now goes to the GPU in parts
(`C3D_FrameSplit`), so the GPU draws the zone while the CPU builds the
characters' commands. With the shiny armour (below) added:

| | Before | After |
| --- | --- | --- |
| Frame rate | 47.2 fps | 59.8 fps (vsync) |
| CPU | 8.8 ms | 2.9 ms |
| GPU | 10.8 ms | 9.8 ms |

So a Bastok crowd with the zone around it holds the 3DS's 60 fps.

**Shiny armour.** Environment-mapped materials are FFXI's shiny armour.
- In them, the texture's alpha is the strength of the reflection, not
  the opacity. So the viewer draws them without the alpha test. It does
  not draw the reflection yet.
- When the back end draws no environment layer, the scene renderer
  leaves such meshes to the game. The dump frame records them anyway.

**What the dump still misses.** About 59 small meshes a frame, belts among
them, have no index buffer of the game's. They are drawn by another path
of the game that the scene renderer doesn't take. The dump only measures
the cost, from one posed frame. A real client would read the game's model
files: every mesh, and the animations as well.

## Reading the game's model files

A real client reads its characters from the game's DAT files, not from a
dump of the PC game. `tools/xidat.py` reads them, and checks each part
against a dump of the player-crowd scene.

| Chunk | Type | What `xidat.py` reads | Checked against the game |
| --- | --- | --- | --- |
| os2 (mesh) | 0x2a | Vertices with their bones and mirrors; the triangles with their texture coordinates | All 82 meshes: every vertex, and every triangle drawn |
| img (texture) | 0x20 | The name the meshes use, the size, DXT3 texels | — |
| sk2 (skeleton) | 0x29 | Each bone's parent, rest rotation and offset | Bone offsets as the game posed them, for every race in the scene |
| mo2 (motion) | 0x2b | Each bone's rotation, translation and scale, by frame | A Hume's posed bones, from its idle motions at the dumped frame |

A bone's local rotation is the motion's quaternion times the rest
rotation. Its offset from its parent is the rest translation plus the
motion's. A Galka's bones also carry a size scale of 0.96.

Of the Hume's 27 posed bones, the game's idle motions (idl0, btl1,
btl2) at frame 13 give 24 within 0.001. The other 3 are posed by the
game's code, not a motion: the head and the like.

Equipment variants share a mesh's vertices but not its triangles. So a
mesh's file is found by its vertices and its first triangle together.

## A character from the game's files, animated

`tools/char3ds.py` builds one character from the DAT files alone: its
meshes, textures, skeleton and motions. A character dump only says which
files it wears and where it stands.

- **Hiding.** Each mesh's hide byte hides material classes of the others.
  The Hume of the player-crowd scene comes to 1,864 triangles, exactly
  what the game drew for him.
- **Layers.** The motions are layered in order, a later element over an
  earlier one. Elements whose scale is not 1 are left out: the game
  poses those bones itself.
- **Frames.** Each frame holds every bone's local rotation (the motion's
  times the rest), offset and scale. The pack's frame 13 gives 67 of the
  Hume's 94 bones as the game posed them. The other 27 are the bones the
  game poses in code, and their children.

The viewer's `anim.c` plays the idle (idl0, idl1, idl2, 15 frames) in a
loop. Each frame it blends the keys between two frames, builds the bones'
matrices parents first, and uploads each batch's bones. ZR brings the
character in front of the camera.

On a New 3DS, 2026-12-01, the character drew correctly and its idle
looked right, beside the crowd and the zone at 60 fps.

Textures had been upside down: the image went into the tiles bottom row
first and v was turned into 1 - v as well. Faces showed it. The
converters now use D3D's v as it is.

## A character from its race and equipment

`tools/xifiles.py` turns a character's race and Look into the game's file
numbers, with two tables found by their contents in the client:

- **The gear groups**: for each race and slot, six groups of {first
  file, models}. A model number is counted off group by group.
- **The race files**: one a race. It holds the skeleton and the main
  motions, and the next four hold more motion layers.

`tools/char3ds.py` builds the character from those files alone, with no
dump. `--from` can take the race, Look, place and heading from an entity
in a dump's `.res` file, which the dump now records.

Checked on the player-crowd replay scene, for all 26 actors of the
player races (Hume male and female, Galka):

- the triangles built from race and Look equal what the game drew, actor
  by actor (1,726 to 2,420 each);
- bone 0, placed from the entity's position and yaw, is within 0.0005 of
  the game's.

Not done:

- The idle's last layer comes from the third or the fourth race file
  after the base. On the scene the third matched armed characters and
  the fourth unarmed ones, so the converter picks by the main hand. That
  rule is read from the scene, not from the game's code.
- The game scales some races (Galka by 0.96 on the scene). That scale
  is not read yet. `--scale` gives it.
- Race 31 and other bodies past the eight player races are NPC models,
  not covered by these tables.

Sheathed weapons hang from two bones of their own, which the idle places
with a scale (1.2 and 1.35 for the Galka's). Motion elements with a
scale are kept on those bones and left out elsewhere. On a New 3DS,
2026-12-01, an armed Galka built from its race and Look drew with its
weapons on its back and played its idle.

## An animated crowd

`tools/char3ds.py --crowd <res>` builds every entity of a player race in
a dump into one pack. Textures are shared by their bytes. Characters of
the same race and Look share their batches and frames. Each character's
idle starts at its own frame. `anim.c` poses and draws only the
characters near enough and in view.

On a New 3DS, 2026-12-01, the player-crowd scene's 46 characters (12
kinds) all played their idle. Their gear and weapons were in place.

| | ms a frame | fps |
| --- | --- | --- |
| whole crowd in view: 1,823 draws, 92,680 triangles | 43.0 (CPU 24.6, GPU 18.3) | 23.3 |

The first pack cut each texture's triangles into batches of at most 28
bones, about 40 a character, each a draw that uploaded its bones again.
Now a character's triangles go into groups of 28 bones whatever their
texture, two or three a character. Each group sends its bones once and
draws a part for each texture. The 12 kinds went from 479 batches to 89.

| | ms a frame | fps |
| --- | --- | --- |
| grouped, crowd in view: 326 draws, 86,814 triangles | 26.8 (CPU 11.6, GPU 14.7) | 37.4 |

The CPU and the GPU now take turns: the frame starts by waiting about
15 ms for the GPU.

Posing needs no GPU, so `anim_pose` now runs before the frame begins,
while the GPU still draws the last one. `anim_draw` only copies the
posed bones into the uniforms.

| | ms a frame | fps |
| --- | --- | --- |
| posed before the frame, crowd in view: 348 draws, 92,680 triangles | 25.1 (pose 9.0, wait 10.5, draw 5.2; GPU 18.5) | 39.9 |

The GPU is now the limit: 18.5 ms a frame, most of it the characters'
triangles.

### Far versions

The game's gear files hold one mesh each, with no lower detail one. So
`tools/charlod.py` makes a far version of each kind. It collapses edges
by their quadric error, in the rest pose, until 40% of the triangles are
left (`--far-share`). A vertex only moves onto one already there, so
every vertex left keeps its bones, weights and texture coordinates.
Open edges cost more to move off, so outlines and texture seams hold. A
collapse that would turn a triangle over is not made. The viewer draws
the far version past 10 units. A touch of the bottom screen turns it on
and off.

A test build that drew a share of each batch's triangles found the
GPU's cost: about 0.10 ms a thousand character triangles, 0.15 ms a
thousand zone triangles, 4.5 ms a frame besides.

| | ms a frame | fps |
| --- | --- | --- |
| far off: 92,680 character triangles | 25.1 (GPU 18.2) | 39.9 |
| far on: 37,148 character triangles | 22.3 (GPU 12.8) | 44.9 |

The GPU has room now. The CPU poses for 9.1 ms and draws for 5.0 ms.

### Cheaper posing

Each bone's transform is now built as the 3 rows of 4 that the shader
takes: its parent's rows times its local transform. Before, it was a
4x4 product, then a transpose. A character past 10 units is posed every
second frame, half of them each frame, at the nearest motion frame
without blending.

| | ms a frame | fps |
| --- | --- | --- |
| draw distance 120, crowd partly near, far on: 38,363 character triangles | 16.7 (pose 1.2, draw 5.0; GPU 11.5) | 59.9 |

Posing went from 9.1 ms to 1.2 ms, and the viewer holds 60 fps with
the crowd in view.

The draw distance and the far versions are on the bottom screen: its
left half turns the far versions on and off, and its right half changes
the draw distance. No button does it, so Rosalina's menu (L, D-pad down,
SELECT) changes nothing in the view.

### A crowd of 139

The game makes actors for only some of a crowd, so the dump now writes
every entity, whether it has an actor or not. The player-crowd scene
has 139 characters of a player race (26 Hume males, 26 Hume females, 87
Galka), 12 kinds. The first pack of all of them, on a New 3DS at draw
distance 120:

| | ms a frame | fps |
| --- | --- | --- |
| all far, from afar: 1,060 draws, 112,012 triangles | 31.2 (pose 3.2, draw 10.9; GPU 19.9) | 32.1 |
| inside the crowd: 866 draws, 113,894 triangles | 34.5 (pose 4.0, draw 10.1; GPU 24.3) | 29.0 |

The GPU is the limit. Starting it during the frame was tried:
`C3D_FrameBegin` stops citro3d's command queue and only `C3D_FrameEnd`
runs it again, so the viewer ran the queue itself after each split. That
saved about 3 ms inside the crowd and cost as much from afar, so it was
taken out.

Each kind now has a second, farther version at 15% of its triangles,
drawn past 20 units. At most the 60 nearest characters in view are
drawn, as the game leaves out some of a crowd.

| | ms a frame | fps |
| --- | --- | --- |
| from afar, the nearest 60: 404 draws, 18,228 triangles | 16.7 (pose 1.5, draw 4.4; GPU 6.4) | 59.9 |
| inside the crowd: 448 draws, 63,362 triangles | 23.4 (pose 2.6, draw 6.5; GPU 16.1) | 42.7 |

Inside the crowd most of the 60 are within 10 units and draw whole.

## The network client

`platforms/3ds/net/` (xinet) speaks to a LandSandBoat server as xiloader
and the game do together:

- **Sign-in:** auth over TLS (54231) with the name, the password and the
  loader version. A server that wants another version names it, and the
  client signs in again with that.
- **Lobby:** the data port (54230) answered as the server asks (0xA1,
  0xA2). The view port (54001) takes the game's requests: 0x26 with the
  game's version, 0x1F (the characters), 0x24 (the worlds) and 0x07 (the
  one picked; 0x0B gives its zone server). From loader 3 on, both are TLS.
- **Zone key:** md5 of the session hash, then a counter that starts at
  0x05's key plus one. It steps for each of some requests and replies
  (LandSandBoat `view_session.cpp`), and twice more at zone connect.
- **Zone:** the login (0x00A) goes in the clear. Everything else is
  Huffman-compressed (or raw, a leading 0), followed by its bit count and
  an MD5, and enciphered with the game's Blowfish. A message goes again in
  each packet until the server's header says it took that packet. The
  client reads its own place (0x00A) and other players' race, Look and
  place (0x00D).

`tools/build_3ds.py net-test` builds it for the PC with a test,
`xinet_test`, that signs in, enters the zone and lists the players.

On 2026-12-01 it entered the zone on the repo's static server and on
CatsEyeXI. CatsEyeXI runs LandSandBoat from about October 2025: loader
2.0 (plain TCP on the data and view ports), the game's version from its
deciphered `patch.ver` (`30251227_0`). That server acts on the login only
when its sync is past 0, and sends a character's inventory ahead of the
zone reply. All 50 packets of the zone-in decrypted.

Not done: logging out, changing zones, and reading NPCs (0x00E).

### On the console

`tools/build_3ds.py net` builds `xinet.3dsx` (`platforms/3ds/net/net_main.c`):
the same client, with libctru's sockets and mbedtls on the ARM11. Its
entropy comes from the system's random service (`tls_3ds.c`). Its files
are in `sdmc:/3ds/xinet/`:

- `net.txt`: the server, the game's version and the loader version
  (written with CatsEyeXI's the first time);
- `compress.dat`: the zone protocol's Huffman table, a LandSandBoat
  install's `res/compress.dat`;
- `account.bin`: the sign-in once remembered, sealed with AES-256-GCM
  under SHA-256 of a label and the console's friend code seed
  (`account.c`), so it opens on no other console;
- `log.txt`: the run's messages and, every 5 seconds in the zone, where
  we are and who is there.

The keyboard asks for the name and the password the first time. No
button opens Rosalina's menu (L, R, SELECT, the D-pad's down): X and Y
together forget the sign-in, START quits. A packet the socket will not
take is lost, as UDP's are. Only 50 in a row end the zone: Rosalina's
menu pauses the app.

On a New 3DS, 2026-12-01, it signed in to CatsEyeXI with the remembered
sign-in and stayed in zone 118 for 3 minutes, 539 packets, none
unreadable, none lost, across Rosalina's menu.

## Characters from gear pieces

`tools/gear3ds.py` converts every gear file the client's tables name, all
races and slots, into pieces the console puts together. A piece is one
file's meshes in three versions (whole, 40% and 15%). Each is grouped by
bones into a batch for each texture and material class. A piece also
holds the classes it hides, the bones it uses and its textures, already
converted. Race files hold each race's skeleton and idle layers, frame by
frame. `tables.bin` holds the client's gear groups and race files. Every
piece goes into one `gear.pak`, because the console's FAT32 card is slow
with many files.

In this install: 41,822 pieces from 0.79 GB of DAT files, 1.87 GB in
all, made in under 5 minutes on 16 cores. Put together from pieces on
the PC, the 12 kinds of the player-crowd scene had exactly the whole
characters' triangles (1,726 to 2,420 each). The far versions differ by
a few, as each piece is simplified alone.

`platforms/3ds/gear.c` makes a kind from a race and a Look on the
console. It reads the nine pieces from `gear.pak`, shares their
textures by hash, leaves out the classes they hide, and composes the
idle from the race file. It poses and draws as `anim.c` does. The viewer
puts together a `crowd.txt` (`gear3ds.py --crowd`) at start.

On a New 3DS, 2026-12-01, the player-crowd's 139 characters made from 68
pieces drew as the whole-character pack does: 51.3 fps inside the crowd,
487 draws, 59,758 triangles.

## Live players in the viewer

The zone viewer signs in with the sign-in `xinet.3dsx` remembered
(`platforms/3ds/net/session.c`, which both use) and enters the zone with
the first character. Each frame it takes what the server sent without
waiting. Every player the server tells of is put together from
`gear.pak` (`gear.c`) where the server says, facing its way. A player
who goes is taken out. ZR brings the camera back to our character.

The server may keep a height off the ground. CatsEyeXI keeps this
character at 0.53 in Buburimu Peninsula (zone 118), where the ground is
at -15 (up is -y). The game stands its own character on the ground, so
the viewer draws each player on the zone's surface under it that is
nearest the server's height. It does not send that height back yet.

Zone 118's pack came from the PC game in that zone (the static server
put a character there, `FFXI_ZONE_DUMP`): 150,593 triangles in 1,064
cells. The dump now waits for a zone's slots to fill: an empty key
counted as settled and wrote an empty dump.

A weapon's bones take their parents with them. A Mithra's main hand
hangs from bone 84, and its parent 83's scaled element places it. No
race has a scaled bone above another, so the Galka checked against the
game is unchanged. A weapon hung from bone 0 alone is left out. Every
such file is a placeholder of three vertices: for the Hume female and
the Mithra, 4 main hand, 627 sub and 124 ranged models. The other races
hang the same placeholders from the bone of a skeleton point (point 126
for the sub and most ranged ones, 127 for the main hand).

A skeleton's points follow its bones in the sk2 chunk: a count (128),
0xffff, then 26 bytes a point, its bone (16 bits) and six floats, the
last three an offset from the bone.

A real ranged weapon hangs from a bone of its own (89 to 93 for the
Hume male), which the idle, the walk and the run scale to 0 in every
frame. As in the game, it shows only in the motions of a ranged attack.

On a New 3DS, 2026-12-01, the viewer signed in to CatsEyeXI and drew
the character on the ground in zone 118, with its gear, at 60 fps.

### Walking

With the zone server's word of where our character stands, the circle
pad walks it the way the camera looks, at the game's base speed (4 units
a second), and it faces the way it walks. The heading is LandSandBoat's,
(cos h, -sin h) in x and z. Each step stands on the ground under it
nearest its height. A step onto ground more than 2 units up or down is
not taken. The C-stick turns the camera around the character, and the
camera follows. Our place and heading go to the server in the position
message each frame, its height on the ground from the first, as the
game does.

Left and right had been the wrong way round in the free camera: FFXI's
up is -y, which shows +x on the left. Both now take up's sign.

On a New 3DS, 2026-12-01, on CatsEyeXI: the controls went the right way,
the character faced where it walked and kept to the ground. It still
plays its idle as it walks.

### Running

Race files (`XR3R0002`) hold the idle, the walk and the run, each in
the idle's three layers. Every race keeps `wlk` and `run` where it keeps
`idl`. A kind on the console has frames for each motion, and a character
plays one at a time, from its start when it changes. Our character runs
while the circle pad is pushed and stands when it is let go. Other
players glide to where the server last said (see NPCs and monsters
below for how), running while they glide; a jump of more than 15 units
goes at once.

How fast a character moves comes from the server: `0x00A` and `0x00D`
carry Speed (tenths of a unit a second) and SpeedBase, and the motion
plays at Speed / SpeedBase times its own rate. CatsEyeXI sends 50 and
50. The 40 used before made the character slower than the game's.

On a New 3DS, 2026-12-01, the character ran and stood as it should, at
the game's pace.

## NPCs and monsters

An NPC or monster of one model (`0x00E`, SubKind 0) names a model
number. FFXiMain turns it into a file by range (its function at
0x387959 in CatsEyeXI's build): 1300 + model under 1500, 51795 +
(model - 1500) from 1500, 99907 + (model - 3000) from 3000 and 101739 +
(model - 3500) from 3500. The file holds the whole model: skeleton,
meshes, textures and motions.

`tools/model3ds.py` makes `model.pak` from every such file: 2,820 models
of the 4,500 numbers, 1.3 GB, in about three minutes. Each is a piece as
gear has, and a race file of its own with its `idl0`, `wlk0` and `run0`
in one layer (the idle where the others are missing). A monster keeps
its scaled elements, which a player's race file leaves to weapons. The
console reads a model the first time one is seen. The largest has 120
bones and 22 textures. NPCs in player gear (SubKind 1) are drawn from
their race and Look, as players are.

A humanoid model, a trust (3000 and up) or a town NPC, splits each
motion in layers as a player's race files do: `idl0` moves the legs
(14 to 24 bones), `idl1` the body and arms (about 70) and `idl2` the
rest (10 to 12). The race file keeps layers 1 and 2 when they move
bones that layer 0 does not, so a monster's motions are unchanged.
Trusts have no `ma` casting motions, and cast with `mb` or `mw` (black
or white magic).

CatsEyeXI's monster updates carry the model without SendFlg's Model
bit, so the model is read until an entity has one, not only with that
bit.

The server sends what it has for a client only when the client sends,
so the position message goes each frame, as the game's does. Between
updates an entity walks to the last place at its own speed, faster when
more than 0.6 s behind. It runs until it has stood for 0.25 s, since it
can arrive a moment before the next update and a motion that changes
starts over. It turns to the server's heading the shorter way, most of
the way in about 0.1 s.

`sdmc:/3ds/xinet/zone_log.txt` lists each NPC and monster the server
sends, its kind, model, place, and whether it was drawn.

On a New 3DS, 2026-12-01, in zone 118 on CatsEyeXI: monsters stood on
the ground, faced and turned the way they moved, played their idle and
run at the game's pace, and chased the character. No attack or battle
motion plays yet.

## Every zone

The zone dump (`FFXI_ZONE_DUMP`) needs the game in the zone. One client
session on the static server goes through all of them, moved to the
next as soon as a dump is written. A session's first dump is the title
screen's scene, written before the client signs in: it is taken only
after the server has seen the client enter the zone it wants. The
"zone 118" pack made before was that scene, which is why the character
had stood 15 units under its ground.

298 of the 300 zones LandSandBoat lists gave a dump, at about 10 s
each; 0 has no map and 286 gave none.

`tools/zonedump3ds.py --windows N --hidden` runs N copies of the game at
once, with no window shown (`FFXI_HIDDEN`). Each copy has its own static
server on its own loopback address. A hidden copy took about 350 MB of
memory and a fifth of a core, and its packs matched a shown copy's byte
for byte, apart from the starting camera in their headers. Four copies
dumped 12 towns in 98 s, start-up included, against about 15 s a zone
for one. The setup's window app sets the number of copies, by default
what the PC's memory allows, up to four. Some share one map: the Dynamis
cities and their [D] versions, the ships, the airships, the Spires.

A model with no far version had been in both of a cell's lists.
`tools/zone3ds.py` keeps it once: a cell's batches are the near models'
alone, then those in both, then the far models' alone, so that each
list is still a run of them and the viewer is unchanged. Zone 118 went
from 33.5 MB to 20 MB, all 298 from 5.3 GB to 3.2 GB. A pack is read
whole into the 48 MB of linear memory, which the largest (zone 35,
93 MB) does not fit.

## The Mog House

The Mog House is the town's zone with the zone-in's login state 1
(+0x80). The room is a model of its own, named at +0xAA
(`MyroomMapNumber`). It depends on the town and our nation, or is one
of four upstairs styles. LandSandBoat uses 16 rooms
(`GetMogHouseModelID`): 0x100 to 0x102, 0x120 to 0x124, 199, 214, 219,
745 and 0x267 to 0x26A.

- **Drawing:** `tools/zonedump3ds.py` dumps each room from the PC client
  with the static server's `!mog <room> <town>`, into `mh<room>.xz3`.
  The rooms are 0.2 to 2 MB each. In the Mog House, the viewer reads
  the room's pack in place of the town's, and reads the town's again on
  leaving.
- **Collision:** a room's collision is not in the file the zone rule
  gives. Rooms 199 to 292 use file 100 + the room, the upstairs rooms
  83806 to 83809, and room 745 file 83936. Each was found by matching a
  file's mesh with the room's dumped pack. `tools/collision3ds.py` writes
  `mh<room>.col`.
- **The Moogle:** LandSandBoat sends it only to the player inside, after
  0x01A action 0x14 (SendResRdy), which the client sends on each Mog
  House zone-in. Talking to it sends 0x02E, and the viewer opens the
  game's Moogle menu: Storage, Delivery Box, Change Jobs, Gardening,
  Layout, Open Mog and Remodel.
  - **Storage** lists the bags we have. A bag opens on the bags page.
  - **Change Jobs** asks Main Job or Support Job, then shows the 22 jobs
    with their levels (0x01B). Jobs at level 0 are grey. A job is asked
    for with 0x100.
  - Gardening, Layout and Open Mog are under Furniture below.
    Remodel is greyed out, as the viewer can't do it yet.
- **The door:** each room's file has one area, `_720`.
  `tools/lines3ds.py` writes its place to `mhdoors.bin`, and the viewer
  puts a "Back to Town" door there to target. A on it opens the game's
  door menu. The zone-in says which choices it has: the town whose other
  areas it opens on (`MyRoomExitBit`, +0xAE) and whether we are upstairs
  (`MyroomSubMapNumber` 2, +0xA8).
  - With neither, it asks "Exit your Mog House?", with No first.
  - Otherwise it asks "Which area do you want to exit to?": Stay in
    your room, Area you entered from, Change floors (upstairs only)
    and Select an area to exit to. That last lists the town's areas,
    then the Mog Garden.
  - Leaving sends 0x05E "zmrq" with the town and the choice:
    - 0 for the area we came from;
    - 1 to 4 for the town's areas, in LandSandBoat's
      `moghouseCityExit` order;
    - 126 to go downstairs;
    - 127 for the Mog Garden.
  - Downstairs, Change floors goes up (125) when 0x067's
    MogExpansionFlag (+0x27) says the 2F is open, and is grey when not.
- **Checking on the PC:** the static server's `!mog <room> <town>
  <exit>` sets `MyRoomExitBit`, and `!mogmenu` sends 0x02E.
- **On CatsEyeXI, 2026-12-06:** the Moogle's menu opened (0x02E),
  Change Jobs changed the support job, and the door's "Area you
  entered from" left the Mog House.

### Furniture

A piece of furniture is an item in a Mog Safe whose extra data (0x020's
last 24 bytes) says it is installed (bit 0x40 of byte 1), on which floor
(bit 0 of byte 1), and where: byte 6 its column (or wall place), 7 its
level, 8 its row and 9 its rotation. Visitors get the host's installed
pieces in their own two safes, so the viewer draws both the same way.

`tools/furniture3ds.py` makes `furniture.pak` (about 54 MB) from the
game's files, by FFXiMain's rules (its docstring has them and their
addresses):
- File 32922 holds each piece's flags (wall, surface, on a table,
  gardening pot), width and depth in cells, and height.
- A piece's model is its own file, by its item number: textures and a
  scrambled map mesh. 580 pieces have one. 24 more are skinned models,
  as a character's, and are not drawn yet.
- A cell is 0.6 across, from the floor's middle (column 10, row 12, or
  13 upstairs). A level is 0.1 high, and a rotation a quarter turn.
  Wall pieces stand at one of the floor's wall places, which the client
  keeps in a table.

The viewer reads the pack's index once and a piece's model when it is
first drawn, up to 48 models, kept until the room changes.

- **Layout** lists the pieces in both safes. A starts placing one; it
  blinks where it would go. The D-pad moves it a cell the way the
  camera faces, L and R turn it, and A places it (0x0FA: the item, its
  slot and safe, the floor, then column, level, row and rotation). A
  wall piece steps through the floor's wall places instead, turned as
  each one says. A piece for a table stands on a surface piece under
  its cell, at that piece's height in tenths. The page greys out a
  place the server refuses, by LandSandBoat's checks: off the grid,
  downstairs in the 8 by 18 cells in front of the door, on another
  floor piece, a wall place taken, or a pot upstairs. Y puts a piece
  away (0x0FB). Leaving the page sends 0x0FA with no item, once
  anything moved.
- **Gardening** lists the installed pots, each with its stage (byte 0
  of its extra data, and bit 0x80 of byte 1 when dried). A pot can be
  given a seed or a crystal from a safe (0x0FC), examined (0x0FD),
  harvested or uprooted (0x0FE, its +8 1 to uproot) and dried (0x0FF).
  The server's answers are basic messages: "Your moogle plants the
  Herb Seeds in the flowerpot.", "In this flower pot: Seeds sown: Herb
  Seeds", "Your moogle picked 2 King Truffle from the plant!"
- **Open Mog** sends 0x0CB kind 1 (open) or 2 (shut). 0x067's
  MogHouseFlag (+0x24) says which.

On LandSandBoat, 2026-12-07: a workbench placed and turned, a tapestry
hung, a flag put away, herb seeds planted, the pot examined, uprooted,
and harvested when mature; each change came back in 0x020.

### Another's Mog House

A town NPC (Port Bastok's Wurteh, event 382) asks "Visit the Mog House
of a party member." Its script asks the client with 0xC2 (FFXiMain
0x100bbd80):
- Mode 1 puts a mask in the word at +2: a bit for each party or
  alliance member, by place (0 us), whose Mog House is open to us. That
  is 0x0DD's MoghouseFlg (+0x1B), which the server sets from the
  member's open flag.
- Its menu names each member by the text code 0x19 and their place,
  and hides those not in the mask.
- Mode 2 turns the chosen place (the word at +2) into the member's id,
  in the word at +4. The event ends with that id as its option, which
  LandSandBoat takes as the host.

The viewer numbers members by place: 0 us, then the others in the
order 0x0DD brought them. Run by event.c on the PC with one open
member, event 382 lists that member and ends with their id.

Inside, 0x067's +0x20 holds the host's id (sent only to ourselves), and
our two safes hold the host's installed pieces, which are drawn as our
own. A visitor's Moogle greys out Gardening, Layout and Open Mog, and
the door only asks to leave, as the server allows a visitor no other
way out. The static server plays a visit with its character's
`mog_host` and `furniture`.

Not tested end to end: the LandSandBoat build in Docker (February 2026)
has no visits. There Wurteh plays only event 95, and 0x0CB does
nothing, so Open Mog's reply was never seen either. Checked
against the PC client on LandSandBoat: a desk turned once, a table with
a flowerpot on it, and a flag on the wall stand alike.

## Zone changes

A zone change is `0x00B` with its kind 2 at +4 and the next zone
server's address and port at +8 and +12. The client sends one more
packet under the old key, which acknowledges it, moves the key's last
word on by 2, and logs in at the new address as at the first zone. The
entities are dropped. The viewer then places our character again and
reads `sdmc:/3ds/xinet/zones/z<zone>.xz3`, after a frame that waits
for the GPU to finish with the old pack.

Teleporting on a public server is not something to test there, so
zone changes are tried on the static server on the PC
(`staticserver.py --bind 0.0.0.0 --public-ip <PC>`), with `net.txt`
naming it. A touch of the bottom screen's top strip opens a number
keyboard and says `!zone <number>`, only to a server on a private
address: on a public one, the line would be said aloud. On Windows the
static server's port must be open on the network's profile. A Wi-Fi
marked Public keeps the console out.

With the position message each frame, 50 failed sends in a row had
been under a second, and Wi-Fi that drops for a moment (ENETDOWN, 115)
ended the session. Failed sends and reads now go on, the socket opened
again each second while sends fail. Only 15 s with nothing from the
server end it.

On a New 3DS, 2026-12-01, on the static server: 118, 231, 235 and 244
in one session, each map read at its zone (from 21.6 to 33.3 MB of
linear memory free), and back to the same free memory each time. Zones
35, 91 and 104 logged in and drew nothing, as their packs do not fit.

## Streaming the large zones

The viewer reads a pack's index and textures at its zone, and each
cell's geometry only when the cell comes within the draw distance and
16 units more. A thread of its own reads from the card, as reads are
slow, and the main thread alone allocates and frees. When linear memory
runs short (6 MB is kept for the characters and the GPU), the farthest
cells the GPU has finished with are dropped. Before our character is
placed, the cells within 8 units of it are read, so that it has ground
under it.

On a New 3DS in zone 35, the frame rate fell to 19 fps with nothing
being read: the GPU draws about 6000 triangles a millisecond, and the
worst views drew 290,000. So the far models' distance and the draw
distance shrink when a frame passes 110,000 triangles, to 30% at the
least, and grow back when there is room. The cells are still read out
to the full distance. The worst views then run at 30 fps, the rate
below 60 with vsync: at 30% the nearest cells alone are still 130,000
triangles.

## Logging out

The game's `/logout` and `/shutdown` are `0x0E7`, 8 bytes, with the
kind at +6: 1 and 3. The server answers with `0x00B` of kind 1, at once
in a Mog House and on the static server, else after LandSandBoat's 30 s
countdown, which moving cancels. START sends the `/shutdown` one and
keeps our character standing. The viewer acknowledges the server's
logout and quits. A second START, or 40 s with no answer, quits at
once.

On a New 3DS, 2026-12-01, on the static server: START logged out and
the viewer quit.

Config's **After logout** (`logout_title=`) can go back to the sign-in
menu instead: after the server's logout, and with START while offline.
Signing in from there plays on as the first sign-in does, with another
profile or data set too. START on the sign-in menu quits.

### A lost connection

When the zone server sends nothing for 15 seconds, a box says why:

- **A** signs in again with the same profile and character, as the
  sign-in menu does (the data set, the server's loader, Forever
  Offline's service). A sign-in that fails tries again by itself every
  10 seconds, 6 times, since a server may hold the last session for a
  while.
- **B** stays offline.
- **X** goes back to the sign-in menu.

## Fighting

The server says what each entity does in `0x028`, packed in bits from
+5: the actor, the target count, the category (1 a melee round, 4 a
spell, 6 a job ability, 11 a monster's skill) and, from bit 150, each
target and its results, a message (1 a hit, 15 a miss, 67 a critical
hit) and a value (the damage). Checked against the 33 action packets of
the effects replay scene. An entity's HP percent and status (1 fighting,
3 dead) are at +30 and +31 of its update, and a monster has bit 0 of
+32 set.

`tools/model3ds.py` keeps ten motions of a model: idle, walk and run,
then `btl0` (the battle stance), `at00` to `at20` (three attacks),
`dfi0` (a hit), `ded0` (dying) and `cor0` (dead). One the file lacks is
written with no frames, and the console plays another in its place.
The console makes a motion's frames when it first plays, and plays an
attack, a hit or dying once over the motion it stands in. A player's
attacks are in motion files of each weapon, not read yet.

Attacking is `0x01A` with the target's id and index and action 2, and
disengaging action 4 with our own; the PC game sent the same on the
static server, to a monster it was given. The server only lets us hit
what we face: our character turns to its target while it fights.

## The game's controls

Signed in, the buttons are the game's controller functions, by their
names as on the Switch: A confirms, B cancels, the D-pad goes from
target to target, L is Autorun, a touch of the log the Soft Keyboard
(a line said), SELECT Hide Menus, Y the Map, START Logout. A targets the nearest
monster or NPC, opens the command menu, then takes its item: Attack,
Disengage, Talk, or Return to home point when we are dead (`0x01A`
action 11).

## Zone lines

A zone's file (100 to 399, and 83800 to 84099 for Adoulin's) starts
with a `RID` chunk (type 0x36): an area each 64 bytes, its centre, its
rotation, its size and its name. The areas named `z…` that lead to
another are the zone lines LandSandBoat names in
`data/zones/*/zone.yaml`. `tools/lines3ds.py` writes all 825 of 200
zones to `zones/lines.bin`. Walking into one, the console sends `0x05E`
with its name, once until it has left them all.

The areas named `m…` are a zone's sub-maps, with their number at +44.
The tool writes the 337 of 30 zones to `zones/submaps.bin`. As the one
we stand in changes, the console sends `0x0F2`: state 1 at +4 (2 is for
events only, and LandSandBoat refuses 0) and the number at +6, or 0 for
none. LandSandBoat keeps it as `loc.boundary`. A ship or airship takes
aboard only those whose boundary is its own: Port Bastok's airship deck
is 315.

LandSandBoat's ship timer moves on only when it sees the clock inside
each step. From away, the ship arrives only if the clock falls within
its arrival animation (Bastok's airship: the first 14 minutes after 0:00,
6:00, 12:00 or 18:00). A `!addtime` that jumps past that leaves the ship
away until the next one. To test, set the clock a few minutes before
the arrival and let it run.

A zone change keeps the UDP socket: the server knows a session by its
address and port, and one opened again is a stranger. The static server
did not mind, so zone changes worked there and not on CatsEyeXI. The
game sends about every 430 ms, standing or running; the console sends
every 100 ms, where it had sent each frame.

## Home point crystals

Talking to a crystal (`0x01A` action 0) begins its event (`0x034`):
8700 for a zone's first crystal, 8701 its second, and so on. Its
numbers say where we have been, our gil and the crystal's index. The
console shows its menu itself, from LandSandBoat's
`scripts/globals/homepoint.lua`: `0x05B` ends it with 1 to set the home
point, or 2 and the destination's index times 65536 to go there. Any
other event is ended at once. The crystal is an effect, not drawn yet:
a turning diamond stands in for it.

## Battlefields

Trading an orb to a battlefield's entrance (LandSandBoat's
`BC_Entrance`, the game's "Burning Circle") begins event 32000. Its
fourth number is a mask of the battlefields we may enter, by index. The
circle's own part of the event only ends, so the zone's part runs, on
us. It lists the battlefields the mask allows ("None." first), and,
when the fifth number has the chosen one's bit, asks a difficulty.

The script then asks for each of the zone's areas in turn with op 0x47:
an update with a place (`0x05C`), the option the area (bits 0 to 3),
the battlefield's index (4 to 8) and the difficulty (9 to 11), the place
the area's entry in thousandths and the turn in 4096ths. It waits for
the answer (0x47 1). The server takes the first free area, sends `0x05C`
with its numbers and then `0x05D` with the record's name and its
numbers 0, and moves us in (`0x065`). The `0x05C`'s numbers stand
until the viewer has them, or the `0x05D` would hide the answer and the
script would go on to the next area and say to wait.

Waughroon Shrine's Cloudy Orb ("Crustacean Conundrum") was entered so in
Azahar on LandSandBoat: the level cap, the 15-minute timer and the
arena. A used orb is cracked and cannot be traded again; `!delitem`
and `!additem` give a new one. The circle's entrance is a separate NPC
from the three areas' `Burning_Circle` exits.

## Mounts

A rider's status is 5 on a chocobo and 85 on another mount. The mount's
number is Flags6's MountIndex in 0x00D (bits 4 to 11 at +68), and ours is
0x037's mount_id at +91. The viewer draws the mount where the rider
stands, walking and running as the rider does, and the rider on it.

`tools/mounts3ds.py` makes `mounts.pak` (as `model.pak`, a model a mount)
and `mounts.bin` (each race's place on each mount). The PC client loads
these files when a character mounts:

- **The chocobo** is file 39275. Its rider plays the race's chocobo
  motions, from the file one before the race's rod file
  (`gear3ds.rod_number`). They are made for the same origin as the
  chocobo and sit the rider in its saddle.
- **Mount n** is file 102704 + n. Its rider plays one of seven sets of
  motions (1hi to 7vb) from the file 4 after the rod file. The mount's
  `moun` chunk (type 0x45) has 8 bytes a race: the rider's turn, then
  its set.
- **Where the rider sits**, as FFXiMain places it each frame
  (0x100c9510): a skeleton has a list of points after its bones (a
  16-bit count, then 26 bytes each: a bone and an offset from it). The
  rider's point 107, just under the hips, goes to the mount's point
  48 + race - 1 (the table at 0x1032eed4), both as they are posed. The
  rider then turns about the upright by its turn byte times pi / 127.75
  (0x40 is a quarter turn: the women ride the tiger side-saddle). The
  viewer pins the two points each frame from the bones it posed last;
  until both are posed, `mounts.bin`'s offset stands in.
- **The mount's size** (0x100cf3b5): a model's `info` chunk (type 0x45)
  has four sizes in hundredths at bytes 10 to 13. The rider's race's
  byte 13 picks the mount's, times the race's own at byte 11. The
  magic pot is half size, the tiger and raptor 0.85.
- **Digging** (0x02F, the digger's id at +4): the chocobo's scheduler
  `chor` plays `chh` on the chocobo and its rider. LandSandBoat lets any
  mount dig and sends 0x02F for each, but only the chocobo has a dig in
  its files, so only a chocobo plays it. `/dig` digs too.

The rider motions are in each race's extra file (`race/<race>.xe`):
qhi, qlk, qun, qvb and qdg on the chocobo, 1hi to 7vb on other mounts.
`/mount ["Name"]` calls the mount whose name starts so, or lists them,
and `/dismount` gets off.

Checked against the PC client with a Hume woman: its rider actor's
offset (+0x60C), turn (+0x62C) and the mount's size (+0x754), read
through the control port, match `mounts.bin` on the moogle, raptor and
tiger, and Azahar's pictures match the PC's on the chocobo, tiger,
raptor, moogle, morbol and magic pot. Not right yet: the magic pot's
lid stands above its body, where the PC's sits on it. Riders of other
sizes (the 2 bits the client reads at +0x120) are drawn medium.

## Unity

Status → Unity is the PC client's Unity page: Unity Info, Ranking Info
and Unity Lists. The words are the client's, from its string table 0xC
(file 55653): "Unity Information" at 0x18B, the leaders' names at 0x192
+ the leader, "Personal Evaluation:" at 0x1C4.

- **Unity Info:** our Unity (0x061 +0x58, bits 0-4), last week's and
  this week's result (Ranking Results, Partial Ranking Results), our
  personal evaluation for each (0x061 +0x5E and +0x5C), Unity chat
  (0x061 +0x60 bit 0; A sends 0x118, 1 on and 0 off) and our accolades
  (+0x58, bits 10-26, out of 99,999).
- **Ranking Info:** each week's ranking of the 11 leaders, ours in gold.
  Opening it asks for them (0x116: 0 last week, 1 this week).
- **Unity Lists**, a search for a Unity's members, is not done.

The rankings come in 0x063 kind 7: the week at +8, the type at +9, then
a word a leader from +0xC (leader 0 none). The client keeps 32 words of
each of 32 types (FFXiMain 0x10099151). Type 1 is each Unity's members,
type 2 its points. A Unity's points are its points over its members (0
with none). The Unities are sorted most first, ties by number, and
equal points share a rank, the next one skipping past them. With all at
0, none has a rank, and the client shows "--" (0x100fda80, 0x100fdb20).

LandSandBoat writes its members and points from +0x12, after a status
word at +0x10, so the client reads that word as Pieuje's: 0x0208 over
0x0108, 1 point. On LandSandBoat the PC client and the viewer both show
Pieuje first with 1pt, and everyone else 2nd at 0.

The client keeps Unity chat as its setting 0xB2 (on unless turned off:
the setting's default, read from a running PC client) and sends it in
0x118 at every zone-in (0x10095420). The viewer does the same, from
`unity_chat=` in xizone.cfg, which the Unity Info row sets. Checked on
LandSandBoat: Active at sign-in as on the PC, and turned off it stays
off at the next sign-in.

## Weather and water

A zone file keeps a folder for each weather it has, inside "weat", named
as the client names the weathers by number (a table of 20 in FFXiMain):
fine, suny, clod, mist, dryw, heat, rain, squl, dust, sand, wind, stom,
snow, bliz, thdr, bolt, aura, ligt, fogd and dark. The sky's colours, the
fog and the light come from the folder of the weather the server says
(0x00A, 0x057), or from "fine" when the zone has none for it. Jugner
Forest's rain is a grey sky and thick fog, as on the PC.

Each weather folder also has effect generators (type 0x05) with their
meshes (0x2E), quads (0x21, a texture's cell) and curves (0x19). The
viewer runs them as the client's generator VM does (tools/weather3ds.py
says which ops and where in FFXiMain): rain, squalls, snow, blizzards,
dust and sand storms, wind, mist, ripples, lightning and auroras, as
quads facing the camera or as meshes, each faded, coloured and blended
as its generator says. Curves bound with 0x60-0x63 follow the time of
day. They share a pool of 320 particles, thinned while the frame is
short of time, and halved with 3D on. The zones' own cloud domes and sky walls (generators
that live as long as the weather) are left to the sky.

Those generators are the sky: stars, clouds, the sun's glow, the moon
and its halo. tools/skydome3ds.py writes them to zones/<zone>.dome, for
the 160 zones that have any, and says which commands it reads and where
they are in FFXiMain. platforms/3ds/skydome.c draws them behind the
zone.

- The sun and the moon go round the camera once a day, across from each
  other: the sun rises in the east at 6:00 and is overhead at noon.
- The moon's picture is its phase, `(day % 84) / 7`, where 0 is new. Its
  colour is the weekday's times the phase's.
- Each piece is drawn nearer and smaller by the same amount, so that it
  fits in the draw distance. That changes it on no pixel.
- A new weather's sky fades in over 2 seconds.
- With 3D on, a weather with two cloud layers shows only the nearer one.
  Each fills much of the screen, twice.
- A file takes 0.1 to 1.3 MB of linear memory. A zone without one, or
  without the room, gets the older sky: two flat cloud layers, a sun and
  a moon, no stars.

The sun's lens flare is in the file and is not drawn. How the client
draws one is not read yet, and it has to fade behind walls and trees.

The zone's water is drawn by the same generators, from its effects'
folders (inside "effe": rivers, ponds, waterfalls, fountains, the
sea's waves), always and whatever the weather, while the camera is
near: meshes that last as long as the zone, often without a texture,
their colours by the time of day. Bastok Mines' basin is the dark green
water the PC shows. The water's reflection (op 0x55, a sphere map) is
not drawn, so Windurst's canals, whose look is mostly that, are as dark
as their floor. A zone's pack does not hold these meshes: the dump reads
only the zone's own models.

Lamps, torches and fires are generators in the same folders ("ligh",
"ramp", "lamp", "fire" ...). tools/glows3ds.py writes them to a file of
their own, zones/<zone>.glow, and says which ops it reads. A generator
with an op it cannot read is left out. The viewer runs them beside the
weather with a pool of their own, so rain never takes a lamp's place.
The nearest lamps come first, and fewer are lit while the frame is short
of time. Many follow the time of day and are out at noon. They cast no
light on walls or characters. Config's "Lamp glows" turns them off and
frees their memory. A zone without the file has no glows.

The sun by day and the moon by night light the zone from a side, as in
the game: every face gets the ambient light, and the sun's by how much
it looks at it. The shares are the characters', and a face half turned to
the light keeps the brightness the zone's tint gives. The zone's vertex
shader does it, from the normals tools/zone3ds.py puts in the two spare
bytes of each vertex. It skips this for what has none, such as the sea,
the effects and packs made before the normals, which draw flat. Config's
"Area shading" turns it off.

The sea is a mesh the game builds itself, with no texture and colours
of their own, not 0x80 for full: Selbina's (36, 97, 90). The PC client
draws it as that colour times the light, not doubled as the zone's
textured meshes are, and so does the viewer. Late in the day the PC's
sea is darker still (Selbina at 16:30, (26, 65, 50) against the
viewer's (41, 96, 82)), as if lit by the sun at its angle, which the
viewer does not do.

## The map

Y shows the zone on the bottom screen, from just above our character's
head so that roofs and ceilings are left out, north up, with a marker
for each character. It draws the far models every third frame. While
it shows, the text goes to a console that no screen shows.

At a zone change everything the characters were made of is freed, once
the GPU is done with the last frame: linear memory had fallen from 41
to 0.8 MB over four zones. A model's motions go to the heap and only its
piece to linear memory; the heap is 20 MB and linear memory 40.

On a New 3DS, 2026-12-02, on CatsEyeXI: monsters fought with their
motions, zone lines between the Windurst zones, a crystal's travel to
Mhaura and Bastok Markets, and the map.

## A player's battle motions

A player's stance and attacks depend on the main hand. Each race has a
block of battle files right after its ranged weapons: the one numbered by
the weapon's battle kind holds layers 0 and 1, the one 256 after it
layer 2. The kind is byte 3 of the weapon file's info chunk (0x45); 0
there is kind 127, and no weapon kind 10. Every race lays them out the
same, with 7 to 11 kinds. Read from the files the PC game opened
(`FFXI_OPEN_LOG`) when it fought, on the static server, with fifteen
weapons: the server had to answer the attack with the character's
status 1 before the game read them.

`tools/gear3ds.py` writes `battle/<race>.xk` (a byte a main hand model,
its kind) and `battle/<race>/<kind>.xr`: the stance, three attacks,
drawing and sheathing the weapon (`in` and `ot` with a letter of the
kind's) and the battle run (the race's `run0` and `run2` around the
battle file's `run1`). The race files gain dying, dead and casting
(`ma0` to `ma2`); `tools/model3ds.py`'s models gain casting too.

The server does not say in our own updates that we fight: the viewer
takes it from the attack and disengage it sends.

## The bottom screen's tabs

The last row names the tabs: Main (the target, HP, a log of what was
done and said, the menus), Map, Chat, Party, LS and Debug (the frame's
cost). A touch on the row, SELECT for the next and Y for the map change
them. A tab's text goes to the screen only while it shows, else to a
console no screen shows.

## Menus, chat and names

X opens the main menu: the status (`0x061`), the inventory (`0x01F`,
`0x020`) and what is worn (`0x050`). `tools/items3ds.py` reads the item
names from the item files (73 to 77, 91, 55667 to 55671 but 55669): 0xC00
bytes an item, each byte turned right by 5 bits, its name the first
string of a table found by its first offset, 4 + 8 times its count.

Chat (`0x017`) goes to the Main tab's log and to the Chat, Party and LS
tabs. Names over heads on the top screen are citro2d text in the
system's font, of the characters within 20 units and always of the
target, with a marker over it.

A's command menu has Magic, Abilities and Weapon skills, from what we
know (`0x0AA`, `0x0AC`), used with `0x01A` action 3, 9 or 7 and the
number at +12. `tools/skills3ds.py` reads their names from the d_msg
tables 55702 (spells) and 55701 (abilities, a job ability's at 512 and
its number), each name 40 bytes into its entry. A spell begun (`0x028`
category 8) plays the caster's casting until it ends (4).

In the main menu's items, A uses an item on us and Y on the target
(`0x037`): the target's id at +4, its index at +12, the item's slot at
+14 and its bag at +16, from LandSandBoat's
`src/map/packets/c2s/0x037_item_use.h`. Only the inventory's items are
listed.

On a New 3DS, 2026-12-02, on CatsEyeXI: the battle stance and attacks,
the tabs, names over heads, and magic and abilities used from the menu.
The main menu, the chat tabs, drawing and sheathing, dying, casting and
using items were built but not yet checked.

## Packed motions

A race file's motion stored ten floats a bone a frame. Most of it never
changes: of a trust's 972 moved bones, 94% keep their offset, 93% a
scale of 1 and half their rotation through a whole motion. Race files
are now `XR3R0003`: each moved bone has a track that holds a part once
when it does not change, rotations as 16-bit numbers, and no scale when
it is 1 (`tools/gear3ds.py` has the layout). The console turns a track
into frames when a motion first plays, as before.

Over eight models' motions that is 17% of the bytes, with at most
0.0035 degrees of rotation lost and the offsets and scales exact. The
race files went from 1.8 to 0.8 MB, the battle files from 23 to 9.7 MB
and `model.pak` to 1,224 MB. Every race file, battle file and
`model.pak` has to be made again, as the console reads only the new
layout.

## Menus in the game's art

The game draws its menus from layouts (chunk type 0x30) made for its
512 by 448 screen and a D-pad, with sprites from sprite sheets (0x31) of
its images. The English ones are `ROM/119/51.DAT`: 400 layouts, 41
sheets and 61 images. The window themes are `ROM/0/14.DAT` to `21.DAT`.
Drawn as they are on the bottom screen, a layout is a picture of the
window with its words and ornaments painted in, so the viewer keeps the
art and lays out menus of its own for the 320 by 240 touch screen.

`tools/ui3ds.py` writes `ui.pak` (1.4 MB): the images as textures with
no mip levels, the font cut to the rows English uses with each
character's width, and the two sheets drawn with, the window theme's
(`win00`) and the pointing hand's (`yubi`). On the console `ui.c` reads
the sheets with `host/ui/datui.c`, as the PC's sign-in screen does, and
has text in the game's font, the theme's window at any size, plain bars
and the hand. It draws them into a render target of its own on the
bottom screen with the zone's shader, only when the picture changes,
and a texture goes to linear memory the first time it is used.

X opens the main menu: a button for each page that works (Status,
Equipment, Items, Magic, Abilities, Party, Linkshell and Map), two to a
row, opened with A or a touch. Status shows the gauges and stats, and
Items, Equipment, the command menu (A) with its spells and abilities,
and the home point crystal's menu are lists of eight rows: a bar shows
where more are, and a touch moves the cursor to a row, a second touch
chooses it. Without `ui.pak` the text pages show as before. While a page
shows, the console's text goes to one that no screen shows, as for the
map, and the tab's text is made again when the last page closes: the
pages and the console share the bottom screen's framebuffer.

The Main, Chat, Party and LS tabs are pages too: the Main tab's two
lines of how we are over its log, each log in a window with its newest
lines at the foot, wrapped by width at a space (the font is not of one
width, so the lines are kept whole for these pages and cut to 40
columns only for the text), chat in its kind's colour, and the tabs'
names along the foot, touched to change tab. A page is made at most
once a frame, when its lines change. The Debug tab stays text, and Y
still gives the map.

On the top screen, our window (name, HP, MP and TP gauges) sits at the
foot of the right side, as the game's party window does, and the
target's (name, HP) above it, lit while we fight. They are the theme's
windows over a dark shade, made each frame after the world and the
names over heads.

In every menu the D-pad held repeats after a third of a second, the
cursor goes from the end of a list to its start and back, L and R go a
page up and down, and each page and list keeps where its cursor was. The menus are made again only when
a button is pressed: they had been cleared and made every frame, which
flickered.

Not yet checked on the console.

## Gear and the bags

`tools/items3ds.py` also writes `equip.bin`: for each of the 16,010
pieces of gear, the slots it fits, the races and jobs that can wear it
and its level, from the item record's words at +0x0E (level), +0x10
(slots, bit n the slot 0x050 numbers n), +0x12 (races, bit n race n,
0 for any) and +0x14 (jobs, bit n job n). 15,359 of the 15,528 items of
LandSandBoat's `item_equipment` table agree; its jobs are these shifted
down a bit.

The client reads three more packets: `0x01E`, an item's new count (0
empties its slot), so that a count drops when an item is used;
`0x01C`, each bag's size, one more than its slots in the inventory's
case, as gil has one; and `0x051`, the look the server gives us after
we change what we wear, so that our model follows it. The Items page is
made again when a bag changes. `tools/build_3ds.py net-test` signed in
to the static server with them and read its 138 packets.

On the Equipment page, A on a slot lists what can be worn in it: first
taking off what is there, then the gear in the inventory and the
wardrobes (bags 0, 8, 10, 11 and 12) whose slots, jobs, level and races
allow it for our main job, level and race, what is worn there now
marked, and what is worn in another slot with that slot's name. A wears
it with `0x050`: the item's bag slot at +4, the equipment slot at +5,
the bag at +6; a bag slot of 0 takes the slot's item off
(LandSandBoat's `charutils::EquipItem`). On the Items page, A on gear
wears it in the first slot it fits, the empty one of the two ears or
rings first, or takes it off if it is worn. The pages are made again as
the server answers with `0x050` and `0x051`.

The server sends our stats (`0x061`) and our HP, MP and TP (`0x0DF`)
when the client asks with `0x061` of its own, as the game does after
`0x00C` at each zone-in (LandSandBoat's
`charutils::SendLocalPlayerPackets`), and otherwise only as they
change. Without the ask our job and level stayed unknown, so no gear
was listed to wear, and HP, MP and TP read 0 until a hit or a spell.
`0x0DF` also has our jobs and levels at +0x20, which fill them too.

The bags page lists all thirteen bags we have, the Wardrobes and the
second Mog Safe too. Y goes from bag to bag. In another bag, A moves the
stack to the Inventory. In the Inventory, A opens "Move to", a list of
the bags that take the stack here, each with its free slots and with the
cursor on the bag used last. A moves the stack there, and B goes back.
The Mog Safes, the Storage and the Mog Locker take items only in our Mog
House, so outside it they are not listed. A Wardrobe takes only gear,
and the server refuses anything else. A touch on a row moves the cursor
there, and a second touch chooses it.

Not yet checked on the console.

## Cross hotbar

ZL and ZR hold a cross hotbar, as console MMOs have it: hold ZL or ZR
and press a D-pad or face button to use that slot's action on the
target. Tapping a trigger and holding it again within 250 ms takes a
second layer, so there are four layers of eight slots: ZL, ZR, ZLx2 and
ZRx2, and R's two below. While a layer is held, the D-pad and face buttons are the
hotbar's alone. ZL and ZR keep their debug uses when not signed in.

The bar is in the middle of the top screen. The HP and target windows
are 96 pixels wide to make room, our name left to the party card. Each
layer is two diamonds of slots, the D-pad's and the face buttons'. A
spell shows its element's
icon, an item its icon, and anything else the first letters of its
name. A slot darkens while it cannot be used (on recast, short of MP,
under 1000 TP for a weapon skill, none of the item left), with its
recast's seconds. The layer held lights up, and its slots are listed by
name in the other pair's place, to keep the world above clear.

The Main tab's Bar button, left of Pin, turns the crossbar off: it then
shows only while ZL or ZR is held. The setting is kept in `xizone.cfg`.

R holds two more layers, R and Rx2 (R tapped, then held). They show only
while R is held, at the right of the top screen above the crossbar, by
the R button, with their slots' names above them, over the status
icons. Most menus page with L and R, so there R shows no bar.

To set a slot, open a list (Magic, Abilities, Weapon Skills, Items, or
the Hotbar page's Macros), put the cursor on an entry, hold a layer and
press the button. Items are kept by item number, so a slot finds the
item wherever it is in the inventory.

On those lists R both pages and sets. It pages when it is let go, unless
a button was pressed with it or it was held for half a second. Tapped,
then held for Rx2, it puts the cursor back on the entry it was on before
the tap, so that entry is the one set.

The Main Menu's Hotbar page has three tabs, changed with SELECT:

- Bars: one layer's eight slots (L and R change the layer). A picks a
  slot up and A on another, of any layer, swaps them. Y empties one.
- Macros: up to 40, of six lines each. A on a line types it on the
  system keyboard; Y builds it from lists instead: what it does, then
  which spell, ability, item or gear (from what we know and hold),
  then on whom. A macro runs its lines in turn. `/wait N` or a
  trailing `<wait N>` waits N seconds. Commands: `/ma` (and `/nin`,
  `/song`), `/ja`, `/pet`, `/ws`, `/item`, `/equip slot "Item"`,
  `/recast "Name"`, `/attack`, `/target`, `/check`, `/follow`,
  `/assist`, `/macro book N` and `/macro set N` (both load preset N),
  `/echo`, and chat with `/s`, `/sh`, `/p`, `/l`, `/l2` and `/t name`.
  A line with no command is said where R's line would go. Targets are
  `<t>`, `<me>`, `<bt>`, `<p0>` to `<p5>`, and the sub-targets
  `<stpc>`, `<stnpc>`, `<stpt>`, `<stal>` and `<st>`; in chat they
  become the names. A name is matched, in any case, only against what
  we know now. A zone change or holding B stops a macro.
- Library: ready-made macros by job, from slashmacros.com, with each
  job's icon. The grid opens at our job; A lists its macros (the job's,
  then those for any job), A again reads one, Y copies it among ours,
  and a layer held with a button copies it and sets it on the bar.
  The grid's last cell, Basics, holds our own one-line macros for the
  plain commands (attack, check, follow, assist, target).
- Presets: up to 16 named sets of all six layers. A loads one, and A
  on the one loaded renames it. Left and right link it to a job, and it
  loads when that job comes in. The last row copies the loaded preset
  into a new one.

Each character has its own, all of it (bars, macros, presets), in
`sdmc:/3ds/xinet/hotbars/<name>_<id>.cfg` as `name=value` lines, written
on each change. The offline apps' files start with `local_` or
`local-fo_`. The name holds no server address, as a PC's changes with
the Wi-Fi, so the same name and id on two servers share a file.

- A character with no file starts from the hotbar saved by Copy for
  offline under the same name, else from `sdmc:/3ds/xinet/hotbar.cfg`,
  the one every character shared before. That one is only read.
- Copy for offline writes `sdmc:/3ds/xi-characters/<name>.hotbar` beside
  the character. Copying in as a new character uses it. Replace uses it
  too and keeps the old file as `.bak`. Merge keeps the character's own
  and adds the copied presets and macros after them, as far as there is
  room (16 presets, 40 macros). The report on the page says which.
- A visit to another world uses the home character's file.

A sub-target, as the game's, is picked when a run of a macro first
meets one: the run pauses, a line over the top screen names the one
picked, and the D-pad goes through who may be (players for `<stpc>`,
monsters and NPCs for `<stnpc>`, the party for `<stpt>`), nearest
first, shown as the target. A picks, and the run's later sub-targets
are that one, so an Erase, Paralyna and Silena macro asks once. B
skips the run's sub-target lines and the rest go on, so `Cure IV
<stpc>` then `Cure IV <me>` falls back to us.

The library is fetched to the card by `tools/macros3ds.py`:

```bash
py -3.12 tools/macros3ds.py --out E:/3ds/xinet
```

It reads the site's game page once (every macro is in its page data)
and each job's icon, keeps them under `build/macros/cache`, and writes
`macrolib.txt` and `jobicons.bin`. They are fetched content for the
player's own card, as the game's data is: never committed or shared.
Without them the Library shows only Basics.

Not yet checked on the console.

## Names in the world

The console log of a CatsEyeXI session (Port Bastok, then Bastok Mines)
showed the names over heads as the frame's largest cost: 24.1 ms on
average over 687 samples, up to 175 ms, against 8.9 ms for the whole
world. In Bastok Mines they took 42 of the 53 ms of CPU draw time.

The letters themselves were cheap. The time went to hiding names behind
things. Every frame a sixth of the names cast a ray from the camera to
the head through the collision mesh, and tested the line against every
other character's body. The ray walked every cell in its bounding box,
not only those on the line, and Bastok Mines has cells of up to 3,500
triangles. The cache held 24 cells, so rays in many directions read
the card again each frame.

Names are now drawn in the world, after the zone and the characters,
with the depth buffer on and depth writes off (`tags.c`). Walls and
bodies hide them with no rays at all. Each name's letters are copied
once, on the CPU, from `ui.pak`'s font into a 512 by 512 LA4 texture
(256 KB), in slots of 128 by 16 texels (two for a long name). A name
not drawn for a while gives up its slots. The font is a black outline
round a grey to white middle, so its red and alpha nibbles go into the
texture's luminance and alpha as they are, and the vertex colour tints
them. Each frame is one quad a name, sized in view space from the
pixels the HUD gave it, so names keep their old size on screen. Names
fade out over the last quarter of the draw distance. The target's
cursor stays in the HUD and shows through walls.

In Azahar, on the static server's name scene in zone 118, the names'
time is 0.5 ms. It has not been measured on the console yet.

## Memory: pieces without their texels

Each character cost about 500 to 1,300 KB of linear memory, and the log
showed 69 characters not made for lack of it. A gear piece or model was
read whole into linear memory, and its textures were then copied into
textures of their own, so the texels (52% of a piece, over 400 sampled
pieces of `gear.pak`) were held twice. `gear.c`'s `split_piece()` now
reads a piece into the heap, makes its textures, and keeps only its head
and geometry in linear memory.

In Azahar, on the same scene, each new character took about 390 KB of
linear memory instead of about 600 KB, and the scene settled at 21,326
KB free instead of 19,875 KB.

## Stereoscopic 3D

The 3D slider turns on a second picture for the right eye. Each eye has
its own projection (`Mtx_PerspStereoTilt`), and the eyes meet at our
character, so it sits at the screen and the world goes in behind. The
whole of `render()` runs twice, and so do the names and the HUD. The
second eye moves nothing on (its effects step by 0 seconds). Both eyes'
triangles count against the frame's budget, so the draw distance
shrinks to pay for the second eye. With the slider at 0 nothing changes
but the second target's 750 KB of VRAM.

**The cost.** The GPU work and the CPU's draw calls double. Posing, the
network and the HUD's layout do not.

| | One eye | Two eyes |
|---|---|---|
| Azahar, zone 118: triangles | 18,961 | 37,367 |
| Azahar, zone 118: world CPU | 14.1 ms | 28.4 ms |
| Console, Bastok Mines (estimate) | CPU 19 ms, GPU 14 ms | CPU 28 ms, GPU 27 ms |
| Console, Bastok Markets at 60 fps | CPU 2.5 ms, GPU 5 ms | CPU 5 ms, GPU 10 ms |

The Bastok Mines row takes the logged pose (8.5 ms), world (8.7 ms) and
top (1.7 ms) without the names' cost, and doubles the world and the
GPU. Open zones and quiet towns fit at 60 fps. Busy towns fit only at
about 30 fps, and then with a shorter draw distance. So the prototype
stays behind the slider.

In Azahar's side-by-side mode with the slider full, our character is
about 1 pixel apart between the eyes, someone 5 units further 6 pixels,
and the far mountains 10 pixels. It has not been seen on the console's
screen yet.

## Cutscene fades and marks

A schedule's command has, at +4, how long after its start the next one
starts, and at +6 its own length. Kinds 0x0F, 0x51 and 0x72 fade the
picture over their length to the colour at +8, where 0x80 is the picture
as it is, 0 black and 0xFF white. File 200 holds the events' common
fades: `fai1` and `fai2` fade in, `fao1` and `fao2` fade out to black,
`fdil` fades to white. Others end a cutscene, such as `s2a9`, whose
camera runs 420 ticks with a fade to black over its last 60.

`tools/cutscenes3ds.py` writes them in `cut<n>.bin` from `XC3T0002`,
schedules of fades alone too. The viewer reads all three versions. A
schedule of fades alone leaves the camera's path playing. A fade is
drawn over the world, under the HUD's windows, as a black or white veil
by the channels' mean. When an event ends with the picture faded, it
comes back over half a second.

A camera key's fourth float is its focal length. The client takes half
the screen's height as 192 (FFXiMain 0x10015490), so the shot's field of
view is 2 atan(192 / it): 57.5 degrees at the usual 350, against the
viewer's own 55.
`XC3T0003` keeps it, and the viewer narrows the view to it while the
path plays.

A script starts a camera schedule with 0x45, waits for it with 0x55
and ends it with 0x52, each naming it at +11. A fade and a camera
schedule often start in the same frame, so the viewer takes them as a
queue. 0x55 waits until the viewer says the schedule's paths have
played, or that it has none.

Actors are put on their marks by the opcodes atom0s's XiEvents notes
describe: 0x36 and 0x37 place the script's actor (with a heading for
0x37), 0xBA places a given actor, and 0x1F, 0x31 and 0x5A walk the
script's actor to a place. 0x7A mode 2 makes another actor the script's,
and mode 3 gives it back. A place's numbers are thousandths of a unit,
x, z, then height, and a heading is 4096 a turn. The viewer keeps each
actor there while the event runs, since the server's updates would move
it back, and puts it back where it was when the event ends. Our own
character is not moved, since its place goes to the server every frame.
Each mark is logged (`mark <id> at x y z`).

Our own character goes to its marks too, as the PC client puts it
there, and back where it stood when the event ends.

## Event timing and other actors' scripts

The client gives each actor its own interpreter, with 16 entries, each
at a priority (255 free, lower first). Every tick it runs each actor's
most urgent entry until that yields. The viewer runs the event's own
script as before, and keeps a "side" for each other actor the script
starts one on (four at most), with that actor's block, its words and
its 16 entries, run after it each frame.

- 0x1C waits the ticks its operand gives (60 a second), and 0x6F 16:
  each yields every frame until they have passed.
- 0x27 starts the entry at the index at +6 of the actor at +2's event
  list, at the priority at +1. 0x28 does the same. 0x29 starts it and
  waits until it ends. 0x2A waits while that actor has an entry as
  urgent as its +1 set.
- A side's entry that ends (0x00, 0x21, or 0x1B with nothing to return
  to) frees its place, not the event.

On LandSandBoat, `!cs 242` in Port Bastok plays Ensetsu and Kaede's
scene: Kaede's own entries walk her to her father and away again, the
five camera schedules (`s021` to `s025`) play one after another as the
script waits on each, and the shots match the PC client's. Kaede is a
child (see Children).

## Children

An NPC's Look's race 29 to 31 is a child's body. The client keeps them
in the races' own tables: its race files' table goes on past the eight
races (29: 30696, 30: 29912, 31: 30304), and a list of pointers into
the gear groups (0x1035d380 in build 30251227_0, a pointer a race)
gives races 29 to 36 rows 8 to 15, after the eight races'. Races 32 to
36 are chocobos', which no NPC on LandSandBoat wears. A child's file
has a skeleton of 68 bones and only the idle, the walk and the run.

`tools/xifiles.py` calls the children bodies 9 to 11, which index the
tables as a race does. `tools/gear3ds.py` makes their race files
(`race/9.xr` to `race/11.xr`, from those three motions), their gear's
pieces (1,152, 7 MB) and `tables.bin` version `XT3T0002` with all
eleven bodies; the viewer reads both versions. 115 of LandSandBoat's
NPCs are children.

## Actions in events

0x66 plays an action on a character of a player race: the value at +1
names its files, the actor is at +3, and +11 names a scheduler in
them. As FFXiMain reads them (0x100d1f70), the files are the same for
every race: under 70, 32712 + the value, its third layer in 32852 + it
(or 32782 + it for some characters); then 61241, 87825 and 102239 for
the next three blocks of 70. A scheduler plays its motions one after
another (`tlk0` plays `ta1`, then `ta2`). 0x2C plays another action
from the files loaded before; 0x53 waits while the actor plays it.

`tools/eventmotions3ds.py` joins each scheduler's motions into one, for
each race's skeleton, in `race/<race>.xv` (about 40 MB a race). The
viewer reads one when it first plays, as it reads the extra motions.
Ensetsu's six actions in event 242 play.

0x5B plays an action the same way on any NPC, from files by value
(32104 + it under 512, then 49135, 56345, 59739 and 66339; FFXiMain
0x100b50e0), made for the NPC's own skeleton: its model's, or its
body's (a race's or a child's). The game's files do not say what an NPC
looks like; the server does. So `tools/eventactions3ds.py` reads
LandSandBoat's `npc_list.sql` for each actor's look, walks every zone's
scripts for the 0x5B they play, and makes each for its skeleton:
13,469 actions in `evactions.pak` (390 MB, about 6 minutes). It needs
the server's own `npc_list.sql`: an old checkout of LandSandBoat has
far fewer NPCs (4,740 against 31,402). `setup_3ds.py` takes it from
the LandSandBoat archive it downloads.

The viewer keeps the pack's index (20 bytes an action) and the last 24
actions read. Kaede's `ikr0` and `ikr1` in event 242 play.

## Actors hidden for an event

0x22 sets the event's own NPC's hide flag for the event (bit 17 of its
render flags) from its +1, and 0x4E another actor's (at +2). 0x6C fades
the actor at +1 to the alpha at +5 over the ticks at +7, waiting while
it does. The viewer hides or shows each one, and undoes them all when
the event ends. It has no see-through characters, so a fade shows its
actor at the start and hides it at the end when it fades to nothing.
An actor an event shows is drawn while it runs, though the server's
updates hide it.

LandSandBoat sends no NPC whose status is 6 ("cutscene only") unless
its own scripts ask: Port Bastok's event 231 shows Cornelia, whom
`!cs 231` alone never spawns.

An actor's emote in an event is opcode 0x63 (the script's own actor,
the emote a word at +1) or 0x6E (the actor at +1, the emote at +5): the
emote's number is the low byte, its parameter the high one, and the
viewer plays its motion as a chat emote's. Port Bastok's events 249,
347, 351 and 378 use them.

Text an event asks for (a password, a partner's name) is opcode 0x71,
as XiEvents notes it: mode 0 opens the system keyboard (15 letters),
mode 1 waits for it and sends what was typed (0x060, even nothing), and
mode 2 waits for the server's answer (0x052). Lower Jeuno's event 199
asks this way. `tools/replay/staticserver.py`'s `!cs <event>` starts
one and answers the text with a 0x05D.

## Fishing

Fish, in the command menu when we target ourselves with a fishing rod
worn (its skill, 48, from `equip.bin`), casts, as `/fish` does in a
macro's line or typed: 0x01A action 0x0E, and our status goes to 56.
The PC offers it only facing water. The viewer asks the collision mesh:
`tools/collision3ds.py` keeps each triangle's surface kind (the flags'
bits 4 to 7, as `XC3C0002`), and kind 9 is water. As the client does
(FFXiMain 0x10180090), a cast looks 4 units ahead and 1 over our feet
for water below, with nothing between, and says "You cannot fish
here." when there is none. Run `collision3ds.py` again for the new
`.col` files. As the PC client does, the viewer waits 13 seconds,
LandSandBoat's longest wait for a bite, then asks whether anything bit
(0x110 mode 2). A fish comes as 0x115, and the fight is `fish.c`'s, with
the numbers XiPackets gives for the PC's game:

- the fish's stamina changes by 0x115's regen less 128 a frame (60 a
  second), up to where it began;
- an arrow comes every 5 to 10 seconds, and must be met with the D-pad's
  left or right within 10 times 2 to 2 x arrow delay + 1 frames. A hit
  takes off the arrow's damage, a miss or a wrong press gives back its
  regen. A golden arrow, by the fish's intuition, doubles the one and
  quarters the other;
- the time limit is 0x115's in seconds; 10 seconds before it ends,
  mode 5 says so.

A reels in: mode 3 with the stamina left in percent, which LandSandBoat
takes as a catch at 4 or less. B lets go (200), and the time running out
fails (300). The outcome is our status, 58 to 62, which plays its motion;
4 seconds later mode 4 lets us go. The fight shows over the top screen:
the stamina, the time left, the arrow (gold when golden), and "A: reel
in" once it can be.

The static server casts, hooks a fish of 2000 stamina for 60 seconds,
and answers the reel-in as LandSandBoat does.

## The Palborough Mines lift

The pack's lifts rest at their node's height in the zone file, and go as
far as LandSandBoat's doors are apart. That holds in Port Bastok and
Pso'Xja, where the node is 2 units under its door. In Palborough Mines
(zone 143) the node is at 0.85, and the collision mesh has a floor there
in the shaft, so the lift rests at the right height. But its doors
(-14.194 and -36.407) are 22.2 apart, and the landing at the top is the
collision mesh's large floor at -32.0 beside the shaft, 32.85 up. The
doors' trip would stop it 10.6 units short. `tools/zone3ds.py` now takes
a lift's trip from `LIFTS` where it is given, -32.85 for this one.

Zone 143's pack is not on the card yet. Fort Ghelsba (141) and Davoi
(149) are also off by about 1.2 units from the 2-unit rule and want the
same check when their missions come.

## Old 3DS

Not feasible as the viewer stands. An Old 3DS runs its ARM11 at 268 MHz
instead of 804, without the New 3DS's L2 cache, so the CPU work is about
three to four times slower. Bastok Mines' CPU frame of about 19 ms would
be 60 to 75 ms, under 15 fps, before the network and posing stalls. The
viewer also asks for a 20 MB heap and 40 MB of linear memory, which with
its 12 MB of code is more than the 64 MB an Old 3DS normally gives an
application.

A version for it would need its own limits: a much shorter draw
distance, far characters as markers rather than models, fewer motions,
and smaller zone packs. That is a separate project, after the New 3DS
runs well in towns.

## Emotes, fishing, synthesis and smoother motion

**The race's other motions.** Each race keeps more motions in the files
after its first one, from 2984 on. Packed they come to 2 to 3 MB a
race, too much for the heap, so `tools/gear3ds.py` writes them to
`race/<race>.xe` with an index. The console reads one motion when it
first plays (35 to 110 KB), keeps up to 1 MB of them, and poses them
from their tracks without expanding them. Without `.xe` files the
viewer works as before, with no emotes.

**Which motion is which, from the PC client.** The client plays a
motion through a scheduler, a chunk (type 7) of the same file that
names the motions it plays. Its emote table (at 0x10359890 in
`FFXiMain.dll`) gives each emote a number n: the scheduler `em0<n%8>`
in file 2984 + n/8 after the race's first. So:
- Files 2984 to 2988 are the standing emotes. Some share a motion:
  /amazed and /huh play `why`, /doubt plays `pok`, /sulk `sig`, and
  /psych `gut`. /smile, /slap, /stare, /muted, /doze, /grin and plain
  /dance play nothing at all.
- `xe0` to `xe6` (2992) are a few emotes played sitting on the ground
  (/sit), and `ce0` to `ce6` (3013) the same in a chair: /laugh, /cry,
  /no, /yes, /wave, /goodbye, /clap and /huh. Neither is fishing or
  synthesis.
- `ye0` to `ye6` (2993) are /hurray, chosen by the main weapon.
- A job emote is file 3001 + (job - 1) / 2, scheduler `em00` for an
  odd job and `em01` for an even one. Its schedulers call others, which
  play one motion or a few in turn. `gear3ds.py` follows them and joins
  each job's motions into one, `j01` to `j22`. RDM's (`mw1`, `mw2`)
  are in the race's first file. PLD, SAM, DRG, PUP, DNC and SCH play
  only effects, so they have no motion.

**Emotes.** The server sends emotes as 0x05A (who, at whom, LSB's
`xi.emote` number, a parameter, the mode), to us as well when we send
one (0x05D). The viewer plays the motion, says a line in the log and
logs `emote /<name> from ... played`. Sitting (status 47) or in a chair
(63 to 83), only the seated emotes play. For the seven that play
nothing on the PC, a small motion stands in so others see something
(`emote.c`'s `g_stand_in`). The main menu's Emotes page lists them; A
sends one at the target.

**Fishing.** The client plays the rod file's schedulers `fsh0` to
`fsh9` by status (its table at 0x1032b498). The rod files are 38604 and
every 96 after it, one for each skeleton; they hold the motions `fh0`
to `fhd`. Casting (6, 50, 56) plays `fh0`, then `fh1` while waiting.
The fight (38, 51, 57) holds `fhb`, and 52 and 53 hold `fhc` and `fhd`.
The catch (39, 58) plays `fh3`, then `fh4`; the rod breaking (40, 59)
`fh5`, then `fha`; the line (41, 60) `fh6`, a monster (42, 61) `fh7`
and giving up (43, 62) `fh9`, each then `fh4`.

The rod is its own model, separate from the gear: the rod item's model
in the rod files for the race's skeleton (`tools/mounts3ds.py` puts them
in `mounts.pak` from id 0x400, 32 to a skeleton). It plays the angler's
motion, synced to its frame. The cast holds its last frame up to 1.5
seconds while the wait (`fh1`, a race's extra motion) is still being
read, and the rod keeps the wanted motion's pose meanwhile, so it
neither drops away nor casts twice. The end (`fh4`, `fha`) plays once
and stays on its last frame until the status changes.

**Synthesis.** The character plays the race's `res0` (`rx0`, then
`rx1` held) at its start and `res2` (`rx2`) at its end, whatever the
result. The result only picks the crystal's effect and sound (`ednn`,
`edmm` or `edxx` in file 0x1330 plus the effect's number).

**Easing and cancels.** A character used to snap from one motion to
the next. It now eases out of the last over 0.2 s (0.08 s into a blow,
a hit or dying), weighed by a smoothstep. Walking or running off cuts
short anything played once but an attack or dying, and a hit ends an
emote even for a player, who has no hit motion.

**Walking between updates.** Other characters moved at their speed to
each place the server gave and stopped there until the next one came,
which looked choppy. `walk.c` draws each a little in the past, between
the last places given. The delay follows how far apart its updates
come: it takes a longer gap at once and comes down slowly, and it moves
at most 0.3 s a second, so a character slows a little and never steps
back. On the PC, with updates every 0.15 to 0.7 s at 4 units a second,
2 of 254 frames stood still and none jumped. Below 60% of its normal
speed a character walks, and the walk or run plays at the rate its
feet match: a run covers its speed base a second, a walk 37.5% of that
(measured from the feet of the race motions).

**Characters made off the frame.** The log showed `net: entities` up to
1.7 s, which is making a character as it comes into view: reading its
pieces from `gear.pak` or its model from `model.pak` on the main thread
while the sound and effect readers kept the card busy. The battle
motions' reader thread now does those reads too. The main thread asks
and goes on; a character shows once all its pieces are read, and one
whose Look changes keeps its old look until then.

**The test loop.** `!motions` on the static server plays every status,
action, synthesis ending, fishing stage and emote in turn on a player
called Actor beside us, 4 s apart, each named in the chat, then walks
it round a circle with uneven updates. `!motions me` plays them on our
own character, `from <step>` starts later, `race <n>` picks Actor's
race, and `!emote <n> [me]` sends one.

Checked on the PC: the net code against the static server (every step
of the loop arrived, and our own emote came back). Not yet checked on
the console or in Azahar.

## Signing in: profiles

The title screen lists the sign-in profiles, each a name, a server and
the character it enters with. They are kept in
`sdmc:/3ds/xinet/profiles.txt`, a line each:
`label|server|character|version|loader|set`. The first profile's name and
password are in `account.bin`, the others' in `account<k>.bin`.

- A signs in with the lit profile and opens its menu: Characters,
  Create character and Delete a character. On an XI: Forever Offline
  server it also has Squad and Hardcore character (see "XI: Forever
  Offline" below).
- On Characters, A enters with the lit character. Y makes it the
  profile's own, so the next sign-in shows it first.
- Create character has a row for each choice: the name (A types it),
  race, face and hair, size, job and nation. Left and Right change a
  row. "Create this character" asks the server, as the PC's lobby does,
  then lists the characters again. The server's refusals, such as a
  name in use, show on the top screen.
- Delete a character lists the characters. A twice deletes the lit one.
- Y on a profile types its client version, loader and data set in.
  Left empty, the versions are `net.txt`'s and the set is the main one.
- X twice forgets a profile.
- New profile asks for a name and a server; Play offline shows the
  zone pack without a server. START quits.
- Scan QR code turns on the outer camera. A sign-in code, such as the
  one the XI: Forever Offline server window shows, becomes a new profile
  with its sign-in, and the 3DS signs in at once. B cancels. The code
  is `XI3DS2|label|server|version|loader|set|name|password` (the older
  `XI3DS1` has no set).

The sign-in pages take PlayOnline's colours and layout, as the PC's
pages before the game do: a deep blue, a lighter title bar, thin light
frames, a blue bar on the lit row, and the keys along the foot. They are
drawn with the viewer's own fills, from no PlayOnline file. The pages in
the game keep the game's own windows.

The pages about a character show it on the top screen, beside the logo,
in the game's idle motion:

- Characters: the lit character, in the gear the lobby lists.
- Create character: the race, face and hair chosen, redrawn as they
  change. Size is not shown.
- Squad: the lit mate, and a mate's own page, by its race and face. A
  mate has no gear to show, so it wears the race's plain clothes.
- Visit a world: the character about to travel, waving now and then.

The camera keeps each race about the same size, clear of the words. The
character's pieces stay read after the title, so the zone draws it at
once.

### Data sets: two game builds on one card

Each server numbers its NPCs' dialogue for one version of the game, so
the 3DS data must come from that version. A card can hold the data of
two or more versions. The main set is in `sdmc:/3ds/xinet/`. Each other
set keeps only the files that differ from it, in
`sdmc:/3ds/xinet/sets/<name>/`, with `files.txt` listing them. Zone packs
are shared.

A profile names its set. Signing in with it opens that set's models,
menus, text and zone files, and keeps the main set's for the rest. The
3DS remembers the last set in `set.txt` and opens it at the next start.
Profiles, sign-ins, settings, notes and photos are shared by every set.

To make a set, build the main set first, then run the setup again with
the other game folder and a name:

```
py -3.12 tools/setup_3ds.py --game "<other game folder>" --set xifo
    --server <address> --version <client version> --loader <loader>
```

In the setup window, type the name in **Data set**. The set builds into
`build/3ds/sets/<name>/xinet`. Only its files that differ from the main
set go on the card, about 4.8 GB for a November 2026 game over a
December 2025 one. With `--server`, the card's profile for that server
names the set, or a profile is added for it. Leave the name empty to
build the main set.

## Config

Config's first page lists its sections. A opens one, and B goes back.
The settings are kept in `sdmc:/3ds/xinet/xizone.cfg`.

- **Display:** draw distance, character distance, characters first, far
  model detail, frame rate, characters shown, and the map.
- **Names:** the size of the names over heads, and for players, our
  party, NPCs, monsters and our own: shown, shown on the target only, or
  hidden (`name_size=`, `names_<group>=`).
- **Controls:** swap L/R with ZL/ZR (`swap_shoulders=`); invert the
  C-stick's camera left and right or up and down (`invert_x=`,
  `invert_y=`); the battle camera (`battle_camera=`: Off, Pulls back, which
  eases back while we fight, or Game, which turns behind us to face the
  foe as the PC client does); the keyboard. With the swap on, the hints
  and the crossbar name the swapped keys.
- **Sound:** music and effects volume.
- **Log:** the log style, each Main log channel, and the debug log.
- **Other:** how long NPCs' and players' lines over the world stay
  before they move on by themselves (`npc_text=`, `player_text=`: 2 to 12
  seconds, or 0 to wait for A), the Wayfinder and the performance test.
  A question always waits for its answer.

Lines said near us or to us show over the world when an NPC says them:
say, tell and emote. Forever Offline's bots and squad mates are NPCs to
the client, so their party and linkshell lines stay in the log.

## Photo mode

Photo Mode in the Main Menu frees the camera, with no HUD, names or
cursor on the top screen. Our character stands still.

- The circle pad moves the camera, the C-stick turns it, and L and R
  take it down and up. It stays within 20 units of us, out of walls and
  above the ground.
- A saves the top screen in `sdmc:/3ds/xinet/photos/` as a BMP named by
  the date and time, and each eye's with 3D on.
- X picks an emote, sent as the Emotes page sends it.
- Y hides the bottom screen's text. START leaves.

## XI: Forever Offline

[XI: Forever Offline](https://github.com/Hurami89/xi-forever-offline) runs
a 75-era server (a fork of Phoenix, itself a fork of LandSandBoat) on the
player's own Windows PC. The 3DS signs in to it over the home network.

**On the PC:**

1. Install XI: Forever Offline and play once on the PC, so the server
   and the account exist. The 3DS makes characters itself, but not the
   first account (see "A friend's 3DS" below for more accounts).
2. In the launcher's CO-OP page, turn co-op on and host in "Same network
   (LAN / Wi-Fi)". This gives the world the PC's LAN address, so the 3DS
   can reach the zone servers. It also lets the server through Windows
   Firewall for the local network. Note the address it shows, such as
   `192.168.1.20`.
3. Press PLAY. The map server takes a minute or two to load before
   anyone can enter.

The launcher starts the server only with the game. To run the server
alone, press PLAY once so the launcher writes its settings, close the
game, then run:

```
py -3.12 tools/forever_offline_server.py
py -3.12 tools/forever_offline_server.py --cli --lan
```

With no arguments it opens a window instead. Start gives the zones the
PC's LAN address and starts the server. Once the world is ready, the
window shows a QR code for the 3DS's Scan QR code: the address, the
client and loader versions, and the launcher's account name and
password. The code holds the password as plain text, so show it only to
your own 3DS; Hide code covers it. The window needs `pip install qrcode`.
Stop, or closing the window, stops the server and puts the zones'
address back.

Both also start the Forever Offline service (below).

`--cli` keeps it in the console. It starts MariaDB, the five servers and
the auction house simulator as PLAY does, and stops them when Enter is
pressed. `--lan` gives the zones
the PC's LAN address while it runs, in place of co-op hosting, and puts
the old address back when it stops. `--kit` names the XI: Forever Offline
folder if it isn't `D:\Games\XI Forever Offline`.

Without co-op, the world gives out `127.0.0.1`. The 3DS then signs in
and lists the characters, but can't enter the zone.

**On the 3DS:** Scan QR code on the title screen, pointed at the
window's code, does all of this. Start the server with `--set <name>`
when its game data is a data set (see "Data sets" above), so the code
names it. By hand:

1. New profile: any name, and the PC's address as the server.
2. Y on the profile: client version `30261102_0`, loader `3.0.0`, and
   the data set's name if the data is one.
   - The server refuses older clients with "The game's data has been
     updated."
   - A profile left at loader 2.0.0 moves to 3.0 by itself.
3. Sign in with the launcher's account name and password.

**The game data:** make the 3DS data from the game folder the launcher
plays. The launcher's `config.json` names it (`ffxi_client_dir`). That
folder must be:

- **The current retail game**, from September 2026 on. The launcher asks
  for the same. The server numbers each zone's dialogue lines for this
  version.
- **With Phoenix's Era-DATs in it.** The launcher copies them in. They
  replace the dialogue of the zones the 75 era changes.

An older game signs in and fights well, but most zones' dialogue is off.
Checked on 2026-12-08 with a December 2025 game, against the server's
`IDs.lua` line numbers:

- The 26 zones whose dialogue the Era-DATs replace matched.
- The other zones kept the old game's files. There the server's lines
  fell 4 to 6 lines later than the old files have them, as the 2026
  updates added lines. Port Bastok's "Obtained:" is line 6391 in the old
  file, and the server sends 6395, the old file's "Lost key item".

So NPCs, shops, rewards and digging can show a neighbouring line.

With the November 2026 game and the Era-DATs (the same day), 7,393 of
the server's lines matched in 292 zones. The exceptions:

- Temenos and Apollyon: about six lines each, where the server's own
  numbers are off. The PC game reads the same files, so it shows the
  same lines.
- The Residential Areas: two login campaign lines, in zones without a
  dialogue file.

```
py -3.12 tools/setup_3ds.py --game "<ffxi_client_dir>" --server <PC address>
    --version 30261102_0 --loader 3.0.0
```

`--server`, `--version` and `--loader` go into `net.txt`. On a card
with no profiles yet, the first profile takes them. Data made from the
same folder before the launcher installed the Era-DATs is out of date:
run it again with `--redo-data`.

To keep another server's data on the same card, such as CatsEyeXI's
December 2025 game, make this one a data set: add `--set xifo` to the
command above. The profile for the PC's address then plays with it.

The kit's theme can play on the 3DS's sign-in pages. Add
`--theme "<kit>/assets/press/default.mp3"` to the command, and
`--ffmpeg <ffmpeg.exe>` when ffmpeg is not on PATH.
`tools/theme3ds.py` decodes the song and writes it in the game's own
music format, as music 900 in the set (`music/900.bgw`, about 9 MB). It
starts once a profile's sign-in finds the Forever Offline service, and
the zone's own music takes over in the game. The song is made again
only when the MP3 is newer. Like the game's data, it stays on this PC
and the card.

### The builder, for players without the launcher

`XI3DS-Builder.exe`, on each 3DS release, is one file to download. Put it
in a folder with about 25 GB free and run it:

1. It fetches the newest 3DS source release and checks it against the
   release's `SHA256SUMS.txt`.
2. It unpacks it into `xi3ds\` beside itself.
3. It opens the setup window (`platforms\3ds\setup-3ds.bat`), which
   installs Python 3.12 when it is missing.

Run it again for a newer release: it fetches only when there is one, and
what was built stays. It is not signed, so Windows SmartScreen asks once
("More info", then "Run anyway").

`tools/build_3ds_builder.py` compiles it from
`platforms/3ds/builder/builder.cs` with the C# compiler that comes with
Windows. `tools/release_3ds_src.py <tag> --with build/3ds/XI3DS-Builder.exe`
attaches it and lists it in `SHA256SUMS.txt`.

### From the kit, and over Wi-Fi

`--kit <Forever Offline folder>` fills in the rest of the command from
the kit:

- the game folder (`ffxi_client_dir`)
- the client version, from the server's `settings/login.lua`
- the loader `3.0.0`. The 3DS takes the server's own number when it
  wants another.
- the PC's LAN address as the server
- the kit's song as the theme

When the main set was made from another game build, the kit's data
goes in set `xifo`. The card's `profiles.txt` gets a profile named
"XI Forever Offline" for the PC's address.

```
py -3.12 tools/setup_3ds.py --kit "D:\Games\XI Forever Offline" --sd E:\
```

`--sd` can be any folder, not only the card. On the same drive as
`build\3ds` the folder gets hard links, so the 20 GB are not kept twice.
`tools/card3ds.py` then puts that folder on the 3DS:

```
py -3.12 tools/card3ds.py drives
py -3.12 tools/card3ds.py send <folder> --to E:\
py -3.12 tools/card3ds.py send <folder> --ftp 192.168.1.30
```

`--ftp` sends to an FTP server on the 3DS, such as ftpd: start it, and
give the address it shows (port 5000 unless you add another). Both keep a
list of what they sent in `3ds/xinet/card.json`:

- the next run sends only what changed;
- a stopped send carries on;
- a file the folder lost is deleted from the card.

The folder's `profiles.txt` is merged into the card's. Profiles made on
the 3DS stay, and the kit's profile takes the folder's versions and
set.

`card3ds.py send <folder> --to <folder> --link` is for an emulator's
card on the same drive, such as Azahar's: the files are hard links, so
nothing is copied. The files right in `3ds/xinet/` are copied all the
same, since the app writes there. The Forever Offline launcher's 3DS
page uses it for Play in Azahar, which downloads Azahar into the kit,
runs it portable (its settings and card in `azahar/user/`) and starts
the app. The app's sound needs `3ds/dspfirm.cdc`, which only a real 3DS
can dump, but Azahar's usual sound emulation (HLE) never runs it, so the
launcher puts a small stand-in on Azahar's card. Azahar set to LLE sound
needs the real file.

`--json`, on both tools, prints one JSON object a line in place of text,
for a launcher: steps, notes, progress, and a last `done` or `error`
event. The top of each tool lists the events. `setup_3ds.py --check
--json` lists what this PC lacks without building anything.

The service answers `hello` with the oldest 3DS app it serves (`min`).
When a kit's service is newer than the app, the 3DS still signs in and
plays, without the Forever Offline pages. Its title page says the menus
need a newer 3DS app.

### The Forever Offline pages

`tools/forever_offline_menu.py` gives the 3DS what the kit's launcher
and its in-game menu add-on give the PC. The server script starts it on
port 54290 of the address the 3DS signs in to, under the kit's own
Python, and imports the kit's own modules at run time. If the port is
taken, the world runs without it.

- It answers only with an account's own name and password, and only
  about that account's characters.
- It changes nothing about a character that is signed in, as the
  launcher warns.

After a sign-in, the 3DS asks the service for one second. When it
answers, the profile's menu gains its entries, and the Main Menu gains
a second page, Forever Offline. Other servers never see these.

**At sign-in:**

- **Squad**: pick a character, then its mates. A on a mate opens its
  main and support jobs, role and mode (saved together), its look (race
  and face, set once, as the launcher allows), Rename, and Delete (A
  twice). New squad mate takes a name, a job and a level.
- **Hardcore character**: the mode (Iron, Steel, Silver or Randomized),
  the name, and for Randomized whether a fall is for good. Begin asks
  twice for Steel and Silver. Randomized makes the character with a
  rolled look, and the 3DS signs in again so it is listed. The other
  modes mark a character made with Create character. Below are the
  account's Hardcore characters, their levels, and how long they
  lasted.
- **GM level**: Left and Right set how many of the server's `!` commands
  a character may use, from Off to 5. Only the account the launcher
  plays with may do this, and only for its own characters while they are
  logged out. A friend's account is refused, so nobody can make
  themselves a GM on another player's world. Off also ends GM mode and
  hiding. The row is missing when the kit's own service is too old to
  know the request.

The offline profiles have the same setting for the save on the card:
SELECT on the profile, then "GM level" under the character.

**In game**, L and R turn the Main Menu to its Forever Offline page, as
does its "Forever Offline" button. The page's buttons are Squad, Camp,
Help and Co-op, and each can go on a tab like any other. B on their
pages goes back to it. Squad and Camp send the server's own chat
commands, as the kit's menu add-on does, one
a second. The server's `squadpanel:` answers fill the pages and stay out
of the log.

- **Squad**: each mate with its jobs and levels, and whether it is out.
  Call all, Dismiss all, Give an item (from our bags to the squad),
  Auto-equip on or off, and Refresh. A on a mate: Call or Dismiss, role,
  mode, main and support job, the gear it wears, Equip an item by name,
  Take all gear off, and Gear lock for every slot.
- **Camp**: what the camp is doing, Set camp here, Start, Pause or
  Resume, Off, who pulls (us or a mate), the pull range, rest between
  pulls, and what to pull.
- **Help**: the server's `!help` topics, each on a page of its own.

Answers that are sentences, such as the gear a mate wears or what an
Equip did, show on a page of their own, since the log is behind the
menu.

### Visiting another world

The launcher's co-op sends a character to a friend's world, or to an
open world such as The Hub, and brings it back. The 3DS has no world of its own: its characters live in the
PC's world, so the service does the launcher's part with the kit's own
code. It also looks in on each visit every 20 seconds, as the launcher
does, and keeps a fresh copy of the character.

**Visit a world**, in the profile's menu:

- **World**: Left and Right pick a friend's world the kit keeps (one
  visited before, from the 3DS or the launcher), an open world, or a
  code. A types an invite code (`XIFO1-...`, a short code, or an open
  world's `XIFO2-` link), and Y scans it as a QR code. The 3DS sees
  only the worlds' names, since their codes hold the worlds' secrets.
- The open worlds are the launcher's OPEN WORLDS: The Hub first, then
  the worlds listed on the project's website. Each shows how many are
  there, or that it is not taking visitors. The service asks them every
  minute, so the list is ready when the page opens.
- **Character** and **Travel**. Travel waits up to a minute for the
  friend's world. An open world may ask for a visiting name or its
  password. Then the 3DS makes a profile, "<character> @ <world>", with
  the sign-in the friend's world gave, and signs in to it.
- The page lists the account's visits. A signs in to the visit's world
  again, X comes home, and Y twice takes the character back without the
  friend's world, when the kit allows it (the world has been out of
  reach for a day, or it never arrived). Coming home forgets the
  visit's profile and lists the character at home again.

Log out at the friend's world before coming home: its server keeps a
character that is signed in.

A visit's profile keeps the key of the friend's server, as the
launcher's `--fingerprint` does. A server with another key is refused
before the password is sent.

A visit's profile also keeps its home world's address (the last field
of `profiles.txt`). Squad mates travel with the character, and the
friend's world runs the same server, so the in-game Forever Offline
page (Squad, Camp, Help) and the theme work there: they use the
server's own `!squad` commands. Co-op needs the home's service, so on
a visit it says to come home first, and the profile's menu has no
Forever Offline entries. A profile made before this has no home: A on
the visit in Visit a world makes it again.

The friend's world must be one the 3DS can reach: on the same network,
or at an address the friend opens. The 3DS has no Tailscale.

#### Playing a visit with the PC off

A visit's profile signs in to the friend's world, or The Hub, without
the home PC. The character is safe there. While it is away, that world
holds the only live copy, and the home world keeps its own copy locked
until it comes home. The title screen says so after signing in.

Once the PC is on again, the service looks in on the visit at once and
keeps a fresh copy. Coming home needs the PC on, with the world
started and the 3DS's service running. There are two ways:

- **Come home** in the visit's own profile menu, in place of Squad. It
  asks the home PC's service first and says so when the PC is not
  answering. Then the service brings the character back, the visit's
  profile is forgotten, and the 3DS signs in at home. It needs the home
  profile on the card, signed in to once.
- X on the visit in the home profile's Visit a world.

Come home from the visit's profile:

```
3DS (on "<char> @ The Hub")      home PC's service (54290)      The Hub
---------------------------      -------------------------      -------
A on Come home
| the home profile on the card
| (its server = this one's home)
|   none: "This visit's home profile is not on this 3DS."
|-- hello ----------------------> answers?
|   no answer: "Your PC isn't answering: turn it on and press
|   PLAY." The trip stays as it is.
|-- visits (home sign-in) ------> this account's trips
|   the one with this profile's guest login
|   none: "Your PC has no visit for this profile."
|-- visit_home -----------------> come_home --- go_home ------> last copy
|                                 merged at home <-------------
|                                 folder on: <name>.xichar saved,
|                                 <name>.away.json removed
|   things held there: "A again: without them"
|<- ok -------------------------
the visit's profile forgotten, signed in at home:
"<name> is home."
```

In the game, the Forever Offline page's Co-op says to log out and use
Come home on the title menu.

With the launcher's character folder on (its CO-OP page, "play on
another PC"), the service also:

- saves the character to the folder as soon as it comes home, as the
  launcher's own sync would when the world stops;
- leaves a `<name>.away.json` in the folder while it is away. The other
  PCs' launchers then say, on PLAY and on their 3DS page, that the
  character is on a trip from another PC, so nobody plays a stale copy.

The PC's launcher does the same on PLAY with "Let the 3DS play on this
world" on. With that switch off, the launcher does none of this.

### Hosting friends

The Forever Offline page's **Co-op** button hosts friends from the 3DS.
The service runs the kit's own host on port 54100, as the launcher's
CO-OP page does. Only the account the launcher plays with can host.

- The first time, host once from the launcher's CO-OP page. That backs
  the world up and lets the server through Windows Firewall, which asks
  on the PC. Until then the page says so.
- The server must run with `--lan`, so friends have an address to reach.
- **Hosting**: A turns it on or off. Turning it off sends each visitor
  who is out of the game home. Visitors still playing go home when they
  log out, and the page shows "Closing" until then.
- **Invite**: A shows the invite code as a QR code, with the short code
  under it. Y shows both codes as text, to type in. A friend's 3DS reads
  the QR code with Y in Visit a world. The short code (`ABCDEF-234-GHJ`)
  is what the launcher shows: the service asks the Hub for one when
  hosting starts, renews it, and takes it off the Hub when hosting
  stops. The Hub keeps the long code sealed with the short one, and
  cannot open it. With no Hub, only the long code shows.
- **Join a world**: A types an invite code, Y scans one. The character
  logs out, the sign-in menu signs in again, and Visit a world opens
  with the code and the character that played, on Travel.
- Below are the visitors: playing, away, or going home. A twice kicks
  one that is playing. Y refreshes the page.

### A friend's 3DS

The server window's **New account** makes an account with the Name and
Password fields, with the kit's own setup code. The window's QR code
then signs in to it. On the friend's 3DS, Scan QR code makes the
profile, and Create character makes the first character.

**What works** (Azahar, 2026-12-08, on a December 2025 game):

- Sign-in, zone-in, and walking in towns and the field.
- Targeting, the command menu, and attacking.
- The server's chat commands. Type `!help`, `!squad new`, `!squad call`
  and the rest on the soft keyboard. The answers come back in the log.
- Squad mates appear and speak in party chat, and have party cards on
  the bottom screen. The server's member packet (0x0DD) is only as long
  as the member's name needs, which the 3DS once read as too short.

**What doesn't:**

- The project's other Ashita add-ons don't exist on the 3DS: the
  Gambits editor, Tetra Master, Crystal Boy and the rest. Their chat
  commands still work when typed. The Forever Offline pages cover the
  squad, camp, gear and help, but not all of the menu add-on.
- With a game older than the server's, the dialogue of most zones (see
  above). At zone-in in Port Bastok the log showed "Lost key item: ?."
  in place of the server's "Obtained:".
- Not yet tried on a console.

## The auction house and the search server

An auction house counter opens with the zone's 0x04C. Its lists come
from the search server (LandSandBoat's xi_search, TCP port 54002).

- **Lists.** The categories are LandSandBoat's item_basic `aH` numbers,
  in the game's own tree. A category's items, with how many are on sale
  singly and as stacks, and an item's last sales come from the search
  server (`net/xinet_search.c`). Each request has a connection of its
  own, as the server drops idle ones. Its packets are sealed with
  Blowfish and MD5, as the PC client's are.
- **Bidding.** A, on an item, asks for a bid; Y switches between one
  and a stack. The client sends 0x04E command 0x0E. LandSandBoat sells
  the cheapest listing at or under the bid, and charges the bid itself,
  as retail does. A refusal says why: 0xC5 for no sale that cheap or
  too little gil, 0xE5 for full bags or a rare item already held.
- **Selling.** Pick an item from the bags and type a price. The client
  asks the fee first (0x04), then puts it up (0x0B) once A confirms.
  A stack must be a full one. The server refuses (197) for the fee,
  a part stack or seven sales already up.
- **Our sales.** The sales window (0x05) lists the seven slots; A takes
  one back (0x0C).
- **/sea.** A type 3 request: a byte count at 0x10, then bit-packed
  fields from 0x11, each a 5-bit kind, a sort bit, a bit that it is set
  and its value (a name in 7-bit letters, a zone in 10 bits). The answer
  (0x80) has each player as a size byte and bit-packed fields: name,
  zone, nation, jobs, levels, race, rank, flags (0x4000 anonymous), id,
  comment and languages. The zero bits that pad a player to a byte read
  as another name field, so a name that would run past its player ends
  it.

`tools/replay/menutest.py` serves all of this on the static server
(`!menu auction`), search server included, with made-up items. Fed the
client's messages as `xinet_zone.c` builds them, it answered opening,
the fee, selling, a bid taken, a bid too low and taking a sale back,
each read back at the offsets the client reads.

## Custom menus

A server script can open a menu of its own without an event
(LandSandBoat's `customMenu`). It comes as a chat line, 0x017, whose
sender is `_CUSTOM_MENU`; the line holds the title and the options. The
viewer shows it as a list page. A choice, or B to cancel, is answered
with a tell back to that sender, as the PC addon does. `!menu custom`
on the static server opens a test one.

## Pin and Guide

A quest or mission's walkthrough can be pinned (Pin on its page). The
pins show on the top screen: the name, how far along it is, and the
next step on up to two lines.

Over the Main tab's log is a row of buttons: L3 (heal, or lock the
target) at the left, R3 (the view from our eyes) at the right, and,
while something is pinned, Pin and Guide between them. Pin hides or
shows the pins. Guide opens the first pin's walkthrough at its next
step. R3 hides while the flick keys are open, as they cover it.

**Short steps.** Many steps are too long for the pin's two lines. For
each of those, `tools/chronicle3ds.py` writes a short form to
`chronicle_short.bin`, found by a hash of the full step. It rewrites
common wordings in turn ("Speak to" becomes "Talk to", "a cutscene"
becomes "CS", "Northern" becomes "N."), drops remarks in brackets but
keeps map squares such as (G-8), then keeps the first sentence. Only
if that still does not fit is the step cut at a word, with "...". The
fit is measured with the console's own font widths. The walkthrough
page keeps the full text. `--short-only` makes the file again from
already built `chronicle.bin` and `chronicle_steps.bin`.

## Survival guides

A survival guide's event (8500) shows its travel list on the bottom
screen: every guide we have been to, by zone.

- SELECT changes the view: all, favourites, or by region. X marks a
  guide as a favourite.
- A on a guide asks how to pay: 1,000 gil or 50 tabs (200 gil or 10
  tabs with Rhapsody in White, nothing when travel is free). A fare we
  cannot pay is greyed. Y pays in tabs at once.
- A free trip goes at once, with no question.
- B leaves the guide.

## The map: the list and the D-pad

The Map tab shows the game's map of the zone, our arrow pointing the
way we face, and the others as dots.

- **Maps** opens the list of maps we may look at. First come the maps
  of this area, then each region (LandSandBoat's regions, from
  `zone_region()` in `homepoint.c`). A region opens to its zones' maps,
  with a row back to the groups.
- **The D-pad** moves the map. With the list open, up and down choose a
  row, A picks it and B goes back, then closes the list.
- **Recenter** follows us again.
- A menu opened over the Map tab takes its place, and the map comes
  back when it closes.

## The Emote tab

The Emote tab opens the Emotes page with the tabs still under it. A
sends the lit emote at the target, or alone with none. B, or another
tab, closes it. The same page is in the Main Menu.

## The Main tab's top rows

With a party, the top of the Main tab shows its cards. Without one it
shows our HP, MP and TP as bars with their numbers, in the cards'
colours. Under them is the target's name, its HP bar and how far it is
(gold when targeted, red when fought). With no target, it shows the
zone and Vana'diel's day and time, the day in its element's colour.
When we are dead it says how to go home.

A member's card takes their HP, MP and TP from 0x0DF, which the server
sends for each member as it changes, and their jobs from 0x0DD and
0x0DF. 0x0C8 lists who is in the party: a player it leaves out has
left, and their card goes. It doesn't always list trusts, so they stay
until it lists no one. The Party page lists the members with their
jobs, the leader in gold.

On the static server, `!hp <k> <hp>` sends member k's 0x0DF and
`!leave <k>` a 0x0C8 without them. The config's `mog` and `mog_exit`
start the session in a Mog House, and its `job_info` fills each job's
level (`job_lev2`, from +0x48 by job) as LandSandBoat does.

## Main log channels

The Config page has a row for each kind of line: say, shout, yell,
tell, party, linkshell, emotes, battle and system. A or left and right
shows or hides it in the Main tab's log. Every line still goes to the
Chat tab. Shouts, yells and linkshell lines start hidden, as before.
The choice is saved in `xizone.cfg` (`log_<kind>=0` or `1`).

Battle lines are the ones `battle()` and the battle messages (0x029,
0x02D) say. Chat lines take the kind the server gives them. Lines said
by events, menus and the viewer itself are system lines.

## Tab slots

The tab row along the foot has five slots. Main is always the first.
Each other slot holds a Main Menu menu (Map, Emotes, Config, Items,
Synthesis...) or the Chat tab. They start as Map, Chat, Emote and
Config.

To change one, hold a button in the Main Menu for half a second, or
press Y on it. A chooser shows the four slots: touch one, or pick it
with left, right and A. B or Cancel leaves it as it was. The slots are
saved in `xizone.cfg` (`tab_slot1` to `tab_slot4`).

A slot opens its menu the way the Main Menu does. Config and Emote
keep the tabs under them; other menus go back to the Main Menu on B.

## Messages the viewer reads now, and those it skips

From the logs' "not read" lines, named from LandSandBoat's
`src/map/packets`:

| Message | What it is | Done |
|---|---|---|
| 0x02D | battle message 2: experience, level ups, skillchains | said as 0x029's are |
| 0x04F | equipment cleared, before it is sent again | our worn list cleared |
| 0x070 | another player's synthesis result | "X synthesized a Y." |
| 0x0D2 | an item found, into the treasure pool | "You find a Y on Z.", and the item in the pool's slot |
| 0x0D3 | the pool's lots and its outcome | the game's standard messages 17 (a lot), 18 (obtains), 164 (lost) and 208 (no room); a pass, which has none, "X passes on the Y." |
| 0x115 | a fish on the line: its stamina, regen, how often it moves, an arrow's damage, delay and regen, the time limit, sense and intuition | the fight (`fish.c`) |
| 0x105, 0x106 | a bazaar's items, one a message (slot, item, count, price), and a purchase's answer (0 bought, 1 not, 2 sold out) | the bazaar page; "You buy it." and the like |
| 0x0C9 | a player checked: mode 1 their jobs and linkshell, mode 3 their gear, 8 items a message | a page of their jobs, linkshell and each slot's item |
| 0x033, 0x05D | an event begun with four strings and eight numbers (0x033), and an update with nine numbers and four strings (0x05D) | the strings named by a line's code 0x1C k; the event goes on as 0x032's |
| 0x027 | a line of the zone's dialogue naming someone: speaker, line (top bit: no speaker), four numbers, the name at +0x20 | said as 0x036's, the name for the line's name codes |
| 0x075 | a battlefield's extra, by its flags (+0x24): a countdown (its start on Vana'diel's clock +8, length +0x0C, warning +0x10), six progress bars (+0x28, when the mode is 0xFFFF), a fence (middle, radius, how far it shows, blue or red) | the time left at the top, red after the warning; the bars at the top left; the fence a ring of dots on the ground. The scoreboard (mode 0x1000) and help text skipped |
| 0x068 | our pet: its index, HP and MP percent, TP and name | a window left of ours |
| 0x08D | job points, 64 a message: each one's number (its job times 32 and its place), level and next cost | Status → Job Points |
| 0x057 | the zone's weather changes: its start and number | its icon and name after the time |
| 0x10A | a sale from our bazaar: how many, the item, who bought it | "Zorba bought Fire Crystal x1." |
| 0x020's price | an inventory item's price in our bazaar | the Bazaar page |
| 0x082 to 0x086 | a guild shop: open, closed or a holiday (0x086), what it sells (0x083) and buys (0x085), and a purchase's or sale's answer (0x082, 0x084) | the shop page as the guild's; "You bought 3 Fire Crystal." |
| 0x0CC | the linkshell's message: its text, who set it, and whether it was loaded or newly set; or a refusal | to the log in the linkshell's colour; "You cannot change the linkshell message." |
| 0x0F4 to 0x0F6 | widescan: each find's index, level, kind and place from us (0x0F4) between a start and an end (0x0F6); the tracked one's place (0x0F5) | the Widescan page and the tracking line |
| 0x04B | the delivery box's answers: opened, its slots (Work), what is new (Check), one brought in (Recv) or a delivered one cleared (Confirm), taken (Accept, Get), returned (Reject), set and sent (Set, Send), called back (Cancel), closed | both boxes, from the Moogle's menu |
| 0x0F9 | a Raise (1) or a Tractor (2) offered while we are dead | "Accept revival?" or "Accept Tractor?" (the game's own words, file 54); A sends 0x01A 0x0D or 0x13 with 0, B with 1 |
| 0x05B | an entity put somewhere by the server: a script's `setPos`, a monster's draw-in | we or the entity moved there, as 0x065 moves us; modes 2, 8 and 9 move nothing, 10 only turns |
| 0x0CA | a checked player's bazaar message | the message, and if they have a bazaar |
| 0x008 | the zones we have been to | skipped: no menu uses it |
| 0x041, 0x042 | the blacklist, 12 a message (an id and a name each), and a change's answer (added, taken off, refused) | the Blacklist page; their chat hidden |
| 0x009, 0x053 | a standard message by number, from file 7031 (`sysmes.bin`): 0x009 with a text of keys (`Para0` to `Para3`, `string2`, `string3`, `CasUniqueNo`, `TarUniqueNo`), 0x053 with two numbers | said in the log, as 0x029's are |
| 0x058 | the answer to /assist | skipped: the viewer finds the target itself |
| 0x067 | a character's or a trust's extra data (level sync, mounts, trust master, the Mog House 2F open at +0x27) | the 2F flag, for the door's Change floors; the rest skipped |
| 0x076 | party members' status effects | a targeted member's icons, over the target window |
| 0x063 kind 9 | when each of our effects ends (Vana'diel's timestamp times 60, kept to 32 bits) | an effect's last minute counts down over its icon |
| 0x08C | our merits: each one's number, its next upgrade's cost and its count, a whole list in several messages or one after a change | Status → Merits, a page a category |
| 0x0AE | mounts owned: a bit each, mount n named by key item 3072 + n | the Mounts list |
| 0x02F | a chocobo digs: the digger's id at +4 | its dig motion (see Mounts) |
| 0x0B4 | the client's settings | skipped: the viewer has its own |
| 0x0C8 | who is in the party and the alliance, each with their party's number | players it leaves out are dropped; each member's party kept |
| 0x0E0 | the linkshell equipped | skipped: its name and colour are not shown |
| 0x1A2 | CatsEyeXI's Party Finder: its action at +4 (see Party Finder) | the listings, acks, join requests and their answers |

The treasure pool is on the Party page, under Seek Party and Leave
Party: each item with how many, then our lot (grey once lotted or
passed) or the best lot and whose. A lots (0x041) and Y passes
(0x042), as the PC's `/lot` and `/pass`. The PC keeps the pool in a
window of its own, not in its menus. On the static server, `!drop
<item> [count]` fills a slot, and a lot wins it 5 s later.

### Party Finder

CatsEyeXI's Party Finder is the Party page's second row. It speaks the
server's own 0x1A2, as CatsEyeXI's `partyfinder` add-on does for the PC
(MIT, github.com/CatsAndBoats/cexi-addons). The 3DS sends nothing
until the page opens. Then it asks for the list, three times 6 s apart,
and a server that never answers "has no Party Finder". LandSandBoat
logs each ask as an unhandled packet and goes on.

- **Show**: Left and Right pick the category: All, EXP, Mission, BCNM,
  Mentor or Venture.
- **Register...**: looking for a group (LFG) or for members (LFM, for a
  party leader), the category, the role, and for LFM whether requests
  are accepted at once and the lowest level. A types a comment. Once
  listed, the row withdraws the listing instead.
- **The listings**: each player or group, LFG or LFM, with job, level
  and party size. A asks to join a group, or invites a player (by id,
  so in any zone). Y says the listing's role and comment. When a group's
  leader accepts, its party invite is taken without a prompt, as the
  add-on does.
- A join request to our listing comes as a prompt: A accepts and the
  server invites them, B declines.

Duty Roulette, Mission Help, ready checks and Ventures are not on the
3DS yet. On the static server the page has two listings, and `!pfask
<name>` asks to join ours.

## The Wayfinder

The Wayfinder shows the way to the first pin's next step. Under the pin
on the top screen a line says the first leg to take, how far and which
way ("Way: to Mhaura, 118' SE"). The Map tab draws the legs in our zone
as a dotted line, with a square where each ends. Config's Wayfinder row
turns it off, or picks the fastest way or the cheapest in gil.

**Where a step leads.** `tools/wayfinder3ds.py` reads each step's text
and finds, in order, an NPC it names in the zone (from LandSandBoat's
`data/zones/<zone>/npcs.yaml`), a map square it gives, or the zone
alone. The zone is the one the step names, else the last one an earlier
step named, else where the entry starts. Of 6,514 steps, 2,682 lead to
an NPC, 643 to a map square, 3,037 to a zone only and 152 to no place.
A quest not begun yet shows the way to its first step.

**The route.** The places are every zone line (from LandSandBoat's
`zone.yaml`: where it is, the zone it leads to and where it puts us),
every home point crystal and every survival guide, and us and the
target. Within a zone we walk from any place to any other: a straight
line made 1.4 times longer, at 5 units a second. A zone line adds 10 s,
a warp 15 s. A crystal or guide is used only if we have been to it and
can pay: the crystals' fees as `homepoint.c` reckons them, 1,000 gil a
guide. Which we have been to is noted each time a crystal's or guide's
menu opens, kept per character in `way_<character>.bin`. The cheapest
mode counts each gil as 10 s, the fastest as a thousandth of one. The
route is the cheapest by Dijkstra's algorithm. It is made again when the
step, our zone or the mode changes, and every 2 s.

**Airships and ferries.** Port Jeuno's airships to the three nations'
ports need the airship pass, Kazham's the airship pass for Kazham;
each ride is 200 gil. The Selbina–Mhaura ferry is 100 gil, a ticket
bought at the dock. The tool's `TRANSPORTS` table holds them, from
LandSandBoat's zone scripts: the docks are the departure doors' and
ticket NPCs' places. A trip counts 4 minutes by airship and 10 by ferry
with the wait. The pin's line says "airship to" or "ferry to". Mhaura's
ferry to Aht Urhgan Whitegate also needs the boarding permit;
Whitegate's to Nashmau is 100 gil. The Manaclipper stays within Bibiki
Bay, so it links no zones and is left out.

**Waypoints.** Adoulin's waypoints with a menu come from
`scripts/globals/waypoint.lua`. Their event (5000 to 5008, from an NPC
named Waypoint) says which are unlocked (numbers 1 and 3 to 6, a bit
each by the waypoint's offset) and our kinetic units (number 0's high
half). Both are kept with the crystals and guides in
`way_<character>.bin`. A trip costs what the script charges: 1 or 15
units between the cities' waypoints, 2 or 50 to a field's, the less
within one zone. A field's waypoint is reached only from the two
Adoulins'. Lower Jeuno's waypoint is always there and goes to the
Adoulins only (15 units). The warp runes take us one way, for 100
units, from any waypoint to their town (San d'Oria, Bastok, Windurst,
Selbina, Mhaura, Kazham, Rabao, Norg, Tavnazia, Whitegate's Wajaom
Woodlands, Nashmau's Caedarva Mire), each when we hold its rune key
item. Each hop is checked against the units we have, not what is left
after the hops before it.

**Teleports.** The White Mage's six Teleport spells (Holla, Dem, Mea,
Yhoat, Altep, Vahzl) go from wherever we stand to their crag, at the
place LandSandBoat's `scripts/globals/teleports.lua` gives. The tool's
`TELEPORTS` table names each spell, as `spells.bin` has it, and its gate
crystal key item. One is used when we know the spell, our job or
support job learns it at our level or below (`spellinfo.bin`), our
most MP covers it, and we hold the gate crystal. A cast counts 30 s with
the zoning. The pin's line says "Way: cast Teleport-Holla, to La
Theine Plateau". A Teleport someone else casts on us is not counted.

LandSandBoat has no airship to Adoulin: Lower Jeuno's waypoint is the
way there.

A way.bin of an older version (`XW3W0001` to `XW3W0003`) still reads,
without what it lacks.

**Made by the setup.** The setup window's Wayfinder option
(`tools/setup_3ds.py --wayfinder`) downloads LandSandBoat's archive
once, keeps only the zone and script files `wayfinder3ds.py` reads
(about 4,000 files, 12 MB, in `build/3ds/lsb/server`), and makes
`way.bin` and `places.bin`. Without the quest guides, `way.bin` has the
routes but no step's place. It also downloads LandSandBoat's navmeshes
once (360 MB) and makes the walk grids below.

**Along the ground.** The first leg, the one walked now, follows the
ground. `tools/walkgrid3ds.py` reads LandSandBoat's navmeshes
(xiNavmeshes, Detour's polygons of where a character can walk) and lays
a grid of 2-unit squares over each zone, `walk/<zone>.wg` (296 zones,
30 MB). Each square has its floors, so a bridge and the road under it
are two, and each floor has its height and which of the eight floors
round it one can walk to. Two floors are joined only when the straight
line between them stays on the navmesh, so a path does not cross a
cliff or a wall. Parts of the mesh that join nothing and hold no NPC or
zone line, such as cliff tops, are left out.

`waygrid.c` finds the path by A* on a thread of its own, on the New
3DS's third core, so that no frame waits. A step beside an edge or up a
steep slope costs more, so the path keeps to open ground and takes a
narrow way only when the way round is much longer. It is then pulled
straight where the straight line costs no more. The map draws it, and
the pin's line gives its length and the way to its first turn. Until
the path is found, and in a zone with no grid, the leg is straight. The
legs after it stay straight until we are in their zone.

A grid of the older version (`XW3G0001`) still reads. It has no heights,
so its paths may cross cliffs: run the setup again for new ones.

Not yet: chocobos, Warp, and the Recall spells. On the PC
the route from Port Jeuno to Monberaux in Upper Jeuno went through
Lower Jeuno's zone lines; with every crystal known and 10,000 gil,
Upper Jeuno to Southern San d'Oria warped for 500 gil, and in the
cheapest mode it walked. Port Jeuno to Port Bastok took the airship
with the pass and 200 gil, and walked without the pass or with 100 gil;
Selbina to Mhaura took the ferry with 500 gil and walked with none.
Bastok Mines to La Theine Plateau and to Xarcabard took one Teleport
with the spell and the gate crystal; with neither, or without the
crystal, it went by zone lines and the airship.

## What the viewer lacks as a full client

An audit of 2026-12-06, at 2f57a85 with that day's uncommitted work.
It compares the messages `net/xinet_zone.c` reads and sends with
LandSandBoat's `src/map/packets/s2c/` and `c2s/` and atom0s's XiPackets,
and the viewer's menus with the PC client's.

### Measuring a session

Each message type the server sends is counted from the sign-in
(`counts[]` in `struct xi_zone`). The log writes the counts at each zone
change, at a lost connection and at the end, a line of them at a time:
`counts: 00D:812 00E:3410 053:2* ...`. A star marks a type no reader
took. The first of each such type in a zone is also logged as before,
with "not read".

Fourteen logs from 2026-12-02 to 12-06 (towns, fights, the Mog House,
zone changes, on CatsEyeXI) already show these types arriving unread:
0x008, 0x038, 0x041, 0x053, 0x057, 0x058, 0x067, 0x076, 0x08C, 0x0AE,
0x0B4, 0x0C8, 0x0D3, 0x0E0 and CatsEyeXI's 0x1A2. The "Seen" column
below is from them. A session with the counts will say how often each
comes.

### Messages read only in part

| Message | What the viewer skips | Cost |
|---|---|---|
| 0x00A login | the weather, the sub-map | cosmetic |
| 0x00D player | Flags1 to Flags6: anonymous, away, LFG, bazaar, GM, linkshell colour, costume, the target fought (BtTargetID), the pet's index | information lost: no bazaar or LFG marks, no costumes, no target-of-target |
| 0x00E NPC, monster | the TargetOffFlag and name flags, the target fought, SubKind 2 (doors) and 5 to 7 | cosmetic: untargetable NPCs can be targeted, some objects are not drawn |
| 0x01F, 0x020 item | the item's state (worn, in a bazaar, locked) and its extra data (augments, charges, a signature) | information lost |
| 0x028 action | the results past the 32nd of one action | none: an area spell reaches 18 at most |
| 0x063 misc | kinds 3, 4 (Monstrosity), 6 (home points) and 7 (Unity) | information lost |
| 0x0DF HP, MP, TP | the Monstrosity fields | none |

0x063 kinds 2 (merits) and 5 (job points) were taken from the type's
high byte, always 0, so the Status page showed none. They are read from
the 16-bit type at +4.

### Messages not read

"Can't" is something the player cannot do. "Lost" is information the
player does not get.

| Message | What it is | Seen | Cost |
|---|---|---|---|
| 0x005 | the client's packet rate | | none |
| 0x006 | a request for the client's collision | | none |
| 0x008 | the zones we have been to | yes | none |
| 0x012, 0x013 | GM | | none |
| 0x026 | an item's sub-container | | none |
| 0x031 | a recipe's skills, for guild support | | lost |
| 0x038 | an entity's scheduler run by name (LandSandBoat's GP_SERV_COMMAND_SCHEDULOR): "kesu" fades it out, read since 2026-12-08 and the entity hidden; the others (casting, "hitl", scripts' own) not | yes | cosmetic |
| 0x039, 0x03A | a zone's or a spell's animation | | cosmetic |
| 0x03B | a formatted message from the DAT files | | lost |
| 0x041, 0x042 | the blacklist | yes | yes |
| 0x043 | (LandSandBoat never sends it) | | none |
| 0x044 | BLU spells set, the automaton, Monstrosity | | can't set them |
| 0x047, 0x049 | /translate and /itemsearch answers | | can't |
| 0x048 | linkshell concierge | | can't |
| 0x04B | the delivery box | | yes |
| 0x04D | the server's message of the day, fishing rankings | | lost |
| 0x057 | the weather | yes | named, not drawn in the world |
| 0x058 | /assist's answer | yes | none: the viewer finds the target |
| 0x059 | world pass | | can't |
| 0x060 | the music's volume | | cosmetic |
| 0x067 | a character's extra data (level sync, mount) | yes | lost: our 2F flag is read, the rest not |
| 0x069, 0x073, 0x074 | chocobo racing | | can't |
| 0x071 | Campaign and Colonization | | lost |
| 0x077 | which NPCs a script shows to us | | cosmetic: such NPCs show wrongly |
| 0x078, 0x079 | alliance votes | | can't |
| 0x082 to 0x086 | guild shops | | yes |
| 0x08C, 0x08D | merit categories, job points per job | yes | yes |
| 0x08E, 0x08F | trust ascension | | can't |
| 0x096, 0x097 | another's Mog House | | can't |
| 0x0A0 | the party's places on the map | | lost |
| 0x0AB | (unknown) | | none |
| 0x0AD | Moblin Maze Mongers | | can't |
| 0x0AE | mounts owned | yes | yes |
| 0x0B4 | the client's settings | yes | none |
| 0x0B5 to 0x0B7 | GM calls | | none |
| 0x0BF | battlefield registration (Dynamis and others) | | can't |
| 0x0CC | the linkshell's message | | yes |
| 0x0DE | an invite turned down | | lost |
| 0x0E0 | the linkshell worn | yes | lost: no linkshell name or colour |
| 0x0E1, 0x0E2 | the party's id, another party list | | none |
| 0x0E6 | Ballista | | none |
| 0x0F4 to 0x0F6 | widescan and tracking | | yes |
| 0x0FA | furniture placed | | none: 0x020 follows |
| 0x107 to 0x10A | our own bazaar: shoppers, sales | | sales said; shoppers coming and going lost |
| 0x10E | the sub-map we are in | | none |
| 0x116, 0x117 | equipment sets | | can't |
| 0x11A | job emotes and chairs owned | | lost |
| 0x11C | a lockstyle refused | | can't lockstyle |
| 0x11D | a request to join a party | | can't |
| 0x11E | another player's /jump | | cosmetic |
| 0x1A2 | CatsEyeXI's own, 8 bytes | yes | unknown |

### Requests the viewer does not make

The viewer sends 0x00A, 0x00C, 0x015, 0x016, 0x01A, 0x029, 0x032 to
0x034, 0x036, 0x037, 0x03A, 0x03D, 0x041, 0x042, 0x04D, 0x04E, 0x050,
0x051, 0x053, 0x059, 0x05A, 0x05B, 0x05C, 0x05D, 0x05E, 0x060, 0x061, 0x06E,
0x06F, 0x071, 0x074, 0x077, 0x083 to 0x085, 0x096, 0x0AA to 0x0AD,
0x0B5, 0x0B6, 0x0BE to 0x0C0, 0x0C4, 0x0CB, 0x0DC, 0x0DD, 0x0E1, 0x0E2, 0x0E7,
0x0E8, 0x0F2, 0x0F4 to 0x0F6, 0x0FA to 0x0FF, 0x100, 0x105, 0x106, 0x109 to 0x10B, 0x10C,
0x10D, 0x10E, 0x10F, 0x110, 0x115, 0x116 and 0x118. Of 0x01A's actions it sends Talk,
Attack, Magic, Disengage, Weapon skill, Job ability, Ranged attack, the
home point, Raise, Tractor, Mount, Dismount, Dig and SendResRdy.

Since 2026-12-08 it also sends 0x028 (Items: Right asks how many to throw
away, as the shop asks) and 0x0F1 (Status → Effects: A cancels an
effect, as a right-click on its icon on the PC; LandSandBoat keeps those
it flags NoCancel, such as Protect).

None of the others is one the server waits for, as it waited for
SendResRdy in the Mog House. LandSandBoat's handlers for 0x00D, 0x00F
and 0x011 do nothing, and 0x112 is not written yet. These are the ones a player misses:

| Request | What it does | Cost |
|---|---|---|
| 0x01A 0x11 | chocobo digging | can't |
| 0x01A 0x05, 0x0F | call for help, change target in a fight | can't |
| 0x03B | a sub-container | none |
| 0x03C | ask for the blacklist again | none: it comes at zone-in |
| 0x052 | ask the server to check a set's items | none |
| 0x058 | ask a recipe's skills | can't |
| 0x063 | dig | can't |
| 0x064 | mark key items seen | none |
| 0x070, 0x076, 0x078 | break up the party, ask for its list | can't break up |
| 0x0A0, 0x0A1 | alliance votes | can't |
| 0x0A2 | /random | can't |
| 0x0B7 | the assist channel | can't |
| 0x0C1, 0x0C5, 0x0C6 | trust ascension | can't |
| 0x0C3, 0x0C4 | make a linkshell or pearl, wear the second one | can't |
| 0x0D2 | ask for the party's places | can't show them |
| 0x0DE, 0x0E0 | set our bazaar and search messages | can't |
| 0x0E2 with rights, 0x0E4 | who may set the message | can't |
| 0x0EA, 0x113 | /sit, /sitchair | can't (emotes still play) |
| 0x102 | set BLU spells, the automaton | can't |
| 0x104 | leave another's bazaar | none |
| 0x11C | ask to join a party | can't |
| 0x11D | /jump | can't |

### Features

**Done** means it works as on the PC. **Partial** means part of it does.
How much it matters: **high** for something most players do every
session, **medium** for something regular, **low** for something rare.

| Area | State | Matters | Notes |
|---|---|---|---|
| Melee | done | high | attack and disengage; each hit of a round, spikes and counters |
| Weapon skills, job abilities | done | high | |
| Magic | done | high | |
| Ranged attacks | done | high | the target menu's Ranged Attack (with a ranged weapon or ammunition worn), and `/ra` in a macro or typed |
| Pets | done | medium | commands from the hotbar; the pet's name, HP and TP in a window by ours (0x068) |
| Trusts | done | high | |
| Status effects, recasts | done | high | our icons, their last minute, ability recasts; a targeted member's icons |
| Death | done | high | home point, Raise and Tractor |
| Party | done | high | invite, leave, kick, leader, seek; cards' HP from 0x0DF; jobs on the Party page |
| Alliance | partial | medium | the cards show our party; the others' members are on the Party page with their party and HP; a party's leader invites another party's from its target menu, and takes the party out with Leave Alliance. The top screen shows the other two parties as cards (name, HP and MP): the first on the left under the pins, the second under it when the two have 9 or fewer, else on the right under our status icons (the first row kept), its cards with no room there under the first; held hotbars draw over them. No breaking it up |
| Linkshells | partial | medium | chat; A on a linkshell or pearl in Items wears it, as the second when the first is worn (0x0E0 says which is where), or takes it off; its message shows at the start and with `/lsmes`, and `/lsmes text` sets it. Can't make one |
| Tells, say, shout, party chat | done | high | |
| Blacklist | done | low | `/blacklist` lists it (A takes one off), `/blacklist add` or `delete` a name, and a player's target menu offers Blacklist; what they say is not shown |
| Search (/sea) | done | medium | `/sea` lists who is in our zone, `/sea all` everyone, `/sea name` by a name's start, with zone and jobs; A begins a tell. No job, level or area filters |
| Trade with players and NPCs | done | high | |
| Bazaar | done | medium | a player's bazaar from the target menu: its items, A buys one. Main → Bazaar prices our own items (A a price, Y off), and B opens it; a sale is said in the log |
| Auction house | done | medium | |
| Delivery box | done | medium | the Moogle's menu opens it: A takes an item, SELECT returns it, Y goes to the send box, where A on an empty slot sends an item (how many, to whom) and A on one sent calls it back or takes it. The towns' post NPCs not checked |
| Shops | done | high | |
| Guild shops | done | medium | the shop page in the guild's way: Buy lists its stock and prices, Sell what it buys, how many more it takes and its price; closed and holiday said |
| Synthesis | done | medium | no guild support or recipe skills |
| Fishing | done | medium | Fish on ourselves with a rod, facing water, `/fish`, and the fight on the top screen; the rod drawn; others' fishing is drawn |
| Digging | partial | low | riding, our own target menu offers Dig (0x01A 0x11); what is found comes as the server's messages. The chocobo and its rider dig (0x02F, see Mounts) |
| Gardening, furniture | partial | low | installed furniture is drawn (ours, or the host's when visiting); Layout places, turns and puts away pieces; Gardening plants, feeds, examines, harvests, uproots and dries; skinned pieces missing |
| Mog House storage | done | high | Safe, Storage, Locker, wardrobes |
| Mog House 2F, another's Mog House | partial | low | the door goes up and down; a visit's menu (0xC2, the members' names), the host's furniture, and a visitor's limits; not tried on a server with visits |
| Job change | done | high | the Moogle's Change Jobs (0x100) |
| Equipment | done | high | |
| Equipment sets, lockstyle | done | medium | Equipment's Y: 20 sets kept on the card for each character; A wears one, Y keeps what is worn, SELECT locks the look to it, and the last row lets it go |
| Merits | done | medium | the points and categories show; A raises a merit and Y lowers it in a Mog House; A on Earn chooses experience or limit points |
| Job points | done | low | Status → Job Points: each job's points, then A on a job its job points with the game's names (jobpoints.bin from table 55694); A raises one in a Mog House (0x0BF) |
| Records of Eminence | done | medium | set and drop objectives; A claims one at its goal (0x10E) |
| Unity | done | low | Status → Unity: Unity Info (our Unity, results, evaluation, accolades, Unity chat on or off, kept and sent at each zone-in), both weeks' rankings, by the client's rules, and Unity Lists: our Unity's members online, a search whose second flags hold the Unity (bits 22 to 27, LandSandBoat's unityMask) |
| Currencies | done | low | read only, as on the PC |
| Mounts, chocobos | partial | medium | on ourselves the target menu offers Mount, a list of the mounts we know (0x0AE), or Dismount (0x01A 0x1A, 0x12); `/mount` and `/dismount` too. Riders are drawn on their mounts (see Mounts), placed and sized as the PC client does |
| Home points | done | high | travel and setting; Raise missing |
| Survival guides | done | medium | |
| Waypoints | done | medium | |
| Airships, ferries | done | medium | the Wayfinder routes by them. Riding works on LandSandBoat: Port Bastok's airship to Jeuno, checked in Azahar |
| Treasure pool | done | high | on the Party page: lot, pass, the best lot |
| Missions, quests | done | high | logs and walkthroughs |
| Key items | done | medium | |
| Events | partial | high | talk, choices, numbers and typed text; events with strings; the scripts' emotes on actors (0x63, 0x6E); waits and other actors' scripts (see Event timing); the actors' actions (0x66, 0x5B, 0x2C; see Actions in events) |
| Cutscenes | partial | medium | camera paths with their field of view, fades, marks (ours too), the actors' actions, and actors hidden or shown, at the script's pace; the schedules' sounds (0x0A, 0x57, 0x60: tools/cutscenes3ds.py), with those of the schedules they play; their effects not done |
| Weather | done | low | its element's icon and name after the time (0x00A at zone-in, 0x057); the sky, fog and light of the weather's own folder; its particles (rain, snow, dust, lightning, auroras) and the zone's water (see Weather and water). No water reflections, and the zones' own cloud domes are not drawn |
| Time, day | done | low | |
| Music | done | low | |
| Maps | done | high | no party places |
| Emotes | done | low | no job emotes owned list |
| Widescan, tracking | done | medium | Main → Widescan lists what is near, nearest first, with names from the zone's list; A tracks one, shown at the top. Not drawn on the map |
| /check | done | medium | a monster's strength; a player's jobs, linkshell and gear on a page (0x0C9) |
| System messages | done | high | 0x009, 0x027, 0x029, 0x02D and 0x053 |
| Battlefields (BCNM) | done | medium | entering by an orb (event 32000, area requests by 0x05C), checked on LandSandBoat; the countdown, progress bars and fence (0x075); no scoreboard |
| Logout | done | high | |

### Next to build

Every item on it is now done; see the tables above.

## Offline play

The app can hold a LandSandBoat server of its own and play with no other
machine. It is optional: `setup_3ds.py --offline`, or the box in the setup
window. The setup then fetches the server built from the release, links it
into the `.cia` and copies the server's folder to `sdmc:/3ds/xiserver`.

The server comes from the
[xi3ds-lsb](https://github.com/hasanzainul10/xi3ds-lsb) fork and is
GPL-3.0, so a `.cia` built with it is too. It needs a New 3DS. A `.cia`
with it has 8 MB less linear memory than one without, also when playing
online. **Play offline** shows on the sign-in page only when the server's
folder is on the card.
