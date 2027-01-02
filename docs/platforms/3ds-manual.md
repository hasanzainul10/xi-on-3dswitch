# XI on Anything on the New 3DS: player's manual

How to install the app, sign in, play, change settings and update. The
technical notes are in [3ds.md](3ds.md).

This port is for testing. It runs on a **New 3DS, New 3DS XL or New 2DS XL**
with custom firmware. The older 3DS and 2DS do not have enough memory.

- [Which way to play](#which-way-to-play)
- [Install](#install)
- [The Sign in page](#the-sign-in-page)
- [Regular online](#regular-online)
- [XI: Forever Offline, online with your PC](#xi-forever-offline-online-with-your-pc)
- [XI: Forever Offline on the 3DS](#xi-forever-offline-on-the-3ds)
- [LandSandBoat on the 3DS](#landsandboat-on-the-3ds)
- [Offline server settings](#offline-server-settings)
- [Controls](#controls)
- [Cross hotbar](#cross-hotbar)
- [Settings](#settings)
- [Updating](#updating)
- [Problems](#problems)

## Which way to play

| | Where the world runs | Needs | App |
| --- | --- | --- | --- |
| [Regular online](#regular-online) | A private server, such as CatsEyeXI, or your own | Wi-Fi and an account there | Any of them |
| [Forever Offline, online](#xi-forever-offline-online-with-your-pc) | Your PC | The PC on, same Wi-Fi | Any of them |
| [Forever Offline on the 3DS](#xi-forever-offline-on-the-3ds) | The 3DS itself | Nothing while you play | XI Forever Offline (`.cia`) |
| [LandSandBoat on the 3DS](#landsandboat-on-the-3ds) | The 3DS itself | Nothing while you play | XI on Anything, offline (`.cia`) |

The two offline apps can be installed side by side, each with its own world
and characters. Both can also play online. The official PlayOnline servers
do not work on the 3DS.

## Install

You need:

- your own FINAL FANTASY XI game folder on a Windows PC. No game files are
  in the download. The builder makes the 3DS's files from yours.
- about 25 GB free on that PC
- the 3DS's SD card in the PC
- FBI on the 3DS, to install a `.cia`

### 1. Start the builder

1. Download `XI3DS-Builder.exe` from the newest 3DS release on the
   [releases page](https://github.com/hasanzainul10/xi-on-3dswitch/releases).
2. Put it in an empty folder on a drive with room and run it. If Windows
   warns about an unknown program, choose **More info**, then
   **Run anyway**.
3. It downloads what it needs, installs Python if it is missing, and opens
   the setup window.

### 2. Go through the pages

**Game files.** Choose your game folder. The page checks the game's version
and what this PC still needs.

![The builder's Game files page](../images/3ds/builder_game.png)

**Server.** Choose the server you play on. The builder picks one from your
game folder, and you can change it. For your own server choose
**A private server** and type its address. For offline play only, you can
leave the address empty.

![The builder's Server page](../images/3ds/builder_server.png)

**Overlays.** Extra game files that a server gives its players. Skip this if
you have none. The first folder in the list wins.

![The builder's Overlays page](../images/3ds/builder_overlays.png)

**Card and options.** Choose the SD card and what goes on it.

![The builder's Card and options page](../images/3ds/builder_card.png)

| Option | What it does |
| --- | --- |
| Zone packs | The areas you can walk in. **Every zone** takes about an hour the first time. **Towns only** takes a few minutes. |
| Copies of the game at once | More is faster, but each needs about 1 GB of memory. |
| Also make a .cia | An app with a HOME Menu icon and more memory. Recommended. |
| Offline play with no server | The LandSandBoat world on the 3DS. |
| Offline play with XI: Forever Offline | The Forever Offline world on the 3DS. |
| Make all the game's data again | Use it after your game is patched. |
| Quest and mission guides | Walkthroughs inside the Quests and Missions pages. |
| Fetch the macro library | Ready-made macros for each job. |
| The Wayfinder's routes | Walking routes to places and people. |
| Combat effects | What spells, weapon skills, abilities and hits look and sound like. The builder records them from your game. This takes about two hours the first time. You can stop it, and it carries on next time. |

**Summary.** Check the list and press **Build and install**. You can use the
PC meanwhile.

![The builder's Summary page](../images/3ds/builder_summary.png)

### 3. Install the app on the 3DS

1. Put the card back in the 3DS and open FBI.
2. Find the `.cia` on the SD card and install it.
3. Start the app from the HOME Menu.

Ready-made `.cia` files are on the releases page too. They still need the
game data that the builder puts on the card.

## The Sign in page

![The Sign in page, with a server lit and with Updates lit](../images/3ds/sign_in.png)

The page has three parts:

- **ONLINE**: servers, and a PC running Forever Offline
- **ON THIS 3DS**: the offline worlds. One marked **other app** belongs to
  the other offline app. Choosing it closes this app and starts that one.
- **MORE**: New profile, Scan QR code, Updates

The top screen shows more about the lit row.

| Button | What it does |
| --- | --- |
| A | Sign in, or open |
| Y | The game version, loader version and data set of an online profile |
| X | Forget the saved sign-in. It asks for a second press. |
| ZR | Offline profile: visit another world |
| SELECT | Offline profile: the [offline server settings](#offline-server-settings) |
| START | Quit |

After signing in, choose **Characters** and press A on yours. Y makes it the
default. **Create character** makes a new one: Left and Right change a row,
and A on the last row creates it.

![Create character](../images/3ds/create_character.png)

## Regular online

Play on a private server over Wi-Fi.

1. Make an account the way the server asks you to, usually on its website
   or in its PC launcher.
2. Light the server under **ONLINE** and press A. The server you chose in
   the builder is already there. For another one, choose **New profile** and
   type its name and address.
3. Type your account name and password. The 3DS remembers them until you
   press X.
4. Choose your character.

If the server refuses the version, press Y on the profile and set the client
and loader versions the server asks for.

**Your own LandSandBoat server on a PC** works the same way, with the PC's
address on your network. If the PC gets a new address, change the profile.

**Two servers with different game files** each need their own data. Give the
second one a name under **Data set** in the builder, then choose that set in
the profile with Y.

**To take a character offline**, open **Status** in the game, then
**Copy for offline**. If it asks, press A again. The copy goes to the SD
card. [Copy it in](#copy-a-character-in) from an offline app.

## XI: Forever Offline, online with your PC

The Forever Offline world runs on your PC and the 3DS plays in it over your
home network.

### On the PC

1. Install XI: Forever Offline and play it once on the PC.
2. In its launcher, open **CO-OP** and choose to host on
   **Same network (LAN / Wi-Fi)**.
3. Press **PLAY** and give the world a minute or two to start.
4. Build the 3DS data with **XI: Forever Offline** chosen on the builder's
   Server page. If the card already holds data from another game version,
   use a data set named `xifo`.

If you have this project's source, `py -3.12 tools/forever_offline_server.py`
opens a small window instead. It starts the server, shows a QR code for the
3DS, and makes accounts for friends. The QR code holds the password, so show
it only to people you trust.

### On the 3DS

1. Choose **Scan QR code** and point the camera at the code. Or choose
   **New profile** and type the PC's address.
2. Press A on the profile to sign in.

![The Forever Offline menu, and the GM level page](../images/3ds/xifo_menu.png)

| Row | What it is for |
| --- | --- |
| Characters | Play |
| Create, Delete a character | Deleting asks for a second press |
| Squad | Make squad mates and set their jobs, role and look |
| Hardcore character | A character with harder rules: Iron, Steel, Silver, Randomized or Era. **Falls for good** means one death ends a Randomized character. For Era it reads **Era+ (2x rates)** and makes an Era+ character. |
| Visit a world | Take a character to another Forever Offline world |
| GM level | Allows the server's `!` commands. It works on the launcher's own account only, while the character is logged out. |

![Squad, and one mate's page](../images/3ds/xifo_squad.png)

![Visit a world, and Hardcore character](../images/3ds/xifo_visit_hardcore.png)

To visit, pick a **World** (A types a code, Y scans one), pick the
**Character** and choose **Travel**. **Come home** in the visit's own menu
brings the character back. Your home PC must be on for that.

The game itself has extra pages here: see
[Squad, gambits and camp](#squad-gambits-and-camp).

## XI: Forever Offline on the 3DS

The whole world runs on the 3DS. No PC or Wi-Fi is needed to play.

1. In the builder, tick **Offline play with XI: Forever Offline** and
   **Also make a .cia**. Install the XI Forever Offline `.cia`.
2. Start it and light **Forever Offline (this 3DS)** under **ON THIS 3DS**.
3. Press A. The world takes a little while to start. The app makes the
   account itself, so there is nothing to type.
4. Choose **Create character**, or play one you have.

![The offline profile, and its server settings](../images/3ds/xifo_device.png)

The menu has Characters, Create character, Delete a character, Squad,
Hardcore character and Visit a world, as with a PC. The GM level is on the
[server settings page](#offline-server-settings), which SELECT opens.

**ZR** on the profile visits another world over the internet. The 3DS then
does not have to run its own world.

### Squad, gambits and camp

In the game, open the Main Menu with X and press L or R for the
**Forever Offline** page. It is there on your PC's world and on the 3DS's
own.

![Forever Offline page, Squad, Camp and Help](../images/3ds/xifo_game.png)

- **Squad**: your mates, orders for all of them (Call all, Dismiss all, Give
  an item) and settings for the squad. A on a mate opens their page.
- **Camp**: set a camp, choose who pulls and how far, and start or pause
  pulling.
- **Help**: the world's own guide. A opens a topic.
- **Co-op**: open your world to friends, invite them, or join theirs. It is
  for worlds on a PC, and the PC's launcher must have hosted once.

![A mate's page, and a gambit set](../images/3ds/xifo_gambits.png)

**Gambits** tell a mate what to do and when. The list runs from the top, so
put the most important rule first.

1. Open a mate, then **Gambits**, then **+ New gambit set**.
2. **+ Add a gambit** makes a rule: who, when, and what to do.
3. Left or Right turns a rule off and on. Y moves it.
4. Choose **Save**, then **Use for** that mate.

## LandSandBoat on the 3DS

The same idea with a plain LandSandBoat world: the classic game, without
squads or camps.

1. In the builder, tick **Offline play with no server** and
   **Also make a .cia**. Install the offline `.cia`.
2. Start it and light **Offline (this 3DS)** under **ON THIS 3DS**. If it is
   not there yet, choose **Play offline** under **MORE**.
3. Press A and wait for the world to start. There is no account to type.
4. Choose **Create character**, or [copy one in](#copy-a-character-in).

![The offline profile, and its server settings](../images/3ds/lsb_device.png)

SELECT on the profile opens the settings below.

## Offline server settings

Press **SELECT** on the offline profile, in the app it belongs to. Left and
Right change a row, Y puts the defaults back, and B leaves. The world reads
the first group when it starts. If you have already played since opening
the app, close it and start it again.

**The world**

| Setting | Choices |
| --- | --- |
| Experience, Capacity points, Gil from quests | How much you get |
| Shop prices | Normal, Half, Quarter, Tenth |
| Skill-up chance | 1x, 2x, 5x, 10x |
| Experience lost at death | Normal, Half, None |
| Monster HP | Normal, Half, Double |
| Starting gil | 10 to 1,000,000, for new characters |
| Opening scene | On, Off, for new characters |
| All maps at the start | For new characters |
| Auction house fees | Normal, None |
| Fishing | Off, On |
| Records of Eminence | Off, On |
| Match dialogue lines | On, Off. On makes the server's dialogue fit your game files, so leave it on. |
| Scholar and Dancer, Geomancer and Rune Fencer | Off, On. Forever Offline only: lets players and squad mates take these jobs once unlocked. |

**One character.** Choose it in the **Character** row, then change its Gil,
Level of the job, Jobs (A unlocks all), GM level, or give it an item.
**Auction house** clears the auction house after two presses.

### Copy a character in

![The character rows and Copy a character in](../images/3ds/server_page.png)

1. On the other server, use **Status**, **Copy for offline**
   ([Regular online](#regular-online)).
2. Here, pick the copy in **Copy a character in**.
3. Choose **As a new character**, or **Onto** one you have. Onto a
   character, you can replace what it has or merge the two.
4. Press A twice on **Copy**.

The character's hotbar comes along. Replace keeps the old hotbar as a
backup. Merge adds the copied presets and macros after your own.

## Controls

![In the field, and with a target](../images/3ds/field.png)

| Button | In the field |
| --- | --- |
| Circle Pad | Run |
| C-Stick | Turn the camera |
| Hold L, C-Stick up or down | Zoom |
| A | Target the nearest, or open the commands for your target |
| B | Cancel |
| D-Pad | Go from target to target |
| X | Main Menu |
| Y | Map |
| L | Autorun |
| ZL, ZR, R | [Cross hotbar](#cross-hotbar) |
| SELECT | Hide the menus. In a page with tabs, the next tab. |
| START | Log out |
| 3D slider | 3D depth |

**The touch screen** has the tabs Main, Map, Chat, Emote and Config. Touch
the log to open the keyboard. **L3** rests, or locks on when you have a
target. **R3** changes the view.

![The keyboard and the map](../images/3ds/keyboard_map.png)

**The map**: Maps shows other areas, Find looks for a place or person, Pin
marks a spot, Draw lets you draw on it, and + and − zoom. The D-Pad moves it.

**The Main Menu** opens with X. To put a page on one of the tabs, press Y on
it or hold it for half a second.

![The Main Menu](../images/3ds/main_menu.png)

**Photo Mode** is in the Main Menu. The Circle Pad moves the camera, the
C-Stick turns it, L and R go down and up, X picks an emote, Y hides the text
and A takes the picture. START leaves. Pictures are in `3ds/xinet/photos` on
the SD card.

**To log out**, press START and stand still for 30 seconds. Moving cancels
it. Always log out before you close the app, so the server lets you back in
at once.

![Logging out](../images/3ds/logout.png)

## Cross hotbar

Hold a shoulder button and press one of the D-Pad or X, A, B, Y. Six layers
hold eight actions each.

| Layer | How |
| --- | --- |
| ZL, ZR, R | Hold it |
| ZLx2, ZRx2, Rx2 | Tap it, then hold it |

![The ZL layer and the R layer](../images/3ds/crossbar.png)

**To set a slot**, open Magic, Abilities, Weapon Skills, Items, or the
Macros or Library tab of the Hotbar page. Put the cursor on an entry, hold
the layer, and press the button you want. A quick tap of R still turns the
page.

**The Hotbar page** in the Main Menu has four tabs. SELECT goes to the next.

![Bars, Macros, Presets and Library](../images/3ds/hotbar_pages.png)

- **Bars**: every slot. A picks one up and puts it down, L and R change the
  layer, and Y empties a slot.
- **Macros**: up to 40, with six lines each. A edits, Y deletes.
- **Presets**: up to 16 whole hotbars. Left and Right tie one to a job.
- **Library**: ready-made macros for each job, if the builder fetched them.

Each character has its own hotbar. In 3ds-v0.8.9 and older, all characters
share one, and R and Rx2 cannot be set from the lists. A character's first
hotbar is a copy of that shared one.

## Settings

Open the **Config** tab. Left and Right, or A, change a setting. Changes are
kept.

![The Config pages](../images/3ds/config.png)

| Page | What is there |
| --- | --- |
| Display | Draw distance, how many characters are drawn, far detail, frame rate, map size |
| Visuals | Character shading, shadows, lamp glows, area shading |
| Names | Text size, and whose names show: always, only as your target, or never |
| Controls | Swap L/R with ZL/ZR, invert the camera, [camera zoom](#camera-zoom), battle camera, keyboard style |
| Sound | Music and effects volume |
| Log | Log style, and which chat goes to the main log |
| Other | How long dialogue stays, what happens after logout, Wayfinder, a performance test |

If the game feels slow, lower **Draw distance** and **Character distance**
first, then turn off **Shadows** and **Lamp glows**.

### Camera zoom

Hold L and push the C-Stick up or down to zoom. **Camera zoom** on the
Controls page chooses what that does:

- **Distance**: the camera moves closer to your character or further away.
- **Lens**: the view narrows or widens, as in the PC game. Your character
  and everything behind it grow or shrink together. It works in first
  person too.

### The sky

The sky is the game's own: stars at night, drifting clouds, and a moon that
shows its phase and the colour of the day. Press **R3** for first person and
push the C-Stick up to look at it.

With 3D on, there are fewer clouds, raindrops and dust, to keep the game
smooth.

It needs files that the builder makes from your game. If you updated from
the app and see no stars on a clear night, [run the builder
again](#from-the-pc).

## Updating

### From the app

Since 3ds-v0.8.2 the app can update itself over Wi-Fi. Open **Updates** at
the bottom of the Sign in page, before you start an offline world.

![The Updates page](../images/3ds/updates.png)

1. **Check now** looks for a newer version. **Builds** chooses between
   Stable and Testing. This port's releases are test builds, so choose
   Testing to get them.
2. **Download** fetches it. The row then turns into **Install update**.
   Press A twice.
   If the offline world's files need it, they are updated first.
3. The `.cia` app starts again by itself. With the `.3dsx`, close it with
   START and start it again.

**Offline card** updates the offline world's own files. Press A to compare
them with the newest ones, and A again to update. Your characters are kept.
If it says **new save**, the old save does not fit the new version: it is
moved aside, stays on the SD card, and the world starts empty. To bring your
characters along, use **Status**, **Copy for offline** on each one before you
update, then [copy them in](#copy-a-character-in).

**PC builder after** says **needed** when the new version also wants new
game data. Run the builder once then.

### From the PC

Run `XI3DS-Builder.exe` again. It fetches the newest version and keeps the
data it already made. Use it when:

- your app is older than 3ds-v0.8.2
- the app says the builder is needed
- spells and weapon skills show no effect, or look broken. Leave
  **Combat effects** ticked. An update from inside the app does not bring
  them, as they are made from your own game.
- your game was patched. Tick **Make all the game's data again**.

The builder keeps the zone packs it finds. To make them again, for example
to get lamp glows and area shading, first move the `z*.xz3` files out of
`build/3ds/xinet/zones` in the builder's `xi3ds` folder.

## Problems

| What you see | What to do |
| --- | --- |
| "No answer: start the world on your PC, then try again." | Start the world on the PC and wait a minute. Check that both are on the same Wi-Fi and that the PC's address is still the one in the profile. |
| The server refuses the version | Press Y on the profile and set the versions the server asks for. |
| Signed out badly, and the server does not let you in | Wait a few minutes and try again. |
| "Restart the app first: the offline world is running." | Close the app, start it again, and open Updates before playing. |
| A message about old or missing data | Run the builder again. |
| An area is missing | Its zone pack is not on the card. Choose **Every zone** in the builder. |
| Spells and weapon skills show no effect, or look broken | Run the builder with **Combat effects** ticked. See [From the PC](#from-the-pc). |
| No glows or area shading | Your zone packs are old. See [From the PC](#from-the-pc). |

When you report a problem, add `3ds/xinet/zone_log.txt` from the SD card.
Look through it first, as it can hold your server's address and character
names.
