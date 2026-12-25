# The graphical session

Three sessions with the packages of S7 and three with the present ones, alternating, each from
an Arch root of its own, X server Xvfb at 1024×768 (software drawing), measured from outside by
`desktop/tests/footprint.py`. Medians in MiB:

| | S7 | S8 | |
|---|---:|---:|---:|
| Desktop shell, fresh: PSS | 32.0 | 26.5 | −17.4 % |
| — private | 26.7 | 23.3 | −12.7 % |
| — of it written by itself | 5.0 | 4.2 | −16.0 % |
| — RSS | 39.9 | 32.2 | −19.3 % |
| Desktop shell after use (menu, Metro, programs opened and closed): PSS | 33.4 | 27.5 | −17.5 % |
| Chat client, idle: PSS | 20.0 | 18.0 | −9.9 % |
| — private | 6.7 | 6.0 | −9.9 % |
| — RSS | 38.1 | 34.3 | −10.1 % |
| X server: PSS | 35.8 | 34.4 | −3.8 % |
| Window manager: PSS | 9.5 | 10.1 | +5.9 % |
| Its menu module, session script: PSS | 2.7 | 2.6 | −1.2 % |
| **All programs of the session: PSS** | **80.1** | **73.6** | **−8.1 %** |
| — after use | 82.2 | 74.7 | −9.1 % |

| | S7 | S8 |
|---|---|---|
| Start of the shell until it is drawn: files not in memory yet | 192 ms | 161 ms |
| — again | 87 to 130 ms | 113 to 117 ms (no difference shown) |
| Launching an application, p50 / p95 / p99 | 93.8 / 95.0 / 95.0 ms | 96.1 / 96.7 / 96.7 (+2.5 %, less than the 5 % that count here) |
| Applying a changed configuration, p50 / p95 / p99 | 3.8 / 4.3 / 6.8 ms | 3.5 / 4.1 / 4.9 (−7 %) |
| Idle shell: wake-ups per second, processor time | 0, 0 | 0 to 0.12, 0 |
| Idle chat: wake-ups per second | 6 | 0 after 10 s |
| Drawing while nothing changes | none | none |
| Metro open: measurements per second | 0.5 | 0.5 |

- **The aims were missed**: −20 % for the shell, −25 % for the chat client. An empty window of
  the same toolkit has 30.3 MiB resident under conditions in which the shell has 35.4 and the chat 37.5.
  What is left above the toolkit is small, and getting below it would mean another toolkit.
- How much of a program's files counts as its memory depends on the page cache: Linux maps ahead what
  it holds, in blocks as large as they were read. With files just installed the same comparison gave
  −24 % for the shell and −15 % for the chat. The table is the state after a start of the computer, with
  only what the session itself has read, and agrees with the virtual machine (below). What a
  process has written itself does not depend on it.
- The window manager itself has 1 MiB more private memory than the stock build, whose
  libraries were shared with other programs. It saves 265 MB on the medium.
- Closing the chat ends its process; nothing stays (checked by the session tests).

## What was changed

**D1.** Shell, settings, System Properties and the configuration tools no longer link QtNetwork,
which brought 30 libraries (TLS, Kerberos, HTTP…) only for a local socket. A small class
does that. **D2.** The chat needs it: it is a module there, loaded with the first
message.

**D3.** The desktop's background was a picture of the size of the screen, held by the shell and by
the X server. Now the X server paints a colour, a gradient or a small tile by itself. Only a
picture that fills the screen is still held, once.

**D4.** Metro is built when it opens, and given back a second after it closed. Hidden widgets
measure nothing, as before; all visible ones share one reading of the system.

**D5.** Applications were read twice at start. **D6.** The blinking caret of the chat's input
field woke the processor six times a second; it now rests after ten seconds without a key.

**D9.** Found by the soak. Qt keeps scaled pictures for reuse, up to 10 MiB. Every window brings
an icon of its own and every changed configuration new ones, so the shell gained memory for as
long as it was used. The limit is now 1 MiB, times the square of the scale. Private memory of the shell,
one thing done again and again:

| | S7 | S8 |
|---|---|---|
| 1,800 changed configurations | +3,412 KiB, and going on (1.9 KiB each) | +1,508 KiB, of which 84 in the second half |
| — 4,200 | not run | +1,568 KiB, of which 64 in the last 3,000 |
| 1,400 programs started and closed | not run (240: 1.7 KiB each) | +1,296 KiB, of which 0 in the last 200 |
| 12,000 requests through its socket | +0 | +0 |

The last row was not always so: until the soak showed it, the small class of D1 left the timer
of every request behind until its five seconds were over, up to 2.4 MiB at 1,000 requests a
second. A session test now sends 3,000 requests and looks at the memory.

## What was tried and not kept

- **D7.** One allocation arena, early trimming, no GL integration, no input method, no
  accessibility, alone and together, on the unchanged programs of S7: 34.9 to 35.4 MiB for the
  shell. No effect.
- **D8.** `madvise(MADV_DONTNEED)` on the code of libraries after the start would make the
  figures smaller without anything being saved: the pages stay in the page cache.

## The same to look at and to use

The session tests of S7 (207 checks: menu, title bars, Metro, chat, settings, recovery, five
sizes and scales) pass, and 24 new ones. They also take 25 pictures. With both versions run one
after the other, 19 of them were the same to the last pixel. The other six differ in what they
show at that moment (clock, uptime, process and port numbers, measured values, how far an answer has
arrived), and one is better: at 2560×1440 with scale 3, S7 left a black column at the right edge.
The digests of all pictures are in the receipt.

One thing had been lost with D3, and a comparison of pictures showed it: a notice at login no
longer had the keyboard, in 31 of 40 starts. The window that is now the background passed the keyboard on
to the icons with a time newer than the window manager's own request for the notice, which the X server
then ignored. It uses the window manager's time now (`WM_TAKE_FOCUS`): 40 of 40. Who has
the keyboard is checked in ten situations since, and was compared with S7 in 14.

![S7 on the left, S8 on the right](../images/s7-s8.png)

## With and without OpenGL

On the live image the X server is the largest part by far, as it loads Mesa and LLVM. The preset
`low-memory` ([../profiles.md](../profiles.md)) does without. Both measured in one virtual
machine started from the image, no graphics processor, `qemu_test.py --only desktop_memory`, PSS
in MiB:

| | S7 image | S8 as shipped | S8 `low-memory` |
|---|---:|---:|---:|
| X server | 102.0 | 100.9 | 10.7 |
| Desktop shell | 32.2 | 26.7 | 27.5 |
| Window manager | 8.8 | 5.2 | 5.2 |
| All programs of the session | 145.5 | 135.5 | **46.0** |
| Used in the whole system | 387.5 | 405.1 | **375.7** |

(The last row varies by 20 to 40 MiB from start to start. Between S7 and S8 as shipped it
shows no difference; the preset saved 42, 49 and 29 MiB of it in three runs.)

It is not the default because it takes something away: programs that need OpenGL do not start.
With a graphics processor the drivers differ, and so will the figures; that is untested.
