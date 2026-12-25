# Metro

A launcher with pages of tiles, opened from the Start menu, by Ctrl+Alt+M or `aios-shellctl metro`.
A tile starts an application or is a widget. *All applications* lists everything by category; typing
searches. A right click on an application pins it; a right click on a tile sizes, moves or removes it.
Tiles can also be dragged. Esc or *Return to desktop* closes it.

![Metro above the taskbar](images/metro.png)

## The file

`~/.config/aios/metro.json`, checked against `/usr/share/aios/schemas/metro.schema.json`. A page list in
your file replaces the default one as a whole. Tiles fill rows from left to right in the order given.

```json
{
  "format": 1,
  "mode": "fullscreen",
  "tile": {"width": 110, "height": 72, "gap": 8},
  "pages": [
    {"name": "Work", "tiles": [
      {"app": "qterminal.desktop", "size": [2, 1]},
      {"widget": "memory", "size": [2, 1], "interval_ms": 5000}
    ]}
  ]
}
```

| Value | Range |
|-------|-------|
| `mode` | `panel` above the taskbar, or `fullscreen` |
| `tile.width`, `.height`, `.gap` | 48 to 240, 40 to 240, 2 to 24 pixels before scaling |
| `pages` | 1 to 12, each with up to 100 tiles |
| `app` | file name of a desktop entry. One that is not installed is shown as missing |
| `widget` | see below |
| `size` | columns and rows, 1 to 6 each |
| `interval_ms` | 500 to 3600000 |

## Widgets

| Name | Shows | Asks |
|------|-------|------|
| `clock`, `calendar` | time; the month | the clock |
| `cpu`, `memory` | the whole computer | `/proc` |
| `entitlement`, `lanes` | one runtime instance: how much it may run and why; what its lanes do | its diagnostics socket |
| `service` | whether the configured chat service can be reached | opens a connection, sends nothing |

A widget without a source says so; no value is made up. The list is fixed in the program; a file
cannot add code. Widgets only measure while they are visible. All that show the same thing share
one measurement, taken in one place at the shortest interval among them. Nothing is measured when
something is painted, and no widget has a thread.

## Mistakes and the way back

An invalid file does not stop the desktop or Metro. The last version that worked is used, and a
window says what is wrong where.

```sh
aios-config validate metro FILE
aios-config restore last-known-good metro
aios-config reset metro
```

*Restore factory layout* in Metro is the last one. Your file is kept as a backup each time.
