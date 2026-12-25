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
| `DEVICE_AVAILABLE_BYTES_*` | what the driver reports as free, before and with the budget in use |
| `COPY_*`, `COPIES_IDENTICAL` | contents there and back; median, 95th and 99th percentile of the time |
| `EVERY_END_TOLD_ONCE`, `SMALL_*` | a thousand small operations, sixteen at once; the cost of submitting |
| `COMPUTE*` | one computation, compared number by number with the processor |
| `CONTRACTION_AND_RECOVERY` | the entitlement is taken away during work and given back |
| `OPERATION_CONSERVATION`, `MEMORY_CONSERVATION` | nothing is left, nothing was counted twice |

`COMPUTE=NOT_TESTED` with a reason means that the copies worked but the kernel could not be made.

## Which devices are of interest

| | Why |
|---|---|
| NVIDIA RTX PRO 4000 Blackwell, 24 GB | large memory; run with `16M`, `4G` and `16G` |
| NVIDIA RTX 2080 SUPER (Turing), 8 GB | less memory, older generation; run with `16M` and `4G` |
| Both in one computer | one run each, then both at the same time in two terminals |
| Any of them through Vulkan | the same hardware, another adapter |
| Intel or AMD graphics on Linux through Vulkan | unified memory |
| Intel Mac with Iris Plus 645, through Metal | unified memory, small budget |

Two devices at once:

```bash
aios-device-qualify --backend cuda --device 0 --memory 1G > cuda-0.txt & aios-device-qualify --backend cuda --device 1 --memory 256M > cuda-1.txt; wait
```

## What stays untested

`DEVICE_LOSS=NOT_TESTED`: whether an adapter recognises a reset or a card that has fallen off the bus was tested with imitations only. The program does not reset anybody's hardware. If it happens to you, the output of the program from that moment is worth keeping.

## Send back

The outputs, `uname -r`, the version of the driver (`nvidia-smi`, or `vulkaninfo --summary`) and `aiosctl version`. The outputs contain no serial number and no name of a user.
