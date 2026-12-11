"""Where each race's eyes are, for the eyes tools/sprite_nds.py paints.

  py -3.12 tools/eyes_nds.py <game folder> [--races 1 2 3 4 5 6 7 8]
      [--image <FFXiMain>] [--sheet <png>] [--sizes]

The game paints its eyes on the face texture. In a sprite 26 pixels tall
they come out under a pixel and are lost, so tools/sprite_nds.py paints a
short dark line and a white for each eye instead. This finds the eyes on
the head.

For each race, the face alone (its first face, in the idle's first
frame, with no proportions) is drawn from straight in front, close up.
The eyes are the two places, one row and mirrored about the face's
middle, that are most darker than the pixels a little to their left and
right: an iris has the white of the eye beside it, while a brow or hair
is dark all along. They are looked for in a band across the face, a
third to three fifths down from its top, near the face's front and away
from its edges. Each eye's place on the face is turned into the head
bone's own space, the two are made a mirrored pair, and they are written
to the race's "eyes" in tools/nds_proportions.json.

--sheet saves each race's face with the eyes found, marked in red, to
check them. Where the search misses, --at gives a race's eyes as pixels
of that close-up (RACE=X,Y,X,Y).

--sizes writes each race's drawn size instead (tools/sprite_nds.py
size_for): measured on the bare body, so every piece of gear of a race
is drawn at the same size and its layers line up.

Made from your own game files.
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

BARE = '0x3,0x1000,0x2000,0x3000,0x4000,0x5000,0,0,0'
SIZE, PX = 240, 700
BAND = (0.33, 0.6)
# how far behind the face's front a pixel may be, in yalms, and the
# share of each half's width the eyes are looked for in
FRONT = 0.05
INNER = (0.12, 0.8)
# how far to each side an eye's iris is compared, in pixels
SIDE = 7
# where down the head, from its top, the face's own texture is looked for
SKIN_AT = 0.7


def keep_only(ch, keep):
    """ch with only the triangles keep marks."""
    corners = np.repeat(keep, 3)
    for name in ('a', 'b', 'na', 'nb', 'uv', 'ba', 'bb'):
        setattr(ch, name, getattr(ch, name)[corners])
    for name in ('slot', 'tex', 'cls'):
        setattr(ch, name, getattr(ch, name)[keep])


def face_only(ch):
    keep_only(ch, ch.slot == xifiles.SLOTS.index('face'))


def blur(a):
    """Each pixel the mean of the 3x3 around it."""
    out = np.zeros_like(a)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            out += np.roll(a, (dy, dx), axis=(0, 1))
    return out / 9


def find(game, image, race, given=None):
    """The race's two eyes in the head bone's space, and the close-up
    with them marked.
    """
    ch = sprite_nds.Character(game, image, race,
                              xifiles.parse_look(BARE), 'idl', {})
    face_only(ch)
    found, shot = eyes_on(ch, given)
    if found is None:
        raise SystemExit(f'race {race}: no face in the band')
    return found, shot


def eyes_on(ch, given=None, skin=False, band=None):
    """The two eyes of ch, which holds a face alone, in its head bone's
    space, and the close-up with them marked; None, None without a face.
    With skin, the band the eyes are looked for in is measured on the
    texture at the face's middle, so a hat or headband above the face
    does not move it. band, (top, bottom) as shares of the face's
    height, is where the eyes are looked for in place of BAND.
    """
    basis = sprite_nds.camera_basis(0, 0)
    right, up, forward = basis
    yaw = sprite_nds.facing_yaw('s', basis)
    tris, normals = ch.corners(0, yaw, {})
    centre = tris.reshape(-1, 3).mean(axis=0)
    img, depth, ids = sprite_nds.rasterize(
        ch, (tris - centre, normals), (SIZE, SIZE), (SIZE / 2, SIZE / 2),
        PX, basis)
    solid = ids >= 0
    face = solid
    if skin and solid.any():
        rows = np.nonzero(solid.any(axis=1))[0]
        cols = np.nonzero(solid.any(axis=0))[0]
        y = int(rows[0] + SKIN_AT * (rows[-1] - rows[0]))
        x = int((cols[0] + cols[-1]) / 2)
        if not solid[y, x]:
            return None, None
        face = solid & (ch.tex[np.maximum(ids, 0)] == ch.tex[ids[y, x]])
    lum = img[..., :3] @ np.array([0.299, 0.587, 0.114])
    rows = np.nonzero(face.any(axis=1))[0]
    if len(rows) < 2:
        return None, None
    top, height = rows[0], rows[-1] - rows[0]
    band = band or BAND
    rows = (int(top + band[0] * height), int(top + band[1] * height))
    band = np.zeros_like(solid)
    band[rows[0]:rows[1]] = True
    # the front of the face: hair at the sides and ears are farther back
    if not (solid & band).any():
        return None, None
    front = depth[solid & band].min()
    near = solid & band & (depth <= front + FRONT)
    xs_near = np.nonzero(near)[1]
    middle, reach = xs_near.mean(), (xs_near.max() - xs_near.min()) / 2
    head = np.linalg.inv(ch.bones(0, yaw, {})[ch.head])
    # each pixel against the pixels SIDE to its left and right: an eye's
    # iris is darker than the white beside it, a brow is dark all along
    soft = blur(np.where(solid, lum, 0))
    side = (np.roll(soft, SIDE, axis=1) + np.roll(soft, -SIDE, axis=1)) / 2
    contrast = np.where(near, side - soft, -1e9)
    best = None
    for y in np.nonzero(near.any(axis=1))[0]:
        for dx in range(int(INNER[0] * reach), int(INNER[1] * reach)):
            xl, xr = int(round(middle - dx)), int(round(middle + dx))
            if not (0 <= xl < SIZE and 0 <= xr < SIZE):
                continue
            score = contrast[y, xl] + contrast[y, xr]
            if best is None or score > best[0]:
                best = (score, y, xl, xr)
    if best is None:
        return None, None
    _, y, xl, xr = best
    pixels = given or [(xl, y), (xr, y)]
    found, marks = [], []
    for x, y in pixels:
        # the filled pixels around it: some faces' textures leave holes
        around = depth[y - 3:y + 4, x - 3:x + 4]
        z = float(np.median(around[np.isfinite(around)]))
        place = (centre + right * (x - SIZE / 2) / PX +
                 up * (SIZE / 2 - y) / PX + forward * z)
        found.append((np.array([*place, 1.0]) @ head)[:3])
        marks.append((x, y))
    # the face's middle is the head bone's z = 0: the eyes are made a
    # mirrored pair about it
    x, y = (found[0][:2] + found[1][:2]) / 2
    z = (abs(found[0][2]) + abs(found[1][2])) / 2
    found = [[round(float(v), 4) for v in (x, y, side * z)]
             for side in (np.sign(found[0][2]) or 1,
                          np.sign(found[1][2]) or -1)]
    shot = Image.fromarray(img, 'RGBA')
    draw = ImageDraw.Draw(shot)
    for x, y in marks:
        draw.ellipse((x - 3, y - 3, x + 3, y + 3), outline=(255, 0, 0, 255))
    return found, shot


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--races', type=int, nargs='*',
                    default=list(range(1, xifiles.RACES + 1)))
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--proportions', default=sprite_nds.PROPORTIONS)
    ap.add_argument('--sheet')
    ap.add_argument('--sizes', action='store_true',
                    help="write each race's drawn size, not its eyes")
    ap.add_argument('--at', nargs='*', default=[], metavar='RACE=X,Y,X,Y',
                    help='eyes as pixels of a race close-up, '
                    'where the search misses them')
    args = ap.parse_args()
    given = {}
    for item in args.at:
        race, xy = item.split('=')
        v = [int(n) for n in xy.split(',')]
        given[int(race)] = [(v[0], v[1]), (v[2], v[3])]
    with open(args.proportions, encoding='utf-8') as f:
        table = json.load(f)
    shots = []
    for race in args.races if args.sizes else []:
        ch = sprite_nds.Character(args.game, args.image, race,
                                  xifiles.parse_look(BARE), 'idl', {})
        tall = sprite_nds.height_of(ch)
        size = round(sprite_nds.size_for(tall), 3)
        table.setdefault(str(race), {})['size'] = size
        print(f'race {race}: {tall:.2f} yalms, size {size}')
    for race in [] if args.sizes else args.races:
        eyes, shot = find(args.game, args.image, race, given.get(race))
        table.setdefault(str(race), {})['eyes'] = {'at': eyes}
        shots.append(shot)
        print(f'race {race}: eyes at {eyes}')
    with open(args.proportions, 'w', encoding='utf-8') as f:
        json.dump(table, f, indent=1)
        f.write('\n')
    if args.sheet:
        sheet = Image.new('RGBA', (SIZE * len(shots), SIZE),
                          (90, 90, 100, 255))
        for i, shot in enumerate(shots):
            sheet.alpha_composite(shot, (i * SIZE, 0))
        sheet.save(args.sheet)


if __name__ == '__main__':
    sys.exit(main())
