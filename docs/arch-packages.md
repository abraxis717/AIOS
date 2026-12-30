# Arch packages

## Build

```sh
sudo make builder           # once: an isolated Arch root, about 6 GB
sudo make packages          # packages of the committed source
sudo make packages-check    # the same, then install, use and remove them in another root
```

Any Linux with `curl`, `tar`, `zstd` and `unshare` will do. Results are in
`build-arch/out/packages` with `SHA256SUMS`, the source revision in
`build-arch/out/source/revision`. These variables choose other places:

| Variable | Default | |
|----------|---------|---|
| `AIOS_BUILD_DIR` | `build-arch` | builder and temporary roots |
| `AIOS_CACHE_DIR` | `$AIOS_BUILD_DIR/cache` | downloaded Arch packages, about 3 GB |
| `AIOS_OUT_DIR` | `$AIOS_BUILD_DIR/out` | results |
| `AIOS_MIRROR` | `https://geo.mirror.pkgbuild.com` | |
| `AIOS_SNAPSHOT` | none | fixed package versions: `local:NAME`, saved with `make snapshot`, or `YYYY/MM/DD` from archive.archlinux.org ([live-image.md](live-image.md#build-the-same-again)) |

Each package is built as an ordinary user in a fresh root with only `base-devel` and
what its `PKGBUILD` declares. Tests run as part of the build. For work in progress use
`distribution/arch/scripts/packages.sh --worktree`.

`make clean-build` removes the build directory; it asks first. Nothing in the
repository is touched.

## Install and remove

On an Arch system, from the directory with the packages:

```sh
sudo pacman -U aios-runtime-0.10.0-1-x86_64.pkg.tar.zst aios-tools-0.10.0-1-x86_64.pkg.tar.zst
aiosctl doctor
sudo pacman -Rs aios-tools aios-runtime
```

Nothing is started or enabled by installing. `aios-desktop` adds a session that you
start yourself with `aios-session-start` from a text console, or choose in a display
manager. `aios-live-profile` and `aios-live-desktop` are only of use in a live image and
stay inactive on an installed system. `aios-obscura` is the optional browser engine for
`aiosctl web`: `packages.sh aios-obscura` builds it, no other package needs it, and it is in an
image only if that was asked for ([browser-sessions.md](browser-sessions.md#obscura)). [deployment.md](deployment.md#packages) lists them all.

## Devices

The runtime works on processors alone. For devices there is a package each, on a computer whose
driver is installed and works; installing a driver is yours to do, as Arch documents it:

| Package | For | Needs at run time |
|---|---|---|
| `aios-cuda` | NVIDIA devices | the driver's `libcuda.so.1` and `libnvidia-ml.so.1` (`nvidia-utils`) |
| `aios-vulkan` | devices with a Vulkan driver | `vulkan-icd-loader` and the driver (`vulkan-intel`, `vulkan-radeon`, `nvidia-utils`) |

```sh
sudo pacman -U aios-cuda-0.10.0-1-x86_64.pkg.tar.zst
aios-device-qualify --backend cuda --memory 16M
```

Neither contains or depends on a proprietary package. Without a driver a program is told so and
goes on with processors. No image contains them. [physical-devices.md](physical-devices.md) is how
to find out whether a device really works.

## Use the library

```cmake
find_package(AIOS 0.10 REQUIRED)
target_link_libraries(program PRIVATE AIOS::aios)   # or AIOS::aios_static
```

or `pkg-config --cflags --libs aios`. [`examples/consumer`](../examples/consumer/main.c)
is a complete C program and [`examples/rust_consumer`](../examples/rust_consumer/src/main.rs)
the same in Rust, [`examples/python_consumer`](../examples/python_consumer/main.py) in
Python. [abi-contracts.md](abi-contracts.md) says what every caller may rely on.

`libaios.so.1` exports the functions declared in `include/aios` and nothing else,
under the version nodes `AIOS_1`, `AIOS_1.1` and `AIOS_1.2`, which never change, and `AIOS_1.3` for
what 0.10.0 added. The first number is `AIOS_ABI_VERSION`. A library with a
larger second or third number runs programs built against a smaller one.

## License

The project has no license yet, and the packages say so. They are for the machine of
the person who built them.
