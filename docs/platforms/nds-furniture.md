# DS furniture: what it costs and how to thin it

The rooms and the placed furniture are drawn. The furniture models are the
PC game's, and most are too detailed for the DS. This is the plan to
thin them. None of it is done yet.

## The limit

The DS draws 2048 polygons a frame. The room goes first and a piece is
drawn only if it fits whole in what is left, nearest first. So detail
costs pieces, never walls.

## Measured in melonDS

Room 290 with 32 pieces placed, the heaviest and some ordinary ones:

- 4 pieces fit beside the room. The most drawn was 1864 polygons, at a
  steady 60 fps.
- 21 models filled the 384 KB kept for them. The other 11 are never
  drawn.
- 861 KB of memory stayed free, 795 KB in one piece.

Before pieces were fitted to what the room leaves, the same test drew
holes in the walls.

Rooms 199, 292 and 745, the largest, stayed under 2048 polygons but fell
to 37 to 47 fps while walking. Room 290 held 59 fps on the same walk.

## The models

580 items have a model, 427 of them different.

| | median | 90% | largest |
|---|---|---|---|
| Triangles | 362 | 926 | 5385 |
| Longest side, yalms | 1.4 | 3.6 | 9.4 |

A third of all triangles (37%) are under about 2 pixels on the DS screen.
The heaviest models are small statues: Arciela's is 0.8 yalm and 5385
triangles.

## Targets

| Class | Longest side | Triangles |
|---|---|---|
| Small | up to 1 yalm | 60 |
| Medium | up to 2.5 yalms | 120 |
| Large | over 2.5 yalms | 250 |

This takes all 580 from 279,000 triangles to 70,000, and about eight
medium pieces fit beside an ordinary room.

`furniture-triangles.csv`, kept outside the repository as it holds item
names, lists every model with its class, target and method:

| Method | Models | What it means |
|---|---|---|
| Keep | 77 | Already within its target |
| Weld | 21 | Joining close corners should be enough |
| Collapse | 403 | Needs a real simplifier |
| Collapse or picture | 79 | Over eight times its target |

## Steps

1. A preview on the PC that renders each model before and after at the
   size the DS shows it, as contact sheets. Each step is judged on these.
2. In `tools/furniture_nds.py`: store identical models once, join close
   corners, drop triangles too small to see. Check for new gaps.
3. A simplifier in the converter that collapses the edges that change the
   shape least, keeping texture seams and outlines. It is written with
   numpy, which the tools already use.
4. Look at the 79 heaviest on the sheets. Where 60 triangles cannot keep
   a statue readable, draw it as a picture from four sides instead.
5. Set targets by hand for items the rules get wrong.
6. In `source/house.c`: drop the farthest model to make room for a nearer
   one, then see how far the 384 KB can come down.
7. For the heavy rooms, find what the time goes on (camera collision or
   drawing) and then run the same simplifier on the room if it helps.

Done when the 32-piece test shows every piece in view, the sheets read
well, and the walls stay whole.
