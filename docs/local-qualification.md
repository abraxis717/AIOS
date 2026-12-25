# Qualification on your own machine

CI qualifies Linux only: Ubuntu 24.04 and an Arch Linux container, both x86_64.
macOS has no CI job. A new source revision is `DEFERRED_LOCAL_HOST` on Darwin
until somebody runs the procedure below on a Mac. Earlier macOS results remain
evidence for the sources they name, and for nothing else.

Nothing here installs software, needs administrator rights, or writes outside
the checkout and the build directory.

## Darwin (x86_64 is the target; arm64 also works)

Needs the Xcode command line tools (`clang`, `git`) and CMake 3.19 or newer.

```sh
git clone https://github.com/abraxis717/AIOS && cd AIOS
git checkout <commit to qualify>
cmake -DPHASE=AIOS_LOCAL_DARWIN -P qualification/qualify.cmake
```

This configures, builds and tests four arms from scratch: release, debug,
ASan+UBSan and TSan. Expect `STATUS=PASS` and `DARWIN_QUALIFICATION=PASS`. Check
three lines before relying on the result:

- `SOURCE_HEAD` is the commit you meant;
- `TREE_CLEAN=true`;
- `BUILDABLE_SHA256` equals the value in the Linux receipt for that source.

Suites that read `/proc` or cgroups are not built on macOS, so the test count is
lower than on Linux.

## Physical Arch Linux

Needs `base-devel cmake clang compiler-rt git`, and `valgrind` if you want that
arm (without debuginfod for the stripped loader, pass `-DSKIP_VALGRIND=ON`).

```sh
cmake -DPHASE=AIOS_LOCAL_ARCH -P qualification/qualify.cmake
```

A sanitizer runtime that is not installed makes its arm `BLOCKED` and the status
`PARTIAL`; it is never counted as a pass.

Manjaro is Arch with older packages: the same command works, and the receipt names the
system. AIOS's own packages are built for Arch; `sudo make packages` builds them in an Arch
root of its own there, too. Installing them on Manjaro is untested.

## The live system on a real computer

CI and QEMU say nothing about hardware. To qualify one computer, start the image from a USB
stick ([usb-deployment.md](usb-deployment.md)) and run, in the terminal:

```sh
aios-qualify --ask
```

It takes about two minutes and needs no password. It writes `receipt.txt` and logs to
`~/Diagnostics`, which is gone after shutdown unless persistence keeps it: copy it to another
medium, or photograph the end of the output, which is the receipt.

| It finds out by itself | You are asked |
|---|---|
| maker, model, processor, memory, firmware, Secure Boot | boot menu, picture, keyboard and pointer |
| graphics, network and sound devices, and the driver of each | sound, wired network, Wi-Fi |
| whether this is a virtual machine, and whether it runs from USB | USB storage, a second display |
| screen sizes, failed services, start-up time | safe mode, text console, persistence |
| whether anything was written to an internal disk since the start | restart, shutdown |
| `aiosctl doctor`, and a soak of the runtime | |

Points that nobody answered are `NOT_TESTED`. `PHYSICAL_USB_BOOT=PASS` appears only on a real
computer started from a USB stick. The receipt contains no serial numbers, addresses, user or host
names. Nothing is written to a disk of the computer, nothing is mounted, no setting changes,
and no firmware variable is touched.

What cannot be answered before it happened (restart, shutdown, persistence) goes into a second
run, for example `aios-qualify --soak none --answer SHUTDOWN=PASS --answer PERSISTENCE=PASS`.

**Which computers.** Of interest are, each with a receipt of its own: graphics by Intel,
AMD and NVIDIA (`nouveau`; proprietary drivers are not on the image), Intel, Realtek, MediaTek and
Qualcomm wireless, a laptop and a computer with BIOS. If the picture stays black, start *safe
mode*, which uses the picture of the firmware, and run it there.

**Secure Boot** is not supported by the image: its boot loader is not signed. Whether that matters
depends on the computer's settings; the receipt says how they are. Changing them is
your decision, and AIOS never does. Installing the packages on a system that starts with
Secure Boot needs no change.

## Darwin: what stays open

The procedure above covers what is built on a Mac: the core, the Darwin adapters, their tests
and the C examples, with the static library. The shared library, `aiosctl`, profiles, the
Python binding and `benchmarks/` (which reads `/proc`) are Linux only so far. For sustained use
on a Mac, multiply the stress suites:

```sh
for suite in build/test_*_stress; do AIOS_STRESS_ROUNDS=400 "$suite"; done
```

Packages, images and the desktop are Linux only by nature. Until a receipt
for the present source exists, Darwin is `DEFERRED_LOCAL_HOST`.

## One configuration, faster

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

## Sustained use

```sh
benchmarks/soak.sh short          # 1 minute, Linux only
benchmarks/soak.sh extended       # 30 minutes
benchmarks/soak.sh 8h             # over night
benchmarks/soak.sh 24h
```

Two fifths of the time run the optimized build, one fifth each ASan with UBSan, TSan, and the
[external fixture](integration-qualification.md), which uses the runtime as an application does.
Every arm uses contexts, resources, messages, entitlement and withdrawal at once, counts
everything, and compares at the end ([optimization/sustained.md](optimization/sustained.md)).

- *Limits:* time and number of operations are bounded, memory is that of the arenas (well
  below 1 GB; TSan needs the most), at most eight worker threads.
- *It leaves behind* `build-soak`, about 60 MB. Deleting the directory removes everything.
- *Ctrl+C* ends it in order; the report then says `interrupted` and how long it ran.
- *Send back* `build-soak/results/summary.json`; if something failed, the whole directory.

On a computer with the package `aios-tools`, `aios-qualify --soak 8h` runs the optimized arm without
a compiler. For the desktop, `make desktop-soak SECONDS=3600` uses a session on a virtual display
in the builder, together with the runtime. On GitHub the manually started workflow *Linux
extended soak* does the first.

`AIOS_STRESS_ROUNDS` multiplies the work of every `test_*_stress` binary.

## Recording the result

The receipt is `build-qual/receipt.json`, with full logs in `build-qual/logs`;
both are ignored by git and replaced by the next run. To keep a result as
evidence, copy the receipt to `qualification/<name>_receipt.json` under a new
name and commit it; receipts are excluded from the source hash. It contains no
user name or host name, only operating system, kernel and compiler versions.
