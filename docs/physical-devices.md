# Qualifying a device on your computer

No accelerator was available where AIOS is developed. The adapters for CUDA and Metal have never run on hardware, the one for Vulkan only on a driver that is software. This is how to find out on a computer that has one.

`aios-device-qualify` uses one device through its adapter and the runtime, within a budget you choose, and prints `NAME=VALUE`. It installs nothing, changes no setting, writes no file and does not provoke errors on the device. It needs neither a desktop nor root.

## Steps

1. Install the driver of the device as your distribution documents it. AIOS never does.
2. Install the runtime and the adapter: `aios-runtime`, `aios-tools` and `aios-cuda` or `aios-vulkan`. For macOS, see [metal.md](metal.md).
3. Run it, first with a small budget:

```bash
aios-device-qualify --backend cuda --memory 16M | tee cuda-16M.txt
```

```bash
aios-device-qualify --backend vulkan --memory 16M | tee vulkan-16M.txt
```

`RESULT=PASS` with `EVIDENCE=PHYSICAL_DEVICE` is a qualification of that device, driver and version, and of nothing else. `EVIDENCE=SOFTWARE_DRIVER` or `IMITATION` is none. `RESULT=NOT_TESTED` comes with a `REASON`.

| Option | |
|---|---|
| `--device 1` | another device of the same adapter. One run per device |
| `--memory 1G` | budget; at least `1M`, most of a card is reasonable, all of it is not |
| `--rounds 4096` | longer computation |
| `--options software` | Vulkan: also drivers that are software |

## What is looked at

| Lines | |
|---|---|
| `BUDGET_*` | memory is granted up to the budget, refused beyond, and returned |
| `CHARGED_TO_THE_COMPUTER_BYTES`, `COUNTED_ONCE` | memory that device and computer share is in one budget, not in two |
| `DEVICE_AVAILABLE_BYTES_*` | what the driver reports as free, before and with the budget in use |
| `COPY_*`, `COPIES_IDENTICAL` | contents there and back; median, 95th and 99th percentile of the time |
| `EVERY_END_TOLD_ONCE`, `SMALL_*` | a thousand small operations, sixteen at once; the cost of submitting |
| `COMPUTE*` | one computation, compared number by number with the processor |
| `CONTRACTION_AND_RECOVERY` | the entitlement is taken away during work and given back |
| `OPERATION_CONSERVATION`, `MEMORY_CONSERVATION` | nothing is left, nothing was counted twice |

`COMPUTE=NOT_TESTED` with a reason means that the copies worked but the kernel could not be made.

## Procedures

Every one of them is **`NOT_TESTED`** until somebody has run it on that hardware. The budgets are upper limits: beyond
`--memory` nothing is allocated on the device, and the copies take at most half as much of the host, never more than 512 MiB.
None needs a full computer, a file, a partition, swap or a restart.

| Computer | Procedure |
|---|---|
| Arch Linux, processors only | [A](#a-processors-only) |
| Manjaro, or another system close to Arch | [B](#b-manjaro-and-others-close-to-arch), then what fits |
| NVIDIA RTX PRO 4000 Blackwell, 24 GB | [C](#c-one-nvidia-device) with `16M`, `4G`, `16G` |
| NVIDIA RTX 2080 SUPER (Turing), 8 GB | [C](#c-one-nvidia-device) with `16M`, `4G` |
| Both of them, or any two | [D](#d-two-devices-at-once) |
| Any device with a Vulkan driver | [E](#e-vulkan-and-integrated-graphics) |
| Intel or AMD graphics that share the memory of the computer | [E](#e-vulkan-and-integrated-graphics) and [F](#f-memory-that-is-shared-counted-once) |
| Mac with Metal, for example Iris Plus 645 | [metal.md](metal.md#qualifying-it-on-a-mac), with `--memory 16M`, then [F](#f-memory-that-is-shared-counted-once) |

### A. Processors only

No adapter is installed. The first command looks at the computer, the second runs the runtime for a minute within fixed limits:

```bash
aiosctl doctor && aiosctl devices; aiosctl topology
```

```bash
aios-qualify --soak short
```

Expected: `RUNTIME_SOAK=PASS`, and in `aios-device-qualify --backend cuda` `RESULT=NOT_TESTED` with the reason that there is no
driver: a missing adapter or driver is an answer, not an error.

### B. Manjaro, and others close to Arch

The packages are built against the C library of Arch at that day; Manjaro may have an older one. So build it there, without
root and without installing anything:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 2 && ctest --test-dir build --output-on-failure
```

```bash
./build/aios-device-qualify --backend "$PWD/build/libaios-cuda.so.1" --memory 16M
```

The Vulkan adapter is built if `vulkan-headers` is installed. Say `cat /etc/os-release` and `ldd --version | head -1` with the result.

### C. One NVIDIA device

Close programs that use much of its memory. Then once for each budget:

```bash
aios-device-qualify --backend cuda --device 0 --memory 4G | tee cuda-0-4G.txt
```

`nvidia-smi` must show, a second later, that nothing of it is left.

### D. Two devices at once

One run each first, so that a difference can be told from a mistake. Then both together:

```bash
aios-device-qualify --backend cuda --device 0 --memory 1G > both-0.txt & aios-device-qualify --backend cuda --device 1 --memory 256M > both-1.txt; wait
```

Both have to say `RESULT=PASS`: each has a queue, a budget and an end of its own. Compare the times with those of the single runs.

### E. Vulkan, and integrated graphics

```bash
aios-device-qualify --backend vulkan --memory 256M | tee vulkan.txt
```

`EVIDENCE=PHYSICAL_DEVICE` is required; with `SOFTWARE_DRIVER` nothing about hardware has been shown. On NVIDIA the same device
can be compared through both adapters.

### F. Memory that is shared, counted once

For graphics without memory of its own the output says `UNIFIED_MEMORY=yes`, and with the budget in use
`CHARGED_TO_THE_COMPUTER_BYTES` is that budget: once, not a second time for the device. For a card with memory of its own both
say the opposite, `no` and 0. `COUNTED_ONCE=PASS` compares it.

```bash
aios-device-qualify --backend vulkan --memory 1G | grep -E '^(UNIFIED_MEMORY|CHARGED|COUNTED|BUDGET|DEVICE_AVAILABLE)'
```

### What each run contains

| Asked for | Lines |
|---|---|
| Pressure and contraction | `CONTRACTION_AND_RECOVERY`: the runtime is told that the device is short, admits nothing, lets what runs end, and goes on. The device is not brought into real need |
| Explicit transfers | `COPY_*`, `COPIES_IDENTICAL` |
| Life of a completion | `EVERY_END_TOLD_ONCE`, `OPERATION_CONSERVATION` |
| Budget and accounting | `BUDGET_*`, `MEMORY_CONSERVATION` |

## What stays untested

`DEVICE_LOSS=NOT_TESTED`: whether an adapter recognises a reset or a card that has fallen off the bus was tested with imitations only. The program does not reset anybody's hardware. If it happens to you, the output of the program from that moment is worth keeping.

## Send back

The outputs, `uname -r`, the version of the driver (`nvidia-smi`, or `vulkaninfo --summary`) and `aiosctl version`. The outputs contain no serial number and no name of a user.
