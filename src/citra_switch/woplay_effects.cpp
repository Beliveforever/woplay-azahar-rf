// SPDX-License-Identifier: GPL-3.0-or-later
#include "woplay_effects.h"
#include "TicoShaderChain.h"
#include "rf_shader_stack.hpp"
#include "native_game.h"
#include <array>
#include <cstring>
#include <nlohmann/json.hpp>

#ifndef WOPLAY_SINGLE_SCREEN
// Decode LUTs with the same image loader as overlays.
extern "C" unsigned char* stbi_load(const char* file, int* w, int* h, int* components, int desired) {
    *components = 4;
    return desired == 4 ? wo_load_overlay_rgba(file, w, h) : nullptr;
}
extern "C" void stbi_image_free(void* pixels) { std::free(pixels); }

#endif

namespace TicoVulkan {
// Adapter for the SFC shader chain. Only the upload command pool belongs to us.
// The game owns the Vulkan device, queue, frame submission and presentation.
static Context s_ctx;
static VkCommandPool s_commandPool;
static unsigned slot;
static std::array<std::vector<std::function<void()>>, kFramesInFlight> deferred;
const Context& Ctx() { return s_ctx; }
uint32_t FrameIndex() { return slot; }
void DeferDestroy(std::function<void()> fn) { deferred[slot].push_back(std::move(fn)); }
void Collect(unsigned index) {
    for (auto& fn : deferred[index]) fn();
    deferred[index].clear();
}
void WaitIdle() { vkQueueWaitIdle(s_ctx.queue); }
// RF binds the output view in its own descriptor set.
ImTextureID RegisterImage(VkImageView view) { return reinterpret_cast<ImTextureID>(view); }
void UnregisterImage(ImTextureID) {}
static bool Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) woplay_core_log(4, "Slang", operation);
    return result == VK_SUCCESS;
}

// Allocation and transition helpers adapted from woplay-snes9x/tico/TicoVulkan.cpp.
bool FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props, uint32_t &index)
{
    for (uint32_t i = 0; i < s_ctx.memProps.memoryTypeCount; i++)
    {
        if ((typeBits & (1u << i)) &&
            (s_ctx.memProps.memoryTypes[i].propertyFlags & props) == props)
        {
            index = i;
            return true;
        }
    }
    return false;
}

VkCommandBuffer BeginOneShot()
{
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = s_commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(s_ctx.device, &ai, &cmd);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return cmd;
}

void EndOneShot(VkCommandBuffer cmd)
{
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(s_ctx.queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(s_ctx.queue);
    vkFreeCommandBuffers(s_ctx.device, s_commandPool, 1, &cmd);
}

void TransitionImage(VkCommandBuffer cmd, VkImage image, uint32_t mipLevels,
                     VkImageLayout oldLayout, VkImageLayout newLayout,
                     VkAccessFlags srcAccess, VkAccessFlags dstAccess,
                     VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mipLevels, 0, 1};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

bool CreateImage(Image &out, uint32_t width, uint32_t height, VkFormat format,
                 VkImageUsageFlags usage, uint32_t mipLevels, bool swizzleAlphaOne)
{
    out = {};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {width, height, 1};
    ci.mipLevels = mipLevels;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (width > 4096 || height > 4096 || !Check(vkCreateImage(s_ctx.device, &ci, nullptr, &out.image), "vkCreateImage"))
        return false;

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(s_ctx.device, out.image, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    if (!FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, ai.memoryTypeIndex) ||
        !Check(vkAllocateMemory(s_ctx.device, &ai, nullptr, &out.memory), "vkAllocateMemory(image)"))
    {
        DestroyImage(out);
        return false;
    }
    if (vkBindImageMemory(s_ctx.device, out.image, out.memory, 0) != VK_SUCCESS) {
        DestroyImage(out);
        return false;
    }

    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    if (swizzleAlphaOne)
        vci.components.a = VK_COMPONENT_SWIZZLE_ONE;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mipLevels, 0, 1};
    if (!Check(vkCreateImageView(s_ctx.device, &vci, nullptr, &out.view), "vkCreateImageView"))
    {
        DestroyImage(out);
        return false;
    }

    out.format = format;
    out.width = width;
    out.height = height;
    out.mipLevels = mipLevels;
    out.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void DestroyImage(Image &img)
{
    if (img.view)
        vkDestroyImageView(s_ctx.device, img.view, nullptr);
    if (img.image)
        vkDestroyImage(s_ctx.device, img.image, nullptr);
    if (img.memory)
        vkFreeMemory(s_ctx.device, img.memory, nullptr);
    img = {};
}

void DeferDestroyImage(Image &img)
{
    if (!img.image)
        return;
    Image copy = img;
    img = {};
    DeferDestroy([copy]() mutable { DestroyImage(copy); });
}

bool CreateBuffer(Buffer &out, VkDeviceSize size, VkBufferUsageFlags usage)
{
    out = {};
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!Check(vkCreateBuffer(s_ctx.device, &ci, nullptr, &out.buffer), "vkCreateBuffer"))
        return false;

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(s_ctx.device, out.buffer, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    if (!FindMemoryType(req.memoryTypeBits,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        ai.memoryTypeIndex) ||
        !Check(vkAllocateMemory(s_ctx.device, &ai, nullptr, &out.memory), "vkAllocateMemory(buffer)"))
    {
        DestroyBuffer(out);
        return false;
    }
    if (vkBindBufferMemory(s_ctx.device, out.buffer, out.memory, 0) != VK_SUCCESS ||
        vkMapMemory(s_ctx.device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped) != VK_SUCCESS) {
        DestroyBuffer(out);
        return false;
    }
    out.size = size;
    return true;
}

void DestroyBuffer(Buffer &buf)
{
    if (buf.mapped) vkUnmapMemory(s_ctx.device, buf.memory);
    if (buf.buffer)
        vkDestroyBuffer(s_ctx.device, buf.buffer, nullptr);
    if (buf.memory)
        vkFreeMemory(s_ctx.device, buf.memory, nullptr);
    buf = {};
}

void DeferDestroyBuffer(Buffer &buf)
{
    if (!buf.buffer)
        return;
    Buffer copy = buf;
    buf = {};
    DeferDestroy([copy]() mutable { DestroyBuffer(copy); });
}

} // namespace TicoVulkan

namespace WoEffects {
using namespace TicoVulkan;
#ifdef WOPLAY_SINGLE_SCREEN
constexpr size_t screenCount = 1;
#else
constexpr size_t screenCount = 2;
#endif
struct Layer {
    std::array<std::unique_ptr<TicoShaderChain>, screenCount> chains;
    std::vector<TicoSlang::Parameter> defaults;
};
static std::vector<Layer> layers;
static Image overlay;
static bool above;
static std::string lastPreset, lastOverlay;

static void ReleaseChains() {
    layers.clear();
    for (unsigned i = 0; i < kFramesInFlight; ++i) Collect(i);
    lastPreset.clear();
}

void Setup(VkPhysicalDevice gpu, VkDevice device, VkQueue queue, unsigned family) {
    s_ctx.gpu = gpu;
    s_ctx.device = device;
    s_ctx.queue = queue;
    s_ctx.queueFamily = family;
    vkGetPhysicalDeviceProperties(gpu, &s_ctx.props);
    vkGetPhysicalDeviceMemoryProperties(gpu, &s_ctx.memProps);
}

void Shutdown() {
    ReleaseChains();
    DestroyImage(overlay);
    lastOverlay.clear();
    if (s_commandPool) vkDestroyCommandPool(s_ctx.device, s_commandPool, nullptr);
    s_commandPool = VK_NULL_HANDLE;
    TicoSlang::Shutdown();
    s_ctx = {};
}

static bool LoadOverlay(const std::string& path) {
    int w{}, h{};
    std::unique_ptr<unsigned char, decltype(&std::free)> pixels(
        wo_load_overlay_rgba(path.c_str(), &w, &h), std::free);
    if (!pixels || w <= 0 || h <= 0) return false;
    Buffer staging;
    const size_t size = size_t(w) * h * 4;
    if (!CreateImage(overlay, w, h, VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !CreateBuffer(staging, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
        DestroyImage(overlay);
        return false;
    }
    std::memcpy(staging.mapped, pixels.get(), size);
    const auto cmd = BeginOneShot();
    TransitionImage(cmd, overlay.image, 1, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {unsigned(w), unsigned(h), 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, overlay.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    TransitionImage(cmd, overlay.image, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    EndOneShot(cmd);
    DestroyBuffer(staging);
    return true;
}

bool Reload() {
    const auto enabled = [](const char* key){ return std::strcmp(wo_option(key,"false"),"true")==0; };
    const std::string picture = enabled("overlayEnabled") ? wo_option("overlayPath","") : "";
    const std::string path = enabled("shaderEnabled") ? wo_option("shaderPreset","") : "";
    if ((!picture.empty() || !path.empty()) && !s_commandPool) {
        VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ci.queueFamilyIndex = s_ctx.queueFamily;
        if (!Check(vkCreateCommandPool(s_ctx.device, &ci, nullptr, &s_commandPool), "upload pool"))
            return false;
    }
    above = std::strcmp(wo_option("overlayLayer","above"), "below") != 0;
    if (picture != lastOverlay) {
        DestroyImage(overlay);
        lastOverlay.clear();
        if (!picture.empty()) {
            if (LoadOverlay(picture)) lastOverlay = picture;
            else woplay_core_log(4, "Overlay", "Cannot load overlay");
        }
    }
    if (path != lastPreset) {
        ReleaseChains();
        if (path.empty()) return false;
        const auto paths = RFSlang::decode(path);
        if (paths.empty()) return false;
        for (const auto& file : paths) {
            auto& layer = layers.emplace_back();
            std::string error;
            for (auto& chain : layer.chains) {
                chain = std::make_unique<TicoShaderChain>();
                if (!chain->Init() || !chain->LoadPreset(file, error)) {
                    woplay_core_log(4, "Slang", (file + " " + error).c_str());
                    ReleaseChains();
                    return false;
                }
            }
            layer.defaults = layer.chains.front()->Parameters();
        }
        lastPreset = path;
        const auto msg = "Loaded Slang layers: " + std::to_string(layers.size());
        woplay_core_log(2, "Slang", msg.c_str());
    }
    if (layers.empty()) return false;
    const auto edits = nlohmann::json::parse(wo_option("shaderParameters","{}"), nullptr, false);
    for (size_t i = 0; i < layers.size(); ++i) {
        for (const auto& param : layers[i].defaults) {
            const auto it = edits.find(RFSlang::key(i,param.id));
            const float value = it != edits.end() && it->is_number() ? it->get<float>() : param.value;
            for (auto& chain : layers[i].chains) chain->SetParameter(param.id, value);
        }
    }
    return true;
}

void BeginFrame(unsigned index) {
    slot = index;
    Collect(index);
}

VkImageView Process(VkCommandBuffer cmd, unsigned screen, VkImage source, unsigned sw, unsigned sh,
                    unsigned width, unsigned height) {
    VkImageView view{};
    const float aspect = float(sw) / sh;
    for (auto& layer : layers) {
        auto& chain = layer.chains.at(screen);
        chain->SetSourceImage(source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, sw, sh);
        view = reinterpret_cast<VkImageView>(chain->Process(cmd, width, height, aspect, 60.0));
        const auto* result = chain->OutputImage();
        if (!view || !result) return VK_NULL_HANDLE;
        source = result->image;
        sw = result->width;
        sh = result->height;
    }
    return view;
}

VkImageView Overlay(bool upper) { return above == upper ? overlay.view : VK_NULL_HANDLE; }
} // namespace WoEffects
