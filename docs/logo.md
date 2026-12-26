# The logo

A green cube, on the Start button and at the top of Metro. Nothing else uses it.

![The cube at its four drawn sizes, and Start and Metro with it](images/logo.png)

## Another one

It is an ordinary PNG file, of any size, with transparency; what is transparent shows the button.
It is enlarged without smoothing. No program has to be rebuilt:

```sh
mkdir -p ~/.local/share/aios
cp my-logo.png ~/.local/share/aios/start-logo.png
aios-config reload
```

| Looked for | |
|------------|---|
| `start.logo` in `desktop.json`, if it is an absolute path | that file |
| `~/.local/share/aios/` | yours |
| `/usr/share/aios/desktop/` | for everybody on this computer |
| in the program | if the others are missing or no pictures |

Removing your file, or `aios-config reset desktop` if you set a path, brings the cube back.
`aios-theme logo FILE SIZE` writes it at any size.

## Sizes

There are four drawings, of 40, 32, 24 and 16 pixels. Other sizes are whole multiples of one of them, in
the middle of a transparent square: 48 has the one of 40, 64 the one of 32 twice as large. So every
line of the outline is as thick as the others. The desktop uses 16 on Start and 24 in Metro, times the
scale. A file of your own is used as it is, at every size.

## Colors

| | |
|---|---|
| `#000000`, `#FFFFFF` | outline; highlights. Both as in the reference |
| `#1B4D3E` (Brunswick green), `#225A3B` | right face, in two halves |
| `#BFFF00` (lime) | upper face |
| `#A0E419`, `#80C832` | bands on it |
| `#CEFF55`, `#DCFFAA` | left face and the reflections on it |
| `#32852D` | dark bands on the left face, edges of the right one |
| `#87C26B`, `#EEFFD5` | lit edge in the shade; glow around the highlights |

## Where it comes from

The owner of the project supplied a picture of a blue cube as reference: JPEG, 1600 by 1600 pixels,
SHA-256 `64818e2f2323637ed99538d08723e3c935b0407e90ccff7f19195173a3904841`. It is a drawing of 128 by 128
pixels, enlarged 12.5 times, and the cube is 40 by 40 of these.

[`desktop/assets/cube.py`](../desktop/assets/cube.py) reads it from there. For each pixel of the drawing it takes the
median of the middle of its square, which leaves out what the compression did at the edges, then the
nearest of the drawing's twelve colors, and puts one green in the place of each. Nothing is drawn by
hand and nothing is smoothed. Run again, it gives the same file:

```sh
python3 desktop/assets/cube.py REFERENCE.jpg
```

Two things are left out: the background with its frames, and the ends of the star of light that reach
over the outline. In the four places where the light lies on the outline, the outline is black again.

**Rights.** The reference was supplied for this purpose; who made it and under which terms it may be
passed on is not known to this project. The cube follows its drawing pixel by pixel. So it is no
independent work, and it is **not cleared for public distribution**. The reference itself is not in the
repository or in any package. Clear this, or put another PNG in its place, before anything is
published.
