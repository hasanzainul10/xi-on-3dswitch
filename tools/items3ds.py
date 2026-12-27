"""Item names and what gear fits, for the 3DS client, from the game's
item files.

  py -3.12 tools/items3ds.py <game folder> --out <folder>

The item files (73 to 77, 91, and 55667 to 55671 but 55669) are 0xC00
bytes an item, each byte turned right by 5 bits. An item starts with
its number (32 bits), and somewhere after its fixed fields comes a
string table: a count, then a word pair a string (its offset from the
table, a kind). The first string is the name; its offset is 4 + 8 times
the count, just past the table, which is how the table is found. The
text follows a few words of its own head, up to a zero.

  <out>/items.bin   "XI3I0001", the items, then each item's number (16
                    bits, 16 bits of nothing) and where its name starts,
                    by number, then the names, each ending in a zero

The third and fourth strings are the names the log uses, one and
more than one: "fire crystal", "fire crystals".

  <out>/items_one.bin, items_many.bin   as items.bin, with those names

The fifth string is the item's description, or a piece of gear's
stats. An 0xEF before a byte from 0x1F to 0x26 is an element's mark,
written here as the element's name.

  <out>/descs.bin   "XI3I0001" and as items.bin, each item's description

Gear has these after its number and four more words: its level (16
bits at +0x0E), the slots it fits (16 bits at +0x10, bit n the slot
0x050 numbers n: main, sub, range, ammo, head, body, hands, legs, feet,
neck, waist, two ears, two rings, back), the races (16 bits at +0x12,
bit n race n, 0 for any) and the jobs (32 bits at +0x14, bit n job n).
Checked against LandSandBoat's item_equipment table: 15,359 of its
15,528 items agree, and its jobs are these shifted down a bit. Every
item has its flags at +0x04 (0x8000 Rare, 0x4000 Ex), and a weapon,
ranged weapon or ammunition its skill at +0x22 (3,813 of LandSandBoat's
3,899 weapons agree; fishing rods and bait are 48).

Game versions from late 2026 make each item 0x1400 bytes and its flags
32 bits. The level is then at +0x10, the slots at +0x12, the races at
+0x14, the jobs at +0x18 and the skill at +0x26. Each file is read the
way its first two items' numbers fit.

  <out>/equip.bin   "XE3E0002", the items, then each item by number:
                    its number, slots (0 for an item that is not gear),
                    races and level (16 bits each), jobs (32 bits),
                    flags (16 bits), skill (8 bits) and a byte of nothing

Each item's icon is at +0x280: its size (32 bits), a byte, a 16-byte
name, a BITMAPINFOHEADER of a 32 by 32 picture of 8 bits a pixel, its
256 colours (blue, green, red, alpha to 0x80) and its pixels, rows from
the bottom up. Each is halved for the 3DS's small screens.

  <out>/item_icons.bin   "XI3C0001", the icons, ICON (32 bits each),
                         then each icon's item number (16 bits, 16 bits
                         of nothing) by number, then the icons in that
                         order: ICON by ICON RGBA4, in the PICA200's
                         tiles (tools/zone3ds.py's tile())

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

FILES = (73, 74, 75, 76, 77, 91, 55667, 55668, 55670, 55671)
ITEM = 0xC00
# An item's size, then where its level, slots, races, jobs and skill are
OLD = (ITEM, 0x0E, 0x10, 0x12, 0x14, 0x22)
NEW = (0x1400, 0x10, 0x12, 0x14, 0x18, 0x26)


def unturn(data):
    return bytes(((b >> 5) | (b << 3)) & 0xff for b in data)


def layout(data):
    """NEW when the file's items are 0x1400 bytes: then the second
    item's number follows the first's."""
    size = NEW[0]
    if len(data) % size or len(data) < 2 * size:
        return OLD
    first, second = (struct.unpack_from('<I', data, at)[0] & 0xffff
                     for at in (0, size))
    return NEW if second == first + 1 else OLD


def records(files):
    """Each item in the item files, with its file's layout."""
    for number in FILES:
        path = files.path(number)
        if not path or not os.path.exists(path):
            continue
        with open(path, 'rb') as f:
            data = unturn(f.read())
        where = layout(data)
        size = where[0]
        for at in range(0, len(data) - size + 1, size):
            yield data[at:at + size], where


ELEMENTS = ('Fire', 'Ice', 'Wind', 'Earth', 'Lightning', 'Water', 'Light',
            'Dark')
ONE, MANY, DESCRIPTION = 2, 3, 4


def strings(item):
    """The item's strings, by their place in its table; None for numbers."""
    for at in range(8, 400, 4):
        count = struct.unpack_from('<I', item, at)[0]
        if not 1 <= count <= 12 or \
                struct.unpack_from('<I', item, at + 4)[0] != 4 + 8 * count:
            continue
        out = []
        for k in range(count):
            off, kind = struct.unpack_from('<II', item, at + 4 + 8 * k)
            if kind:
                out.append(None)
                continue
            text = at + off
            while text < len(item) and item[text] < 0x20:
                text += 1
            end = item.find(0, text)
            out.append(item[text:end] if end > text else b'')
        return out
    return []


def readable(raw):
    """A description's bytes as text, its elements' marks as names."""
    out, k = [], 0
    while k < len(raw):
        if raw[k] == 0xEF and k + 1 < len(raw) and \
                0x1F <= raw[k + 1] <= 0x26:
            out.append(ELEMENTS[raw[k + 1] - 0x1F])
            k += 2
            continue
        out.append(raw[k:k + 1].decode('latin-1'))
        k += 1
    return ''.join(out).strip()


def name_of(item):
    """An item's name, or None."""
    for at in range(8, 400, 4):
        count = struct.unpack_from('<I', item, at)[0]
        if not 1 <= count <= 12 or \
                struct.unpack_from('<I', item, at + 4)[0] != 4 + 8 * count:
            continue
        text = at + 4 + 8 * count
        while text < len(item) and item[text] < 0x20:
            text += 1
        end = item.find(0, text)
        return item[text:end].decode('latin-1') if end > text else None
    return None


FLAGS = 0x04
MOST_LEVEL = 150  # past it, the words are not gear's


def items(files):
    """Each item's name, description, (slots, races, level, jobs,
    flags, skill), the first four 0 for an item that is not gear, and
    its log names for one and for more."""
    found, gear, descs, one, many = {}, {}, {}, {}, {}
    for item, where in records(files):
        name = name_of(item)
        # an unused number's name is a dot, and CatsEyeXI's unused
        # custom ones have a control character in theirs
        if not name or name == '.' or min(name) < ' ':
            continue
        key = struct.unpack_from('<I', item, 0)[0] & 0xffff
        found[key] = name
        texts = strings(item)
        if len(texts) > DESCRIPTION and texts[DESCRIPTION]:
            descs[key] = readable(texts[DESCRIPTION])
        if len(texts) > MANY and texts[ONE] and texts[MANY]:
            one[key] = readable(texts[ONE])
            many[key] = readable(texts[MANY])
        level, slots, races = (struct.unpack_from('<H', item, at)[0]
                               for at in where[1:4])
        jobs = struct.unpack_from('<I', item, where[4])[0]
        flags = struct.unpack_from('<H', item, FLAGS)[0]
        if not slots or level > MOST_LEVEL:
            slots, races, level, jobs = 0, 0, 0, 0
        # a weapon's skill, and a ranged one's, ammunition's and a
        # fishing rod's and bait's (48)
        gear[key] = (slots, races, level, jobs, flags,
                     item[where[5]] if slots & 0x0F else 0)
    return found, gear, descs, one, many


ICON_AT, ICON_SIZE, ICON = 0x280, 32, 16


def icon_rows(item):
    """An item's icon as RGBA rows, top row first; None when it has
    none."""
    head = ICON_AT + 4 + 1 + 16
    width, height, _, bits = struct.unpack_from('<iiHH', item, head + 4)
    if (width, height, bits) != (ICON_SIZE, ICON_SIZE, 8):
        return None
    colours = head + 40
    pixels = colours + 256 * 4
    rows = []
    for y in range(ICON_SIZE):
        src = pixels + (ICON_SIZE - 1 - y) * ICON_SIZE
        row = []
        for x in range(ICON_SIZE):
            c = colours + item[src + x] * 4
            row.append((item[c + 2], item[c + 1], item[c],
                        min(255, item[c + 3] * 2)))
        rows.append(row)
    return rows


def halve(rows):
    """Each 2 by 2 block as one pixel: its colour weighted by alpha."""
    out = []
    for y in range(0, len(rows), 2):
        row = []
        for x in range(0, len(rows[0]), 2):
            px = [rows[y + j][x + i] for j in (0, 1) for i in (0, 1)]
            a = sum(p[3] for p in px)
            if a:
                row.append(tuple(sum(p[c] * p[3] for p in px) // a
                                 for c in range(3)) + (a // 4,))
            else:
                row.append((0, 0, 0, 0))
        out.append(row)
    return out


def icons(files):
    """Each named item's icon, as ICON by ICON tiled RGBA4 texels."""
    found = {}
    for item, _ in records(files):
        name = name_of(item)
        rows = icon_rows(item) if name and name != '.' else None
        if rows:
            key = struct.unpack_from('<I', item, 0)[0] & 0xffff
            found[key] = zone3ds.tile(halve(rows), True)
    return found


def write_icons(path, found):
    with open(path, 'wb') as f:
        f.write(b'XI3C0001' + struct.pack('<2I', len(found), ICON))
        for number in sorted(found):
            f.write(struct.pack('<HH', number, 0))
        for number in sorted(found):
            f.write(found[number])


def write_names(path, found):
    index, text = bytearray(), bytearray()
    for number in sorted(found):
        index += struct.pack('<HHI', number, 0, len(text))
        text += found[number].encode('latin-1') + b'\0'
    with open(path, 'wb') as f:
        f.write(b'XI3I0001' + struct.pack('<I', len(found)) + index + text)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    found, gear, descs, one, many = items(xifiles.Files(args.game))
    os.makedirs(args.out, exist_ok=True)
    write_names(os.path.join(args.out, 'items.bin'), found)
    write_names(os.path.join(args.out, 'descs.bin'), descs)
    write_names(os.path.join(args.out, 'items_one.bin'), one)
    write_names(os.path.join(args.out, 'items_many.bin'), many)
    found_icons = icons(xifiles.Files(args.game))
    write_icons(os.path.join(args.out, 'item_icons.bin'), found_icons)
    print(f'{len(found_icons)} icons')
    with open(os.path.join(args.out, 'equip.bin'), 'wb') as f:
        f.write(b'XE3E0002' + struct.pack('<I', len(gear)))
        for number in sorted(gear):
            f.write(struct.pack('<4HIHBx', number, *gear[number]))
    print(f'{len(found)} item names, '
          f'{sum(1 for g in gear.values() if g[0])} pieces of gear in '
          f'{args.out}')


if __name__ == '__main__':
    main()
