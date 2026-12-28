# AIOS Linux portable deployment

## Current scope

This update introduces the portable deployment compiler,
bundle verification, Linux device discovery, interactive
planning and a shared deployment transaction lifecycle.

The Linux transaction has been qualified against a
disposable kernel-backed loop device, including GPT
publication, EFI and SYSTEM transfer, persistence
formatting and independent readback verification.

Automated physical-device deployment remains disabled.

## Commands

    make usb-tests
    make usb-list
    make usb-wheel
    make usb-check
    make usb

The usb-wheel target requires a previously built desktop
release ISO, build.json, SHA256SUMS and the compiler
utilities available in a compatible Linux environment.

Compiler dependencies include Python 3, xorriso, mtools,
squashfs-tools, dosfstools and e2fsprogs.

The release directory and bundle output can be selected
using USB_RELEASE_DIR and USB_BUNDLE.

USB_SOURCE_COMMIT must match the committed source
recorded in the release metadata.

The usb target currently provides interactive planning,
not physical deployment.

With a target plan ([target-builds.md](target-builds.md)) `make usb-wheel PLAN=plan.json` refuses an image that does not
prove what the plan asks for, and the manifest names the plan. Without one a bundle is portable, as before.

## Bundle layout

`manifest.json` has a schema number, and the number alone says how large the partitions are. The table is
`LAYOUTS` in `distribution/deployment/bundle.py`; sizes in a manifest are compared with it and never used.

| schema | EFI.img (FAT32) | SYSTEM.img (ext4) | persistence starts at | minimum medium | persistence on it |
|---|---|---|---|---|---|
| 1, bundles up to R10 | 200 MiB | 1024 MiB | 1225 MiB | 2,000,000,000 bytes | 682 MiB |
| 2, what is built now | 200 MiB | 1536 MiB | 1737 MiB | 2,000,000,000 bytes | 170 MiB |

- A bundle of schema 1 is verified and deployed as it is, with its own geometry. Nothing converts one or
  enlarges a partition; build the wheel again for the larger one.
- `SHA256SUMS` has the checksums of both images and the manifest and must agree with them.
- What remains becomes an ext4 partition labelled `AIOS_PERSIST`, in whole MiB, in front of the second
  partition table (33 sectors). With schema 2 it is 512 MiB smaller on every medium.
- Partitions start at whole MiB. Media with 512-byte sectors are supported; others, 4096 among them, are
  refused, because the EFI filesystem and the partition table are written for 512.

What the image needs of `SYSTEM.img` is its compressed payload and the metadata of ext4, not the size of the
ISO. The build refuses a payload that is larger than the partition, and prints `SYSTEM_PAYLOAD_BYTES` and
`SYSTEM_FREE_BYTES`, which is what the finished filesystem has left. The version of the release, of target plans
and of inventories have nothing to do with the schema.

The transaction is tested on loop devices with the real sizes (`test_loop_transaction.py`; needs root, a kernel
that knows GPT, and a directory for the files in `AIOS_LOOP_FIXTURES`).

## Qualification boundaries

- Linux loop-backed transaction: qualified.
- Physical USB transaction: not qualified.
- Automatic physical-device writes: disabled.
- macOS and Windows adapters: deferred.
- Automatic native installation: deferred.
- Secure Boot compatibility: not established.
- Publisher signatures: not implemented.

Checksums establish artifact integrity, not publisher
authenticity.

The existing hybrid ISO deployment procedure remains
available as documented in usb-deployment.md.
