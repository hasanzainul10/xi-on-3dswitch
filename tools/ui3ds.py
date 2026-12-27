"""The game's menu art for the 3DS client, from its English menu files.

  py -3.12 tools/ui3ds.py <game folder> --out <folder> [--theme N]

The console draws menus of its own, laid out for its touch screen, from
the game's art: its font, a window theme's frame and background, the
pointing hand and the icons. The art is images (chunk type 0x20) and
sprite sheets (0x31) that cut them into parts (host/ui/datui.h). The
English menus' are ROM/119/51.DAT; the window themes are ROM/0/14.DAT
to 21.DAT (theme 1 to 8). The game's own layouts (0x30), made for its
512 x 448 screen, are left out. The title screen's logo is the menu
image xilogo of ROM/0/2.DAT, its lower half (the logo without the
copyright lines over it).

The console reads the sheets with host/ui/datui.c, so they stay as the
game has them, in a DAT of their own. The images become the PICA200's
textures (tools/zone3ds.py), with no mip levels, as menus are drawn a
texel a pixel. The font (font/moji, 1024 by 2048) keeps its first rows,
as English needs only those, and each character's width is measured
here, as datui.c's ui_font measures it.

  <out>/ui.pak   "XU3U0002", where the DAT starts and its bytes, the
                 image count, the font's widths (a byte each from the
                 space to "~", then one of padding), then each image: its
                 name (8 bytes, lower case, zero padded), format (0
                 RGB565, 1 RGBA4), width, height, where its texels start
                 and their bytes (words); then the DAT and the texels,
                 each 128-byte aligned.

The pack is made from your own game files. Keep it on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

MENUS = 'ROM/119/51.DAT'
THEMES = 'ROM/0/{}.DAT'  # 14 + theme - 1
LOGO, LOGO_NAME, LOGO_TOP = 'ROM/0/2.DAT', 'xilogo', 128
SHEET, IMAGE = 0x31, 0x20
FONT_ROWS = 64  # font/moji's rows kept: its first four lines
FONT_CELL, FONT_ROW, FONT_CHARS = 16, 64, 95  # datui.c's
# the sheets the console draws with: the window theme's, the pointing hand
SHEETS = (b'win00', b'yubi')
MAX_TEX = 1024


def image_pixels(d, at):
    """An image chunk's name and RGBA rows (alpha 0 to 255, from the
    game's 0 to 0x80), or None for a format not read here."""
    p = at + 16
    name = d[p + 9:p + 17].decode('latin-1').strip().lower()
    w, h = struct.unpack_from('<ii', d, p + 21)
    bpp, = struct.unpack_from('<H', d, p + 31)
    src = p + 57
    fourcc = d[src:src + 4][::-1].decode('latin-1')
    if fourcc in ('DXT1', 'DXT3', 'DXT5'):
        fmt = struct.unpack('<I', fourcc.encode('latin-1'))[0]
        rows = zone3ds.decode_dxt(fmt, w, h, d[src + 12:])
    elif bpp == 8:
        # kind 0xB1 (some maps): a word before the palette, and the rows
        # bottom first, as a BMP's
        bmp = d[p] == 0xB1
        if bmp:
            src += 4
        pal, idx = d[src:src + 1024], d[src + 1024:src + 1024 + w * h]
        flat = [(pal[i * 4 + 2], pal[i * 4 + 1], pal[i * 4], pal[i * 4 + 3])
                for i in idx]
        rows = [flat[y * w:(y + 1) * w] for y in range(h)]
        if bmp:
            rows.reverse()
    elif bpp == 32:
        s = d[src:src + w * h * 4]
        flat = [(s[i * 4 + 2], s[i * 4 + 1], s[i * 4], s[i * 4 + 3])
                for i in range(w * h)]
        rows = [flat[y * w:(y + 1) * w] for y in range(h)]
    else:
        return name, None
    # PS2 alpha: 0x80 is opaque (host/ui/datui.c does the same)
    rows = [[(r, g, b, min(255, a * 2)) for r, g, b, a in row]
            for row in rows]
    return name, rows


def texture(rows):
    """Rows as a PICA200 texture with no mip levels: (format, w, h,
    texels), or None when it is too large."""
    if len(rows[0]) > MAX_TEX or len(rows) > MAX_TEX:
        return None
    if len(rows[0]) < 8 or len(rows) < 8:
        rows = zone3ds.resize(rows, max(8, len(rows[0])), max(8, len(rows)))
    alpha = any(p[3] < 250 for row in rows for p in row)
    return (1 if alpha else 0, len(rows[0]), len(rows),
            zone3ds.tile(rows, alpha))


def sheets_of(d):
    """The whole chunks of the sheets in SHEETS (xidat.chunks's size has
    the header in it)."""
    return [d[at:at + size] for at, _, typ, size in xidat.chunks(d)
            if typ == SHEET and d[at + 24:at + 32].strip() in SHEETS]


def check(dat):
    """The DAT walks chunk by chunk to its end, as the console walks it,
    and has the sheets the console draws with."""
    found = xidat.chunks(dat)
    end = found[-1][0] + found[-1][3] if found else 0
    names = {dat[at + 24:at + 32].strip() for at, _, typ, _ in found
             if typ == SHEET}
    if end != len(dat) or not set(SHEETS) <= names:
        raise SystemExit('ui.pak: the sheets do not walk to their end, or '
                         'win00 or yubi is not there')


def font_widths(rows):
    """Each character's width from the space to "~": its last column
    with any alpha, plus one, and a third of the cell for the space."""
    out = bytearray()
    for c in range(FONT_CHARS):
        x0, y0 = c % FONT_ROW * FONT_CELL, c // FONT_ROW * FONT_CELL
        right = max((x for y in range(FONT_CELL) for x in range(FONT_CELL)
                     if rows[y0 + y][x0 + x][3] > 24), default=-1)
        out.append(FONT_CELL // 3 if right < 0 else right + 1)
    return bytes(out) + b'\0'



def build(game, theme):
    with open(xifiles.find(game, MENUS), 'rb') as f:
        menus = f.read()
    with open(xifiles.find(game, THEMES.format(13 + theme)), 'rb') as f:
        themes = f.read()
    dat = b''.join(sheets_of(menus) + sheets_of(themes))
    check(dat)
    images, widths = {}, None
    for d in (themes, menus):
        for at, _, typ, _ in xidat.chunks(d):
            if typ != IMAGE:
                continue
            name, rows = image_pixels(d, at)
            if rows is None or name in images:
                continue
            if name == 'moji':
                rows = rows[:FONT_ROWS]
                widths = font_widths(rows)
            tex = texture(rows)
            if tex:
                images[name] = tex
    if widths is None:
        raise SystemExit('ui.pak: no font/moji in the menus')
    with open(xifiles.find(game, LOGO), 'rb') as f:
        d = f.read()
    for at, _, typ, _ in xidat.chunks(d):
        if typ == IMAGE:
            name, rows = image_pixels(d, at)
            if name == LOGO_NAME and rows:
                images[name] = texture(rows[LOGO_TOP:])
    return dat, images, widths


def pack(dat, images, widths):
    head = 8 + 12 + len(widths) + 24 * len(images)
    at = head + (-head % 128)
    dat_at = at
    at += len(dat) + (-len(dat) % 128)
    table, body = bytearray(), bytearray()
    for name in sorted(images):
        fmt, w, h, texels = images[name]
        table += name.encode('latin-1')[:8].ljust(8, b'\0')
        table += struct.pack('<4H2I', fmt, w, h, 0, at + len(body),
                             len(texels))
        body += texels + bytes(-len(texels) % 128)
    out = bytearray(b'XU3U0002')
    out += struct.pack('<3I', dat_at, len(dat), len(images))
    out += widths
    out += table
    out += bytes(dat_at - len(out))
    out += dat
    out += bytes(-len(out) % 128)
    out += body
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--theme', type=int, default=1, choices=range(1, 9))
    args = ap.parse_args()
    dat, images, widths = build(args.game, args.theme)
    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, 'ui.pak')
    blob = pack(dat, images, widths)
    with open(path, 'wb') as f:
        f.write(blob)
    print(f'{len(images)} images, {len(dat) // 1024} KB of sheets, '
          f'{len(blob) // 1024} KB in {path}')


if __name__ == '__main__':
    main()
