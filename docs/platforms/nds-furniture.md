# DS furniture: what it costs and how it is thinned

The furniture models are the PC game's, and most are too detailed for the
DS. `tools/furniture_nds.py` thins them as it makes `furniture.bin`.

## The limit

The DS draws 2048 polygons a frame. The room goes first and a piece is
drawn only if it fits whole in what is left, nearest first. So detail
costs pieces, never walls.

## Targets

| Class | Longest side | Triangles |
|---|---|---|
| Small | up to 1 yalm | 60 |
| Medium | up to 2.5 yalms | 120 |
| Large | over 2.5 yalms | 250 |

A few pieces stop reading at their size's count and have their own
(`BY_HAND`): the statues, a shell, a banner and a console. A piece made
of many small leaves loses them at its count, so its target is raised, up
to 300, until most of its surface is left.

## How a model is thinned

`tools/thin_nds.py` joins close corners, drops specks, then collapses the
edges that change the shape least. It keeps outlines, texture seams and
folds, and carries each corner's place on the texture through a collapse.
Models that come out the same are stored once.

The 580 models went from 7440 KB to 2929 KB.

A statue is small but still reads, so none is drawn as a picture from
four sides.

`tools/furniture_preview_nds.py` renders each model before and after at
about the size the DS shows it, as contact sheets.

## Memory

`source/house.c` keeps 192 KB of models. To load a nearer one it drops
the farthest, one a frame. Textures go in places set aside when the room
opens, as video memory cannot be freed.

## Measured in melonDS

Room 290 with 28 pieces shown, the heaviest and some ordinary ones:

- 10 pieces drawn beside the room at 59 to 60 fps, standing. 4 were drawn
  before thinning.
- All 28 models held in 138 KB. 1079 KB of memory stayed free.
- A build limited to 64 KB kept 12 to 16 models while walking, at 60 fps.

Walking with the same furniture, the room's polygons and the pieces reach
the limit of 2048, so some pieces in view are still left out.

## The large rooms

Rooms 199, 292 and 745 are slow to walk in. The time goes on collision,
not drawing: they have over 10,000 collision triangles to room 290's
4500, and drawing them costs only 1 to 2 ms more.

`col_ray()` now passes over most triangles with whole numbers before the
float test. Its results are the same. Time a frame while walking:

| Room | Camera ray before | After | fps before | After |
|---|---|---|---|---|
| 290 | 2.7 ms | 0.8 ms | 40, 55 | 49, 53 |
| 199 | 11.4 ms | 3.1 ms | 32, 16 | 41, 38 |
| 292 | 5.0 ms | 1.4 ms | 41, 28 | 37, 41 |
| 745 | 11.3 ms | 2.8 ms | 41, 26 | 46, 44 |

Each fps pair is two 10-second stretches of one walk. Walking collision
still takes 4 to 5 ms in the large rooms. It and drawing are what is left
to cut.
