// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <vulkan/vulkan.h>
#include <atomic>

namespace WoEffects {
inline std::atomic<int> fps{0};
void Setup(VkPhysicalDevice gpu, VkDevice device, VkQueue queue, unsigned family);
void Shutdown();
bool Reload();
void BeginFrame(unsigned slot);
VkImageView Process(VkCommandBuffer cmd, unsigned screen, VkImage source, unsigned sw, unsigned sh,
                    unsigned width, unsigned height);
VkImageView Overlay(bool above);
} // namespace WoEffects
