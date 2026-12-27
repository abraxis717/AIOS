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

- EFI.img: 200 MiB FAT32 boot partition.
- SYSTEM.img: 1024 MiB ext4 live-system partition.
- manifest.json: payload sizes, hashes and source identity.
- SHA256SUMS: independent artifact checksums.

Remaining target capacity is allocated to an ext4
persistence partition labelled AIOS_PERSIST.

The 2 GB minimum capacity applies to the currently
qualified reference bundle. Updated release images
must be checked against the fixed partition capacities.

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
