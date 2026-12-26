# On a USB stick

Physical USB sticks have not been tested; only their emulation in QEMU.

## Write

**Everything on the stick is lost.** Check the image first:

```sh
cd build-arch/out/image && sha256sum -c SHA256SUMS
```

On Linux, `aios-usb-write` from the package `aios-tools`, or `tools/aios-usb-write` in the
repository:

```sh
aios-usb-write --list                          # disks that could be written
aios-usb-write --check /dev/sdX                # would it accept this one? writes nothing
sudo aios-usb-write aios-0.10.0-x86_64.iso /dev/sdX
```

You name the device; it never chooses. It shows model, size and connection, asks you to type
the device's name, writes, and reads everything back to compare. It refuses partitions,
disks that are neither removable nor attached by USB, anything mounted or in use, and
every disk that carries the running system.

Elsewhere any program that copies an image unchanged will do, for example Rufus in "DD" mode
or `dd` on macOS. Programs that copy the files onto a filesystem of their own do not work.

Then start the computer from the stick; the key for the boot menu is often F12, F10 or Esc.
The boot loader is not signed: a computer that enforces Secure Boot refuses it.

To find out what works on this computer, and to report it: `aios-qualify --ask`
([local-qualification.md](local-qualification.md#the-live-system-on-a-real-computer)).

## Keep something: persistence

Off by default. It takes three deliberate steps: a filesystem that you make, a choice of
what to keep, and the boot entry *AIOS with persistence*.

**1. A filesystem.** On a second stick or on a new partition behind the image on the same
one. No AIOS tool partitions or formats. For a partition on the same stick, in the live
system, with `/dev/sdX` being the stick (`lsblk`):

```sh
sudo fdisk /dev/sdX               # n, accept the defaults, w; leave the others alone
sudo mkfs.ext4 -L AIOS_PERSIST /dev/sdX3
```

**2. What to keep.** Each kind has a directory of its own and is switched by itself:

```sh
aios-persist init
aios-persist enable settings documents
```

| Kind | Keeps |
|------|-------|
| `settings` | desktop preferences, `~/.config/aios` |
| `documents` | `~/Documents` |
| `applications` | the rest of `~/.config`, and `~/.local/share` |
| `diagnostics` | `~/Diagnostics`, for reports that you save |
| `appdata` | `~/AppData`, for applications that keep data of their own |

**3. Restart** with the entry *AIOS with persistence*. `aios-persist status` and System
Properties show what is on, and the desktop says so if it does not work. Other entries
ignore the filesystem.

The runtime keeps nothing: contexts, messages and memory are gone when the application ends.
Wi-Fi passwords are not kept either. The filesystem is not encrypted.

**Back to the start.** `aios-persist disable settings` stops using a kind and keeps the
data; `aios-persist forget settings` deletes it after asking. If settings are the problem,
*safe mode* starts without them, and [desktop.md](desktop.md#when-something-is-wrong) has
the smaller steps.
