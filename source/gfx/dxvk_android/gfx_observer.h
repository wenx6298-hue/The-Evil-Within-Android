#pragma once
#include <vulkan/vulkan.h>

// Read-only diagnostic observations at the Vulkan calls made by DXVK.
namespace tew {
void observeDevice(VkPhysicalDevice, const VkDeviceCreateInfo&, VkResult) noexcept;
void observeSwapchain(const VkSwapchainCreateInfoKHR&, VkResult) noexcept;
void observeAcquire(VkResult) noexcept;
void observePresent(VkResult) noexcept;
void observeSurface(VkResult) noexcept;
}
