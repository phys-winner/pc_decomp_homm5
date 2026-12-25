/* Vulkan through the driver the launcher chose (h5r_vk_loader.c): the system loader, the port's
 * Mesa Turnip or PanVK, or the player's own driver. The backend calls no Vulkan symbol of
 * libvulkan.so directly: every function comes from the chosen driver's vkGetInstanceProcAddr and
 * vkGetDeviceProcAddr, the same entry the launcher's probe uses (launcher/native/replacements/
 * vulkan_driver.h), so the device the launcher described is the device that draws. Only Vulkan 1.0
 * core functions and WSI extensions are required. Newer functions are loaded only when available. */
#ifndef H5R_VK_API_H
#define H5R_VK_API_H
#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>
#include <stddef.h>

#define H5R_VK_INSTANCE_FUNCTIONS(X) \
    X(CreateAndroidSurfaceKHR) \
    X(CreateDevice) \
    X(DestroySurfaceKHR) \
    X(EnumeratePhysicalDevices) \
    X(GetPhysicalDeviceFeatures) \
    X(GetPhysicalDeviceFormatProperties) \
    X(GetPhysicalDeviceImageFormatProperties) \
    X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(GetPhysicalDeviceSurfacePresentModesKHR) \
    X(DestroyInstance) \
    X(GetDeviceProcAddr) \
    X(EnumerateDeviceExtensionProperties)
#define H5R_VK_DEVICE_FUNCTIONS(X) \
    X(AcquireNextImageKHR) \
    X(AllocateCommandBuffers) \
    X(AllocateDescriptorSets) \
    X(AllocateMemory) \
    X(BeginCommandBuffer) \
    X(BindBufferMemory) \
    X(BindImageMemory) \
    X(CmdBeginQuery) \
    X(CmdBeginRenderPass) \
    X(CmdBindDescriptorSets) \
    X(CmdBindIndexBuffer) \
    X(CmdBindPipeline) \
    X(CmdBindVertexBuffers) \
    X(CmdBlitImage) \
    X(CmdClearAttachments) \
    X(CmdCopyBufferToImage) \
    X(CmdCopyImageToBuffer) \
    X(CmdDraw) \
    X(CmdDrawIndexed) \
    X(CmdEndQuery) \
    X(CmdEndRenderPass) \
    X(CmdExecuteCommands) \
    X(CmdPipelineBarrier) \
    X(CmdPushConstants) \
    X(CmdResetQueryPool) \
    X(CmdSetBlendConstants) \
    X(CmdSetDepthBias) \
    X(CmdSetScissor) \
    X(CmdSetStencilCompareMask) \
    X(CmdSetStencilReference) \
    X(CmdSetStencilWriteMask) \
    X(CmdSetViewport) \
    X(CmdWriteTimestamp) \
    X(CreateBuffer) \
    X(CreateCommandPool) \
    X(CreateDescriptorPool) \
    X(CreateDescriptorSetLayout) \
    X(CreateFence) \
    X(CreateFramebuffer) \
    X(CreateGraphicsPipelines) \
    X(CreateImage) \
    X(CreateImageView) \
    X(CreatePipelineCache) \
    X(CreatePipelineLayout) \
    X(CreateQueryPool) \
    X(CreateRenderPass) \
    X(CreateSampler) \
    X(CreateSemaphore) \
    X(CreateShaderModule) \
    X(CreateSwapchainKHR) \
    X(DestroyBuffer) \
    X(DestroyFramebuffer) \
    X(DestroyImage) \
    X(DestroyImageView) \
    X(DestroyPipeline) \
    X(DestroyRenderPass) \
    X(DestroySemaphore) \
    X(DestroyShaderModule) \
    X(DestroySwapchainKHR) \
    X(DeviceWaitIdle) \
    X(EndCommandBuffer) \
    X(FreeMemory) \
    X(GetBufferMemoryRequirements) \
    X(GetDeviceQueue) \
    X(GetFenceStatus) \
    X(GetImageMemoryRequirements) \
    X(GetPipelineCacheData) \
    X(GetQueryPoolResults) \
    X(GetSwapchainImagesKHR) \
    X(MapMemory) \
    X(QueuePresentKHR) \
    X(QueueSubmit) \
    X(ResetCommandPool) \
    X(ResetDescriptorPool) \
    X(ResetFences) \
    X(UpdateDescriptorSets) \
    X(WaitForFences) \
    X(DestroyDevice)

typedef struct h5r_vk_api {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
    PFN_vkCreateInstance CreateInstance;
#define H5R_VK_MEMBER(name) PFN_vk##name name;
    H5R_VK_INSTANCE_FUNCTIONS(H5R_VK_MEMBER)
    H5R_VK_DEVICE_FUNCTIONS(H5R_VK_MEMBER)
#undef H5R_VK_MEMBER
} h5r_vk_api;
extern h5r_vk_api h5r_vk;

enum { H5R_VK_DRIVER_SYSTEM = 0, H5R_VK_DRIVER_TURNIP = 1, H5R_VK_DRIVER_PANVK = 2 };

/* GameActivity names the driver before the engine starts: its kind and the folder that holds
 * libadrenotools.so, its hooks and the port's drivers (NULL for the system driver). */
void h5r_vk_select_driver(int kind, const char *directory);
int h5r_vk_driver_kind(void);
const char *h5r_vk_driver_name(void);
/* Opens the chosen driver and resolves vkCreateInstance; 0 with the reason in `error`. */
int h5r_vk_open(char *error, size_t size);
/* After vkCreateInstance and vkCreateDevice: the functions of each; 0 names the missing one. */
int h5r_vk_load_instance(VkInstance instance, char *error, size_t size);
int h5r_vk_load_device(VkDevice device, char *error, size_t size);
/* 1 when `gpu` belongs to the chosen driver (always for the system driver); logs the driver line. */
int h5r_vk_driver_active(VkInstance instance, VkPhysicalDevice gpu, const VkPhysicalDeviceProperties *properties,
    uint32_t instance_api);

#define vkCreateInstance h5r_vk.CreateInstance
#define vkCreateAndroidSurfaceKHR h5r_vk.CreateAndroidSurfaceKHR
#define vkCreateDevice h5r_vk.CreateDevice
#define vkDestroySurfaceKHR h5r_vk.DestroySurfaceKHR
#define vkEnumeratePhysicalDevices h5r_vk.EnumeratePhysicalDevices
#define vkGetPhysicalDeviceFeatures h5r_vk.GetPhysicalDeviceFeatures
#define vkGetPhysicalDeviceFormatProperties h5r_vk.GetPhysicalDeviceFormatProperties
#define vkGetPhysicalDeviceImageFormatProperties h5r_vk.GetPhysicalDeviceImageFormatProperties
#define vkGetPhysicalDeviceMemoryProperties h5r_vk.GetPhysicalDeviceMemoryProperties
#define vkGetPhysicalDeviceProperties h5r_vk.GetPhysicalDeviceProperties
#define vkGetPhysicalDeviceQueueFamilyProperties h5r_vk.GetPhysicalDeviceQueueFamilyProperties
#define vkGetPhysicalDeviceSurfaceCapabilitiesKHR h5r_vk.GetPhysicalDeviceSurfaceCapabilitiesKHR
#define vkGetPhysicalDeviceSurfaceFormatsKHR h5r_vk.GetPhysicalDeviceSurfaceFormatsKHR
#define vkGetPhysicalDeviceSurfacePresentModesKHR h5r_vk.GetPhysicalDeviceSurfacePresentModesKHR
#define vkDestroyInstance h5r_vk.DestroyInstance
#define vkGetDeviceProcAddr h5r_vk.GetDeviceProcAddr
#define vkEnumerateDeviceExtensionProperties h5r_vk.EnumerateDeviceExtensionProperties
#define vkAcquireNextImageKHR h5r_vk.AcquireNextImageKHR
#define vkAllocateCommandBuffers h5r_vk.AllocateCommandBuffers
#define vkAllocateDescriptorSets h5r_vk.AllocateDescriptorSets
#define vkAllocateMemory h5r_vk.AllocateMemory
#define vkBeginCommandBuffer h5r_vk.BeginCommandBuffer
#define vkBindBufferMemory h5r_vk.BindBufferMemory
#define vkBindImageMemory h5r_vk.BindImageMemory
#define vkCmdBeginQuery h5r_vk.CmdBeginQuery
#define vkCmdBeginRenderPass h5r_vk.CmdBeginRenderPass
#define vkCmdBindDescriptorSets h5r_vk.CmdBindDescriptorSets
#define vkCmdBindIndexBuffer h5r_vk.CmdBindIndexBuffer
#define vkCmdBindPipeline h5r_vk.CmdBindPipeline
#define vkCmdBindVertexBuffers h5r_vk.CmdBindVertexBuffers
#define vkCmdBlitImage h5r_vk.CmdBlitImage
#define vkCmdClearAttachments h5r_vk.CmdClearAttachments
#define vkCmdCopyBufferToImage h5r_vk.CmdCopyBufferToImage
#define vkCmdCopyImageToBuffer h5r_vk.CmdCopyImageToBuffer
#define vkCmdDraw h5r_vk.CmdDraw
#define vkCmdDrawIndexed h5r_vk.CmdDrawIndexed
#define vkCmdEndQuery h5r_vk.CmdEndQuery
#define vkCmdEndRenderPass h5r_vk.CmdEndRenderPass
#define vkCmdExecuteCommands h5r_vk.CmdExecuteCommands
#define vkCmdPipelineBarrier h5r_vk.CmdPipelineBarrier
#define vkCmdPushConstants h5r_vk.CmdPushConstants
#define vkCmdResetQueryPool h5r_vk.CmdResetQueryPool
#define vkCmdSetBlendConstants h5r_vk.CmdSetBlendConstants
#define vkCmdSetDepthBias h5r_vk.CmdSetDepthBias
#define vkCmdSetScissor h5r_vk.CmdSetScissor
#define vkCmdSetStencilCompareMask h5r_vk.CmdSetStencilCompareMask
#define vkCmdSetStencilReference h5r_vk.CmdSetStencilReference
#define vkCmdSetStencilWriteMask h5r_vk.CmdSetStencilWriteMask
#define vkCmdSetViewport h5r_vk.CmdSetViewport
#define vkCmdWriteTimestamp h5r_vk.CmdWriteTimestamp
#define vkCreateBuffer h5r_vk.CreateBuffer
#define vkCreateCommandPool h5r_vk.CreateCommandPool
#define vkCreateDescriptorPool h5r_vk.CreateDescriptorPool
#define vkCreateDescriptorSetLayout h5r_vk.CreateDescriptorSetLayout
#define vkCreateFence h5r_vk.CreateFence
#define vkCreateFramebuffer h5r_vk.CreateFramebuffer
#define vkCreateGraphicsPipelines h5r_vk.CreateGraphicsPipelines
#define vkCreateImage h5r_vk.CreateImage
#define vkCreateImageView h5r_vk.CreateImageView
#define vkCreatePipelineCache h5r_vk.CreatePipelineCache
#define vkCreatePipelineLayout h5r_vk.CreatePipelineLayout
#define vkCreateQueryPool h5r_vk.CreateQueryPool
#define vkCreateRenderPass h5r_vk.CreateRenderPass
#define vkCreateSampler h5r_vk.CreateSampler
#define vkCreateSemaphore h5r_vk.CreateSemaphore
#define vkCreateShaderModule h5r_vk.CreateShaderModule
#define vkCreateSwapchainKHR h5r_vk.CreateSwapchainKHR
#define vkDestroyBuffer h5r_vk.DestroyBuffer
#define vkDestroyFramebuffer h5r_vk.DestroyFramebuffer
#define vkDestroyImage h5r_vk.DestroyImage
#define vkDestroyImageView h5r_vk.DestroyImageView
#define vkDestroyPipeline h5r_vk.DestroyPipeline
#define vkDestroyRenderPass h5r_vk.DestroyRenderPass
#define vkDestroySemaphore h5r_vk.DestroySemaphore
#define vkDestroyShaderModule h5r_vk.DestroyShaderModule
#define vkDestroySwapchainKHR h5r_vk.DestroySwapchainKHR
#define vkDeviceWaitIdle h5r_vk.DeviceWaitIdle
#define vkEndCommandBuffer h5r_vk.EndCommandBuffer
#define vkFreeMemory h5r_vk.FreeMemory
#define vkGetBufferMemoryRequirements h5r_vk.GetBufferMemoryRequirements
#define vkGetDeviceQueue h5r_vk.GetDeviceQueue
#define vkGetFenceStatus h5r_vk.GetFenceStatus
#define vkGetImageMemoryRequirements h5r_vk.GetImageMemoryRequirements
#define vkGetPipelineCacheData h5r_vk.GetPipelineCacheData
#define vkGetQueryPoolResults h5r_vk.GetQueryPoolResults
#define vkGetSwapchainImagesKHR h5r_vk.GetSwapchainImagesKHR
#define vkMapMemory h5r_vk.MapMemory
#define vkQueuePresentKHR h5r_vk.QueuePresentKHR
#define vkQueueSubmit h5r_vk.QueueSubmit
#define vkResetCommandPool h5r_vk.ResetCommandPool
#define vkResetDescriptorPool h5r_vk.ResetDescriptorPool
#define vkResetFences h5r_vk.ResetFences
#define vkUpdateDescriptorSets h5r_vk.UpdateDescriptorSets
#define vkWaitForFences h5r_vk.WaitForFences
#define vkDestroyDevice h5r_vk.DestroyDevice
#endif
