# NDS client: the UI

The DS client (`platforms/nds`) shows its UI as text for now. This page
says how it is laid out, which buttons do what, and what a drawn UI, in
the game's own art as the 3DS client has, would need.

## Buttons

| Button | Does |
|---|---|
| D-pad | walks, the way the camera looks; moves a list's cursor while a list is open |
| A | talks to the NPC targeted, attacks the monster targeted, or stops |
| B | lets the target go, when let go of; goes back in a list |
| X | opens the menu, or shuts it |
| Y held, and the D-pad | turns the camera (left, right) and tilts it (up, down) |
| Y held, and L or R | brings the camera closer (L) or further (R) |
| B held, and up or down | brings the camera closer (up) or further (down) |
| L or R tapped | the next target, the nearest first |
| L or R held, and A, B, X or Y | uses a cross bar slot |
| SELECT | the next bottom-screen tab |
| START | logs out |
| touch | picks a list's row, and a second touch uses it; on the Log tab, opens the keyboard to chat |

## What there is

**Top screen.** The zone in 3D, seen by a camera behind us, the
characters standing in it, and the HUD over them (`source/hud.c`).

The camera (`source/map3d.c`) looks at our chest from 3 to 15 yalms
away, tilted 10 to 60 degrees down, and comes in when the zone's
collision is between it and us, as the game's does. It sees 30 yalms,
fading into the zone's fog from 24, in the colours of its sky at
Vana'diel's hour and weather. Options has "3D camera": Free leaves it
where it is turned, Follow swings it round behind us as we walk. A
compass in the top right corner points north. A zone with no 3D map
shows its 2D map instead, under the Camera option's Drift, Stay or
Centred.

- names over heads, in white as the game draws them, the target's with
  its HP bar. Options' "Names" rows choose, for players, party, NPCs,
  monsters and our own, whether a name is Shown, shown only for the
  Target, or Hidden (settings.txt's names_players and so on). Up to 8
  show, the target's and the nearest others'.
- the cast bar
- the newest three log lines, which fade after 8 seconds
- the cross bar's four slots under the cast bar while L or R is held:
  L's at the left, R's at the right

The HUD is text drawn by the CPU into 4-bit sprites in VRAM bank G
(16 KB, mapped after bank E as more sprite memory). Each piece is a box
of sprites, with a half see-through panel behind each sprite, but for
the names over heads, which have a dark edge instead. The HUD
takes OBJ palette 15 and OAM entries 32 to 125. Characters are at
sprite priority 1 and the HUD at 0. Its text comes from a copy of the
console's font in RAM, as the Map tab takes the font's VRAM.

**Bottom screen.** The libnds console, 32 x 24 characters
(`source/page.c`):

| Rows | Holds |
|---|---|
| 0 to 5 | us and our party: name, HP, MP and TP, with bars |
| 7 to 19 | the tab shown: a title, a rule, then 8 rows of a list |
| 21 and 22 | what the buttons do |
| 23 | the tabs: Log, Menu, Party, Map, Info |

The tabs:

- **Log.** The chat and battle log, wrapped and coloured by kind.
  While typing, the libnds keyboard takes the lower rows, and L and R
  change who hears it (say, shout, party, linkshell, tell). A line
  starting with `/` runs as a macro's line (`source/macro.c`).
- **Menu.** Magic, Abilities and Weapon Skills (their kinds, then what
  we know with MP and recasts), Items, Equipment (each slot, and what
  may be worn there) and Status. L or R held and a face button over a
  list's row puts it on the cross bar.
- **Party.** The party list.
- **Map.** The game's map of where we stand (`source/mapview.c`), our
  place a white dot with a short black line the way the camera looks. It
  takes the whole bottom screen as an 8-bit bitmap in banks H and I, so
  leaving it sets the console and the keyboard up again.
- **Info.** Frame rate, place, free memory and the connection.

Some things take the tab's rows while they last, whatever tab is shown:
an event's lines and choices (`source/dialog.c`), and the defeat page
with its Raise or Tractor question (`source/death.c`).

Lists use the 3DS client's `page.h` calls, so a page written for the
3DS works here with the same row builders. Colours are kept in the
console's palettes 1 to 15; palette 0 is the keyboard's. The lit row is
drawn from a second copy of the font, with its empty pixels lit.

## Memory

melonDS runs as a plain DS, with 4 MB. The sprite and gear caches fill
what is left, so `source/reserve.c` keeps 96 KB that an event's script
blocks and a game map's file are read into. Tables too large to keep
(item names, `equip.bin`) are read from the card a row at a time. A
DSi has 16 MB, and none of this is tight there.

## What a drawn UI needs

**Sprite memory on the top screen.** Icons (status effects, jobs, the
cross bar's items) and framed windows need more than bank G's 16 KB.
Either of these would make room:

- fewer character slots: each is 4 KB of bank E
- 4-bit sprites for characters in plain clothes, which halves their
  slots

**Background memory on the bottom screen.** The bottom screen has banks
H and I, 48 KB, and the Map tab already needs all of it. A drawn UI
needs a tiled layer for windows and a layer for text over it. Either of
these would free a bank for the sub engine:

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
