# Metal devices

`libaios-metal` connects `aios/device.h` with Metal on macOS 10.15 or later. It is a library of its own, built on a Mac only; Linux builds contain nothing of Apple's.

It allocates buffers, copies between them and tells when something is done. It contains no kernel.

## State: not verified

| | |
|---|---|
| Built with Apple's compiler and SDK | **not done** |
| Execution on a Mac | **not done** |
| What the adapter decides (`metal.c`, plain C), under the runtime, with an imitation of Metal | `tests/test_metal.c`, passes on Linux |
| The Objective-C (`metal_bridge.m`), read by clang for Apple's targets against declarations of our own | test `syntax_metal_bridge`, passes on Linux |
| Those declarations, compared with bindings generated from Apple's headers | `tests/mocks/metal_stub/compare.py`, no difference |

The last three find mistakes. They do not show that the adapter works on a Mac. Until somebody has run the steps below, the state is `DEFERRED_LOCAL_HOST`. No workflow of this repository starts a macOS runner.

## Qualifying it on a Mac

Xcode's command line tools and CMake 3.18 are enough. Nothing is installed and no setting is changed.

```bash
cmake -S . -B build-mac -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build-mac -j4
```

```bash
ctest --test-dir build-mac --output-on-failure
```

```bash
build-mac/aios-device-qualify --memory 16M | tee metal-16M.txt
```

The last one works through the first Metal device with at most 16 MiB of its memory:

- It fills the budget and checks that one more byte is refused.
- It copies there and back and compares.
- It computes with a small kernel and compares every number with the processor's.
- It takes the entitlement away and gives it back while work is running.
- It counts operations and memory at the end.

It prints `RESULT=PASS` only if all of that was right, and `EVIDENCE=PHYSICAL_DEVICE`.

It reports the time of the computation on the device and on one thread of the processor side by side. **Neither is assumed to be the faster one.** On integrated graphics such as the Intel Iris Plus 645, which shares the memory and the power budget of the processor, the processor may well win for small work.

`--device 1` chooses another device, `--memory 256M` another budget, `--rounds 4096` a longer computation. Memory on a unified device is the system's: choose the budget accordingly.

To run the checks of Metal itself at the same time:

```bash
MTL_DEBUG_LAYER=1 build-mac/aios-device-qualify --memory 16M
```

What to send back: the output of both runs, `sw_vers`, `system_profiler SPDisplaysDataType` without the serial numbers, and the commit.

## Use

```objc
if (aios_operation_begin(devices, &spec, &operation) == AIOS_OK) {
    aios_queue_describe(devices, spec.queue, &q);
    id<MTLCommandBuffer> c = [(__bridge id<MTLCommandQueue>)(void *)q.native.word[0] commandBuffer];
    /* encode */
    aios_metal_watch(metal, device, (__bridge void *)c, &fence);
    [c commit];
    aios_operation_submitted(devices, operation, &fence, 1);
}
```

`aios_metal_watch` comes before `commit`, because Metal accepts no completion handler afterwards. A complete example with a kernel is `qualification/devices/kernel_metal.m`.

## Decisions

- **Two files.** Everything that decides something is plain C and tested here. `metal_bridge.m` holds one or two calls of Metal per function.
- **Unified memory is one domain.** Buffers are in shared storage, reached by both sides, and are charged to the ledger of the host. Nothing is counted twice. A device with memory of its own has two: private storage, and shared storage as `PINNED`. Managed storage is not offered, because it hides copies.
- **The size reported** is `recommendedMaxWorkingSetSize`, Metal's advice, not a size of hardware.
- **Free memory is unknown.** Metal tells what this process has allocated, not what is left. `aios_device_limits.unmeasured` has to allow a budget without measurement.
- **No identity.** The registry number of a device changes with every start of the system.
- **Completion is told by Metal's handler**, not by polling.
- **Copies are of whole words.** macOS wants offsets and sizes that are multiples of 4; others are `AIOS_REFUSED`.
- **An address of the host is refused** as an end of a copy. Allocate in the domain that both reach, or use `aios_metal_import_host`.

## Whose is what

| | Made by | Let go by |
|---|---|---|
| `id<MTLDevice>` | the adapter | `aios_metal_destroy` |
| Queues and buffers of the runtime | the adapter | the adapter |
| Adopted queue or buffer | the application, which keeps its reference | the application, after `aios_queue_destroy` or `release` |
| Watched command buffer | the application | both keep a reference; the adapter's ends with the fence |
| Imported host memory | the application | the application, after `release` |

Metal has no thread of a caller's in mind: queues, buffers and devices may be used from any thread, one command buffer by one at a time. A queue the application brings accepts 64 unfinished command buffers by default, and makes the caller wait for the next. Give the runtime's queue a smaller capacity.

## Loss

A device that is unplugged, or that has shut out the process after too many faults, reports it as the error of a command buffer. That device is `AIOS_DEVICE_GONE` from then on, and everything outstanding ends with `AIOS_LOST` when Metal says that it is over. It does not come back in the same adapter; make a new one after `aios_devices_detach`.
