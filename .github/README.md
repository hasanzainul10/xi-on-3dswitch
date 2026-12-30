# XI on Anything: New 3DS and Switch

**A FINAL FANTASY XI client written for the New 3DS**, online or with the
whole world running on the console. This fork's default branch, `port/3ds`,
holds it. The fork also has work for the [Switch](#nintendo-switch) and the
[DSi](#nintendo-dsi). The main project, which runs the game's own code on
Mac, Linux, Steam Deck, iPhone and more, is
[rubymatrix/xi-on-anything](https://github.com/rubymatrix/xi-on-anything).

**Newest 3DS version:** [3ds-v0.9.0](https://github.com/hasanzainul10/xi-on-3dswitch/releases/tag/3ds-v0.9.0),
30 December 2026, for testing. Expect bugs, and keep copies of your saves.

[Install](#install) · [Player's manual](../docs/platforms/3ds-manual.md) ·
[What works](#what-works) · [Not done yet](#not-done-yet) ·
[All releases](https://github.com/hasanzainul10/xi-on-3dswitch/releases)

<p>
<img src="../docs/images/3ds/play_towns.png" alt="Southern San d'Oria by day with a crowd, and at night under a lamp" width="49%">
<img src="../docs/images/3ds/play_outside.png" alt="Riding a chocobo, and a torch in Castle Zvahl Keep" width="49%">
</p>
<p>
<img src="../docs/images/3ds/play_squad_route.png" alt="A Forever Offline squad, and a walking route drawn on the map" width="49%">
<img src="../docs/images/3ds/play_story.png" alt="A cutscene, and a home point crystal at night" width="49%">
</p>

Each picture shows two moments, with both of the 3DS's screens. They were
taken in the Azahar emulator with test characters.

> [!IMPORTANT]
> The New 3DS is too slow to run the game's own code (about 4 fps before
> drawing). So this is a separate client, written in C for the 3DS. It
> reads your own game files, converted on your PC. Nothing from Square Enix
> is in this repository or its releases. The data you make from your game is
> for you only, so do not share it.

## Four ways to play

| | Where the world runs | While you play |
| --- | --- | --- |
| [Regular online](../docs/platforms/3ds-manual.md#regular-online) | A private server, such as CatsEyeXI, or your own | Wi-Fi and an account there |
| [XI: Forever Offline with your PC](../docs/platforms/3ds-manual.md#xi-forever-offline-online-with-your-pc) | Your PC | The PC on, same Wi-Fi |
| [XI: Forever Offline on the 3DS](../docs/platforms/3ds-manual.md#xi-forever-offline-on-the-3ds) | The 3DS itself | No PC or Wi-Fi |
| [LandSandBoat on the 3DS](../docs/platforms/3ds-manual.md#landsandboat-on-the-3ds) | The 3DS itself | No PC or Wi-Fi |

The official PlayOnline servers do not work on the 3DS.

<p>
<img src="../docs/images/3ds/sign_in.png" alt="The Sign in page, with online and offline worlds and Updates" width="49%">
<img src="../docs/images/3ds/server_page.png" alt="The offline server page: one character's settings, and copying a character in" width="49%">
</p>

## What works

### The world

- Nearly every zone, from the game's own geometry and textures, with
  collision, doors, lifts and zone lines. Large zones stream in.
- Sky, sun, moon, clouds, fog and light by the time of day.
- Weather: rain, snow, dust, lightning and auroras. Water is drawn too.
- Shadows, shading on characters and areas, and glows on lamps, torches and
  fires. Each can be turned off in Config.
- Airships and ferries on their routes, home points, survival guides and
  waypoints.
- Stereoscopic 3D with the slider, and the game's music and sounds.
- 30 frames a second by default. Config has a setting for no cap.

### Playing

- Fighting, magic, abilities, weapon skills, ranged attacks, pets and
  trusts, with their effects.
- Parties, alliances, two linkshells, tells, search and the blacklist.
- Trading, shops, guild shops, bazaars, the auction house and the delivery
  box.
- Missions, quests and Records of Eminence, with walkthroughs that mark
  each step as you do it. A step can be pinned to the top screen.
- Events and cutscenes, with the actors' motions, camera and sounds.
- Fishing, synthesis, mounts and chocobo digging, and battlefields.
- The Mog House: jobs, storage, furniture layout and gardening.
- Merits, job points, equipment sets, lockstyle and Unity.

### Made for the 3DS

- **Cross hotbar.** Hold ZL, ZR or R, or tap and hold it, for six layers of
  eight slots. Slots hold spells, abilities, items and macros. Each
  character has its own, with presets for each job.
- **Touch screen** with the map, chat, menus and an on-screen keyboard.
- **Wayfinder.** Pick a place or person, and it draws a walking route.
- **Photo Mode**, which saves pictures to the SD card.
- **Updates from inside the app**, for the app and the offline world.

<p>
<img src="../docs/images/3ds/crossbar.png" alt="The cross hotbar, with ZL and with R" width="49%">
<img src="../docs/images/3ds/hotbar_pages.png" alt="The Hotbar pages: bars, macros, presets and library" width="49%">
</p>

### Offline on the 3DS

- Two apps, one for each kind of world. They install side by side and can
  start each other. Both also play online.
- Settings for experience, gil, prices, skill-ups, monster HP and more,
  with no PC needed.
- Edit a character's gil, level, jobs and GM level, or give it items.
- Copy a character from another server, with its hotbar.

### XI: Forever Offline

- Squad mates to make, call, equip and command.
- Gambits: rules that tell a mate what to do and when, made on the 3DS.
- Camp and pulling, hardcore characters, and visits to other worlds.
- With the world on a PC: co-op with friends, and sign-in by QR code.

<p>
<img src="../docs/images/3ds/xifo_gambits.png" alt="A squad mate's page, and a gambit set" width="49%">
<img src="../docs/images/3ds/xifo_squad.png" alt="The Squad page, and one mate's settings" width="49%">
</p>

## Not done yet

| Area | What is missing |
| --- | --- |
| Console | Sleep mode. The Old 3DS and 2DS are not supported: they are too slow and have too little memory. |
| Cutscenes | Some of their visual effects |
| Social | Making a linkshell, breaking up an alliance, party members on the map |
| Jobs | Setting Blue Magic, and the automaton's parts |
| Synthesis | Guild support |
| Mog House | Some moving furniture. Visiting another player's is not tested. |
| World | Water reflections, some zones' own clouds, chocobo racing |

**Testing.** Most testing is done in Azahar, then on a New 3DS. Version
0.9.0 has been tested only in Azahar so far. Each release's page lists what
was and was not tested. The full list of features is in the
[technical notes](../docs/platforms/3ds.md#features).

## Install

You need:

- a New 3DS, New 3DS XL or New 2DS XL with custom firmware, and FBI on it
- a Windows PC with about 25 GB free
- your own FINAL FANTASY XI game folder, of a
  [supported version](../docs/new-client-version.md#supported-builds)
- the 3DS's SD card in the PC

Then:

1. Download `XI3DS-Builder.exe` from the
   [newest 3DS release](https://github.com/hasanzainul10/xi-on-3dswitch/releases/tag/3ds-v0.9.0),
   put it in an empty folder and run it. It fetches what it needs.
2. Go through its pages: game folder, server, overlays, card and options.
   For offline play, tick one or both offline worlds.
3. Press **Build and install**. Every zone takes about an hour the first
   time. **Towns only** takes a few minutes.
4. Put the card back in the 3DS and install the `.cia` with FBI.

<img src="../docs/images/3ds/builder_game.png" alt="The builder's Game files page" width="560">

The [player's manual](../docs/platforms/3ds-manual.md) has every step with
pictures, and what to do when something goes wrong.

### Update

Open **Updates** on the Sign in page, set **Builds** to **Testing**, then
choose **Check now** and **Download**. This works from 3ds-v0.8.2 on. For
older versions, run the builder again.

## Controls

| Button | Does |
| --- | --- |
| Circle Pad, C-Stick | Run, and turn the camera |
| A, B | Target or confirm, and cancel |
| X, Y | Main Menu, and map |
| D-Pad | Go from target to target |
| L | Autorun |
| ZL, ZR, R | Cross hotbar |
| SELECT | Hide the menus, or go to the next tab |
| START | Log out |

The rest is in the [manual](../docs/platforms/3ds-manual.md#controls).

## For developers

- [docs/platforms/3ds.md](../docs/platforms/3ds.md): how it works, with every
  measurement.
- `tools/setup_3ds.py --help` lists the builder's options for a terminal.
  `tools/build_3ds.py` builds the app.
- The offline servers' source is in
  [xi3ds-lsb](https://github.com/hasanzainul10/xi3ds-lsb).

## Nintendo Switch

Unlike the 3DS, the Switch runs the game's own code, as a homebrew `.nro`
for a console with Atmosphère. It is experimental and playable: sign-in,
the world, battles, menus and sound. Missing: the scene effects (Modern FX,
water, sun shadows), addons, and sleep and resume.

- **Get it:** the Switch work is part of the
  [main project](https://github.com/rubymatrix/xi-on-anything). Follow
  [its Switch guide](https://github.com/rubymatrix/xi-on-anything/blob/main/docs/platforms/switch.md).
- **Speed work:** the branch
  [`switch/parallel`](https://github.com/hasanzainul10/xi-on-3dswitch/tree/switch/parallel).
  Busy towns run at about 50 to 60 fps there, with the CPU at 1785 MHz.

## Nintendo DSi

An early experiment on the branch
[`port/nds`](https://github.com/hasanzainul10/xi-on-3dswitch/tree/port/nds),
with no release yet. It is another separate client, with 3D zones and 2D
characters. It plays on a LandSandBoat server and has fighting, menus, a
cross bar, the auction house, fishing, synthesis and the Mog House. Its
[page](https://github.com/hasanzainul10/xi-on-3dswitch/blob/port/nds/docs/platforms/nds-ui.md)
says what is there and what is missing.

## Credits

This builds on other people's work, and took ideas from more.

- [rubymatrix/xi-on-anything](https://github.com/rubymatrix/xi-on-anything):
  the project this forks. Its PC client makes the zone packs, and its
  test servers are where the 3DS client was tried out.
- [LandSandBoat](https://github.com/LandSandBoat/server): the server the
  client plays on. Its source was the guide to the packets, messages,
  gear tables and zone data, and its `compress.dat` is downloaded for the
  card.
- [XI: Forever Offline](https://github.com/Hurami89/xi-forever-offline) and
  [its server](https://github.com/Hurami89/xi-forever-offline-server) by
  Hurami89: the world behind both Forever Offline ways to play, with its
  squads, gambits, camp and visits.
- [Chronicle](https://github.com/jintawk/ffxi-chronicle) by jintawk (BSD
  3-Clause): the quest and mission tracker, whose data, step rules and
  page layout the quest pages follow. Its walkthrough text is from
  [BG-wiki](https://www.bg-wiki.com). The code ported from it
  (`platforms/3ds/progress.c`, `chronicle.c`) keeps its license, in
  [platforms/3ds/LICENSE-chronicle](../platforms/3ds/LICENSE-chronicle),
  and so does an app built from them.
- [atom0s/XiEvents](https://github.com/atom0s/XiEvents): notes on the
  game's event scripts, used for events, cutscenes and actors' marks.
- [Windower](https://github.com/Windower/Lua): its packet field
  definitions, checked against LandSandBoat's.
- [WoW3DS](https://github.com/ponuno/WoW3DS): the idea of a client
  written for the 3DS instead of a port, once the game's own code proved
  too slow.
- [slashmacros.com](https://slashmacros.com): the macro library.
- [devkitPro](https://devkitpro.org) (devkitARM, libctru, citro3d,
  citro2d): the compiler and libraries.
- [makerom](https://github.com/3DSGuy/Project_CTR),
  [bannertool](https://github.com/diasurgical/bannertool) and
  [Steveice10's buildtools](https://github.com/Steveice10/buildtools)
  (MIT, the `.cia` spec's template): the `.cia`.
- [Azahar](https://github.com/azahar-emu/azahar): the emulator most of
  the testing ran in.

Developed with AI assistance (Claude).

## Licence of the offline apps

The offline servers are GPL-3.0, so everything with one in it is too: both
offline `.cia` files and the `xiserver` downloads. Each release links to the
source it was built from.

## This fork

This README lives in `.github/README.md`, so GitHub shows it here while
the root `README.md` stays close to upstream's. Changes meant for
upstream go in their own branches off `main`.
