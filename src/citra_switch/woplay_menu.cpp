// SPDX-License-Identifier: GPL-3.0-or-later

#include "citra_switch/woplay_menu.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <unordered_map>

#define u128 HorizonU128
#define Result HorizonResult
#define Service HorizonService
#include <switch.h>
#undef Service
#undef Result
#undef u128
#undef R_FAILED
#undef R_SUCCEEDED
#undef MAKERESULT

#include "citra_switch/settings_menu.h"
#include "citra_switch/woplay_controls.h"
#include "citra_switch/woplay_lan.h"
#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "common/switch_state_stream.h"
#include "core/cheats/cheats.h"
#include "core/cheats/gateway_cheat.h"
#include "common/switch_fault_trace.h"
#include "core/core.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/image_interface.h"
#include "core/hle/kernel/kernel.h"
#include "core/loader/loader.h"
#include "native_game.h"
#include "video_core/gpu.h"
#include "video_core/renderer_vulkan/renderer_vulkan.h"
#include "vulkan_pause.h"

namespace SwitchFrontend {
namespace {
namespace fs = std::filesystem;

constexpr unsigned SlotCount = 10;
constexpr auto MaxStateSize = Common::Compression::MaxSwitchStateBytes;
bool menu_initialized = false;

struct MenuCheats {
    Core::System& system;
    u64 title_id;
    std::vector<std::string> names;
    std::vector<WoMenuItem> rows;
    bool dirty = false;
    std::unordered_map<std::string, size_t> local_index;

    void Prepare(WoPauseFrame& frame) {
        const auto cheats = system.CheatEngine().GetCheats();
        local_index.clear();
        names.clear();
        names.reserve(cheats.size());
        rows.clear();
        rows.reserve(cheats.size());
        for (const auto& cheat : cheats) {
            names.push_back(cheat->GetName());
            if (cheat->GetComments().starts_with("WoPlay local"))
                local_index.try_emplace(names.back(), rows.size());
            rows.push_back({names.back().c_str(), cheat->IsEnabled(), static_cast<int>(rows.size()),
                            cheat->GetComments().starts_with("WoPlay local"), 0, 0});
        }
        frame.hasCheats = true;
        frame.cheats = rows.data();
        frame.cheatCount = rows.size();
        frame.cheatContext = this;
        frame.addLocalCode = [](void* context, const char* name, const char* code) -> int {
            auto& menu = *static_cast<MenuCheats*>(context);
            std::istringstream input(code);
            std::vector<Cheats::GatewayCheat::CheatLine> lines;
            for (std::string line; std::getline(input, line);) {
                if (line.empty()) continue;
                lines.emplace_back(line);
                if (!lines.back().valid) return 0;
            }
            if (lines.empty()) return 0;
            auto& engine = menu.system.CheatEngine();
            const auto cheats = engine.GetCheats();
            auto cheat = std::make_shared<Cheats::GatewayCheat>(name, std::move(lines), "WoPlay local");
            const auto [entry, inserted] = menu.local_index.try_emplace(name, cheats.size());
            if (inserted) {
                engine.AddCheat(std::move(cheat));
            } else {
                const auto i = entry->second;
                if (i >= cheats.size() || cheats[i]->GetName() != name) return 0;
                cheat->SetEnabled(cheats[i]->IsEnabled());
                engine.UpdateCheat(i, std::move(cheat));
            }
            menu.dirty = true;
            return 1;
        };
    }

    void Toggle(int index) const {
        const auto cheats = system.CheatEngine().GetCheats();
        if (index < 0 || static_cast<size_t>(index) >= cheats.size()) return;
        auto& cheat = cheats[index];
        cheat->SetEnabled(!cheat->IsEnabled());
        system.CheatEngine().SaveCheatFile(title_id);
    }
};

fs::path SlotPath(unsigned slot) {
    return fs::path(wo_state_dir()) / ("slot-" + std::to_string(slot) + ".cst");
}

fs::path PreviewPath(unsigned slot) {
    return SlotPath(slot).replace_extension(".png");
}

// Capture only when saving. The upper screen fits the landscape cards and
// CaptureDualScreen excludes the menu, overlay and remote cursor.
void SavePreview(Core::System& system, Vulkan::RendererVulkan& renderer, unsigned slot) {
    const auto image = PreviewPath(slot);
    const auto pending = image.string() + ".pending";
    std::error_code error;
    fs::remove(image, error); // Never show a previous state's picture after overwrite.
    std::vector<u32> pixels(400 * 480);
    auto encoder = system.GetImageInterface();
    if (encoder && renderer.CaptureDualScreen(pixels.data())) {
        auto* rgba = reinterpret_cast<u8*>(pixels.data());
        for (unsigned i = 0; i < 400 * 240 * 4; i += 4) {
            std::swap(rgba[i], rgba[i + 2]); // Vulkan screenshot readback is BGRA.
            rgba[i + 3] = 255;
        }
        if (encoder->EncodePNG(pending, 400, 240, {rgba, 400 * 240 * 4})) {
            fs::rename(pending, image, error);
            if (!error) return;
        }
    }
    fs::remove(pending, error);
    LOG_WARNING(Frontend, "Saved slot {} without a preview", slot);
}

void RecoverSlot(const fs::path& path) {
    const fs::path backup = path.string() + ".previous";
    if (!fs::exists(path) && fs::is_regular_file(backup)) {
        fs::rename(backup, path);
        LOG_WARNING(Frontend, "Restored interrupted save-state replacement");
    }
}

void SaveSlot(Core::System& system, const fs::path& path) {
    RecoverSlot(path);
    const auto data = system.SaveStateBuffer();
    if (data.empty() || data.size() > MaxStateSize)
        throw std::runtime_error("Save state exceeds the readable size limit");
    const fs::path pending = path.string() + ".pending";
    const fs::path backup = path.string() + ".previous";
    try {
        std::ofstream out(pending, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), data.size());
        out.close();
        if (!out || fs::file_size(pending) != data.size())
            throw std::runtime_error("Could not write the save state");
        // Check SD reads in small chunks before moving the previous good slot.
        std::ifstream verify(pending, std::ios::binary);
        std::vector<u8> block(64 * 1024);
        for (std::size_t offset = 0; offset < data.size(); offset += block.size()) {
            const auto count = std::min(block.size(), data.size() - offset);
            if (!verify.read(reinterpret_cast<char*>(block.data()), count) ||
                !std::equal(block.begin(), block.begin() + count, data.begin() + offset))
                throw std::runtime_error("Could not verify save-state data");
        }
        verify.close();
        if (fs::exists(path)) {
            fs::remove(backup);
            fs::rename(path, backup);
        }
        fs::rename(pending, path);
    } catch (...) {
        std::error_code ignored;
        if (!fs::exists(path) && fs::exists(backup)) {
            fs::rename(backup, path, ignored);
        }
        fs::remove(pending, ignored);
        throw;
    }
    std::error_code ignored;
    fs::remove(backup, ignored);
    LOG_INFO(Frontend, "Committed save state ({} bytes)", data.size());
}

void LoadSlot(Core::System& system, const fs::path& path, bool& restoring) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(MaxStateSize)) {
        throw std::runtime_error("Invalid save-state file size");
    }
    std::vector<u8> data(static_cast<size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(data.data()), size))
        throw std::runtime_error("Could not read the save state");
    in.close();
    LOG_INFO(Frontend, "Restoring save state ({} bytes)", data.size());
    restoring = true;
    const bool loaded = system.LoadStateBuffer(std::move(data));
    restoring = false;
    if (!loaded) throw std::runtime_error("State rejected before restoring 3DS hardware");
}

} // namespace

WoPlayMenuResult RunWoPlayMenu(Core::System& system, SettingsMenu& settings,
                              const std::atomic<bool>& stop) {
    auto& gpu = system.GPU();
    auto* renderer = dynamic_cast<Vulkan::RendererVulkan*>(&gpu.Renderer());
    if (!renderer) {
        return WoPlayMenuResult::Unavailable;
    }
    LOG_INFO(Frontend, "Opening WoPlay pause menu");
    const auto opened_at = std::chrono::steady_clock::now();
    if (!gpu.WaitIdleForPause()) {
        LOG_WARNING(Frontend, "Pause menu deferred: the 3DS GPU decoder did not drain in 500 ms");
        return WoPlayMenuResult::Resume;
    }
    LOG_INFO(Frontend, "3DS GPU command decoder drained for pause menu");
    WoPauseFrame frame{};
    frame.hasMultiplayer = true;
    frame.manualSlots = SlotCount;
    u64 title_id{};
    system.GetAppLoader().ReadProgramId(title_id);
    MenuCheats cheats{system, title_id};
    std::array<std::string, SlotCount> images;
    std::array<const char*, SlotCount> preview_paths{};
    frame.statePreviewPaths = preview_paths.data();
    for (unsigned slot = 1; slot <= SlotCount; ++slot) {
        std::error_code error;
        const auto path = SlotPath(slot);
        try {
            RecoverSlot(path);
        } catch (const fs::filesystem_error& e) {
            LOG_WARNING(Frontend, "Could not recover slot {}: {}", slot, e.what());
        }
        if (fs::is_regular_file(path, error)) {
            frame.occupied |= 1u << (slot - 1);
            images[slot - 1] = PreviewPath(slot).generic_string();
            preview_paths[slot - 1] = images[slot - 1].c_str();
        }
    }
    const auto& layout = renderer->GetRenderWindow().GetFramebufferLayout();
    frame.renderWidth = layout.width ? layout.width : 1280;
    frame.renderHeight = layout.height ? layout.height : 720;

    renderer->BeginSwitchMenu();
    std::vector<u32> preview;
    auto previewLayout = [&] {
        if (!preview.empty() || std::string_view(wo_option("azahar_rf_layout_option","0")) != "7")
            return;
        preview.resize(400*480);
        if (!renderer->CaptureDualScreen(preview.data())) return;
        auto* bottom = preview.data()+400*240;
        for (int y = 0; y < 240; ++y)
            std::memmove(bottom+y*320, bottom+y*400+40, 320*sizeof(u32));
        frame.ndsScreens[0] = preview.data();
        frame.ndsScreens[1] = bottom;
    };
    previewLayout();
    const auto& device = renderer->GetSwitchMenuDevice();
    const WoVulkanMenu menu_graphics{
        .instance = device.GetInstance(),
        .physicalDevice = device.GetPhysicalDevice(),
        .device = device.GetDevice(),
        .queue = device.GetGraphicsQueue(),
        .queueFamily = device.GetGraphicsQueueFamilyIndex(),
        .imageCount = renderer->GetSwitchMenuImageCount(),
        .renderPass = renderer->GetSwitchMenuRenderPass(),
        .getProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr,
        .renderer = renderer,
        .present = [](void* opaque, u32 width, u32 height, void (*draw)(VkCommandBuffer, void*),
                      void* data) {
            return static_cast<Vulkan::RendererVulkan*>(opaque)->DrawSwitchMenu(width, height, draw,
                                                                              data);
        },
        .wait = [](void* opaque) { static_cast<Vulkan::RendererVulkan*>(opaque)->BeginSwitchMenu(); },
    };
    wo_vulkan_menu_setup(&menu_graphics);
    LOG_INFO(Frontend, "Initializing shared menu at {}x{} after {} ms", frame.renderWidth,
             frame.renderHeight, std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - opened_at).count());
    menu_initialized = true;
    WoPlayControls controls;
    controls.Reload();
    PadState pad{};
    padInitializeAny(&pad);
    padUpdate(&pad);
    u64 previous = padGetButtons(&pad);
    WoPlayMenuResult result = WoPlayMenuResult::Resume;
    const auto effects = [] {
        return std::array<std::string, 6>{
            wo_option("overlayEnabled", ""), wo_option("overlayPath", ""), wo_option("overlayLayer", ""),
            wo_option("shaderEnabled", ""), wo_option("shaderPreset", ""), wo_option("shaderParameters", "")};
    };
    const auto initial_effects = effects();
    bool first_frame = true;
    bool checkpoint_requested = false;
    bool room_page = false;
    while (!stop.load(std::memory_order_relaxed)) {
        padUpdate(&pad);
        const u64 held = padGetButtons(&pad);
        const u64 pressed = held & ~previous;
        previous = held;
        if (!frame.bindingActive && controls.Menu(pressed, held)) {
            break;
        }

        frame.action = WoNone;
        frame.changed = 0;
        frame.detailPage = 0;
        if (title_id) cheats.Prepare(frame);
        if (room_page) PrepareWoPlayRoom(frame);
        const bool presented = wo_vulkan_menu_frame(&frame);
        // Imports can add many codes in one frame. Write the complete list
        // once, after all menu callbacks have returned to the emulation thread.
        if (cheats.dirty) {
            system.CheatEngine().SaveCheatFile(title_id);
            cheats.dirty = false;
        }
        if (!presented) {
            LOG_ERROR(Frontend, "WoPlay pause menu graphics failed to initialize");
            result = WoPlayMenuResult::Unavailable;
            break;
        }
        if (!checkpoint_requested && !first_frame && frame.action == WoNone &&
            std::chrono::steady_clock::now() - opened_at >= std::chrono::seconds{2}) {
            checkpoint_requested = true;
            renderer->CheckpointWhilePaused();
        }
        if (first_frame) {
            LOG_INFO(Frontend, "Presented WoPlay pause menu on the game's Vulkan device after {} ms",
                     std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - opened_at).count());
            first_frame = false;
        }
        if (frame.changed) {
            previewLayout();
            settings.ApplyWoPlayOptions(&system);
            controls.Reload();
        }
        if (frame.action == WoCheat) {
            cheats.Toggle(frame.index);
            continue;
        }
        if (frame.action == WoMultiplayer) {
            room_page = true;
            continue;
        }
        if (frame.action == WoDetailBack) {
            room_page = false;
            continue;
        }
        if (frame.action == WoDetailActivate && room_page) {
            ActivateWoPlayRoom(system, frame.index);
            continue;
        }
        if (frame.action == WoExit) {
            result = WoPlayMenuResult::Exit;
            break;
        }
        if (frame.action != WoNone) {
            break;
        }
    }
    wo_glass_end();
    renderer->EndSwitchMenu();
    if (initial_effects != effects()) renderer->Settings().shader_update_requested = true;
    LOG_INFO(Frontend, "Closed WoPlay pause menu (action {})", static_cast<int>(frame.action));
    if (stop.load(std::memory_order_relaxed)) {
        return WoPlayMenuResult::Exit;
    }

    if (frame.action == WoRestart || frame.action == WoReset) {
        system.RequestReset();
    } else if ((frame.action == WoSave || frame.action == WoLoad) && frame.index > 0 &&
               static_cast<unsigned>(frame.index) <= SlotCount) {
        bool restoring = false;
        try {
            // Like Core::System's normal save-state signal, wait for outstanding HLE
            // callbacks. They can contain host I/O that cannot be serialized.
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (system.Kernel().AreAsyncOperationsPending()) {
                if (stop.load(std::memory_order_relaxed) ||
                    system.RunLoop() != Core::System::ResultStatus::Success) {
                    return WoPlayMenuResult::Exit;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    throw std::runtime_error("Timed out waiting for pending 3DS services");
                }
            }
            if (!system.GPU().WaitIdleForPause())
                throw std::runtime_error("3DS GPU busy before state operation");
            const auto path = SlotPath(static_cast<unsigned>(frame.index));
            if (frame.action == WoSave) {
                SaveSlot(system, path);
                try {
                    SavePreview(system, *renderer, static_cast<unsigned>(frame.index));
                } catch (const std::exception& error) {
                    LOG_WARNING(Frontend, "Slot {} preview failed: {}", frame.index, error.what());
                }
                LOG_INFO(Frontend, "Saved WoPlay slot {}", frame.index);
            } else {
#ifdef RF_DUNGEON_DIAGNOSTIC
                // Comparison load for the dungeon fault. Ordinary loads keep the fast path.
                // Only hold the override for this synchronous, validated restore.
                constexpr u64 rebuild_buttons = HidNpadButton_ZL | HidNpadButton_ZR;
                padUpdate(&pad);
                const auto held = Common::SwitchDiagnostics::NeedsDungeonCompatibility(title_id)
                                      ? padGetButtons(&pad) & rebuild_buttons : 0;
                const bool rebuild = held == rebuild_buttons;
                const bool compare = held == HidNpadButton_ZL;
                if (rebuild) {
                    // Retire submissions and detach the menu callbacks before dropping the device.
                    renderer->BeginSwitchMenu();
                    ShutdownWoPlayMenu();
                }
                Common::SwitchDiagnostics::rebuild_on_load = rebuild;
                Common::SwitchDiagnostics::interpret_on_load = compare;
                SCOPE_EXIT({
                    Common::SwitchDiagnostics::rebuild_on_load = false;
                    Common::SwitchDiagnostics::interpret_on_load = false;
                });
                LOG_INFO(Frontend, "[RF123] Restoring slot={} full_rebuild={} dyncom_compare={}",
                         frame.index, rebuild, compare);
#endif
                LoadSlot(system, path, restoring);
                LOG_INFO(Frontend, "Loaded WoPlay slot {}", frame.index);
            }
        } catch (const std::exception& error) {
            LOG_ERROR(Frontend, "WoPlay save-state slot {}: {}", frame.index, error.what());
            if (restoring) return WoPlayMenuResult::RestoreFailed;
        }
    }
    return result;
}

void ShutdownWoPlayMenu() {
    if (menu_initialized) {
        wo_glass_shutdown();
        const WoVulkanMenu empty{};
        wo_vulkan_menu_setup(&empty);
        menu_initialized = false;
    }
}

} // namespace SwitchFrontend
