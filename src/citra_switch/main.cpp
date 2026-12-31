namespace Core11::Cast { void stop(); }
// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/switch_render_diag.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#define u128 HorizonU128
#define Result HorizonResult
#define Service HorizonService
#include <switch.h>
#include <oaknut/horizon_jit.h>
#undef Service
#undef Result
#undef u128
#undef R_FAILED
#undef R_SUCCEEDED
#undef MAKERESULT

#include "common/switch_diagnostics.h"
#include "common/switch_fault_trace.h"
#include "common/switch_run_watch.h"
#include "core/cheats/switch_files.h"
#include "citra_switch/emu_window.h"
#include "citra_switch/file_picker.h"
#include "citra_switch/horizon_heap.h"
#include "citra_switch/input.h"
#include "citra_switch/settings_menu.h"
#ifdef AZAHAR_WOPLAY_MODULE
#include "citra_switch/woplay_lan.h"
#include "citra_switch/woplay_menu.h"
#include "citra_switch/woplay_controls.h"
#include "common/thread_worker.h"
#include "native_game.h"
#include "woplay_effects.h"
#include "woplay_layout.h"
#include <fmt/format.h>
#endif
#include "common/file_util.h"
#include "common/hitch_tracker.h"
#include "common/horizon_boost.h"
#include "common/horizon_display.h"
#include "common/horizon_meminfo.h"
#include "common/horizon_thread.h"
#include "common/logging/backend.h"
#include "common/logging/filter.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/file_sys/cia_container.h"
#include "core/file_sys/ncch_container.h"
#include "core/frontend/applets/default_applets.h"
#include "core/hle/service/am/am.h"
#include "core/hle/service/fs/archive.h"
#include "core/perf_stats.h"
#include "video_core/gpu.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_vulkan/vk_switch_render_probe.h"
#include "citra_switch/game_keyboard.h"

extern "C" {
u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 0;
}

namespace {

constexpr std::array<std::pair<u64, SwitchFrontend::InputButton>, 16> kButtonMap{{
    {HidNpadButton_A, SwitchFrontend::InputButton::A},
    {HidNpadButton_B, SwitchFrontend::InputButton::B},
    {HidNpadButton_X, SwitchFrontend::InputButton::X},
    {HidNpadButton_Y, SwitchFrontend::InputButton::Y},
    {HidNpadButton_Up, SwitchFrontend::InputButton::Up},
    {HidNpadButton_Down, SwitchFrontend::InputButton::Down},
    {HidNpadButton_Left, SwitchFrontend::InputButton::Left},
    {HidNpadButton_Right, SwitchFrontend::InputButton::Right},
    {HidNpadButton_L, SwitchFrontend::InputButton::L},
    {HidNpadButton_R, SwitchFrontend::InputButton::R},
    {HidNpadButton_Plus, SwitchFrontend::InputButton::Start},
    {HidNpadButton_Minus, SwitchFrontend::InputButton::Select},
    {HidNpadButton_ZL, SwitchFrontend::InputButton::ZL},
    {HidNpadButton_ZR, SwitchFrontend::InputButton::ZR},
    {HidNpadButton_StickL, SwitchFrontend::InputButton::L3},
    {HidNpadButton_StickR, SwitchFrontend::InputButton::R3},
}};

using Vulkan::SwitchRenderProbe::Mode;
constexpr std::array kRenderProbeShortcuts{
    std::tuple{HidNpadButton_Up, Mode::Normal, "normal"},
    std::tuple{HidNpadButton_Left, Mode::FragmentDepth, "calculate depth in fragment shader"},
    std::tuple{HidNpadButton_Right, Mode::IgnoreDepthTest, "ignore depth test"},
    std::tuple{HidNpadButton_Down, Mode::KeepDepth, "preserve depth during full-screen draws"},
};

constexpr std::size_t kHandheldSensor = 0;
constexpr std::size_t kFullKeySensor = 1;
constexpr std::size_t kJoyDualLeftSensor = 2;
constexpr std::size_t kJoyDualRightSensor = 3;
constexpr std::size_t kJoyLeftSensor = 4;
constexpr std::size_t kJoyRightSensor = 5;
std::array<HidSixAxisSensorHandle, 6> six_axis_handles{};
bool seven_six_axis_initialized{};
bool seven_six_axis_started{};

void StartSixAxis() {
    hidGetSixAxisSensorHandles(&six_axis_handles[kHandheldSensor], 1, HidNpadIdType_Handheld,
                               HidNpadStyleTag_NpadHandheld);
    hidGetSixAxisSensorHandles(&six_axis_handles[kFullKeySensor], 1, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadFullKey);
    hidGetSixAxisSensorHandles(&six_axis_handles[kJoyDualLeftSensor], 2, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadJoyDual);
    hidGetSixAxisSensorHandles(&six_axis_handles[kJoyLeftSensor], 1, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadJoyLeft);
    hidGetSixAxisSensorHandles(&six_axis_handles[kJoyRightSensor], 1, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadJoyRight);
    for (const HidSixAxisSensorHandle& handle : six_axis_handles) {
        hidStartSixAxisSensor(handle);
    }

    seven_six_axis_initialized = hidInitializeSevenSixAxisSensor() == 0;
    if (seven_six_axis_initialized) {
        seven_six_axis_started = hidStartSevenSixAxisSensor() == 0;
    }
}

void StopSixAxis() {
    if (seven_six_axis_started) {
        hidStopSevenSixAxisSensor();
        seven_six_axis_started = false;
    }
    if (seven_six_axis_initialized) {
        hidFinalizeSevenSixAxisSensor();
        seven_six_axis_initialized = false;
    }
    for (const HidSixAxisSensorHandle& handle : six_axis_handles) {
        hidStopSixAxisSensor(handle);
    }
}

SwitchFrontend::MotionState ReadSevenSixAxis() {
    if (!seven_six_axis_started) {
        return {};
    }

    HidSevenSixAxisSensorState sensor{};
    std::size_t count{};
    if (hidGetSevenSixAxisSensorStates(&sensor, 1, &count) != 0 || count == 0) {
        return {};
    }

    // Un-named libnx values that  map to acceleration, angular velocity, and orientation.
    return {
        .active = true,
        .accel_x = sensor.unk_x18[0],
        .accel_y = sensor.unk_x18[1],
        .accel_z = sensor.unk_x18[2],
        .gyro_x = sensor.unk_x18[3],
        .gyro_y = sensor.unk_x18[4],
        .gyro_z = sensor.unk_x18[5],
    };
}

SwitchFrontend::MotionState PollMotion(PadState& pad) {
    const SwitchFrontend::GyroSource source = SwitchFrontend::GetGyroSource();
    if (source == SwitchFrontend::GyroSource::Console) {
        return ReadSevenSixAxis();
    }

    const u64 style_set = padGetStyleSet(&pad);
    // Some compatible Joy-Cons leave the Handheld motion data empty so give them (and old
    // firmwares), a fallback path.
    if ((style_set & HidNpadStyleTag_NpadHandheld) != 0 &&
        source == SwitchFrontend::GyroSource::Automatic) {
        const SwitchFrontend::MotionState motion = ReadSevenSixAxis();
        if (motion.active) {
            return motion;
        }
    }

    HidSixAxisSensorState sensor{};
    bool read = false;

    if ((style_set & HidNpadStyleTag_NpadHandheld) != 0) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kHandheldSensor], &sensor, 1) > 0;
    } else if ((style_set & HidNpadStyleTag_NpadFullKey) != 0) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kFullKeySensor], &sensor, 1) > 0;
    } else if ((style_set & HidNpadStyleTag_NpadJoyDual) != 0) {
        const u64 attributes = padGetAttributes(&pad);
        const bool left_connected = (attributes & HidNpadAttribute_IsLeftConnected) != 0;
        const bool right_connected = (attributes & HidNpadAttribute_IsRightConnected) != 0;
        if (source != SwitchFrontend::GyroSource::RightController && left_connected) {
            read = hidGetSixAxisSensorStates(six_axis_handles[kJoyDualLeftSensor], &sensor, 1) > 0;
        }
        if (!read && source != SwitchFrontend::GyroSource::LeftController && right_connected) {
            read = hidGetSixAxisSensorStates(six_axis_handles[kJoyDualRightSensor], &sensor, 1) > 0;
        }
    } else if ((style_set & HidNpadStyleTag_NpadJoyLeft) != 0 &&
               source != SwitchFrontend::GyroSource::RightController) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kJoyLeftSensor], &sensor, 1) > 0;
    } else if ((style_set & HidNpadStyleTag_NpadJoyRight) != 0 &&
               source != SwitchFrontend::GyroSource::LeftController) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kJoyRightSensor], &sensor, 1) > 0;
    }

    if (!read) {
        return {};
    }
    return {
        .active = true,
        .accel_x = sensor.acceleration.x,
        .accel_y = sensor.acceleration.y,
        .accel_z = sensor.acceleration.z,
        .gyro_x = sensor.angular_velocity.x,
        .gyro_y = sensor.angular_velocity.y,
        .gyro_z = sensor.angular_velocity.z,
    };
}

constexpr std::array<Settings::LayoutOption, 5> kLayouts{{
    Settings::LayoutOption::LargeScreen,
    Settings::LayoutOption::SideScreen,
    Settings::LayoutOption::Default,
    Settings::LayoutOption::SingleScreen,
    Settings::LayoutOption::HybridScreen,
}};

std::string Trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

bool HasExtension(const std::string& path, const char* ext) {
    const std::string lower = Common::ToLower(path);
    const std::string e = Common::ToLower(ext);
    return lower.size() >= e.size() && lower.compare(lower.size() - e.size(), e.size(), e) == 0;
}

bool IsLoadableRom(const std::string& path) {
    return HasExtension(path, ".3ds") || HasExtension(path, ".cci") ||
           HasExtension(path, ".cxi") || HasExtension(path, ".3dsx") ||
           HasExtension(path, ".elf") || HasExtension(path, ".app");
}

bool ProbeJitAvailable() {
    const auto probe = oaknut::horizon::JitAllocate(1 << 20);
    if (probe.handle == nullptr) {
        return false;
    }
    oaknut::horizon::JitFree(probe.handle);
    return true;
}

void ConfigureDefaultSettings() {
    auto& v = Settings::values;
    v.use_cpu_jit = true;
    v.is_new_3ds = true;
    v.graphics_api = Settings::GraphicsAPI::Vulkan;
    v.use_hw_shader = true;
    v.shaders_accurate_mul = false;
    v.use_shader_jit = false;
    v.spirv_shader_gen = true;
    v.async_shader_compilation = true;
    v.async_presentation = true;
    v.use_disk_shader_cache = true;
    v.resolution_factor = 2;
    v.bottom_resolution_factor = 1;
    v.use_vsync = true;
    v.frame_limit = 100;
    v.layout_option = Settings::LayoutOption::LargeScreen;
    v.audio_emulation = Settings::AudioEmulation::HLE;
    v.output_type = AudioCore::SinkType::Horizon;
    v.enable_audio_stretching = true;
    v.volume = 1.0f;
    v.log_filter = std::string(SwitchFrontend::NormalLogFilter);
    for (const auto& module : Service::service_module_map) {
        v.lle_modules.try_emplace(module.name, false);
    }
}

std::string InstallCiaAndResolveBootPath(const std::string& cia_path, bool allow_update = true) {
    FileSys::CIAContainer cia;
    if (cia.Load(std::make_unique<FileUtil::IOFile>(cia_path, "rb")) !=
        Loader::ResultStatus::Success) {
        LOG_ERROR(Frontend, "Failed to read CIA header: {}", cia_path);
        return {};
    }
    const auto& metadata = cia.GetTitleMetadata();
    const u64 title_id = metadata.GetTitleID();
    if (!allow_update && (title_id >> 32) == 0x0004000E) {
        LOG_ERROR(Frontend, "Select the base game instead of the update CIA: {}", cia_path);
        return {};
    }
    const auto media_type = Service::AM::GetTitleMediaType(title_id);
    const auto installed_tmd = Service::AM::GetTitleMetadataPath(media_type, title_id);
    FileSys::TitleMetadata installed;
    if (FileUtil::Exists(installed_tmd) &&
        installed.Load(installed_tmd) == Loader::ResultStatus::Success &&
        installed.GetTitleVersion() >= metadata.GetTitleVersion()) {
        const auto path = Service::AM::GetTitleContentPath(media_type, title_id);
        FileSys::NCCHContainer installed_content{path};
        if (installed_content.LoadHeader() == Loader::ResultStatus::Success) {
            return path;
        }
    }

    if (metadata.HasEncryptedContent(cia.GetHeader())) {
        LOG_ERROR(Frontend, "CIA requires decrypted content: {}", cia_path);
        return {};
    }
    for (std::size_t index = 0; index < metadata.GetContentCount(); ++index) {
        if (cia.GetContentSize(index) == 0) {
            continue;
        }
        auto content = cia.GetContentFile(index);
        FileSys::NCCHContainer ncch{content.get()};
        if (ncch.LoadHeader() == Loader::ResultStatus::ErrorEncrypted) {
            LOG_ERROR(Frontend, "CIA content {} requires a decrypted NCCH: {}", index, cia_path);
            return {};
        }
    }

    const auto status = Service::AM::InstallCIA(cia_path, {});
    if (status != Service::AM::InstallStatus::Success) {
        LOG_ERROR(Frontend, "Failed to install CIA '{}': status {}", cia_path,
                  static_cast<u32>(status));
        return {};
    }
    return Service::AM::GetTitleContentPath(media_type, title_id);
}

void InstallPendingUpdateCias(const std::string& dir) {
    if (!FileUtil::IsDirectory(dir)) {
        return;
    }
    std::vector<std::string> cias;
    FileUtil::ForeachDirectoryEntry(
        nullptr, dir,
        [&cias](u64*, const std::string& directory, const std::string& virtual_name) {
            const std::string full = directory + virtual_name;
            if (!FileUtil::IsDirectory(full) && HasExtension(full, ".cia")) {
                cias.push_back(full);
            }
            return true;
        });
    std::sort(cias.begin(), cias.end());
    for (const auto& cia_path : cias) {
        InstallCiaAndResolveBootPath(cia_path);
    }
}

std::string ResolveBootTarget(int argc, char* argv[], const std::string& user_dir,
                              SwitchFrontend::SettingsMenu& settings_menu) {
    if (argc > 1 && argv[1] && argv[1][0] != '\0') {
        const std::string arg = argv[1];
        if (HasExtension(arg, ".cia")) {
            return InstallCiaAndResolveBootPath(arg);
        }
        if (IsLoadableRom(arg)) {
            return arg;
        }
    }

    // A standalone launch still uses updates from launch.txt for its configured game.
    std::ifstream launch_file(user_dir + "launch.txt");
    std::string configured_game;
    std::vector<std::string> configured_updates;
    std::string line;
    while (std::getline(launch_file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        if (configured_game.empty()) {
            configured_game = std::move(line);
        } else if (HasExtension(line, ".cia")) {
            configured_updates.push_back(std::move(line));
        }
    }

    return SwitchFrontend::SelectGameFile(
        user_dir + "roms/",
        [](const std::string& path) { return IsLoadableRom(path) || HasExtension(path, ".cia"); },
        [&](const std::string& path) -> std::string {
            const std::string target =
                HasExtension(path, ".cia") ? InstallCiaAndResolveBootPath(path, false) : path;
            if (target.empty()) {
                return {};
            }
            if (Common::ToLower(path) == Common::ToLower(configured_game)) {
                for (const auto& update : configured_updates) {
                    if (InstallCiaAndResolveBootPath(update).empty()) {
                        return {};
                    }
                }
            }
            InstallPendingUpdateCias(user_dir + "install/");
            return target;
        },
        [&](Framebuffer& framebuffer) { settings_menu.RunBeforeGame(framebuffer); });
}

} // namespace

int main(int argc, char* argv[]) {
    using BootClock = std::chrono::steady_clock;
    const auto boot_start = BootClock::now();
    const auto boot_ms = [&] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   BootClock::now() - boot_start).count();
    };
#ifdef AZAHAR_WOPLAY_MODULE
    if (!wo_open_game("azahar-rf")) {
        return 1;
    }
#endif
    std::set_terminate([] {
#ifdef AZAHAR_WOPLAY_MODULE
        const char* crash_path = wo_crash_log_path();
#else
        const char* crash_path = "sdmc:/switch/azahar-rf/log/assert.txt";
#endif
        if (FILE* f = crash_path && *crash_path ? std::fopen(crash_path, "a") : nullptr) {
            if (const auto eptr = std::current_exception()) {
                try {
                    std::rethrow_exception(eptr);
                } catch (const std::exception& e) {
                    std::fprintf(f, "terminate: %s\n", e.what());
                } catch (...) {
                    std::fprintf(f, "terminate: unknown exception\n");
                }
            } else {
                std::fprintf(f, "terminate: no active exception\n");
            }
            std::fclose(f);
        }
        std::abort();
    });

#ifdef AZAHAR_WOPLAY_MODULE
    const std::string user_dir = std::string(wo_system_dir()) + "/";
    FileUtil::SetUserPath(user_dir);
    auto& cheat_dirs = Cheats::SwitchFiles::extra_dirs;
    cheat_dirs.clear();
    if (const char* dir = wo_cheat_dir(); dir && *dir) {
        cheat_dirs.emplace_back(dir);
        cheat_dirs.push_back(cheat_dirs.front().parent_path());
    }
    for (const auto* dir : {"sdmc:/WoPlay/cheats/3ds", "sdmc:/WoPlay/cheats",
                            "sdmc:/WoPlay/library/cheats/3ds"}) {
        if (std::find(cheat_dirs.begin(), cheat_dirs.end(), dir) == cheat_dirs.end())
            cheat_dirs.emplace_back(dir);
    }
    using Path = FileUtil::UserPath;
    if (FileUtil::GetUserPath(Path::UserDir) != user_dir ||
        FileUtil::GetUserPath(Path::NANDDir) != user_dir + "nand/" ||
        FileUtil::GetUserPath(Path::SDMCDir) != user_dir + "sdmc/" ||
        FileUtil::GetUserPath(Path::SysDataDir) != user_dir + "sysdata/") {
        wo_finish("Failed to select the Azahar-RF system directory");
        return 1;
    }
    for (const auto key : {Path::NANDDir, Path::SDMCDir, Path::SysDataDir, Path::CacheDir,
                           Path::ConfigDir, Path::LogDir, Path::CheatsDir, Path::ShaderDir,
                           Path::LoadDir, Path::DumpDir, Path::StatesDir, Path::IconsDir,
                           Path::DLLDir}) {
        if (!FileUtil::CreateFullPath(FileUtil::GetUserPath(key))) {
            wo_finish("Failed to create the Azahar-RF system directories");
            return 1;
        }
    }
    woplay_core_log(2, "Storage", user_dir.c_str());
#endif
    const bool have_socket = socketInitializeDefault() == 0;
    Common::Horizon::PinCurrentThread(Common::Horizon::CoreFrontend);

#ifndef AZAHAR_WOPLAY_MODULE
    const std::string user_dir = "sdmc:/switch/azahar-rf/";
    FileUtil::SetUserPath(user_dir);
    FileUtil::CreateFullPath(user_dir + "log/");
    FileUtil::CreateFullPath(user_dir + "roms/");
    FileUtil::CreateFullPath(user_dir + "install/");
#endif

    ConfigureDefaultSettings();
    SwitchFrontend::SetMapping(SwitchFrontend::MappableControl::CycleLayout,
                               SwitchFrontend::InputButton::None);
    SwitchFrontend::SettingsMenu settings_menu(user_dir);
#ifdef AZAHAR_WOPLAY_MODULE
    Common::Log::InitializeHost({woplay_core_log_enabled, woplay_core_log});
    settings_menu.ImportWoPlayControls();
    settings_menu.ApplyWoPlayOptions();
#else
    settings_menu.Load();
    Common::Log::Initialize();
#endif
    Common::Log::Filter filter;
    filter.ParseFilterString(Settings::values.log_filter.GetValue());
    Common::Log::SetGlobalFilter(filter);
    Common::Log::Start();

    LOG_INFO(Frontend, "Azahar-RF Switch {} starting (total mem {} MiB)", AZAHAR_SWITCH_VERSION,
             Common::GetHorizonMemoryTotal() >> 20);
#ifdef AZAHAR_WOPLAY_MODULE
    SwitchFrontend::LogReturnHeap("startup");
    std::string rom_path = wo_rom();
    if (HasExtension(rom_path, ".cia")) {
        rom_path = InstallCiaAndResolveBootPath(rom_path);
    }
#else
    const std::string rom_path = ResolveBootTarget(argc, argv, user_dir, settings_menu);
#endif
    if (rom_path.empty()) {
        Common::Log::Stop();
        if (have_socket) {
            socketExit();
        }
#ifdef AZAHAR_WOPLAY_MODULE
        wo_finish("Azahar-RF could not open the selected game");
        return 1;
#else
        return 0;
#endif
    }
#ifndef AZAHAR_WOPLAY_MODULE
    Common::Hitches::SetOverlayEnabled(Settings::values.log_filter.GetValue() ==
                                       SwitchFrontend::DetailedLogFilter);
#endif
    if (Settings::values.use_cpu_jit.GetValue() && !ProbeJitAvailable()) {
        LOG_CRITICAL(Frontend, "JIT unavailable (applet mode?); continuing with interpreter");
        Settings::values.use_cpu_jit = false;
    }
    LOG_INFO(Frontend, "Boot target: {}", rom_path);
    LOG_INFO(Frontend, "3D resolution at launch: top {}x, bottom {}x",
             Settings::values.resolution_factor.GetValue(), Settings::values.bottom_resolution_factor.GetValue());
    LOG_INFO(Frontend,
             "Performance settings: CPU JIT {}, emulated CPU {}%, speed limit {}%, async "
             "presentation {}, async shader compilation {}, shader cache {}, VSync {}",
             Settings::values.use_cpu_jit.GetValue(), Settings::values.cpu_clock_percentage.GetValue(),
             Settings::values.frame_limit.GetValue(), Settings::values.async_presentation.GetValue(),
             Settings::values.async_shader_compilation.GetValue(),
             Settings::values.use_disk_shader_cache.GetValue(), Settings::values.use_vsync.GetValue());

    SwitchFrontend::InitializeInput();

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad{};
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();

    if (!SwitchFrontend::CreateWindow(nwindowGetDefault())) {
        SwitchFrontend::ShutdownInput();
        Common::Log::Stop();
        if (have_socket) {
            socketExit();
        }
#ifdef AZAHAR_WOPLAY_MODULE
        wo_finish("Azahar-RF could not initialize the Switch display");
#endif
        return 1;
    }
    StartSixAxis();
    auto* emu_window = GetEmuWindow();
#ifdef AZAHAR_WOPLAY_MODULE
    if (have_socket) SwitchFrontend::InitWoPlayNetwork();
#endif

    std::atomic<bool> stop_requested{false};
    std::atomic<bool> emu_done{false};
    std::atomic<bool> load_ok{false};
    std::atomic<bool> menu_open{false};
    std::atomic<bool> render_probe_enabled{false};
#ifdef AZAHAR_WOPLAY_MODULE
    std::string session_error;
#endif

    auto& watch = Common::SwitchDiagnostics::run_watch;
    std::atomic<bool> watch_enabled{false};
    std::atomic<std::int64_t> menu_time{};
    LOG_INFO(Frontend, "[RF123] Boot window/input ready {} ms", boot_ms());
    std::thread emu_thread([&] {
        Common::SetCurrentThreadName("EmuThread");
        Common::Horizon::PinCurrentThread(Common::Horizon::CoreEmu);

        auto& system = Core::System::GetInstance();
        Frontend::RegisterDefaultApplets(system);
        system.RegisterSoftwareKeyboard(std::make_shared<SwitchFrontend::GameKeyboard>());
        LOG_INFO(Frontend, "Registered Switch software keyboard and default 3DS applets");
        {
            const Common::Horizon::CpuBoostScope boost;
            const auto load_start = boot_ms();
            const auto res = system.Load(*emu_window, rom_path);
            LOG_INFO(Frontend, "[RF123] Boot system.Load={} ms total={} ms status={}",
                     boot_ms() - load_start, boot_ms(), static_cast<int>(res));
            if (res != Core::System::ResultStatus::Success) {
                LOG_CRITICAL(Frontend, "Failed to load '{}' (error {})", rom_path,
                             static_cast<int>(res));
#ifdef AZAHAR_WOPLAY_MODULE
                using Status = Core::System::ResultStatus;
                const char* reason = "无法加载游戏，请检查文件完整性和游戏区域";
                switch (res) {
                case Status::ErrorGetLoader:
                case Status::ErrorLoader_ErrorInvalidFormat: reason = "无法识别游戏格式，请选择游戏本体"; break;
                case Status::ErrorLoader_ErrorEncrypted: reason = "无法加载加密的游戏文件"; break;
                case Status::ErrorLoader_ErrorPatches:
                case Status::ErrorLoader_ErrorPatchesInvalidTitle: reason = "游戏补丁不匹配或无法加载"; break;
                case Status::ErrorSystemFiles: reason = "3DS 系统文件缺失或无法读取"; break;
                default: break;
                }
                session_error = fmt::format("Azahar-RF · {} ({})", reason, static_cast<int>(res));
#endif
                emu_done = true;
                return;
            }
            watch_enabled.store(Common::SwitchDiagnostics::faults.enabled,
                                std::memory_order_release);
            load_ok = true;
#ifdef AZAHAR_WOPLAY_MODULE
            wo_game_loaded();
#endif
            u64 program_id = 0;
            system.GetAppLoader().ReadProgramId(program_id);
            LOG_INFO(Frontend, "Loaded title {:016X}", program_id);
#ifdef AZAHAR_WOPLAY_MODULE
            LOG_INFO(Frontend, "[RF123] Vulkan cache policy=pause/exit, low memory trace={}",
                     Common::SwitchDiagnostics::faults.enabled);
#endif
            // Retail program IDs for Omega Ruby and Alpha Sapphire, including translated dumps.
            render_probe_enabled = program_id == 0x000400000011C400 ||
                                   program_id == 0x000400000011C500;
            // Fire Emblem if (JP Special Edition, CTR-P-BFZJ) uses a second
            // depth-tested pass for units that have already moved. Scope the
            // existing Switch depth workaround to this title, without debug keys.
            if (render_probe_enabled || program_id == 0x000400000012DE00ULL) {
                Vulkan::SwitchRenderProbe::mode.store(Mode::FragmentDepth,
                                                      std::memory_order_relaxed);
                LOG_INFO(Frontend, "Vulkan: fragment depth enabled for title {:016X}", program_id);
            }
        }

#ifdef RF_RENDER_DIAGNOSTIC
        auto apply_diagnostic = [&] {
            const unsigned next = (RFDiag::pending & ~RFDiag::Startup) | RFDiag::launch;
            if (next != RFDiag::active.load()) {
                auto& gpu = system.GPU();
                auto idle = gpu.WaitIdle();
                gpu.ResetHeuristics(VideoCore::GPU::ResetReason::RendererReset, idle);
                RFDiag::active.store(next);
            }
            LOG_INFO(Frontend, "[RFDiag] preset={} requested={:04X} effective={:04X} restart={} "
                     "accurate={} async_shader={} depth_mode={} check={}",
                     char('A' + RFDiag::preset), RFDiag::pending, next, RFDiag::pending != next,
                     Settings::values.shaders_accurate_mul.GetValue(),
                     Settings::values.async_shader_compilation.GetValue(),
                     int(Vulkan::SwitchRenderProbe::mode.load()), RFDiag::Has(RFDiag::Verify));
        };
        apply_diagnostic();
#endif
        using Clock = std::chrono::steady_clock;
        auto last_report = Clock::now();
#ifdef AZAHAR_WOPLAY_MODULE
        auto sample_start = last_report;
        auto last_frames = system.perf_stats->GetGameFrameCount();
        auto show_fps = std::string_view(wo_option("display.showFps", "0")) == "1";
        WoEffects::fps.store(0);
#endif
        auto last_slice_end = last_report;
        auto last_hitch_report = last_report;
        while (!stop_requested.load(std::memory_order_relaxed)) {
            if (menu_open.load(std::memory_order_acquire)) {
                watch.in_menu.store(true, std::memory_order_release);
                LOG_INFO(Frontend, "[RF123] Menu acknowledged in {} ms",
                         boot_ms() - menu_time.load(std::memory_order_relaxed));
                Common::Hitches::NotePaused(true);
#ifdef AZAHAR_WOPLAY_MODULE
                wo_game_frame(0);
                const auto menu_result = SwitchFrontend::RunWoPlayMenu(system, settings_menu, stop_requested);
                if (menu_result == SwitchFrontend::WoPlayMenuResult::RestoreFailed) {
                    session_error = "即时读档中断，已停止模拟以保护进度。请重新启动游戏或选择其他存档。";
                    break;
                } else if (menu_result == SwitchFrontend::WoPlayMenuResult::Exit) {
                    stop_requested = true;
                } else if (menu_result == SwitchFrontend::WoPlayMenuResult::Unavailable) {
                    settings_menu.Run(system, stop_requested);
                }
#else
                settings_menu.Run(system, stop_requested);
#endif
#ifdef RF_RENDER_DIAGNOSTIC
                if (!stop_requested.load()) apply_diagnostic();
#endif
                Common::Hitches::NotePaused(false);
                menu_open.store(false, std::memory_order_release);
                watch.in_menu.store(false, std::memory_order_release);
                [[maybe_unused]] const auto paused_stats = system.GetAndResetPerfStats();
                last_report = last_slice_end = last_hitch_report = Clock::now();
#ifdef AZAHAR_WOPLAY_MODULE
                show_fps = std::string_view(wo_option("display.showFps", "0")) == "1";
                sample_start = last_report;
                last_frames = system.perf_stats->GetGameFrameCount();
                WoEffects::fps.store(0);
#endif
                continue;
            }
            const auto status = system.RunLoop();
            if (Common::SwitchDiagnostics::faults.enabled)
                watch.slices.fetch_add(1, std::memory_order_relaxed);
#ifdef AZAHAR_WOPLAY_MODULE
            wo_game_frame(status == Core::System::ResultStatus::Success);
#endif
            const auto now = Clock::now();
            const auto slice_time = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_slice_end);
            last_slice_end = now;
            if (slice_time >= std::chrono::milliseconds(80) && now - last_hitch_report >= std::chrono::seconds(2)) {
                LOG_WARNING(Frontend, "[RF123] Slow emulation slice: {} ms (last VBlank work "
                            "{:.1f} ms, CPU {:.1f} ms, speed {:.0f}%, GPU tick {}/{})",
                            slice_time.count(), system.frame_limiter.LastIntervalWork().count() / 1000.0,
                            system.frame_limiter.LastIntervalCpu().count() / 1000.0,
                            system.frame_limiter.GetEmulationSpeed() * 100.0,
                            Common::SwitchDiagnostics::completed.load(),
                            Common::SwitchDiagnostics::submitted.load());
                last_hitch_report = now;
            }
#ifdef AZAHAR_WOPLAY_MODULE
            if (show_fps && now - sample_start >= std::chrono::seconds(1)) {
                const auto frames = system.perf_stats->GetGameFrameCount();
                const double elapsed = std::chrono::duration<double>(now - sample_start).count();
                WoEffects::fps.store(frames >= last_frames ? int((frames-last_frames)/elapsed+.5) : 0);
                last_frames = frames;
                sample_start = now;
            }
#endif
            if (now - last_report >= std::chrono::seconds(10)) {
                const auto stats = system.GetAndResetPerfStats();
                LOG_INFO(Frontend, "Perf: game_fps={:.1f} emu_speed={:.1f}% frame_ms={:.2f}",
                         stats.game_fps, stats.emulation_speed * 100.0,
                         stats.time_vblank_interval * 1000.0);
                last_report = now;
            }
            if (status != Core::System::ResultStatus::Success) {
                LOG_INFO(Frontend, "Emulation loop ended (status {})", static_cast<int>(status));
#ifdef AZAHAR_WOPLAY_MODULE
                if (status != Core::System::ResultStatus::ShutdownRequested) {
                    session_error = fmt::format("Azahar-RF emulation stopped ({})", static_cast<int>(status));
                }
#endif
                break;
            }
        }

        stop_requested.store(true, std::memory_order_release);
#ifdef AZAHAR_WOPLAY_MODULE
        const auto& faults = Common::SwitchDiagnostics::faults;
        if (faults.reads || faults.writes) {
            LOG_ERROR(Frontend, "[RF123] Final faults reads={} writes={} first={:08X} last={:08X} "
                      "pc={:08X} guard={}", faults.reads, faults.writes, faults.first, faults.last,
                      faults.last_pc, faults.stopped);
        }
        Common::SwitchDiagnostics::faults.enabled = false;
        // The menu holds callbacks into the live Vulkan renderer.
        SwitchFrontend::ShutdownWoPlayMenu();
        SwitchFrontend::LogReturnHeap("before system shutdown");
#endif
        system.Shutdown();
#ifdef AZAHAR_WOPLAY_MODULE
        SwitchFrontend::LogReturnHeap("after system shutdown");
#endif
        emu_done = true;
    });

#ifdef AZAHAR_WOPLAY_MODULE
    SwitchFrontend::WoPlayControls controls;
    controls.Reload();
#endif
    u64 prev_held = 0;
    u64 release_menu_buttons = 0;
    bool menu_was_open = false;
    bool keyboard_was_open = false;
    std::uint64_t previous_buttons = 0;
    auto next_gpu_report = std::chrono::steady_clock::now();
    auto next_heap_report = next_gpu_report;
    std::uint64_t last_frame = 0;
    Common::SwitchDiagnostics::FrameWatch progress;
    bool first_swap = false, past_boot = false;
    while (appletMainLoop() && !emu_done.load(std::memory_order_acquire) &&
           !stop_requested.load(std::memory_order_acquire)) {
        if (watch_enabled.load(std::memory_order_acquire) && load_ok) {
            const auto frame = Common::SwitchDiagnostics::frames.load(std::memory_order_relaxed);
            const bool paused = watch.in_menu.load(std::memory_order_acquire) ||
                                SwitchFrontend::GameKeyboard::active.load(std::memory_order_relaxed);
            const bool pending = menu_open.load(std::memory_order_acquire);
            const auto action = progress.Poll(BootClock::now(), frame, paused, pending);
            if (action.interrupt) {
                const auto sample = watch.Request();
                if (action.report) {
                    LOG_WARNING(Frontend, "[RF123] Watch idle={} ms frame={} menu={} slices={} "
                                "runs={} jit={} wake={} core={} thread={} entry={:08X} "
                                "last_pc={:08X} budget={} translate={:08X} svc={:02X} in_svc={} "
                                "GPU={}/{}", action.idle_ms, frame, pending, watch.slices.load(),
                                sample.runs, sample.running, sample.running && sample.requested,
                                sample.core, sample.thread, sample.entry, sample.pc, sample.cycles,
                                watch.last_code.load(), watch.last_svc.load(), watch.in_svc.load(),
                                Common::SwitchDiagnostics::completed.load(),
                                Common::SwitchDiagnostics::submitted.load());
                }
            }
            if (!first_swap && frame) {
                first_swap = true;
                LOG_INFO(Frontend, "[RF123] Boot first swap {} ms", boot_ms());
            }
            if (!past_boot && frame >= 120) {
                past_boot = true;
                LOG_INFO(Frontend, "[RF123] Boot frame 120 reached {} ms", boot_ms());
            }
        }
        if (Common::SwitchDiagnostics::Active() && load_ok && !menu_open &&
            !SwitchFrontend::GameKeyboard::active.load(std::memory_order_relaxed) &&
            std::chrono::steady_clock::now() >= next_gpu_report) {
            // No Vulkan calls from the input thread, including during a GPU stall.
            const auto frame = Common::SwitchDiagnostics::frames.load();
            // mallinfo takes the allocator lock and walks every free chunk.
            // Keep it off the five-second progress path.
            const auto now = std::chrono::steady_clock::now();
            if (now >= next_heap_report) {
                const auto heap_mib = Common::GetHorizonHeapInUse() >> 20;
                const auto elapsed = std::chrono::steady_clock::now() - now;
                LOG_INFO(Frontend, "RF heap={} MiB scan_us={}", heap_mib,
                         std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
                next_heap_report = now + std::chrono::seconds(60);
            }
            LOG_INFO(Frontend, "RF frame={} delta={} GPU tick={}/{} memory={}/{} MiB "
                     "textures pending={} freed={} save writes={} bytes={}", frame, frame >= last_frame ? frame - last_frame : 0,
                     Common::SwitchDiagnostics::completed.load(), Common::SwitchDiagnostics::submitted.load(),
                     Common::GetHorizonMemoryUsed() >> 20, Common::GetHorizonMemoryTotal() >> 20,
                     Common::SwitchDiagnostics::retired.load(),
                     Common::SwitchDiagnostics::released.load(), Common::SwitchDiagnostics::writes.load(),
                     Common::SwitchDiagnostics::bytes.load());
            last_frame = frame;
            next_gpu_report = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
        padUpdate(&pad);
        const u64 held = padGetButtons(&pad);
        const u64 pressed = held & ~prev_held;
        prev_held = held;

        if (SwitchFrontend::GameKeyboard::active.load(std::memory_order_acquire)) {
            if (!keyboard_was_open) SwitchFrontend::UpdateInput({});
            keyboard_was_open = true;
            previous_buttons = 0;
            svcSleepThread(4'000'000);
            continue;
        }
        if (keyboard_was_open) {
            release_menu_buttons |= held;
            keyboard_was_open = false;
        }

#ifdef AZAHAR_WOPLAY_MODULE
        if (menu_was_open && !menu_open.load(std::memory_order_acquire)) {
            controls.Reload();
            release_menu_buttons |= held;
            menu_was_open = false;
        }
        const bool menu_shortcut = controls.Menu(pressed, held);
        const char* shortcut_name = "WoPlay binding";
#else
        if ((held & HidNpadButton_Plus) && (held & HidNpadButton_Minus)) break;
        constexpr u64 reserved_gameplay_buttons = HidNpadButton_StickR;
        const bool menu_shortcut = SwitchFrontend::IsSettingsShortcut(pressed, held);
        const char* shortcut_name = (pressed & HidNpadButton_StickR) ? "R3" : "L+R+Plus";
#endif
        if (menu_shortcut && load_ok && !menu_open.load(std::memory_order_acquire) &&
            !release_menu_buttons) {
            SwitchFrontend::UpdateInput({});
            release_menu_buttons = held;
            LOG_INFO(Frontend, "Settings requested via {}", shortcut_name);
            menu_time.store(boot_ms(), std::memory_order_relaxed);
            menu_open.store(true, std::memory_order_release);
        }
        if (menu_open.load(std::memory_order_acquire)) {
            menu_was_open = true;
            previous_buttons = 0;
            svcSleepThread(4'000'000);
            continue;
        }
        if (menu_was_open) {
            release_menu_buttons |= held;
            menu_was_open = false;
        }
        release_menu_buttons &= held;
        constexpr u64 probe_modifier = HidNpadButton_L | HidNpadButton_R;
        if (render_probe_enabled && (held & probe_modifier) == probe_modifier) {
            if (pressed & HidNpadButton_Y) {
                Vulkan::SwitchRenderProbe::capture_requested.store(true, std::memory_order_relaxed);
                release_menu_buttons |= probe_modifier | HidNpadButton_Y;
            }
            // The diagnostic menu owns the depth settings; keep only the trace shortcut.
#ifndef RF_RENDER_DIAGNOSTIC
            for (const auto& [direction, next_mode, name] : kRenderProbeShortcuts) {
                if (pressed & direction) {
                    Vulkan::SwitchRenderProbe::mode.store(next_mode, std::memory_order_relaxed);
                    release_menu_buttons |= probe_modifier | direction;
                    LOG_INFO(Frontend, "Vulkan render diagnostic: {}", name);
                    break;
                }
            }
#endif
        }
        SwitchFrontend::UpdateDisplayMode();

        SwitchFrontend::InputState state{};
#ifdef AZAHAR_WOPLAY_MODULE
        const auto actions = controls.Resolve(state, held & ~release_menu_buttons,
                                              SwitchFrontend::IsPointerModeActive());
        const auto triggered = [edges = actions & ~previous_buttons](auto control) {
            return edges & (1ULL << static_cast<int>(control));
        };
        previous_buttons = actions;
#else
        for (const auto& [nx_bit, btn] : kButtonMap) {
            if ((held & ~release_menu_buttons & ~reserved_gameplay_buttons) & nx_bit) {
                state.buttons |= SwitchFrontend::ButtonMask(btn);
            }
        }
        const std::uint64_t new_buttons = state.buttons & ~previous_buttons;
        previous_buttons = state.buttons;
        const auto triggered = [new_buttons](auto control) {
            return new_buttons & SwitchFrontend::ButtonMask(SwitchFrontend::GetMapping(control));
        };
#endif
        if (triggered(SwitchFrontend::MappableControl::TogglePointer)) {
            SwitchFrontend::TogglePointerMode();
        }
        if (triggered(SwitchFrontend::MappableControl::CycleLayout)) {
#ifdef AZAHAR_WOPLAY_MODULE
            using namespace SwitchFrontend::DualScreen;
            constexpr int next[] = {5,2,4,6,3,1,7,0};
            ApplyMode(next[CurrentMode()]);
            wo_save_option("azahar_rf_layout_option",std::to_string(CurrentMode()).c_str(),0);
#else
            const auto current = std::find(kLayouts.begin(), kLayouts.end(),
                                           Settings::values.layout_option.GetValue());
            const std::size_t layout_idx =
                current == kLayouts.end() ? 0 : (current - kLayouts.begin() + 1) % kLayouts.size();
            Settings::values.layout_option = kLayouts[layout_idx];
#endif
            const auto& layout = emu_window->GetFramebufferLayout();
            emu_window->UpdateCurrentFramebufferLayout(layout.width, layout.height);
        }
        if (triggered(SwitchFrontend::MappableControl::SwapScreens)) {
#ifdef AZAHAR_WOPLAY_MODULE
            SwitchFrontend::DualScreen::config.swap = !SwitchFrontend::DualScreen::config.swap;
            wo_save_option("azahar_rf_swap_screen",SwitchFrontend::DualScreen::config.swap?"1":"0",0);
#endif
            Settings::values.swap_screen = !Settings::values.swap_screen.GetValue();
            const auto& layout = emu_window->GetFramebufferLayout();
            emu_window->UpdateCurrentFramebufferLayout(layout.width, layout.height);
        }
        const HidAnalogStickState left = padGetStickPos(&pad, 0);
        const HidAnalogStickState right = padGetStickPos(&pad, 1);
        state.left_x = left.x;
        state.left_y = left.y;
        state.right_x = right.x;
        state.right_y = right.y;

        HidTouchScreenState touch{};
        if (hidGetTouchScreenStates(&touch, 1) && touch.count > 0) {
            state.touch_pressed = true;
            state.touch_x = touch.touches[0].x;
            state.touch_y = touch.touches[0].y;
        }
        state.motion = PollMotion(pad);
        SwitchFrontend::UpdateInput(state);

        svcSleepThread(4'000'000);
    }

    stop_requested = true;
    if (watch_enabled.load(std::memory_order_acquire))
        watch.Request();
    if (emu_thread.joinable()) {
        emu_thread.join();
    }

    StopSixAxis();
#ifdef AZAHAR_WOPLAY_MODULE
    Core11::Cast::stop();
    SwitchFrontend::ShutdownWoPlayNetwork();
    const auto joined = Common::ThreadWorker::JoinRemaining(
        [](const std::string& name, std::size_t count) {
            LOG_WARNING(Frontend, "Joining remaining worker {} ({} threads)", name, count);
        });
    LOG_INFO(Frontend, "Emulation and network stopped, joined {} remaining worker threads", joined);
#endif
    SwitchFrontend::DestroyWindow();
    SwitchFrontend::ShutdownInput();
    Common::Log::Stop();
    if (have_socket) {
        socketExit();
    }
#ifdef AZAHAR_WOPLAY_MODULE
    wo_finish(session_error.empty() ? nullptr : session_error.c_str());
    SwitchFrontend::LogReturnHeap("return to loader");
#endif
    return load_ok ? 0 : 1;
}
