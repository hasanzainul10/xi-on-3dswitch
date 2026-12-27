# 3DS: the Squad pages

How the Forever Offline Squad pages on the 3DS bottom screen are laid
out, and why. The 3DS has a 320 x 240 touch screen with eight list
rows, so every page is one list.

## Rules for every page

- One list a page. Grey headings split it into groups. The cursor skips
  the headings.
- The same buttons everywhere:
  - Up/Down move. L/R move a page.
  - Left/Right change the value on the right of a row. The change goes
    to the server a moment after the last press, with no A needed.
  - A opens a row or runs it.
  - Y is the page's one extra action, and the key line names it.
  - B goes back one page. X shuts the menu.
- Touch a row to put the cursor on it. Touch it again for A.
- A value the server never told us shows as "-" until it is sent.

## Squad

```
Squad                         1 of 2 out
 [WAR] Bob                    WAR75/NIN37   (gold: out)
 [WHM] Kim                    WHM75
 Orders
   Call all
   Dismiss all
   Give an item
 Squad settings
   Follow                     < close >
   Join fights                < after your swing >
   Auto-equip                 < off >
A: open  Y: refresh  B: back
```

Each mate has its job icon. A mate that is out is gold.

## A mate

```
Bob                              WAR75
 Dismiss
 Gambits                        Tank set >
 Fight
   Party role                   < Tank >
   Distance                     < melee >
   Auto-attack                  < auto >
   Rest in fights               < MP below 30% >
 Job
   Main job                     < WAR >
  Support job                  < NIN >
 Gear
   Gear worn, Equip an item, Take all gear off, Gear lock
```

The fight settings take Left/Right. A job change still needs A: it
changes the mate's gear and levels, so it should not happen by
scrolling past.

## Gambits: the sets

```
Gambits                            WAR
 Job rules (built in)          in use
 Tank set                      6 rules
 Copy of Sam's set             4 rules, copy
 + New gambit set
A: open  Y: use  B: back
```

"+ New gambit set" asks for a name, then opens an empty set.

## Gambits: one set

This page follows Final Fantasy XII's gambit list. Each rule is one
row: a light, the target and condition, then the action. The server
runs the rules from the top. The first rule that fits is done.

```
Tank set                           WAR
 [ 1] Self: HP < 50%           Provoke
 [ 2] Enemy: No Berserk        Berserk
 [ 3] Self: Always             Weapon skill: Best
 + Add a gambit
 Use for Bob
 Save                          changed
A: edit  Left/Right: off/on  Y: move  B: back
```

- The number box is green when the rule is on and dark when it is off.
- Y picks a rule up. Up/Down then carries it, and Y puts it down.
- A set holds at most 32 rules.

## Gambits: one rule

```
Gambit 2                           WAR
 Target                        < Enemy >
 If                            No Berserk
 And                           -
 Do                            < Ability >
 What                          Berserk
 Done
 Delete this gambit
A: choose  Left/Right: change  B: back
```

- Target and Do take Left/Right. A on any of the first five rows opens
  a list to pick from.
- A condition that takes a number asks for it on the system keyboard.
  Left/Right then moves it in steps of 5.
- A condition on a status effect lists the common effects. One on an
  ability lists the mate's abilities.
- The lists come from the server's catalog for this mate (`!gsq catm`):
  targets, conditions, spell families, abilities and spells. Weapon
  skills come from `!gsq wsl`, and only while the mate is out. "Best"
  is always offered.
- The 3DS writes the short rule form, 9 fields. A rule that already
  has more fields keeps the ones after the action. Rules in the long
  forms can be switched on, off and moved, but only the PC edits them.
