#!/usr/bin/env python3
"""The cube of the Start button, read from the picture that the owner of the project supplied.

    cube.py REFERENCE [--write desktop/ui/cube.h]

The reference is 1600 by 1600 pixels for a drawing of 128 by 128, as JPEG. The cube with its black
outline is 40 by 40 of these. For each of them the middle seven by seven pixels are taken, channel by
channel the median, so that nothing is left of the compression at the edges. The result becomes the
nearest of the drawing's own colors (KEYS), and each of those has one green in place of it. Two
things of the drawing are left out: the background with its frames, and the ends of the shine that
reach over the outline; where these cross the outline, it is black again.

Sizes 32, 24 and 16 are not scaled: each has an outline of one pixel, drawn by the same rule, and
inside it the color that covers most of a pixel, where white counts twice.

Without --write the result is compared with the file in the repository. Needs Pillow.
"""
import collections
import hashlib
import pathlib
import sys

REFERENCE = '64818e2f2323637ed99538d08723e3c935b0407e90ccff7f19195173a3904841'
CELL, LEFT, TOP, SIDE = 12.5, 43, 47, 40
# letter: color in the reference, color in the logo
KEYS = {
    '#': ((3, 2, 1), '#000000'),            # outline
    'w': ((250, 250, 247), '#FFFFFF'),      # highlights
    'h': ((213, 243, 246), '#EEFFD5'),      # the glow around them
    'p': ((165, 243, 225), '#DCFFAA'),      # reflections on the left face
    'c': ((157, 253, 252), '#CEFF55'),      # left face
    'l': ((117, 255, 253), '#BFFF00'),      # upper face
    'm': ((67, 255, 224), '#A0E419'),       # bands on the upper face
    't': ((14, 244, 202), '#80C832'),
    'e': ((158, 192, 248), '#87C26B'),      # lit edge in the shade
    'f': ((101, 154, 252), '#32852D'),      # bands on the left face, edges of the right one
    'r': ((103, 117, 223), '#225A3B'),      # right face, upper half
    'd': ((93, 103, 218), '#1B4D3E'),       # right face, lower half
}


def read(path):
    from PIL import Image
    image = Image.open(path).convert('RGB')
    assert image.size == (1600, 1600)

    def color(x, y):
        x0, y0 = int((LEFT + x) * CELL + 3), int((TOP + y) * CELL + 3)
        pixels = [image.getpixel((a, b)) for a in range(x0, x0 + 7) for b in range(y0, y0 + 7)]
        return [sorted(p[k] for p in pixels)[len(pixels) // 2] for k in range(3)]
    return [[color(x, y) for x in range(SIDE)] for y in range(SIDE)]


def outline(n):
    """Columns of the outline per row, for a hexagon with edges of two to one, as in the reference."""
    rows = [set() for _ in range(n)]
    half, top = n // 2, n // 4 if n < SIDE else 8
    for y in range(top):
        # From half the flat top outwards to one pixel before the side.
        a, b = round(y * (half - 1) / top), round((y + 1) * (half - 1) / top)
        for x in range(a, max(b, a + 1)):
            for q in (half - 1 - x, half + x):
                rows[y].add(q)
                rows[n - 1 - y].add(q)
    for y in range(top, n - top):
        rows[y] |= {0, n - 1}
    return rows


def nearest(c):
    return min(KEYS, key=lambda k: sum((a - b) ** 2 for a, b in zip(c, KEYS[k][0])))


def drawing(cells):
    keys = [[nearest(c) for c in row] for row in cells]
    # The outline is what is black, and the few of its pixels that the shine lies over.
    for y in range(SIDE):
        dark = [x for x in range(SIDE) if keys[y][x] == '#' or max(cells[y][x]) < 130]
        a, b = min(dark), max(dark)
        for x in range(SIDE):
            if x in dark:
                keys[y][x] = '#'
            elif x < a or x > b:
                keys[y][x] = '.'
    return [''.join(r) for r in keys]


def smaller(master, n):
    rows, edge = [], outline(n)
    inner, scale = SIDE - 2, (SIDE - 2) / (n - 2)
    for y in range(n):
        a, b, row = min(edge[y]), max(edge[y]), ''
        for x in range(n):
            if x in edge[y]:
                row += '#'
            elif x < a or x > b:
                row += '.'
            else:
                area = collections.Counter()
                for v in range(inner):
                    for u in range(inner):
                        wide = min(u + 1, x * scale) - max(u, (x - 1) * scale)
                        high = min(v + 1, y * scale) - max(v, (y - 1) * scale)
                        k = master[v + 1][u + 1]
                        if wide > 0 and high > 0 and k not in '#.':
                            area[k] += wide * high * (2 if k == 'w' else 1)
                row += max(sorted(area), key=lambda k: area[k]) if area else '#'
        rows.append(row)
    return rows


def header(sizes):
    out = ['// The cube, one letter for each pixel. Made by desktop/assets/cube.py; docs/logo.md has its origin.', '#pragma once', 'namespace aios::cube {',
           'struct Key { char letter; unsigned color; };', 'inline constexpr Key keys[] = {' + ', '.join(f"{{'{k}', 0x{v[1][1:]}}}" for k, v in KEYS.items()) + '};']
    for n, rows in sizes:
        out.append(f'inline constexpr const char *of{n}[] = {{')
        out += [f'    "{r}",' for r in rows]
        out.append('};')
    return '\n'.join(out + ['}', ''])


def main():
    if len(sys.argv) not in (2, 4) or len(sys.argv) == 4 and sys.argv[2] != '--write':
        sys.exit(__doc__)
    if hashlib.sha256(pathlib.Path(sys.argv[1]).read_bytes()).hexdigest() != REFERENCE:
        sys.exit('this is not the reference')
    master = drawing(read(sys.argv[1]))
    text = header([(SIDE, master)] + [(n, smaller(master, n)) for n in (32, 24, 16)])
    if len(sys.argv) == 4:
        pathlib.Path(sys.argv[3]).write_text(text)
    else:
        same = pathlib.Path(__file__).parent.parent.joinpath('ui/cube.h').read_text() == text
        print('the same as in desktop/ui/cube.h' if same else 'NOT the same as in desktop/ui/cube.h')
        sys.exit(not same)


if __name__ == '__main__':
    main()
