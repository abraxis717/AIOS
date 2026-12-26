# The AIOS operating environment

AIOS can be used in two ways that do not depend on each other:

- as a **library** in any program, on any Linux or macOS ([runtime.md](runtime.md));
- as part of a **bootable Arch Linux environment** with a desktop, built from this
  repository. Arch supplies the kernel, drivers, firmware, services and most
  applications. AIOS adds the runtime, its diagnostics and a desktop shell.

## Areas and owners

| Area | Where | May depend on |
|------|-------|---------------|
| Portable runtime | `include/aios`, `src/core` | ISO C11 only |
| Platform adapters | `src/platform` | their operating system |
| Adapters for devices, optional, a library each | `src/backends` | the runtime's public headers; a driver, found at run time |
| Service layer: profiles, instances, diagnostics socket, local services | `src/service` | POSIX, the runtime |
| Command-line tools | `tools` | the runtime; shell tools |
| Runtime packaging | `cmake`, `distribution/arch/packages/aios-runtime` | CMake, pacman |
| Drawing primitives and style | `desktop/ui` | Qt Widgets |
| Shell: desktop, taskbar, menus, Metro | `desktop/shell` | `desktop/ui`, X11 |
| Applications: properties, settings, chat | `desktop/apps`, `desktop/chat` | `desktop/ui` |
| Chat service adapters | `desktop/chat/adapter.*`, `http.cpp`, `service.cpp` | Qt Core; the first module Qt Network, the second one source file of the runtime that needs no runtime; no window |
| Shipped configuration and its schemas | `config` | nothing |
| Live system | `distribution/arch/packages/aios-live-profile`, `distribution/arch/archiso` | Arch, systemd |
| Building and checking images | `distribution/arch/scripts`, `Makefile` | the isolated builder |

Rules that keep it that way:

1. Nothing above the line "Command-line tools" includes, links or starts anything
   below it. The runtime package depends on glibc and nothing else.
2. The desktop does not link the runtime. It reads the snapshots that running
   instances serve ([runtime-configuration.md](runtime-configuration.md)), its chat can use a
   [local service](local-services.md), and it works without any.
3. No area writes to a disk of the machine unless the person using it asks for that.
4. A service for conversation is somebody else's program. The chat window only talks
   to one that you configure. Nothing looks for services by itself.

## Processes in a session

```
systemd ── aios-desktop@tty1 ── aios-session ─┬─ Xorg
   │                                          ├─ fvwm3        window manager
   │ aios-persist (only if asked for at boot) ├─ aios-shell   desktop, taskbar, menus, Metro
   └─ NetworkManager, logind, udev            └─ applications, each on its own
```

A runtime instance lives inside the application that opened it. Two applications
have two instances that know nothing of each other and share no state, though both
react to the same machine. `aiosctl` and the desktop only read what each serves on
its own Unix socket.

## What limits what

| Mechanism | Limits | Set by |
|-----------|--------|--------|
| Entitlement, budgets, arena | work and memory given out by one runtime instance | that instance's profile and its measurements |
| `aios-run`: control group | all memory, processor time and processes of one command | you, enforced by the kernel |
| The machine | everything | its hardware and the other programs |

An instance inside a control group sees the group's limits and stays below them.
Neither mechanism makes a promise about the whole machine.

## Packages

| Package | Contents | Needs |
|---------|----------|-------|
| `aios-runtime` | `libaios.so.1` | glibc |
| `aios-runtime-devel` | headers, `libaios.a`, CMake and pkg-config files | `aios-runtime` |
| `aios-tools` | `aiosctl`, `aios-run`, `aios-persist`, `aios-usb-write`, profiles | `aios-runtime` |
| `aios-python` | the module `aios`, over ctypes | `aios-runtime`, Python |
| `aios-cuda` | `libaios-cuda.so.1`, for NVIDIA devices | `aios-runtime`; at run time a driver, which it does not contain |
| `aios-vulkan` | `libaios-vulkan.so.1` | `aios-runtime`, `vulkan-icd-loader`; at run time a driver |
| `aios-desktop` | session, shell, style, applications, configuration | Qt 6, fvwm3, Xorg; not the runtime |
| `aios-fvwm3` | fvwm3 without its scripts and SVG. Arch's own `fvwm3` does as well, but needs Perl and Python | X libraries |
| `aios-live-profile` | persistence, and protection of the computer, in the live system | `aios-tools` |
| `aios-live-desktop` | the desktop of the live system, started by itself | `aios-live-profile`, `aios-desktop` |

[arch-packages.md](arch-packages.md) tells how to build and install them,
[live-image.md](live-image.md) how to build the image, and
[usb-deployment.md](usb-deployment.md) how to put it on a USB stick.
[desktop.md](desktop.md) describes the desktop.

## How images and packages are built

Everything happens in a separate Arch root below a build directory you choose. The
host needs root rights for private mounts, but nothing is installed or changed on
it, and its disks are not visible inside. The repository is read-only there. The
scripts only ever write files; no block device of the host is a possible target.
