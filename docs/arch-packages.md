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
| `AIOS_SNAPSHOT` | none | `YYYY/MM/DD`: package versions of that day from archive.archlinux.org |

Each package is built as an ordinary user in a fresh root with only `base-devel` and
the declared `makedepends`. Tests run as part of the build. For work in progress use
`distribution/arch/scripts/packages.sh --worktree`.

`make clean-build` removes the build directory; it asks first. Nothing in the
repository is touched.

## Install and remove

On an Arch system, from the directory with the packages:

```sh
sudo pacman -U aios-runtime-0.7.0-1-x86_64.pkg.tar.zst aios-tools-0.7.0-1-x86_64.pkg.tar.zst
aiosctl doctor
sudo pacman -Rs aios-tools aios-runtime
```

Nothing is started or enabled by installing. `aios-desktop` adds a session that you
start yourself with `aios-session-start` from a text console. Do not install
`aios-live-profile` on a computer you use normally: it turns the system into a live
session with automatic login.

## Use the library

```cmake
find_package(AIOS 0.7 REQUIRED)
target_link_libraries(program PRIVATE AIOS::aios)   # or AIOS::aios_static
```

or `pkg-config --cflags --libs aios`. [`examples/consumer`](../examples/consumer/main.c)
is a complete C program and [`examples/rust_consumer`](../examples/rust_consumer/src/main.rs)
the same in Rust.

`libaios.so.1` exports the functions declared in `include/aios` and nothing else,
under the version node `AIOS_1`. The number is `AIOS_ABI_VERSION`. A library with a
larger second or third number runs programs built against a smaller one.

## License

The project has no license yet, and the packages say so. They are for the machine of
the person who built them.
