# An image for one machine

By default an image is for any x86_64 computer. A target plan adds what one machine can use on top of that:
the inventory of the target ([inventory.md](inventory.md)) selects groups of a policy, and the groups select packages.
Nothing is taken away, so the image still starts elsewhere, with the same rescue entries and software rendering.

    make target-plan TARGET=host                          look at it, for this machine
    make target-plan TARGET=target.json PLAN=plan.json    keep it, for another one
    make live-image PLAN=plan.json                        the image, in out/image-target-DIGEST
    make live-image-check PLAN=plan.json
    make usb-wheel PLAN=plan.json                         the bundle for a USB stick
    aiosctl reconcile                                     on the machine: is it the one?

or without `make`:

    aiosctl inventory --json > target.json                on the target
    distribution/deployment/target_plan.py plan --target-snapshot target.json --dry-run
    distribution/deployment/target_plan.py plan --target-snapshot target.json --output plan.json
    distribution/arch/scripts/live_image.sh --target-plan plan.json
    distribution/deployment/target_plan.py compare plan.json --release-dir out/image-target-DIGEST
    distribution/deployment/build_wheel.py --release-dir … --output … --commit … --target-plan plan.json

## Three modes, and no fourth

| | |
|---|---|
| `--portable`, or no plan | as always |
| `--target-host` | the machine that runs the command. The inventory comes through a pipe and is not stored |
| `--target-snapshot FILE` | another machine; `-` reads a pipe |

The builder is never taken for the target. A target that is missing, malformed, incomplete or of an
architecture without an image ends the command before anything is written, and nothing takes its place. In a
virtual machine on a Mac (Lima) `--target-host` is the virtual machine, and the plan says so
(`source-virtual`); for the Mac, take its own inventory there and import it. macOS shows which devices there
are; that Linux drives them it can not show (`source-not-linux`).

An inventory is also held against itself, so that a device it does not describe is not taken for a device
that is not there. It is refused if it counts other numbers of PCI functions or graphics processors than it lists;
if a display controller or an accelerator is on the bus of a Linux system and nothing describes it; if a device is
described twice, has another address than its function, or is on nothing that could carry it. What the
system would not say is no contradiction: the plan is made and names it, and is then not complete.

| `unknown` | |
|---|---|
| `device-undescribed` | the bus has the device, the system said nothing more about it (macOS) |
| `function-unclassified` | a PCI function without a class: it could be any device |
| `device-unidentified`, `network-unidentified` | no vendor and device numbers |
| `device-unmatched` | the policy has no group for it |
| `driver-unbound`, `driver-other` | no driver was bound to it, or another one, such as the firmware's picture |
| `graphics-unreadable`, `processors-cut` | the system refused the list, or it was too long |
| `source-not-linux`, `source-virtual`, `source-recorded` | who looked |

A machine without graphics, several equal cards, several functions on one board and a picture of the firmware are all
in order. That a machine has *no* such device is believed only of an inventory that is whole and agrees with itself.

## What decides

[`policy.json`](../distribution/arch/archiso/target/policy.json) is the only place with names of packages and modules. A
group has a kind of device and a vendor, free drivers only, and the image profiles it is for. From an inventory the
planner takes architecture, system, vendor and device numbers, how many of each, and whether a driver was
bound. No text of it gets into a package list, a path or a command.

| Target has | Added to the desktop image |
|---|---|
| Intel GPU | `vulkan-icd-loader vulkan-intel aios-vulkan` |
| AMD GPU | `vulkan-icd-loader vulkan-radeon aios-vulkan` |
| NVIDIA GPU | `vulkan-icd-loader vulkan-nouveau aios-vulkan` |
| virtio GPU | `vulkan-icd-loader vulkan-virtio aios-vulkan` |
| Mellanox, QLogic, Netronome, Cavium network cards | the firmware package of each, else in the extended image only |

Kernel drivers, firmware of GPUs and Mesa are in every desktop image already: the plan requires the module and adds nothing.

The digest covers all that decides: devices, groups, packages, modules, architecture, the policy, what is
unknown. It does not depend on order, clocks, load, free memory, link speeds or bus numbers. Where the inventory
came from and the bus numbers stand beside it as `evidence`.

A plan is not trusted. Whoever takes one derives it again from its devices and the policy of the source being
built, and refuses it if anything else is in it, whatever its digest says.

## Where it acts

`image_build.sh` puts the package list of a profile together, `packages.x86_64`, which `mkarchiso` installs. The plan's
packages are appended there, then `pacman` resolves the whole list without installing it, so that a missing
package or a conflict ends the build at once. After that nothing changes the contents: `build_wheel.py` puts a
finished image into partitions and never modifies it.

`build.json` then has `target`: the plan's digest, the groups, what was asked for and what was added. Every
image, also a portable one, has `target_modules`: which of the policy's drivers its kernel has.

## An image that exists already

`compare` and `build_wheel.py --target-plan` read `build.json` and `packages.txt`, if `SHA256SUMS` vouches for them:

| | |
|---|---|
| `compatible` | all that the plan asks for is proven to be there, also if the image was built without it |
| `incompatible` | something is missing. No bundle is made: build an image with the plan |
| `unknown` | older images do not say which modules they have. No bundle is made either |

The system partition of a bundle has 1536 MiB (1024 in bundles up to R10, see
[linux-portable-deployment.md](linux-portable-deployment.md#bundle-layout)). A plan that adds large firmware can still make an
image that starts from CD and does not fit: `build_wheel.py` then says by how much and makes nothing.

`compatible` is about packages and modules only, and is what `compare` is for. `build_wheel.py --target-plan` asks for more: the
image has to be built with *that* plan. At the start a system is compared with the plan inside it, so a bundle that
claims plan B around an image of plan A, or around a portable one, would have its claim answered by the wrong plan, or never. It
is refused, with both digests and what to run: `make live-image PLAN=…`.

Without `--target-plan` a bundle can still be made of any image; it claims then only what the image itself was
built for. The bundle's `manifest.json` has `target` with the digest, and `complete`: false as long as something is
unknown about the machine. Bundles without it, and all older ones, stay valid and claim nothing.

## At the start

`aios-inventory.service` of the live system reads the machine again, in memory, and compares it with the plan that is
in the image. The result is in `/run/aios-reconcile`; `aiosctl reconcile` shows it again.

Every image has a note, `/usr/share/aios/target/image.json`: made for no particular machine, or for which plan,
with the plan's digest and the SHA-256 of `plan.json` beside it. The build writes both and compares them with
`build.json`. The note is no signature: whoever can write into the image can change both. It shows damage, a lost plan
and an exchanged one.

| `RECONCILE=` | Exit | Only if |
|---|---|---|
| `MATCH` | 0 | the plan is whole, its content fits its digest and the note of the image, the look at the machine was steady and complete, and nothing in it disagrees |
| `PORTABLE` | 0 | the note says that the image was made for no particular machine, and there is no plan |
| `DIFFERS` | 1 | something was seen that is not as planned: a device missing or new, another driver or none, another architecture, a virtual machine in place of a physical one or the other way round, a missing module |
| `UNKNOWN` | 1 | anything else |

`UNKNOWN` is said without comparing if devices still came or went in the last attempt, if a list was cut or the time ran
out, if the bus could not be listed, and if the plan or the note is missing, unreadable, damaged, of another version or
for something else. A file that is absent, one that this process may not read, and one that is damaged are three different
messages. A device that does not say what it is, a driver link that could not be read, and an endpoint that this process may not
open leave the answer open too; what was seen to differ is still a difference.

`PLAN_DIGEST=` is the plan that the answer is about, `IMAGE_PLAN_DIGEST=` the one that the image was built with, and
`PLAN_INTEGRITY=` what vouches for the first: `image-note`, `own-digest` (a file given with `--plan`: its content fits
its digest, and nobody says where it is from), or `none`. With `--plan` the answer is about that file. If the image was built with
another plan it is never `MATCH`, but says to build an image with the one asked for.

Bus numbers may have changed; that is noted and never matters, because nothing is bound by them. The start does not
wait for the unit, nothing is loaded, installed or changed, and whatever it says the desktop comes up as in any image.
