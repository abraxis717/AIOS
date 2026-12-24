# The live image

A bootable Arch Linux system with the AIOS runtime, tools and desktop. The same file
starts from a CD or a USB stick, with BIOS or UEFI, on x86_64.

## Build

```sh
sudo make builder             # once
sudo make live-image          # packages, then the image
sudo make live-image-check    # looks into it without starting it
sudo make qemu-test           # starts it in virtual machines and uses it
```

The host needs what [arch-packages.md](arch-packages.md) lists, which also explains
the variables for places, mirror and snapshot. Everything runs in an isolated Arch root
under `AIOS_BUILD_DIR`. The build writes files only; no device of the host is visible
in there. Space: 6 GB for the builder, 3 GB for downloads, 6 GB while building, 2 GB for
the results. `make clean-build` removes all of it, after asking.

In `$AIOS_OUT_DIR/image`:

| File | |
|------|---|
| `aios-VERSION-x86_64.iso` | the image |
| `SHA256SUMS` | of every file here |
| `build.json` | source commit and state, digests of the profile, tool versions, sizes |
| `packages.txt` | every package: version, size, licenses |
| `dependencies.txt` | what each package needs |
| `build.log` | |

An image is built from the last commit. `live_image.sh --worktree` takes the directory
as it is, and `build.json` says so. Package versions are those of the mirror on that
day; `AIOS_SNAPSHOT` pins them.

## Start

Both menus have the same entries. After five seconds the first one starts.

| Entry | | Kernel command line |
|-------|---|---|
| AIOS | desktop | |
| AIOS with persistence | attaches a filesystem you prepared ([usb-deployment.md](usb-deployment.md)) | `aios.persist=on` |
| AIOS, safe mode | factory settings, picture from the firmware instead of the card's driver | `aios.mode=safe nomodeset` |
| AIOS, text console | no desktop | `aios.mode=console` |

The user `aios` is logged in automatically, has no password and may use `sudo`, as on
Arch's own live system. Alt+Ctrl+F2 to F6 are text consoles next to the desktop. If the
desktop stops four times within a minute, a text console takes its place.

Other useful words for the kernel command line (key `e` with UEFI, Tab with BIOS):
`vconsole.keymap=de` for the console keyboard, `copytoram=y` to load the image into
memory and free the stick, `cow_spacesize=2G` for the space for changes.

## What it does not do to the computer

- No disk is attached, formatted, partitioned or used for swap by itself. RAID arrays are
  not assembled. The live medium is attached read-only.
- The person at the desktop can attach removable media with a click, but not disks
  built into the computer. `sudo mount -o ro /dev/... /mnt` does that on purpose.
- EFI variables are read-only. The services of systemd that write boot loader entries,
  EFI variables, crash dumps or TPM keys are masked.
- Nothing listens on the network, and nothing asks a server on the Internet whether there
  is a connection. The clock is not set from the network; `sudo timedatectl set-ntp true`
  changes that until shutdown.
- No installer is included.

`make qemu-test` compares the disk of the virtual computer byte by byte after each run.

## Memory

Changes live in memory: a filesystem that may grow to half of it. Files you save, programs
you install and logs all count against the memory of running programs. When it is full,
writing fails; nothing is moved to a disk. 2 GB are enough for the desktop, 4 GB are
comfortable. Without persistence everything is gone after shutdown.

## Hardware

The image has the kernel and firmware of Arch, microcode for Intel and AMD, Mesa for Intel,
AMD and other cards with free drivers, and libinput. The desktop needs no accelerated
graphics: Qt paints in software. **It has run in QEMU only.** Nothing here says that a
particular computer, card, Wi-Fi adapter or USB stick works; if you try one,
[local-qualification.md](local-qualification.md) says what to record.

**NVIDIA.** The image uses nouveau, or the picture of the firmware in safe mode. Arch's
`nvidia-open` packages would add about 1 GB and tie the image to one kernel build and one
range of cards, and they are proprietary in part. They are left out; whoever needs them can
add the packages to `distribution/arch/archiso/packages.x86_64` and build an image.
Installing them in a running live session does not help, as the kernel module must be there
at the start.

## How it is put together

| Where | What |
|-------|------|
| `distribution/arch/packages/aios-live-profile` | session, persistence and protection units; inactive on an installed system |
| `distribution/arch/archiso` | boot menus, package list, and the files that only an image may have: account, `sudo` rule, automatic login |
| `distribution/arch/scripts/image_build.sh` | runs `mkarchiso`, writes the manifests |

A generator reads the kernel command line at boot and decides what starts. Every live start
is a first start for systemd, which then enables what presets name; a preset in the image
limits that to the console login and NetworkManager.
