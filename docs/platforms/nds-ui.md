# NDS client: the UI

The DS client (`platforms/nds`) shows its UI as text for now. This page
says how it is laid out and what a drawn UI, in the game's own art as
the 3DS client has, would need.

## What there is

**Top screen.** The map, the characters, and the HUD over them
(`source/hud.c`):

- our name, with HP, MP and TP as numbers and bars
- the target's window: its name and HP bar
- the cast bar
- the newest three log lines, which fade after 8 seconds
- the cross bar's four slots, while L or R is held
- the target's name over its head

The HUD is text drawn by the CPU into 4-bit sprites in VRAM bank G
(16 KB, mapped after bank E as more sprite memory). Each piece is a box
of sprites. Behind each sprite is a half see-through panel. The HUD
takes OBJ palette 15 and OAM entries 32 to 125. Characters are at
sprite priority 1 and the HUD at 0.

**Bottom screen.** The libnds console, 32 x 24 characters
(`source/page.c`):

| Rows | Holds |
|---|---|
| 0 to 20 | the tab shown: a title, then 8 list rows of 2 lines each |
| 21 and 22 | what the buttons do |
| 23 | the tabs: Log, Menu, Party, Map, Info |

Lists use the 3DS client's `page.h` calls, so a page written for the
3DS works here with the same row builders. Colours are kept in the
console's 16 palettes. The lit row is drawn from a second copy of the
font, with its empty pixels lit.

## What a drawn UI needs

**Sprite memory on the top screen.** Icons (status effects, jobs, the
cross bar's items) and framed windows need more than bank G's 16 KB.
Either of these would make room:

- fewer character slots: each is 4 KB of bank E
- 4-bit sprites for characters in plain clothes, which halves their
  slots

**Background memory on the bottom screen.** The bottom screen has banks
H and I, 48 KB. A drawn UI needs a tiled layer for windows and a layer
for text over it. Either of these would free a bank for the sub engine:

- the map's layers made 512 x 256, or its roof layer 4-bit, so bank C
  can be the sub engine's
- character sprites sharing bank E with the HUD's icons

**Converters** that write DS tiles: 4-bit, with a palette each.

- `item_icons.bin` (11 MB on the 3DS, in 3DS tiles)
- `status_icons.bin`
- the job icons
- `ui.pak`'s window frames and its font

**A `ui.h` for the DS** with `ui.c`'s calls (`ui_fill`, `ui_frame`,
`ui_print`, `ui_image`). With that, `kb.c`, `strip.c` and `tabslots.c`
build as they are.
