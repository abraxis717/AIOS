# Relief style

Everything on the desktop is a rectangle that stands out, lies flat or is sunk in. Light comes
from the upper left. One function, `paintRelief()` in
[`desktop/ui/relief.h`](../desktop/ui/relief.h), paints every border.

![Start menu with the pointer on Settings](images/start-menu.png)

## Colors

| Name | Default | Used for |
|------|---------|----------|
| `desktop_background` | `#008080` | behind the icons |
| `surface` | `#C0C0C0` | panels, buttons, title bars, menus |
| `surface_light` | `#FFFFFF` | outer lit line |
| `surface_highlight` | `#DFDFDF` | inner lit line; surfaces under the pointer |
| `surface_shadow` | `#808080` | inner shaded line; disabled text |
| `surface_dark` | `#404040` | outer shaded line |
| `text` | `#000000` | |
| `field` | `#FFFFFF` | behind text that can be edited |

There is no accent color. A selection is a sunk gray surface with black text. No rounded
corners, blurred shadows, gradients or transparency.

## Border

Two lines, from the outside in:

| | Upper and left | Lower and right |
|---|---|---|
| Raised | light, highlight | dark, shadow |
| Recessed, pressed | dark, shadow | light, highlight |
| Thin (one line) | light | shadow |
| Flat | nothing painted | the place is kept |

In layouts a line takes one logical pixel. Painted, it is `floor(scale)` device pixels wide, on
whole pixels: 1 pixel at 1.0, 1.25 and 1.5, 2 at 2.0, 3 at 3.0. So all sides are equal at any
scale. `contentRect()` gives the space inside, and everything inside is laid out in that; this is
what makes nesting work to any depth.

## States

| State | Look |
|-------|------|
| Flat | menu entries, tool buttons, icons at rest |
| Hovered | raised, surface in `surface_highlight` |
| Pressed, checked, selected, open | recessed, content moved by one logical pixel within its place |
| Focused by keyboard | dotted line inside the border, in any of the states above |
| Disabled | text in `surface_shadow` with a light copy below it |

A state never changes the size or place of anything: the border's place is always reserved.

| Element | At rest | Under the pointer | Pressed or chosen |
|---------|---------|-------------------|-------------------|
| Button, taskbar button, title bar control | raised | raised, lighter | recessed |
| Entry of a menu or menu bar, tool button, desktop icon, tile | flat (tile: raised) | raised | recessed |
| Tab | raised | raised, lighter | joined with its page |
| List entry | flat | raised | recessed |

**Title bars** are raised surfaces with raised controls in them: help where a window offers it,
minimize, maximize, close. An active one has black text and full contrast, an inactive one gray
text and weak edges. Controls act when released, so a press can be taken back by moving away.

## Checked

`desktop/tests/test_relief.cpp` paints and measures every pixel of nested surfaces at depths 1, 2,
4 and 8 and scales 1, 1.25, 1.5, 2 and 3, and that hovering, pressing and focusing move nothing.
`desktop/tests/session.py` checks the same on real sessions of different sizes.
