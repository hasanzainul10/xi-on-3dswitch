# NDS client: the UI

The DS client (`platforms/nds`) follows the 3DS client's look: its
colours, framed windows from the game's art, party cards, a radar and a
keyboard of its own. This page says how it is laid out, which buttons do
what, and what is still missing.

## Buttons

| Button | Does |
|---|---|
| D-pad | walks, the way the camera looks; moves a list's cursor while a list is open |
| A | with no target, picks the nearest one ahead. On an NPC, a door or a home point, talks at once, or says it is too far away. On anything else, opens its command menu. A monster: Attack or Disengage, Magic, Abilities, Weapon Skills, Ranged Attack, Items, Check, and Switch Target first when we fight another. A player: Magic, Abilities, Items, Trade, Check, Tell, Invite, Bazaar. Us: Magic, Abilities, Items, Trust, Heal, Fish, Mount (or Dig and Dismount) |
| B | tapped, lets the target go, or goes back to the one we fight; it never stops a fight. Goes back in a list |
| X | the next friend to target: us first, then each party member |
| Y held, and the D-pad | turns the camera (left, right) and tilts it (up, down) |
| Y held, and L or R | brings the camera closer (L) or further (R) |
| B held, and left or right | the next target that way on the screen, going round at the ends. An autorun goes on, straight ahead |
| B held, and up or down | brings the camera closer (up) or further (down) |
| Y tapped twice | the Map tab; twice again on the map, back to the Log |
| L or R held, and the D-pad or A, B, X or Y | uses a cross bar slot. The buttons do nothing else meanwhile |
| SELECT | the next bottom-screen tab |
| START | opens the menu, or shuts it and goes back to the Log. To rest, use Heal: X, then A, or the Log tab's L3 with no target. L3 with a target locks on to it or lets the lock go, and Disengage lets it go too |
| touch | picks a list's row or a menu's square, and a second touch uses it; on the Log tab, opens the keyboard; on the Map tab, steps through its three sizes |

## What there is

```
TOP 256x192                          BOTTOM 256x192
+------------------------------+     +------------------------------+
|                              |     | [card 1 ][card 2 ][card 3 ] |
|          3D view             |     | [card 4 ][card 5 ][card 6 ] |
|                              |     |                              |
|                              |     |  Log / Menu / Party / Info,  |
| (radar)       [ L ]   [ R ]  |     |  in framed windows           |
|  15:06 (H-9)                 |     | [Log][Menu][Party][Map][Info]|
+------------------------------+     +------------------------------+
```

**Top screen.** The zone in 3D, seen by a camera behind us, the
characters standing in it, and the HUD over them (`source/hud.c`).

The camera (`source/map3d.c`) looks at our chest from 3 to 15 yalms
away, tilted 10 to 60 degrees down, and comes in when the zone's
collision is between it and us, as the game's does. It sees 30 yalms,
fading into the zone's fog from 24, in the colours of its sky at
Vana'diel's hour and weather. Config has "3D camera": Free leaves it
where it is turned, Follow swings it round behind us as we walk. A zone
with no 3D map shows its 2D map instead, under the Camera option's
Drift, Stay or Centred.

Weather falls without polygons (`source/weather.c`): rain and squalls
as grey streaks, snow and blizzards as flakes, dust, sand and wind as
grains blown sideways, up to 16 hardware sprites behind the HUD. Thunder
flashes the top screen white now and then. None indoors, in a Mog House,
while loading, or under a roof: every 16 frames a line goes 30 yalms up
from our head, and any collision it meets stops the weather. Config's "Weather" row turns it off (settings.txt's
weather). Offline, settings.txt's weather_offline= sets a weather number
to try. Tested in melonDS offline: rain, thunderstorm, blizzard at 60
fps. Not tested: the server's weather, the camera turning, a DSi.
log.txt has a "weather N" line each time the weather changes.

Night darkens the map through the blend registers, at no cost per
polygon (`map3d_night()`). The zone's sky file gives the game's world
tint for the hour, and its brightness sets how far the 3D layer fades to
black, up to 9 sixteenths at midnight. The sky and fog colours are drawn
brighter by as much, so they keep their own colours. Characters and the
HUD are sprites and keep theirs. Indoors there is none. Tested in
melonDS offline at 07:45 and 00:22 with the clock moved; not on a DSi.

- names over heads, in white as the game draws them, the target's with
  its HP bar. Config's "Names" rows choose, for players, party, NPCs,
  monsters and our own, whether a name is Shown, shown only for the
  Target, or Hidden (settings.txt's names_players and so on). Up to 8
  show, the target's and the nearest others'.
  On a 3D map they stand in the map over the character, so nearer things
  hide them. Letters are a size smaller from 9 yalms and two from 15.
  They darken with the map at night. A flat map has them as sprites over
  the picture, all one size.
- the cast bar
- the cross bar at the right of the foot, always: L's eight slots and
  R's, each side a D-pad diamond and a face button diamond. A slot has
  its kind's colour and two letters, dim when not ready. Holding L or R
  lights its side and lists its eight names above.
- the radar at the left foot (`source/radar.c`): north, east, south and
  west turning with the camera, and a dot for each one within 20 yalms
  (party purple, players blue, NPCs green, monsters red for the jobs
  that sense them). Under it, Vana'diel's time and the map square. In
  its top left corner, the weather's sign in its element's colour, and
  in the right too for the strong kind (squall, blizzard and the rest),
  as the game doubles it.
- the talk window, across the foot and over both: what an NPC or an
  event says, tells to and from us, and what came of a synthesis or a
  cast of the line. An event's line stays until A; a line said goes
  after 8 seconds. A only goes to an NPC's or an event's line: the rest
  leave it free for the target.
- the server's notices, other players' chat, Unity and the Assist
  Channels are only in the Log tab. The server sends some notices as a
  talk line from us, such as the Assist Channel's on zoning in; those
  are kept out of the talk window too.

The HUD is drawn by the CPU into 4-bit sprites. Each piece is a box of
sprites, redrawn only when what it shows changes. The HUD takes OBJ
palette 15, palette 14 for the window art, and OAM entries 32 to 125.
Characters are at sprite priority 1 and the HUD at 0. Its text comes
from a copy of the console's font in RAM, as the Map tab takes the
font's VRAM.

**Map tab.** The map shows 256, 512 or 1024 square (`source/mapview.c`).
Its file holds each size in tiles, so only what comes onto the screen is
read. `tools/gamemap_nds.py --hd` takes the larger maps from Remapster's
1024 pack (https://github.com/AkadenTK/remapster_maps, CC BY-SA 4.0). A
map it lacks is the game's own, doubled at the largest size. All 661 maps
take 511 MB, or 217 MB without the pack.

**Bottom screen.** The libnds console, 32 x 24 characters
(`source/page.c`), over a layer of framed boxes:

| Rows | Holds |
|---|---|
| 0 to 5 | us and our party: six cards, each a name, HP and MP, with a bar and a number. The menu takes these rows too |
| 7 to 19 | the tab shown, in a window; the menu has 0 to 20 |
| 21 and 22 | what the buttons do |
| 23 | the tabs: Log, Menu, Party, Map, Info |

The tabs:

- **Log.** The chat and battle log, wrapped and coloured by kind. A
  line typed that starts with `/` runs as a macro's line
  (`source/macro.c`).
- **Menu.** A grid of squares over the whole screen, in the order of the
  3DS client's Main Menu, with our jobs and levels in its title. The
  party's cards are not drawn while it shows, and its lists have 16 rows.
  Squares: Status, Equipment (each slot, and what may be worn there),
  Items, Magic, Abilities and Weapon Skills (their kinds, then what we
  know with MP and recasts), Party, Linkshell, Map, Quests, Missions, Key
  Items, Synthesis, Actions, Trade, Config, Bazaar, Records, Unity and
  More. Actions lists Attack, Disengage, Ranged Attack, Check, Fish,
  Target Me and the like, then the emotes; A does one. L or R held and a
  D-pad or face button over a list's row puts it on the cross bar, an
  action or emote as a one-line macro. TP shows in Status.
  More has Search, Fish, Photo Mode, Gallery, Log Out and, in our own Mog
  House, Delivery Box, Change Job and Visitors. Log Out asks first, then
  takes 30 seconds; walking stops it, and choosing it again leaves at
  once.
  Photo Mode (`source/photo.c`) hides the HUD; A saves the top screen in
  the card's `photos` folder as a BMP, and B leaves. Gallery
  (`source/gallery.c`) lists those pictures, the newest first, and shows
  the one at the cursor on the whole top screen. Both need a 3D map.
- **Party.** The party list. A touch on it opens the Party page.
- **Map.** The game's map of where we stand (`source/mapview.c`), at
  twice its size around us, or whole; a touch changes which. Our place
  is a white dot with a short black line the way the camera looks. It
  takes the whole bottom screen as an 8-bit bitmap in banks H and I, so
  leaving it sets the console up again.
- **Info.** Frame rate, place, free memory and the connection.

The keyboard (`source/keys.c`) takes the whole bottom screen: the 3DS
client's keys and two pages, the line typed above them. Touching the
line, or L or R, changes who hears it (say, shout, party, linkshell,
tell), and B closes it.

An event's choices and the defeat page with its Raise or Tractor
question (`source/death.c`) take the tab's rows while they last,
whatever tab is shown.

Lists use the 3DS client's `page.h` calls, so a page written for the
3DS works here with the same row builders.

## Logs and key items

`source/logs.c` has the 3DS client's log pages. Quests lists each area
with how many are under way and done, and Missions lists each story. A
on a row shows what the log says of that quest or mission, and Up and
Down scroll it. Key Items is one list.

The names and texts are in `logs/`, which `tools/quests3ds.py` writes,
and in `keyitems.bin`. A list's names are held until it is left, and a
text is read from the card a row at a time. The 3DS client's Chronicle
walkthrough is not on the DS.

## Bags and jobs

Right or Left on Items, or a touch on its title, opens the bags
(`source/bags.c`). Left and Right change the bag and Y has the server
sort it. A on an item offers the bags it may move to, with their free
slots, and "Throw away", which asks first and takes a count. Worn items
stay where they are. The Mog Safes, the Storage and the Mog Locker are
shown only in our own Mog House.

Change Job, in the Mog House, takes a main or a support job from those
we have.

## Party, search and linkshell

`source/group.c` has these pages, reached from More.

- **Party.** What can be done with the target (check, invite, trade),
  Seek Party, Leave Party, the members and the treasure pool. A on a
  member offers a tell, a check and, for the leader, making them leader
  or kicking them. A on a pool item casts lots or passes.
- **Check.** The target's jobs, linkshell and gear.
- **Search.** This zone, all zones or a name, from the server's search
  service. A on a result starts a tell.
- **Linkshell.** The message of the shell we wear, and Y sets it. A
  shell is put on or taken off with A in Items.

## Economy

Numbers (a count, a price) and names are typed on the keyboard
(`source/ask.c`). `source/market.c` has the delivery box and the bazaars.

- **Delivery Box**, in the Mog House. A takes a parcel out, X returns it
  to its sender, Y changes to the box we send from and B closes it. In
  that box A sends an item or takes a sent one back, and asks who for and
  how many. Y goes back to the received box.
- **Another player's bazaar.** Target them, open More's Party, and take
  "Bazaar of". A buys, Left and Right set the count, B ends.
- **Our bazaar**, More's Bazaar. A sets an item's price, Y takes it off
  and B opens the bazaar.
- **Auction house** (`source/auction.c`). Talk to its counter. Buy goes
  through the categories to an item, which shows what is on sale as
  singles and stacks and the last prices: A bids on one, Y on a stack.
  Sell lists an item (A one, Y a stack) and asks a price, then the fee.
  Sales status shows what we have up, and A takes one back. What sells
  comes to the delivery box.

## Fishing and crafting

**Fishing** (`source/fishing.c`). `/fish`, typed or in a macro, or More's
Fish casts the line. It needs a rod worn and water ahead. The fight is the
3DS client's `fish.c`. The top screen shows the time left, the fish's
stamina and the arrow to press.

| Button | Does |
|---|---|
| Left, Right | answers the arrow |
| A | reels in; pressed early it breaks the line |
| B | lets the fish go, or brings the line in while waiting for a bite |

**Synthesis** (`source/craft.c`), More's Synthesis, or A on a crystal in
Items. The first row starts it, the second changes the crystal, and the
rest are what can go in, up to eight. A adds one, Y takes one out and B
closes the page. The result shows on the top screen and in the Log.

## Records and Unity

`source/records.c` has the 3DS client's two pages.

**Records** (More's Records) goes from the categories to a sub-category to
an objective, with what is done of each, and the objectives we have set are
listed under Current. On an objective's page A sets it or claims its
reward and Y takes it off. L and R page a list. The page reads
`chronicle_roe.bin`, which `tools/chronicle3ds.py` writes. The file is
too big to load, so only the categories and each objective's conditions
are held, about 27 KB while the page is open. The card build copies the
file when `build_all_nds.py` is given `--chronicle` (a Chronicle checkout).
Quests also lists the page, as its last choice.

**Unity** (More's Unity) has our Unity, its rankings, turning its chat on
or off, and the list of its members, which is the Search page.

## Events and cutscenes

An event that asks for text opens the keyboard (`source/dialog.c`). A or
Send answers, and B answers nothing.

A cutscene plays its camera, fades and sounds (`source/cutscene.c`) from
`zones/cut<n>.bin`, which `tools/cutscenes3ds.py` writes. Without the file
the event goes on without the scene. Actors are placed, hidden and turned
as the script says. Their emotes and special motions are not drawn, as
the sprites do not have them. The card build does not copy the cut files
yet.

## Window art

`tools/ui_nds.py` reads the game's first window theme and writes
`ui.bin`: 16 colours and the tiles of a box, of a one-row box and of a
thin box. `tools/build_all_nds.py` runs it, and the file goes in the
card's `xinds` folder. Without it the boxes are drawn flat, in the same
colours.

## Characters' gear

A character is put together from layers made by `tools/gearpack_nds.py`
(`source/gear.c`). Each race, slot and model has a file, packed into
`g/<race>/<slot>.pak`. Battle kinds, shooting, riding, mounts, work and
emotes have files of their own, the emotes in `e/<race>/<slot>.pak`. A view's pieces are put down far to
near.

- Worn armour with no battle file shows bare in a fight, so the swing
  still plays.
- A suit, such as the Kupo suit, sends its own model for the parts it
  covers. The game's files for those parts are empty, and they draw
  nothing.
- A part that only another item's look sends must be in the parts list
  too. A dress's gloves are hands model 116, which no hand item has.
- Weapons show in battle, shooting and fishing. Out of battle they show
  sheathed on a DSi only. melonDS runs as a plain DS, so it never shows
  them.

A sheathed weapon is layered pixel by pixel against the whole body.
Pixels the head or hair hide are left out. Pixels over the body are a
layer in front of it (class 9). The rest goes wholly in front of the
body or wholly behind it, so a robe bigger than the reference body
covers it or not, as the weapon lies.

## Memory

melonDS runs as a plain DS, with 4 MB. The sprite and gear caches fill
what is left, so `source/reserve.c` keeps 96 KB that an event's script
blocks and a game map's file are read into. Tables too large to keep
(item names, `equip.bin`) are read from the card a row at a time. A
DSi has 16 MB, and none of this is tight there.

The heap also depends on what the program leaves out. The Makefile keeps
mbedTLS's server side and unused ciphers out of the link
(`source/tlstrim.c`), and sizes the tables shared with the 3DS to what
the DS shows (`WALKERS`, `HIST_TABS`). The log's line at each zone says
how much is free and the largest piece of it.

The HUD's sprites are in VRAM bank G (16 KB), and the talk window and
the radar in three of bank E's 4 KB character slots. A zone drawn as a
2D map therefore shows 9 characters at most, not 12. The bottom screen's
font and window tiles share banks H and I with the console's two maps.

## Signing in and Wi-Fi

Before the game, `source/signin.c` can take the bottom screen. It opens
when there is no `login.txt`, when the login in it fails, or when SELECT
is held at boot. A good `login.txt` signs in with no page. `login=0` in
`settings.txt` skips the page and the server: the viewer with no server.

- **Form.** Server, User and Password are touched to open the keyboard
  (`keys_type`); the password shows as stars. Remember writes `login.txt`
  (`xinds/` on the card) once a character is in. Sign in, Wi-Fi and
  Offline are buttons; the D-pad walks the items and A uses one.
- **Characters.** More than one on the account shows a list, race beside
  each name. One goes straight in. B goes back to the form.
- **Wi-Fi** (`source/wifi.c`). The networks in range, strongest first,
  with their security and signal. A or a touch joins; a secured one asks
  for its key. The network and key are kept in `wifi.txt`, the next
  start joins it, and a dropped link joins it again. With no `wifi.txt`
  the console's own saved connection is used. The page opens by itself
  when no join works. Keys show as typed.
- A failed join, sign in or zone start comes back to the form with the
  reason in red.

Tested in melonDS: the form, scanning and joining its network, a failed
server connection, the keyboard, Offline. Not tested: a real sign in
from the page, a secured network, a DSi.

## Loading a zone

`source/loading.c` takes over from a zone change, and from the first
zone after signing in, until the new zone is open, the server has let
us in, and the map's chunks in view have loaded (`map_ready`). The top
screen is black and fades in at the end. The bottom screen shows the
zone's name, "Loading..." and a bar. The bar moves through the zone's
open, and the music is fed between its steps. The screen gives up after
10 seconds.

Tested in melonDS, offline: the first zone's screen. Not tested: a zone
change online, a DSi.

## Pages the game opens

These take the bottom screen until closed (`source/shop.c`).

- **Shop and guild.** A buys or sells, Y changes between the two, Left
  and Right set the count. A sale asks its price first.
- **Server menu.** A custom NPC's question. A answers, B cancels.
- **Trade.** For the NPC targeted. A offers an item, Y gives.
- **Player trade.** A offers an item or takes it back, Left and Right
  set the count, X shows what they offer, Y confirms and B cancels. Gil
  takes the window's first slot, as the server wants.
- **Party invite.** Join or refuse.
- **Mog House door.** A on it asks to leave.

## Mog House

The room is drawn like a zone, from `maps/mh<room>`, with the furniture
placed in the Mog Safe and Mog Safe 2. L and R can target the door, or
use "Leave Mog House", the last row of Config. The door has no
picture, so its name shows only while it is on the screen.

`tools/build_all_nds.py` makes `furniture.bin` with
`tools/furniture_nds.py`, and the rooms with `tools/mogroom_nds.py`. The
rooms are made from the room dumps (`mh<room>.xizd`) in the `--room-dumps`
folder, or in `--dumps` without it.

A piece is drawn only if the room leaves it enough polygons, so many
pieces are missing from a full house.
[nds-furniture.md](nds-furniture.md) has how the models are thinned.

The furniture cannot be moved. When the server opens the Moogle's menu
in our own Mog House, the menu opens on More's Mog House squares:
Delivery Box, Change Job, and Open House or Shut House for visitors.
Gardening and Layout are not ported.

## Airships and ferries

A ship runs on its route as on the 3DS (`platforms/3ds/ship.c`, built
in through `source/shared/ship.c`), tipped up or down as it climbs or
lands. `tools/ships_nds.py` writes `ships.bin`: each hull thinned to
about 400 triangles, and to about 150 for a ship more than 8 yalms off.
Both keep the hull's six most used textures; the rest is drawn in each
texture's mean colour.

The map leaves a ship room in its polygons, so the farthest of the map
goes first and the ship is never dropped. A ship that reaches past the
map's 30-yalm far side is drawn shrunk toward the eye until it fits.
It looks the same and is in the fog, but it can show in front of a
wall that stands before it. Ships are drawn up to 100 yalms past their
size. The card build does not make `ships.bin` yet.

## Status effects

Our effects' icons are at the top right of the top screen, eight a row and
16 at most, with the seconds left in an effect's last minute.
`tools/status_nds.py` writes them to `effect_icons.bin`, in the HUD's
colours, as no sprite palette is free. They use the last 2 KB of the
HUD's part of bank E. The card build does not make the file yet.

## Not drawn yet

A party member's effects, job icons and item icons. A list's rows are 8
pixels and the bottom screen has no free sprite memory, so an item icon
has no place in the lists.
