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

## One configuration, faster

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

## Longer soak

`AIOS_STRESS_ROUNDS` multiplies the work of every `test_*_stress` binary:

```sh
for suite in build/test_*_stress; do AIOS_STRESS_ROUNDS=400 "$suite"; done
```

On GitHub the same soak is the manually started workflow *Linux extended soak*.

## Recording the result

The receipt is `build-qual/receipt.json`, with full logs in `build-qual/logs`;
both are ignored by git and replaced by the next run. To keep a result as
evidence, copy the receipt to `qualification/<name>_receipt.json` under a new
name and commit it; receipts are excluded from the source hash. It contains no
user name or host name, only operating system, kernel and compiler versions.
