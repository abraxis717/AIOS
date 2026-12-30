# The desktop

A shell with a taskbar, a Start menu and a launcher, in gray relief on a picture. It is inspired by
desktops of the late nineties and contains no code, image, font or icon of any of them.

- [relief-style.md](relief-style.md): how surfaces are drawn
- [metro.md](metro.md): the launcher and its widgets
- [logo.md](logo.md): the cube, its origin, and how to replace it
- [chat.md](chat.md): the chat window and services for it

![The live system in QEMU: file manager, and a terminal with aiosctl doctor](images/live-desktop.png)

## Parts and why

| | Choice | License | Reason |
|---|--------|---------|--------|
| Toolkit | Qt 6 Widgets | LGPL-3.0 | Paints in software, has a style interface that covers every control, and other Qt programs can use the same style |
| Window manager | fvwm3 | GPL-2.0-or-later | Small, reads its look from a file and pictures, so title bars need no code of ours |
| Display | X11, Xorg | MIT | Window managers, panels and input tools for it are mature. Runs without privileges |
| Fonts | Liberation | OFL-1.1 | |
| Shell, style, applications | `desktop/` | none chosen yet | |

There is no compositor: nothing here is transparent. No graphics accelerator and no browser
engine is used. On Wayland the shell does not run; a taskbar there needs protocols that not
every compositor has. The desktop does not link the runtime library. It reads what running
instances serve ([runtime-configuration.md](runtime-configuration.md)).

## Keys

| | |
|---|---|
| Super or Ctrl+Esc | what Start opens: the menu, or Metro if you chose so |
| Ctrl+Alt+S, Ctrl+Alt+M | the Start menu, Metro |
| Ctrl+Alt+D, Ctrl+Alt+T | show desktop, terminal |
| Alt+Tab, Alt+F4 | next window, close |
| Alt+Space, Alt+F7 to F10 | window menu; move, size, minimize, maximize |

## Settings

The program *Settings* covers everything. The same values are in three files that you can edit:
`desktop.json`, `metro.json` and `chat.json`.

```sh
aios-config show desktop                         # values in force
aios-config set desktop taskbar.height 34        # checked before it is written
aios-config validate desktop my-desktop.json     # a file, before using it
aios-config diff                                 # what differs from the defaults
aios-config reload                               # after editing a file by hand
```

Each layer overrides the one before, value by value:

| Layer | Where | |
|-------|-------|---|
| Defaults | `/usr/share/aios/defaults` | from the package, and built into the programs |
| System | `/etc/xdg/aios` | an administrator |
| You | `~/.config/aios` | Settings and `aios-config` write here |
| Session | `$XDG_RUNTIME_DIR/aios-session` | gone at logout |

Useful values, all in `desktop.json`; the schemas in `/usr/share/aios/schemas` describe each:

| Value | |
|-------|---|
| `theme.palette.*` | eight colors |
| `theme.scale` | 1 to 4 for everything; from the next session |
| `taskbar.height`, `taskbar.order` | parts from left to right: `start` `quick` `tasks` `tray` `network` `settings` `clock` `chat` |
| `taskbar.quick_launch`, `start.shortcuts` | desktop entries |
| `start.mode` | what Start opens: `menu` or `metro` ([metro.md](metro.md#what-start-opens)) |
| `start.label`, `start.logo` | |
| `clock.hours`, `.seconds`, `.date`, `.format` | 12 or 24; `format` replaces them, for example `ddd HH:mm` |
| `desktop.icons` | name, icon, and what it opens |
| `desktop.grid` | side of the square of an icon, and the gap between two |
| `desktop.wallpaper.image`, `.mode` | the picture; `fill` `fit` `stretch` `center`, or `solid`: only the color `theme.palette.desktop_background` |

**The logo** is an ordinary PNG file. Copy yours to `~/.local/share/aios/start-logo.png` and run
`aios-config reload`; nothing has to be rebuilt. [logo.md](logo.md) has the details.

## System Properties

![System Properties, General](images/system-properties.png)

What the computer is, and what the kernel and running AIOS instances report. It changes
nothing. What cannot be read says "not reported" instead of a guess.

*Devices* shows what computes here: this computer, and every device that a running program has
registered with its AIOS runtime. Of each, five things are kept apart, because they are not the same:

| | |
|---|---|
| physical | what is built in |
| estimated available | what nobody used when it was last measured; *Measured* says when that was |
| granted entitlement | what the runtime may use now |
| allocated by the runtime | what it has in use |
| registered from outside | memory that a program brought along, outside the entitlement |

![Devices, with a simulated accelerator of a test program](images/devices.png)

What nobody has measured is "not known", never zero. The desktop starts no driver to fill this page. It
asks the programs that run, once for all windows and widgets, and only while one of them can be
seen. Without any device there is still this computer. The Metro widget `devices` shows the same in short.

## What it costs

On a virtual display of 1024 by 768 the shell has a proportional share of 29 MiB of memory
and the whole session with its X server 89 MiB. While nobody touches it, nothing is painted
and the shell does not run at all; the clock wakes it when it has something new to show. Some
parts exist only while they are used:

- Metro and its widgets are made when Metro opens and given back one second after it closes.
  Until it closes there is one measurement every two seconds for all widgets together, and none
  for a widget that cannot be seen.
- The background is painted by the X server, from one color; no picture of the screen is kept.
- Settings, System Properties and the chat window are programs of their own, gone when closed.
- The network code of the chat window is loaded with the first message.

[optimization/desktop.md](optimization/desktop.md) has the measurements and how to repeat them.

## Sessions

The Session Inspector lists the programs, windows and web pages that the session keeper knows
([sessions.md](sessions.md)): state, memory, what could be given back, last use, relevance, why one
stays, and whether it can be brought back. Its buttons keep one in memory, make it smaller, put it
away, restore it or close it. What would be refused is not offered, and nothing is chosen for you.

The shell reports windows to the keeper, which of them has the keyboard, and every ten seconds at
most that mouse or keyboard have been used at all (the X server's own idle time; no key is read).
Without a keeper it looks for one every 15 seconds. Losing the focus closes nothing.

A program of yours can take part with two lines in its desktop entry: `StartupWMClass=`, the class of
its windows, and `X-AIOS-Restorable=true`, if closing it asks nothing and loses nothing.

## When something is wrong

A file with a mistake is never used in part. The last version that worked stays in force, and a
window names the file, line and reason. After that, in growing order:

```sh
aios-config restore last-known-good desktop    # put the last working file back
aios-config backups                            # copies; one is made before every reset
aios-config restore NAME
aios-config reset metro                        # one area; the others stay as they are
```

If the shell stops, it is started again; after three times within a minute it goes on with
factory settings. To start that way yourself, with your files neither read nor changed, use
*safe mode* in the boot menu, or from a text console:

```sh
aios-session-start --factory
```

## Other programs

The live system has these from Arch:

| Program | For | Look |
|---------|-----|------|
| pcmanfm-qt, featherpad, qterminal, pavucontrol-qt | files, text, terminal, sound | the relief style; their own icons |
| nmtui, in a terminal | network | text |
| xterm | terminal if nothing else starts | its own |

Any Qt 6 Widgets program takes the style through `QT_STYLE_OVERRIDE=aios`, which the session
sets. GTK, Qt Quick and other programs keep their own look inside our title bars.
