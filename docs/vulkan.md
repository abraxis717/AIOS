# Vulkan devices

`libaios-vulkan` connects `aios/device.h` with Vulkan 1.1 or later. It is a library of its own; AIOS and the desktop do not need it. The loader `libvulkan.so.1` is looked for when `aios_vulkan_create` is called. Without a loader, a driver or a device it answers `AIOS_REFUSED` with the reason in words. The Khronos headers are needed to build it, nothing to link it.

It allocates buffers, copies between them and tells when something is done. It contains no shader.

## State

| | |
|---|---|
| Under the runtime, with an imitation of a loader: failures of single calls, loss, missing capabilities | `tests/test_vulkan.c`, passes |
| With a real driver that computes on the processor (Mesa lavapipe) and the Khronos validation layer | `qualification/vulkan_software.sh`, passes without a message |
| Execution on graphics hardware | **not tested**: no device here |

A software driver is evidence for the use of the interface: order of calls, ownership, synchronisation, completion. It says nothing about graphics hardware, its memory or its speed.

## Use

```c
aios_vulkan *vulkan; aios_backend backend; char why[160];
if (aios_vulkan_create(NULL, &vulkan, why, sizeof why) == AIOS_OK) {
    aios_vulkan_backend(vulkan, &backend);
    aios_devices_attach(devices, &backend, &limits, &found);
}
```

Command buffers of the application's go to a queue of the runtime's like this:

```c
if (aios_operation_begin(devices, &spec, &operation) == AIOS_OK) {
    aios_queue_describe(devices, spec.queue, &q);
    aios_vulkan_submit(vulkan, device, q.native, &submit_info, 1, &fence);
    aios_operation_submitted(devices, operation, &fence, 1);
}
```

`aios_vulkan_handles` gives the instance, the physical and the logical device for pipelines and pools. `word[0]` of an allocation is a `VkBuffer`, `word[1]` its `VkDeviceMemory`.

An application that needs features or extensions of its own makes its `VkDevice` itself and lends it (`aios_vulkan_lend_device`), and brings its queues with `aios_vulkan_wrap_queue`.

## Heaps are not memories

A heap of Vulkan is a budget the driver keeps, not a piece of hardware. A graphics card often shows three for two memories: its own, the window through which the host reaches that same memory, and the system's. Some drivers divide the one memory of a laptop into two heaps. Adding them up, or treating each as a domain, would count memory twice.

So at most two domains come out of the heaps:

| Device | Domains |
|---|---|
| Discrete, or not said | `DEVICE`: the largest heap local to it. `PINNED`: the largest that is not |
| Integrated, or software | `UNIFIED`: the largest heap local to it, which is the system's memory and is charged to the ledger of the host |

`aios_vulkan_describe` lists all heaps and says of each which domain it became, or that it was left out.

Free memory is known with `VK_EXT_memory_budget` only. Without it, `aios_device_limits.unmeasured` decides.

## What is negotiated

| Capability | With | Without |
|---|---|---|
| Timeline semaphores (1.2) | one per queue, a number per submission | a `VkFence` per submission |
| `VK_EXT_memory_budget` | free memory is reported | it is unknown, not zero |
| `VK_EXT_external_memory_host` | `aios_vulkan_import_host`: memory of the host used without a copy | `AIOS_REFUSED` |
| Several queue families | each is an engine; buffers are shared between them | one engine |

Completion is waited for, not polled: the observer sleeps in `vkWaitSemaphores` or `vkWaitForFences`, with a time limit.

## Decisions

- **Software devices are left out** unless `aios_vulkan_config.software` is 1. They compute on the processors that the runtime already grants, and would appear as capacity that is not there.
- **An address of the host is refused** as an end of a copy. Vulkan copies between buffers; taking an address would mean a second copy into a hidden one. Allocate in the domain that the host reaches, or import the memory.
- **One `VkQueue` for each queue of the runtime.** When they are used up, `aios_queue_create` answers `AIOS_REFUSED`. Two that shared one would wait for each other without anybody seeing why. An aios queue can be shared by contexts.
- **Copies carry their barriers**: a copy sees everything submitted to its queue before, and everything after sees the copy. With that, `AIOS_QUEUE_ORDERED` means what it says.
- **No copies between devices.** The memory of one `VkDevice` means nothing to another. Copy through memory of the host, in two operations.

## Whose is what

| | Made by | Ended by |
|---|---|---|
| `VkInstance` | the adapter | `aios_vulkan_destroy` |
| `VkDevice` | the adapter, at the first queue or allocation | `aios_vulkan_destroy`, or after a loss when nothing is left of it |
| Lent `VkDevice`, wrapped `VkQueue` | the application | the application |
| Fence given with `aios_vulkan_fence` or `aios_vulkan_timeline` | the application | the application, after the end of the operation has been told |
| Imported host memory | the application | the application, after `release`; the adapter frees only the buffer |

**Threads.** Any thread may call anything. A `VkQueue` may be used by one at a time; the adapter sees to that for its own, and takes the application's lock around a wrapped one.

## Loss

`VK_ERROR_DEVICE_LOST` from any call ends the device: its operations end with `AIOS_LOST`, but memory they used stays until the driver has let go of it. Other devices go on. When nothing is left of the lost `VkDevice`, `aios_devices_scan` finds the hardware as a new device, with a new `VkDevice` and none of the old contents.
