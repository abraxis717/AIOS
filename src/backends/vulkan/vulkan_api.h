/* The functions of Vulkan that the adapter uses, all asked of the loader at run time. The
 * types are those of the Khronos headers (vulkan/vulkan_core.h, Apache-2.0 or MIT), which
 * are needed to build it. */
#ifndef AIOS_VULKAN_API_H
#define AIOS_VULKAN_API_H
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#if !defined(VK_VERSION_1_2) || !defined(VK_EXT_external_memory_host) || !defined(VK_EXT_memory_budget)
#error "The Vulkan headers are older than 1.2"
#endif
/* F: has to be there. */
#define AIOS_VULKAN_INSTANCE(F) \
    F(vkDestroyInstance) F(vkEnumeratePhysicalDevices) F(vkGetPhysicalDeviceProperties2) \
    F(vkGetPhysicalDeviceFeatures2) F(vkGetPhysicalDeviceMemoryProperties2) \
    F(vkGetPhysicalDeviceQueueFamilyProperties) F(vkEnumerateDeviceExtensionProperties) \
    F(vkCreateDevice) F(vkGetDeviceProcAddr)
/* O: is there with a version or an extension. */
#define AIOS_VULKAN_DEVICE(F,O) \
    F(vkDestroyDevice) F(vkGetDeviceQueue) F(vkQueueSubmit) F(vkQueueWaitIdle) \
    F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements) F(vkAllocateMemory) F(vkFreeMemory) \
    F(vkBindBufferMemory) F(vkMapMemory) F(vkCreateCommandPool) F(vkDestroyCommandPool) F(vkAllocateCommandBuffers) \
    F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkCmdPipelineBarrier) F(vkCmdCopyBuffer) \
    F(vkCreateFence) F(vkDestroyFence) F(vkResetFences) F(vkGetFenceStatus) F(vkWaitForFences) \
    F(vkCreateSemaphore) F(vkDestroySemaphore) O(vkGetSemaphoreCounterValue) O(vkWaitSemaphores) \
    O(vkGetMemoryHostPointerPropertiesEXT)
#endif
