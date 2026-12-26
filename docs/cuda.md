# NVIDIA devices

`libaios-cuda` connects `aios/device.h` with the CUDA driver interface and, for measurements, the NVIDIA management library (NVML). It is a library of its own. AIOS does not need it, it needs nothing of NVIDIA's to be built, and it is linked to nothing of theirs: `libcuda.so.1` and `libnvidia-ml.so.1` are looked for when `aios_cuda_create` is called. If there is no driver, it answers `AIOS_REFUSED` with the reason in words, and nothing else changes.

It allocates, copies and tells when something is done. It contains no computation.

## State

| | |
|---|---|
| Declarations, compared with NVIDIA's `cuda.h`/`nvml.h` 12.0 and 13.5 and the names in their libraries | `qualification/cuda_contract.sh`, passes |
| Behaviour under the runtime, against an imitation of the driver | `tests/test_cuda.c`, passes |
| Execution on NVIDIA hardware | **`NOT_TESTED_NO_DEVICE`** |

The imitation (`tests/mocks/mock_cuda.c`) shows that the adapter follows the documented rules: right context, no use after destruction, no memory freed under a copy, no context left current. It cannot show how a driver behaves, how fast anything is, or that a device works.

## Use

```c
aios_cuda *cuda; aios_backend backend; char why[160];
if (aios_cuda_create(NULL, &cuda, why, sizeof why) == AIOS_OK) {
    aios_cuda_backend(cuda, &backend);
    aios_devices_attach(devices, &backend, &limits, &found);   /* limits: nothing is granted without */
}
```

Computation is the application's own code on a stream, between `aios_operation_begin` and `aios_operation_submitted`:

```c
if (aios_operation_begin(devices, &spec, &operation) == AIOS_OK) {
    aios_queue_describe(devices, spec.queue, &q);              /* q.native.word[0] is the CUstream */
    /* ... push the context of aios_cuda_context, cuLaunchKernel(..., stream, ...), pop ... */
    aios_cuda_mark(cuda, device, q.native, &fence);
    aios_operation_submitted(devices, operation, &fence, 1);
}
```

If the launch fails, call `aios_operation_withdraw` with `AIOS_CUDA_ERROR(result)`.

## Whose is what

| | Made by | Ended by |
|---|---|---|
| Primary context | the driver, one per device and process | retained at the first allocation or stream, released by `aios_cuda_destroy`. Never reset or destroyed |
| Lent context (`aios_cuda_lend_context`) | the application | the application, after `aios_cuda_destroy` or after lending another |
| Stream of `aios_queue_create` | the adapter | the adapter, in `aios_queue_destroy` |
| Stream of `aios_queue_adopt` | the application | the application, after `aios_queue_destroy`. It may belong to another context of the same device |
| Memory of `aios_allocation_create` | the adapter | the adapter, when no operation uses it any more |
| Memory of `aios_allocation_adopt` | the application | its own `release`, called at that same moment |
| Event of a copy or of `aios_cuda_mark` | the adapter | the adapter, when the operation is over |
| Event of the application's (`owned` 0) | the application | the application, after the end of the operation has been told |

**Current context.** CUDA works on the context that is current in the calling thread. Every function here pushes the one it needs and pops it again, so a thread keeps what it had. An application's own calls need a current context of their own.

**Threads.** Any thread may call anything, several at a time. CUDA events and streams have no thread they belong to.

**After `fork`** a driver that has been initialised cannot be used in the child. That is a property of CUDA.

## Decisions

- **Finding devices makes no context.** A context takes memory on the device. Names, identity, capacity and, through NVML, free memory are had without one. Without NVML the free memory is unknown until a context exists; then `aios_device_limits.unmeasured` decides whether that is enough.
- **Free memory is that of the device, not of the process.** What other processes hold is missing from it. That is what the entitlement needs.
- **Devices are matched by UUID** between the two libraries, because they may number them differently (`CUDA_VISIBLE_DEVICES`).
- **Nothing is added up.** Two devices have two descriptions, two memories, two entitlements and two compute capabilities. Code for one need not run on the other (`aios_cuda_device.compute_major`).
- **Completion is asked for** (`cuEventQuery`), by the one observer of the runtime, only while something is outstanding. `cuEventSynchronize` is not used: it has no time limit. `cuLaunchHostFunc` is not used to announce completion: the driver leaves the call out when the context breaks, the moment at which it matters, and it holds up what follows in the stream.
- **Copies between devices** happen only where `cuDeviceCanAccessPeer` says yes. Elsewhere the driver would accept them as well and go through the memory of the host by itself; here that is `AIOS_REFUSED`, and the application makes the two copies that it then really has.
- **An alignment above what the driver gives** is refused, not faked: `cuMemAlloc` takes none.
- **A copy that fails half-way** ends when the part that was submitted has ended, and as failed.

## Loss

Some errors leave the context unusable for the rest of the process: among others an illegal address, a launch that failed or timed out, an uncorrectable memory error. The adapter then reports the device as gone. Its outstanding operations end with `AIOS_LOST`; other devices are not affected. So does NVML's "GPU is lost".

A primary context cannot be replaced in the same process while others hold it. With a context of its own, lent before or afterwards, an application can go on: `aios_cuda_lend_context`, then `aios_devices_scan`, gives a new device handle, because nothing of before is there any more.

## To be found out on hardware

[physical-devices.md](physical-devices.md) has the procedure. Open until then: whether an event can be queried while another context of its device is current, which the adapter does for streams of a second context; what `cuMemcpyPeerAsync` does on the machine in question; how long after an error on the device a query tells of it; the behaviour of a laptop whose device is switched off; every number for time.
