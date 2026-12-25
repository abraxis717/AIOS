# Packages and images

## Result

| | S7 | S8 *desktop* | | S8 *core* |
|---|---:|---:|---:|---:|
| Image file | 1,633,009,664 B | 959,787,008 B | −41.2 % | 690,302,976 B |
| Packages | 401 | 382 | | 189 |
| Installed, as packages say | 2,222,782,676 B | 1,986,368,441 B | −10.6 % | 1,228,199,858 B |
| Files in the root filesystem | 2,240,906,117 B | 1,717,781,973 B | −23.3 % | 998,736,063 B |
| — compressed (SquashFS) | 1,133,879,296 B | 793,378,816 B | −30.0 % | 523,689,984 B |
| Loaded before the system (initramfs) | 225,494,069 B | 59,406,915 B | −73.7 % | 59,401,041 B |

The aim was about −20 %. S7 is the image that its receipt describes, S8 is built from the source
that the receipt of S8 names, both from the same package mirror within a day.

## The three images

| | For | Contains |
|---|---|---|
| `core` | servers, headless work, the runtime alone | text console, network, disk and file system tools, runtime, `aiosctl`, Python binding. No graphical library at all |
| `desktop` | the default | core, X11, Qt 6, the desktop, sound, file manager, terminal |
| `extended` | rare hardware, a workbench | desktop, manuals, firmware of network switches, further tools |

`make live-image PROFILE=core|desktop|extended`. The lists are in
`distribution/arch/archiso/packages`, with a reason for each group. Of the 401 packages of S7:

| Class | Where now |
|-------|-----------|
| Needed to start: kernel, systemd, file systems, boot loaders | all |
| Hardware: firmware, microcode, wireless | all; graphics firmware not in core |
| The runtime and its tools | all |
| Desktop, X server, Mesa, fonts, sound | desktop, extended |
| Drawn in by fvwm3 only: Python, Perl, librsvg, glycin, libjxl, pango, cairo … (21) | gone |
| Manuals, switch firmware | extended |
| Build tools and qualification tools | none; never were |

## Where it came from

| | Change | In the image |
|---|---|---:|
| I1 | The initramfs has no graphics drivers. They are loaded from the medium once it is there. The initramfs is on the image twice (UEFI and BIOS), and each held 146 MiB of firmware for them | −332 MB |
| I2, I3 | Firmware that no driver of this kernel can ask for; firmware of switches; manuals | −247 MB |
| I4 | `aios-fvwm3` instead of `fvwm3` | about −60 MB |
| I5 | The kernel and the microcode are beside the root filesystem already | −35 MB |

(I4 is what remains after the others were measured one by one.)

**What "can ask for" means (I2).** Left out are, by name (`archiso/exclude`):

- parts of ARM and MIPS chips, which no PC has;
- versions of Intel wireless firmware older than the newest that `iwlwifi` knows for that radio,
  which it asks for first;
- NVIDIA's 535.113.01, where 570.144 is there: `nouveau` takes the newest.

Nothing is left out because a device is rare. `image_check.py` compares pacman's own file lists with
the image and with what its 6,575 modules ask for, follows links, and wants a reason for **every**
missing file. It was needed. The first list had three mistakes: the 570.144 bootloader of GeForce 16
and 20 cards is a link to the older file, and versions of Intel firmware that were taken for old ones
are the newest for some radios (100 for *gf* and *hr*, 77 for *jf*). Those computers would have had
no `nouveau` acceleration or no Wi-Fi. No test in a virtual machine would have shown it.

**License texts** stay: `/usr/share/licenses`, and the notices beside the firmware, also those of
files left out. `packages.txt` beside each image lists every package with its licenses.

**Translations** of messages (38 MB compressed) stay: they are a function.

## Compression

The reduced desktop tree, 4 processors, one build each. Reading is the processor time of one thread
to read 346 MB of files.

| | Size | Building | Reading | Decision |
|---|---:|---:|---:|---|
| zstd 19, blocks of 1 MiB | 843.8 MB | 141 s | 0.48 s | kept |
| zstd 22 | 843.7 MB | 166 s | | rejected: nothing gained |
| zstd 19, 256 KiB | 868.6 MB | 142 s | 0.66 s | rejected: larger and slower |
| xz with x86 filter | 816.0 MB | 259 s | 4.86 s | rejected: 28 MB for ten times the processor time, at every start of a program |
| zstd 19, modules unpacked before | 820.3 MB | 225 s | | rejected: files would differ from what pacman installed |
| — firmware too | 814.3 MB | 239 s | | rejected: the same |

## Building the same image again

`build.json` names the source, the digest of every profile file and the versions of the
builder; `packages.txt` every package. The package mirror moves on every day, therefore:

```sh
make snapshot                          # keeps every package in use, with digests
AIOS_SNAPSHOT=local:NAME make live-image      # built from these only, no network
```

Tried from end to end: 503 packages were kept, a second builder was made from them, and all
eight packages and both images were built in it, in a network namespace that has no network. The
packages and **both images are identical byte for byte** to those built with network (digests:
[measurements.json](measurements.json)). For that, everything had to go that is different in each
build: made-up identities (`/etc/machine-id`, `/etc/nvme`), the cache of `ldconfig`, and the times
of the files in the ISO. It holds for the same source, the same packages and the same versions of
the tools; a newer `mksquashfs` or `xorriso` may write other bytes.

A dated state of the *Arch Linux Archive* (`AIOS_SNAPSHOT=2026-12-24`) is supported as in S7. It stays
**not qualified**: the machine this was made on may not reach `archive.archlinux.org`.

## Memory and time of the running system

The images of S7 and S8, started three times each, alternating, in the same virtual machine: UEFI, 2
processors and 3 GB, all emulated (`qemu_test.py --only desktop_uefi`). The image of S8 was built from
`f08c522`, which lacks only the last two corrections of the shell. Lowest, median, highest:

| | S7 | S8 *desktop* |
|---|---:|---:|
| Memory used after the start, whole system | 384 / 385 / 388 MiB | 376 / 389 / 392 MiB |
| — with menu, file manager, terminal and System Properties used | 454 / 454 / 471 | 435 / 446 / 450 |
| Programs of the graphical session, PSS | 145 / 146 / 146 | 135 / 135 / 136 |
| Kernel until the desktop is there | 71 / 77 / 82 s | 68 / 83 / 85 s |

The session became smaller, by 7 %. For the system as a whole and for the start no difference is shown:
the two vary more from one start to the next than they differ. The smaller initramfs saves
reading, which costs nothing here; on a slow USB stick it should show, and that is untested. *core* uses
337 to 354 MiB after the start (three runs).

Found on the way and not changed: at every start the live system rebuilds the cache of the
linker, the journal's catalog and the users' records, as if it had just been updated. In emulation that is
about 6 of 60 s, in S7 as well.
