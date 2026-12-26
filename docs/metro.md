# Metro

A launcher that takes the whole display: pages of square tiles, all applications by category, and a
search. Ctrl+Alt+M or `aios-shellctl metro` opens it, and so does its entry in the Start menu. Esc or
*Return to desktop* closes it. The taskbar is covered meanwhile and otherwise left as it is.

![Metro on a display of 1024 by 768](images/metro.png)

| To | |
|----|---|
| start something | click it, or choose it with the arrow keys and press Return |
| find something | type |
| change the page | Page Up, Page Down, or the buttons at the top |
| move a tile | drag it, or Ctrl and an arrow key |
| size, unpin, move to another page | right click on the tile, or the Menu key |
| pin an application | right click on it under *All applications* or in a search |
| add a widget | right click between the tiles |

A tile that is dropped on another takes its turn, and the rest follow. Dropped on a free place it
stays there, and from then on every tile of this page has a place of its own. *Line up all tiles*
ends that.

## What Start opens

The small Start menu stays. `start.mode` in `desktop.json` says which of the two the Start button,
Super and Ctrl+Esc open: `menu`, as shipped, or `metro`. A right click on Start changes it, too, and
the shell goes on running. The other one is never out of reach:

| | Menu | Metro |
|---|---|---|
| Keys | Ctrl+Alt+S | Ctrl+Alt+M |
| Terminal | `aios-shellctl menu` | `aios-shellctl metro [PAGE]` |
| Right click on Start or on the desktop | *Open the menu*, *Start menu* | *Open Metro*, *Metro* |
| From the other | *Start menu* at the bottom of Metro | *Metro* in the menu |

## Which display

One, never several. `display` in `metro.json` chooses it:

| Value | |
|-------|---|
| `pointer`, as shipped | the display where the pointer is |
| `primary` | the one with the taskbar |
| the name of an output, as `xrandr` has it | that one; the one with the pointer if there is none of that name |

If the display is switched off or changes its size while Metro is open, Metro follows.

## Squares

A page is a grid of squares of side *s* with a gutter *g* between them. A tile of *c* columns and *r*
rows is

```text
width  = c * s + (c - 1) * g
height = r * s + (r - 1) * g
```

so a tile of 2 by 2 is exactly as wide as two tiles and the gutter between them. Applications are 1 by
1. Nothing in a tile changes its size: long names wrap and are then cut with an ellipsis, pictures
keep their proportions, and the border is inside. The icons on the desktop are on such a grid too,
with a size of their own (`desktop.grid` in `desktop.json`).

`tile.size` is meant for a display of 1024 by 768. With `adapt` it grows and shrinks with the
display, by the smaller of the two proportions. At fractional scales side and gutter are rounded to
whole device pixels, so all squares are equal. A display too narrow for `columns` gets fewer.

## The file

`~/.config/aios/metro.json`, checked against `/usr/share/aios/schemas/metro.schema.json`. A page list in
your file replaces the default one as a whole.

```json
{
  "format": 2,
  "display": "pointer",
  "columns": 8,
  "tile": {"size": 112, "gap": 8, "adapt": true},
  "pages": [
    {"name": "Work", "tiles": [
      {"app": "qterminal.desktop", "size": [1, 1], "at": [0, 0]},
      {"widget": "memory", "size": [2, 1], "interval_ms": 5000}
    ]}
  ]
}
```

| Value | Range |
|-------|-------|
| `columns` | 2 to 24 |
| `tile.size`, `tile.gap` | 64 to 240, 2 to 24 pixels before scaling |
| `tile.adapt` | whether `size` follows the display |
| `pages` | 1 to 12, each with up to 100 tiles |
| `app` | file name of a desktop entry. One that is not installed is shown as missing |
| `widget` | see below |
| `size` | columns and rows, 1 to 6 each |
| `at` | column and row, from 0. Without it a tile takes the first free place, in the order given |
| `interval_ms` | 500 to 3600000 |

Files of format 1 go on working. Their tiles become squares as wide as they were, and the next change
writes the file in the new format.

## Widgets

| Name | Shows | Asks |
|------|-------|------|
| `clock`, `calendar` | time; the month, with buttons for others | the clock |
| `cpu`, `memory` | the whole computer | `/proc` |
| `devices` | this computer, and every device that running instances have registered, one at a time | `/proc`, `/sys`, the diagnostics socket |
| `entitlement`, `lanes` | one runtime instance: how much it may run and why; what its lanes do | its diagnostics socket |
| `service` | whether the configured chat service can be reached | opens a connection, sends nothing |

A widget without a source says so; no value is made up. The list is fixed in the program; a file
cannot add code. Widgets only measure while they are visible. All that show the same thing share
one measurement, taken in one place at the shortest interval among them. Nothing is measured when
something is painted, and no widget has a thread. While Metro is closed it does not exist: no window,
no tiles, no measurement.

## Mistakes and the way back

An invalid file does not stop the desktop or Metro. The last version that worked is used, and a
window says what is wrong where. Tiles that lie on each other or reach beyond the page are mistakes
too: `pages[0].tiles[3].at: lies on tiles[1]`.

```sh
aios-config validate metro FILE
aios-config restore last-known-good metro
aios-config reset metro
```

*Restore factory layout* in Metro is the last one. Your file is kept as a backup each time.

## Checked

`desktop/tests/test_grid.cpp` measures the squares, places and borders of tiles at scales 1 to 3.
`desktop/tests/session.py` does it in real sessions: `metro`, `start`, `displays` (800 by 600 to 3440
by 1440, and upright) and `two_displays`.
