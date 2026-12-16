// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/switch_render_diag.h"
#include "common/switch_vertex_precision.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include <fmt/format.h>

#define u128 HorizonU128
#define Result HorizonResult
#define Service HorizonService
#include <switch.h>
#undef R_FAILED
#undef R_SUCCEEDED
#undef MAKERESULT
#undef Service
#undef Result
#undef u128

#include "audio_core/dsp_interface.h"
#include "citra_switch/input.h"
#include "citra_switch/menu_canvas.h"
#include "citra_switch/settings_menu.h"
#ifdef AZAHAR_WOPLAY_MODULE
#include "native_game.h"
#include "woplay_layout.h"
#endif
#include "common/file_util.h"
#include "common/logging/backend.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "video_core/gpu.h"
#include "video_core/renderer_base.h"
#ifdef ENABLE_VULKAN
#include "video_core/renderer_vulkan/renderer_vulkan.h"
#endif

extern "C" u64 __nx_vi_layer_id;

namespace SwitchFrontend {
namespace {

using namespace MenuUi;

struct TextPair {
    std::string_view zh;
    std::string_view en;
    std::string_view Get(bool chinese) const {
        return chinese ? zh : en;
    }
};

enum class Effect { Live, Layout, Clock, Stretch, Bindings, NextLaunch };
using RuntimeEffects = std::array<bool, static_cast<std::size_t>(Effect::NextLaunch)>;

void ApplyRuntimeEffects(Core::System& system, const RuntimeEffects& effects) {
    if (effects[static_cast<std::size_t>(Effect::Bindings)]) {
        ApplyButtonMappings();
        system.ApplySettings();
        return;
    }
    if (effects[static_cast<std::size_t>(Effect::Layout)]) {
        system.GPU().Renderer().UpdateCurrentFramebufferLayout();
    }
    if (effects[static_cast<std::size_t>(Effect::Clock)]) {
        system.CoreTiming().UpdateClockSpeed(Settings::values.cpu_clock_percentage.GetValue());
    }
    if (effects[static_cast<std::size_t>(Effect::Stretch)]) {
        system.DSP().EnableStretching(Settings::values.enable_audio_stretching.GetValue());
    }
}

enum Page { Display, Graphics, Performance, Audio, System, Controls, Bindings, PageCount };

constexpr std::array<TextPair, PageCount> Tabs{{
    {"屏幕", "Screens"}, {"渲染", "Graphics"}, {"性能", "Speed"}, {"声音", "Audio"},
    {"系统", "System"}, {"摇杆", "Sticks"}, {"按键", "Buttons"},
}};
constexpr std::array Layouts{Settings::LayoutOption::LargeScreen, Settings::LayoutOption::Default,
                             Settings::LayoutOption::SideScreen, Settings::LayoutOption::SingleScreen,
                             Settings::LayoutOption::HybridScreen};
constexpr int UnboundButton = static_cast<int>(InputButton::R3);

struct Option {
    std::string key;
    TextPair name;
    Effect effect;
    int value;
    int default_value;
    int min;
    int max;
    int step;
    std::function<void(int)> set;
    std::function<std::string(int, bool)> format;
};

std::string FormatPercent(int value, bool) {
    return fmt::format("{}%", value);
}

std::string FormatScale(int value, bool chinese, TextPair automatic) {
    return value == 0 ? std::string(automatic.Get(chinese)) : fmt::format("{:g}x", value / 2.0f);
}

int CurrentLayoutIndex() {
    const auto current = std::find(Layouts.begin(), Layouts.end(), Settings::values.layout_option.GetValue());
    return current == Layouts.end() ? 0 : static_cast<int>(current - Layouts.begin());
}

bool IsResolutionScale(std::string_view key) {
    return key == Settings::values.resolution_factor.GetLabel() ||
           key == Settings::values.bottom_resolution_factor.GetLabel();
}

bool SaveConfig(const std::string& path, std::string_view data) {
    const std::string temporary = path + ".tmp";
    const std::string backup = path + ".bak";
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file.write(data.data(), data.size());
    file.close();
    if (!file) {
        return false;
    }

    // The Switch filesystem rejects renaming directly over an existing file.
    const bool had_config = FileUtil::Exists(path);
    if (had_config) {
        if ((FileUtil::Exists(backup) && !FileUtil::Delete(backup)) ||
            !FileUtil::Rename(path, backup)) {
            return false;
        }
    }
    if (!FileUtil::Rename(temporary, path)) {
        if (had_config) {
            FileUtil::Rename(backup, path);
        }
        return false;
    }
    if (FileUtil::Exists(backup)) {
        FileUtil::Delete(backup);
    }
    return true;
}

class PauseDisplay {
public:
    ~PauseDisplay() {
        Close();
    }

    bool Open(Framebuffer* startup_framebuffer, Core::System* system) {
        if (startup_framebuffer) {
            target_framebuffer = startup_framebuffer;
            return true;
        }
#ifdef ENABLE_VULKAN
        auto& gpu = system->GPU();
        vulkan = dynamic_cast<Vulkan::RendererVulkan*>(&gpu.Renderer());
        if (vulkan) {
            gpu.WaitIdle();
            LOG_INFO(Frontend, "Settings display uses the game's Vulkan swapchain");
            return true;
        }
#endif
        vi_initialized = Check(viInitialize(ViServiceType_Application), "initialize VI");
        if (!vi_initialized || !Check(viOpenDefaultDisplay(&display), "open default display")) {
            return false;
        }

        // libnx reuses a supplied launcher layer ID. Request an independent menu layer.
        const u64 launcher_layer = std::exchange(__nx_vi_layer_id, 0);
        const auto result = viCreateLayer(&display, &layer);
        __nx_vi_layer_id = launcher_layer;
        if (!Check(result, "create menu layer")) {
            return false;
        }
        if (layer.igbp_binder_obj_id == static_cast<u32>(nwindowGetDefault()->bq.id)) {
            LOG_ERROR(Frontend, "Menu layer reused the game buffer queue (ID {})", layer.igbp_binder_obj_id);
            layer = {};
            return false;
        }
        if (!Check(nwindowCreateFromLayer(&window, &layer), "connect menu window")) {
            return false;
        }
        Check(viSetLayerScalingMode(&layer, ViScalingMode_FitToLayer), "fit menu layer to display");
        if (serviceIsActive(viGetSession_ISystemDisplayService())) {
            Check(viSetLayerZ(&layer, 2), "raise menu layer above the game");
        }
        LOG_INFO(Frontend, "Settings layer {} uses queue {}, launcher layer {}", layer.layer_id,
                 layer.igbp_binder_obj_id, launcher_layer);

        target_framebuffer = &framebuffer;
        return Check(framebufferCreate(&framebuffer, &window, Width, Height, PIXEL_FORMAT_RGBA_8888, 2),
                     "allocate menu framebuffer") &&
               Check(framebufferMakeLinear(&framebuffer), "map menu framebuffer");
    }

    void Present(const std::vector<u32>& pixels, bool changed) {
#ifdef ENABLE_VULKAN
        if (vulkan) {
            if (changed) {
                vulkan->PresentSwitchMenu(pixels.data(), Width, Height);
            }
            return;
        }
#endif
        u32 stride{};
        auto* target = static_cast<u8*>(framebufferBegin(target_framebuffer, &stride));
        if (changed) {
            for (int y = 0; y < Height; ++y) {
                std::memcpy(target + y * stride, pixels.data() + y * Width, Width * sizeof(u32));
            }
        }
        framebufferEnd(target_framebuffer);
    }

    void Close() {
#ifdef ENABLE_VULKAN
        if (vulkan) {
            vulkan->EndSwitchMenu();
            vulkan = nullptr;
        }
#endif
        if (framebuffer.has_init) {
            framebufferClose(&framebuffer);
        }
        if (nwindowIsValid(&window)) {
            nwindowClose(&window);
        }
        if (layer.initialized) {
            if (!layer.stray_layer && serviceIsActive(viGetSession_IManagerDisplayService())) {
                viDestroyManagedLayer(&layer);
            }
            if (layer.initialized) {
                viCloseLayer(&layer);
            }
        }
        if (display.initialized) {
            viCloseDisplay(&display);
        }
        if (vi_initialized) {
            viExit();
            vi_initialized = false;
        }
    }

private:
    static bool Check(HorizonResult result, const char* step) {
        if (result) {
            LOG_WARNING(Frontend, "Unable to {} (Switch result 0x{:x})", step, result);
        }
        return result == 0;
    }

    ViDisplay display{};
    ViLayer layer{};
    NWindow window{};
    Framebuffer framebuffer{};
    Framebuffer* target_framebuffer{};
#ifdef ENABLE_VULKAN
    Vulkan::RendererVulkan* vulkan{};
#endif
    bool vi_initialized{};
};

} // namespace

bool IsSettingsShortcut(std::uint64_t pressed, std::uint64_t held) {
    constexpr u64 chord = HidNpadButton_L | HidNpadButton_R | HidNpadButton_Plus;
    return (pressed & HidNpadButton_StickR) || ((held & chord) == chord && (pressed & chord));
}

struct SettingsMenu::State {
    explicit State(std::string directory) : config_path{std::move(directory) + "settings.ini"} {
        auto& v = Settings::values;
        using E = Effect;
        const auto pct = FormatPercent;
        const auto screen_scale = [](int value, bool chinese) {
            return FormatScale(value, chinese, {"自动", "Auto"});
        };
        const auto bottom_scale = [](int value, bool chinese) {
            return FormatScale(value, chinese, {"跟随上屏", "Match top"});
        };
        const auto value_option = [this]<typename S>(Page page, TextPair name, S& setting,
                                                       E effect, int min, int max, int step,
                                                       auto format) {
            using T = std::remove_cvref_t<decltype(setting.GetValue())>;
            Add(page, setting.GetLabel(), name, effect, static_cast<int>(setting.GetValue()), min,
                max, step, [&setting](int x) { setting = static_cast<T>(x); }, format);
        };
        const auto number = [this]<typename S>(Page page, TextPair name, S& setting,
                                                 E effect, int min, int max, int step,
                                                 int multiplier, auto format) {
            using T = std::remove_cvref_t<decltype(setting.GetValue())>;
            Add(page, setting.GetLabel(), name, effect,
                std::lround(static_cast<double>(setting.GetValue()) * multiplier), min, max, step,
                [&setting, multiplier](int x) { setting = static_cast<T>(x / double(multiplier)); },
                format);
        };
        const auto toggle = [this]<typename S>(Page page, TextPair name, S& setting,
                                                 E effect = E::Live) {
            Choice(page, setting.GetLabel(), name, effect, setting.GetValue(),
                   {{"关", "Off"}, {"开", "On"}}, [&setting](int x) { setting = x != 0; });
        };
        const auto choices = [this]<typename S>(Page page, TextPair name, S& setting, E effect,
                                                  std::vector<TextPair> labels, int base = 0) {
            using T = std::remove_cvref_t<decltype(setting.GetValue())>;
            Choice(page, setting.GetLabel(), name, effect,
                   static_cast<int>(setting.GetValue()) - base, std::move(labels),
                   [&setting, base](int x) { setting = static_cast<T>(x + base); });
        };
        const auto integer = [](int value, bool) { return std::to_string(value); };

        number(Display, {"上屏 3D 分辨率", "Top 3D resolution"}, v.resolution_factor,
               E::Live, 0, 12, 1, 2, screen_scale);
        number(Display, {"下屏 3D 分辨率", "Bottom 3D resolution"}, v.bottom_resolution_factor,
               E::Live, 0, 12, 1, 2, bottom_scale);
        Choice(Display, v.layout_option.GetLabel(), {"双屏布局", "Screen layout"}, E::Layout,
               CurrentLayoutIndex(),
               {{"大屏为主", "Large top"}, {"上下排列", "Stacked"}, {"左右并排", "Side by side"},
                {"单屏", "Single screen"}, {"混合布局", "Hybrid"}},
               [&v](int x) { v.layout_option = Layouts[x]; });
        toggle(Display, {"交换上下屏", "Swap screens"}, v.swap_screen, E::Layout);
        toggle(Display, {"旋转屏幕", "Rotate screens"}, v.upright_screen, E::Layout);
        toggle(Display, {"整数缩放", "Integer scaling"}, v.use_integer_scaling, E::Layout);
        number(Display, {"主副屏比例", "Large screen ratio"}, v.large_screen_proportion, E::Layout,
               1, 16, 1, 1, integer);
        value_option(Display, {"屏幕间距", "Screen gap"}, v.screen_gap, E::Layout, 0, 100, 4, integer);
        choices(Display, {"小屏位置", "Small screen position"}, v.small_screen_position, E::Layout,
                {{"右上", "Top right"}, {"右中", "Middle right"}, {"右下", "Bottom right"},
                 {"左上", "Top left"}, {"左中", "Middle left"}, {"左下", "Bottom left"},
                 {"正上", "Above"}, {"正下", "Below"}});
        choices(Display, {"窗口宽高比", "Aspect ratio"}, v.aspect_ratio, E::Layout,
                {{"默认", "Default"}, {"16:9", "16:9"}, {"4:3", "4:3"}, {"21:9", "21:9"},
                 {"16:10", "16:10"}, {"拉伸", "Stretch"}});
        toggle(Display, {"宽屏绘制", "Widescreen rendering"}, v.wide_top_screen, E::Layout);
        toggle(Display, {"拉伸上屏", "Stretch top screen"}, v.screen_top_stretch, E::Layout);
        toggle(Display, {"拉伸下屏", "Stretch bottom screen"}, v.screen_bottom_stretch, E::Layout);

        // MSAA is unstable on Switch. Keep it out of both settings loaders so old
        // settings.ini entries and WoPlay presets cannot re-enable it.
        v.antialiasing = Settings::AntiAliasingMethod::None;
        choices(Graphics, {"纹理增强", "Texture enhancement"}, v.texture_filter, E::Live,
                {{"关", "Off"}, {"Anime4K", "Anime4K"}, {"Bicubic", "Bicubic"},
                 {"ScaleForce", "ScaleForce"}, {"xBRZ", "xBRZ"}, {"MMPX", "MMPX"}});
        choices(Graphics, {"纹理采样", "Texture sampling"}, v.texture_sampling, E::Live,
                {{"游戏默认", "Game controlled"}, {"最近邻", "Nearest"}, {"线性", "Linear"}});
        toggle(Graphics, {"画面线性滤波", "Linear screen filter"}, v.filter_mode);
        choices(Graphics, {"画面放大滤镜", "Screen upscaler"}, v.screen_upscaling, E::Live,
                {{"常规滤波", "Standard filter"}, {"SGSR1", "SGSR1"}, {"SGSR1 Edge", "SGSR1 Edge"},
                 {"轻量", "Light"}, {"三次插值", "Cubic"}});
        value_option(Graphics, {"放大锐度", "Upscaler sharpness"}, v.screen_upscaling_sharpness,
                     E::Live, 0, 200, 10, pct);
        toggle(Graphics, {"下屏放大滤镜", "Upscale bottom screen"}, v.screen_upscaling_bottom);
        toggle(Graphics, {"缩小时超采样", "Supersample when shrinking"}, v.screen_supersampling);
        choices(Graphics, {"立体 3D 显示", "Stereoscopic 3D"}, v.render_3d, E::Layout,
                {{"关", "Off"}, {"左右", "Side by side"}, {"左右全宽", "Full side by side"},
                 {"红蓝", "Anaglyph"}, {"交错", "Interlaced"}, {"反向交错", "Reverse interlaced"},
                 {"VR", "VR"}});
        value_option(Graphics, {"立体 3D 深度", "Stereo depth"}, v.factor_3d, E::Live, 0, 100, 10, pct);
        toggle(Graphics, {"交换左右眼", "Swap stereo eyes"}, v.swap_eyes_3d);
        choices(Graphics, {"单眼画面", "Mono eye"}, v.mono_render_option, E::Live,
                {{"左眼", "Left"}, {"右眼", "Right"}});
        toggle(Graphics, {"禁用右眼绘制", "Skip right eye rendering"}, v.disable_right_eye_render);
        toggle(Graphics, {"自定义纹理", "Custom textures"}, v.custom_textures);
        toggle(Graphics, {"预载自定义纹理", "Preload custom textures"}, v.preload_textures, E::NextLaunch);
        toggle(Graphics, {"异步加载自定义纹理", "Load custom textures async"}, v.async_custom_loading, E::NextLaunch);
        toggle(Graphics, {"导出纹理", "Dump textures"}, v.dump_textures);

        const auto limit = [](int value, bool chinese) {
            return value == 0 ? std::string(chinese ? "不限速" : "Unlimited") : FormatPercent(value, chinese);
        };
        value_option(Performance, {"速度上限", "Speed limit"}, v.frame_limit, E::Live, 0, 400, 10, limit);
        value_option(Performance, {"模拟 CPU 时钟", "Emulated CPU clock"}, v.cpu_clock_percentage,
                     E::Clock, 5, 400, 5, pct);
        toggle(Performance, {"动态分辨率", "Dynamic resolution"}, v.dynamic_resolution);
        toggle(Performance, {"垂直同步", "VSync"}, v.use_vsync);
        toggle(Performance, {"跳过重复帧", "Skip duplicate frames"}, v.use_skip_duplicate_frames);
        toggle(Performance, {"限制 GPU 提前帧数", "Limit frames ahead of GPU"}, v.use_limit_frames_ahead_of_gpu);
        toggle(Performance, {"模拟 3DS GPU 时序", "Simulate 3DS GPU timing"}, v.simulate_3ds_gpu_timings);
        toggle(Performance, {"异步显示", "Async presentation"}, v.async_presentation, E::NextLaunch);
        toggle(Performance, {"异步编译着色器", "Async shader compilation"}, v.async_shader_compilation, E::NextLaunch);
        choices(Performance, {"编译期间临时着色器", "Stand-in shaders"}, v.stand_in_shaders, E::Live,
                {{"关", "Off"}, {"自动", "Auto"}, {"开", "On"}});
        Choice(Graphics, "vertex_precision", {"顶点计算精度", "Vertex precision"}, E::NextLaunch,
               static_cast<int>(SwitchVertex::Precision::Automatic),
               {{"自动", "Auto"}, {"标准", "Standard"}, {"精确", "Precise"}},
               [](int x) { SwitchVertex::requested = static_cast<SwitchVertex::Precision>(x); });
        toggle(Performance, {"硬件着色器", "Hardware shaders"}, v.use_hw_shader, E::NextLaunch);
        toggle(Performance, {"生成 SPIR-V 着色器", "Generate SPIR-V shaders"}, v.spirv_shader_gen, E::NextLaunch);
        toggle(Performance, {"停用 SPIR-V 优化器", "Disable SPIR-V optimizer"}, v.disable_spirv_optimizer, E::NextLaunch);
        toggle(Performance, {"着色器精确乘法", "Accurate shader multiply"}, v.shaders_accurate_mul);
        toggle(Performance, {"磁盘着色器缓存", "Disk shader cache"}, v.use_disk_shader_cache, E::NextLaunch);
        toggle(Performance, {"CPU JIT", "CPU JIT"}, v.use_cpu_jit, E::NextLaunch);
        toggle(Performance, {"快速解释器", "Fast interpreter"}, v.use_fastinterp, E::NextLaunch);

        number(Audio, {"音量", "Volume"}, v.volume, E::Live, 0, 100, 5, 100, pct);
        toggle(Audio, {"音频拉伸", "Audio stretching"}, v.enable_audio_stretching, E::Stretch);
        toggle(Audio, {"实时音频", "Realtime audio"}, v.enable_realtime_audio);
        toggle(Audio, {"模拟耳机已插入", "Simulate plugged headphones"}, v.simulate_headphones_plugged);
        choices(Audio, {"音频模拟", "Audio emulation"}, v.audio_emulation, E::NextLaunch,
                {{"HLE", "HLE"}, {"LLE", "LLE"}, {"LLE 多线程", "LLE threaded"}});

        toggle(System, {"新款 3DS 模式", "New 3DS mode"}, v.is_new_3ds, E::NextLaunch);
        choices(System, {"主机地区", "Console region"}, v.region_value, E::NextLaunch,
                {{"自动", "Auto"}, {"日本", "Japan"}, {"美洲", "Americas"}, {"欧洲", "Europe"},
                 {"澳洲", "Australia"}, {"中国", "China"}, {"韩国", "Korea"}, {"台湾地区", "Taiwan"}}, -1);
        toggle(System, {"跨区补丁", "Region-free patch"}, v.apply_region_free_patch, E::NextLaunch);
        toggle(System, {"虚拟 SD 卡", "Virtual SD card"}, v.use_virtual_sd, E::NextLaunch);
        toggle(System, {"压缩 CIA 安装", "Compress CIA installs"}, v.compress_cia_installs, E::NextLaunch);
        toggle(System, {"异步文件读取", "Async filesystem"}, v.async_fs_operations, E::NextLaunch);
        toggle(System, {"模拟卡带读盘时序", "Game card read timing"}, v.game_card_read_timing);
        toggle(System, {"确定性异步操作", "Deterministic async operations"}, v.deterministic_async_operations, E::NextLaunch);
        value_option(System, {"每小时计步", "Steps per hour"}, v.steps_per_hour, E::Live, 0, 10000, 100, integer);
        choices(System, {"电量来源", "Battery level source"}, v.battery_state_source, E::Live,
                {{"系统", "System"}, {"手动", "Manual"}});
        value_option(System, {"手动电量档位", "Manual battery level"}, v.battery_level, E::Live, 0, 4, 1, integer);
        toggle(System, {"模拟充电", "Simulate charging"}, v.battery_charging);
        Choice(System, "log_detail", {"日志详细程度", "Log detail"}, E::NextLaunch,
               v.log_filter.GetValue() == DetailedLogFilter, {{"简洁", "Compact"}, {"详细", "Detailed"}},
               [&v](int x) { v.log_filter = std::string(x ? DetailedLogFilter : NormalLogFilter); });

        Add(Controls, "stick_deadzone", {"摇杆死区", "Stick deadzone"}, E::Live, GetStickDeadzone(),
            0, 45, 1, SetStickDeadzone, pct);
        Choice(Controls, "pointer_source", {"触屏指针来源", "Touch pointer source"}, E::Live,
               static_cast<int>(GetPointerSource()),
               {{"左摇杆", "Left stick"}, {"陀螺仪", "Motion"}, {"右摇杆", "Right stick"}},
               [](int x) { SetPointerSource(static_cast<PointerSource>(x)); });
        Choice(Controls, "gyro_source", {"体感来源", "Motion source"}, E::Live,
               static_cast<int>(GetGyroSource()),
               {{"自动", "Auto"}, {"左手柄", "Left controller"}, {"右手柄", "Right controller"},
                {"主机", "Console"}}, [](int x) { SetGyroSource(static_cast<GyroSource>(x)); });
        Choice(Controls, "gyro_orientation", {"体感方向", "Motion orientation"}, E::Live,
               static_cast<int>(GetGyroOrientation()), {{"横向", "Horizontal"}, {"纵向", "Vertical"}},
               [](int x) { SetGyroOrientation(static_cast<GyroOrientation>(x)); });
        Add(Controls, "gyro_sensitivity_x", {"陀螺仪横向灵敏度", "Motion pointer sensitivity X"},
            E::Live, GetGyroSensitivityX(), 10, 300, 10,
            [](int x) { SetGyroSensitivity(x, GetGyroSensitivityY()); }, pct);
        Add(Controls, "gyro_sensitivity_y", {"陀螺仪纵向灵敏度", "Motion pointer sensitivity Y"},
            E::Live, GetGyroSensitivityY(), 10, 300, 10,
            [](int x) { SetGyroSensitivity(GetGyroSensitivityX(), x); }, pct);

        constexpr std::array<TextPair, NumMappableControls> button_names{{
            {"3DS A", "3DS A"}, {"3DS B", "3DS B"}, {"3DS X", "3DS X"}, {"3DS Y", "3DS Y"},
            {"十字键 上", "D-pad up"}, {"十字键 下", "D-pad down"},
            {"十字键 左", "D-pad left"}, {"十字键 右", "D-pad right"},
            {"3DS L", "3DS L"}, {"3DS R", "3DS R"}, {"开始", "Start"}, {"选择", "Select"},
            {"3DS ZL", "3DS ZL"}, {"3DS ZR", "3DS ZR"}, {"切换触屏指针", "Toggle touch pointer"},
            {"循环双屏布局", "Cycle layout"}, {"点击触屏指针", "Tap touch pointer"},
            {"交换上下屏", "Swap screens"},
        }};
        for (int index = 0; index < NumMappableControls; ++index) {
            const auto control = static_cast<MappableControl>(index);
            Add(Bindings, ControlConfigKey(control), button_names[index], E::Bindings,
                static_cast<int>(GetMapping(control)), 0, UnboundButton, 1,
                [control](int x) { SetMapping(control, x == UnboundButton ? InputButton::None : static_cast<InputButton>(x)); },
                [](int x, bool chinese) {
                    return x == UnboundButton
                               ? std::string(chinese ? "未绑定" : "Unbound")
                               : std::string(PhysicalButtonName(static_cast<InputButton>(x)));
                });
        }
    }

    void Add(Page page, std::string_view key, TextPair name, Effect effect, int value, int min,
             int max, int step, std::function<void(int)> set,
             std::function<std::string(int, bool)> format) {
        const int initial = std::clamp(value, min, max);
        pages[page].push_back({std::string(key), name, effect, initial, initial, min, max, step,
                               std::move(set), std::move(format)});
    }

    void Choice(Page page, std::string_view key, TextPair name, Effect effect, int value,
                std::vector<TextPair> choices, std::function<void(int)> set) {
        const int last = static_cast<int>(choices.size()) - 1;
        Add(page, key, name, effect, value, 0, last, 1, std::move(set),
            [choices = std::move(choices)](int x, bool chinese) {
                return std::string(choices[x].Get(chinese));
            });
    }

    std::array<std::vector<Option>, PageCount> pages;
    std::string config_path;
};

SettingsMenu::SettingsMenu(std::string directory)
    : state{std::make_unique<State>(std::move(directory))} {}

SettingsMenu::~SettingsMenu() = default;

static std::unordered_map<std::string, int> ReadSettingsFile(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        input.open(path + ".bak");
    }
    std::unordered_map<std::string, int> values;
    for (std::string line; std::getline(input, line);) {
        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        if (line.ends_with('\r')) {
            line.pop_back();
        }
        int number{};
        const auto end = line.data() + line.size();
        const auto [parsed, error] = std::from_chars(line.data() + separator + 1, end, number);
        if (error == std::errc{} && parsed == end) {
            values.insert_or_assign(line.substr(0, separator), number);
        }
    }
    return values;
}

void SettingsMenu::Load() {
    const auto values = ReadSettingsFile(state->config_path);
    for (auto& page : state->pages) {
        for (auto& option : page) {
            if (const auto saved = values.find(option.key); saved != values.end()) {
                option.value = std::clamp(saved->second, option.min, option.max);
                if (IsResolutionScale(option.key) && option.value == 1) {
                    option.value = 2;
                }
                option.set(option.value);
            }
        }
    }
}

#ifdef AZAHAR_WOPLAY_MODULE
void SettingsMenu::ImportWoPlayControls() {
    const auto legacy = ReadSettingsFile(state->config_path);
    std::string changes = "{";
    for (const auto page : {Controls, Bindings}) {
        for (const auto& option : state->pages[page]) {
            const auto it = legacy.find(option.key);
            if (it == legacy.end()) continue;
            const int value = std::clamp(it->second, option.min, option.max);
            if (value == option.default_value) continue;
            if (changes.size() > 1) changes += ',';
            changes += fmt::format("\"azahar_rf_{}\":\"{}\"", option.key, value);
        }
    }
    if (changes.size() == 1) return;
    changes += '}';
    const int imported = wo_import_legacy_options(changes.c_str(), "azahar_rf_legacy_controls_imported");
    if (imported > 0) LOG_INFO(Frontend, "Imported {} legacy Switch controls", imported);
}

void SettingsMenu::ApplyWoPlayOptions(Core::System* system) {
    RuntimeEffects effects{};
    unsigned changed = 0;
    auto number = [](const std::string& key, int fallback, int min, int max) {
        const std::string_view value = wo_option(("azahar_rf_" + key).c_str(), "");
        int parsed{};
        auto [ptr, err] = std::from_chars(value.data(), value.data()+value.size(), parsed);
        return err == std::errc{} && ptr == value.data()+value.size() && parsed >= min &&
               parsed <= max ? parsed : fallback;
    };
#ifdef RF_RENDER_DIAGNOSTIC
    const auto enabled = [&](const char* name) { return number(name, 0, 0, 1) == 1; };
    unsigned manual = 0;
    if (enabled("diag_all")) manual |= RFDiag::FullDraw;
    if (enabled("diag_eye")) manual |= RFDiag::NoEye;
    if (enabled("diag_run")) manual |= RFDiag::NoRun;
    if (enabled("diag_twin")) manual |= RFDiag::NoTwin;
    if (enabled("diag_liveness")) manual |= RFDiag::NoLiveness;
    if (enabled("diag_list")) manual |= RFDiag::NoList;
    if (enabled("diag_depth")) manual |= RFDiag::PreserveDepth;
    if (enabled("diag_load")) manual |= RFDiag::FullLoad;
    if (enabled("diag_ignore")) manual |= RFDiag::Always;
    if (enabled("diag_mul")) manual |= RFDiag::Accurate;
    if (enabled("diag_decoder")) manual |= RFDiag::NoDecoder;
    if (enabled("diag_late")) manual |= RFDiag::Late;
    if (enabled("diag_shader")) manual |= RFDiag::SyncShaders;
    const int depth = number("diag_position", 0, 0, 2);
    if (depth == 1) manual |= RFDiag::Normal;
    if (depth == 2) manual |= RFDiag::Fragment;
    RFDiag::preset = number("diag_preset", 0, 0, 17);
    RFDiag::pending = RFDiag::Preset(RFDiag::preset, manual);
    if (enabled("diag_check")) RFDiag::pending |= RFDiag::Verify;
    if (!system) {
        RFDiag::launch = RFDiag::pending & RFDiag::Startup;
        RFDiag::active.store(RFDiag::pending);
    }
#endif
    DualScreen::Config next_layout;
    next_layout.rotation = number("upright_screen", 0, 0, 3);
    next_layout.swap = number("swap_screen", 0, 0, 1);
    next_layout.mode = number("layout_option", 0, 0, 7);
    for (int i = 0; i < 2; ++i) {
        const std::string p = i ? "custom_bottom_" : "custom_top_";
        next_layout.screens[i] = {number(p+"x", i?880:0, 0, 1279),
            number(p+"y", i?210:96, 0, 1279), number(p+"width", i?400:880, 1, 1280),
            number(p+"height", i?300:528, 1, 1280), number(p+"opacity", 100, 0, 100)};
    }
    if (!system || next_layout != DualScreen::config) {
        DualScreen::config = next_layout;
        DualScreen::ApplyMode(next_layout.mode);
        effects[static_cast<size_t>(Effect::Layout)] = true;
        ++changed;
    }
    for (auto& page : state->pages) {
        for (auto& option : page) {
            if (option.effect == Effect::Bindings) continue;
            if (system && option.effect == Effect::NextLaunch) {
                continue;
            }
            const auto key = "azahar_rf_" + option.key;
            if (key == "azahar_rf_layout_option" || key == "azahar_rf_swap_screen" ||
                key == "azahar_rf_upright_screen") continue;
            const bool follow = key == "azahar_rf_bottom_resolution_factor" &&
                                number("link_resolution", 0, 0, 1);
            const std::string_view value = wo_option(follow ? "azahar_rf_resolution_factor" : key.c_str(), "");
            int next = option.default_value;
            if (!value.empty() && value != "inherit") {
                const auto end = value.data() + value.size();
                const auto result = std::from_chars(value.data(), end, next);
                if (result.ec != std::errc{} || result.ptr != end ||
                    next < option.min || next > option.max ||
                    (IsResolutionScale(option.key) && next == 1)) {
                    continue;
                }
            }
            // Old presets may contain both effects. A Slang selection always
            // disables the native texture filter, including after preset recall.
            if (key == "azahar_rf_texture_filter" &&
                std::string_view(wo_option("shaderEnabled", "false")) == "true") next = 0;
#ifdef RF_RENDER_DIAGNOSTIC
            if (option.key == "shaders_accurate_mul" && RFDiag::Has(RFDiag::Accurate)) next = 1;
            if (option.key == "async_shader_compilation" && RFDiag::Has(RFDiag::SyncShaders)) next = 0;
#endif
            if (option.value != next) {
                option.value = next;
                option.set(next);
                ++changed;
                if (option.effect != Effect::NextLaunch) {
                    effects[static_cast<std::size_t>(option.effect)] = true;
                }
            }
        }
    }
    if (system && changed) {
        ApplyRuntimeEffects(*system, effects);
        LOG_INFO(Frontend, "Applied {} WoPlay settings live", changed);
    } else if (effects[static_cast<std::size_t>(Effect::Bindings)]) {
        ApplyButtonMappings();
    }
}
#endif

void SettingsMenu::Run(Core::System& system, const std::atomic<bool>& stop) {
    RunMenu(&system, stop, nullptr);
}

void SettingsMenu::RunBeforeGame(Framebuffer& framebuffer) {
    const std::atomic<bool> stop{false};
    RunMenu(nullptr, stop, &framebuffer);
}

void SettingsMenu::RunMenu(Core::System* system, const std::atomic<bool>& stop, Framebuffer* startup_framebuffer) {
    const bool gameplay = system != nullptr;
    Canvas canvas;
    if (!canvas.Initialize()) {
        LOG_ERROR(Frontend, "Could not load fonts for the in-game settings");
        return;
    }
    PauseDisplay display;
    if (!display.Open(startup_framebuffer, system)) {
        LOG_ERROR(Frontend, "Could not open Switch settings display (in-game: {})", gameplay);
        return;
    }
    for (auto& option : state->pages[Display]) {
        if (option.key == Settings::values.layout_option.GetLabel()) {
            option.value = CurrentLayoutIndex();
        } else if (option.key == Settings::values.swap_screen.GetLabel()) {
            option.value = Settings::values.swap_screen.GetValue();
        }
    }

    const bool chinese = canvas.HasChinese();
    std::vector<u32> pixels(Width * Height);
    canvas.SetTarget(pixels.data(), Width);
    PadState pad{};
    padInitializeDefault(&pad);
    padUpdate(&pad);
    constexpr int RowHeight = 51;
    constexpr int VisibleRows = 8;
    int current_page = Display;
    int row = 0;
    int first = 0;
    bool dirty = true;
    bool settings_changed = false;
    std::vector<Option*> edited;
    u64 last_present = 0;
    LOG_INFO(Frontend, "Opened Switch settings (in-game: {})", gameplay);

    while (!stop.load(std::memory_order_relaxed) && (gameplay || appletMainLoop())) {
        padUpdate(&pad);
        const u64 pressed = padGetButtonsDown(&pad);
        if ((pressed & HidNpadButton_B) || IsSettingsShortcut(pressed, padGetButtons(&pad))) {
            break;
        }
        if (pressed & (HidNpadButton_L | HidNpadButton_R)) {
            const int direction = (pressed & HidNpadButton_R) ? 1 : -1;
            current_page = (current_page + PageCount + direction) % PageCount;
            row = first = 0;
            dirty = true;
        }
        auto& options = state->pages[current_page];
        const int previous_row = row;
        const u64 up = HidNpadButton_Up | (current_page == Controls ? 0 : HidNpadButton_StickLUp);
        const u64 down = HidNpadButton_Down | (current_page == Controls ? 0 : HidNpadButton_StickLDown);
        if (pressed & up) {
            row = std::max(row - 1, 0);
        } else if (pressed & down) {
            row = std::min(row + 1, static_cast<int>(options.size()) - 1);
        }
        const u64 decrease = current_page == Controls ? HidNpadButton_Left : HidNpadButton_AnyLeft;
        const u64 increase = (current_page == Controls ? HidNpadButton_Right : HidNpadButton_AnyRight) |
                             HidNpadButton_A;
        if (pressed & (decrease | increase)) {
            auto& option = options[row];
            const bool forward = (pressed & increase) != 0;
            int value = option.value + (forward ? option.step : -option.step);
            if (IsResolutionScale(option.key) && value == 1) {
                value = forward ? 2 : 0;
            }
            if (value > option.max || value < option.min) {
                value = forward ? option.min : option.max;
            }
            option.value = value;
            if (option.key == "stick_deadzone") {
                option.set(value);
            } else if ((!gameplay || option.effect != Effect::NextLaunch) &&
                       std::find(edited.begin(), edited.end(), &option) == edited.end()) {
                edited.push_back(&option);
            }
            LOG_INFO(Frontend, "Switch setting {}={} ({})", option.key, option.format(value, false),
                     option.effect == Effect::NextLaunch ? "next launch" : "live");
            settings_changed = dirty = true;
        }
        dirty |= previous_row != row;
        first = std::clamp(first, std::max(0, row - VisibleRows + 1), row);
        const bool time_to_present = armTicksToNs(armGetSystemTick() - last_present) >= 66'000'000;
        const bool redraw = dirty || (current_page == Controls && time_to_present);
        if (redraw) {
            canvas.Fill(0, 0, Width, Height, Background);
            canvas.Fill(56, 40, 5, 46, Accent);
            canvas.Label(gameplay ? (chinese ? "游戏内设置" : "In-game settings")
                                  : (chinese ? "启动设置" : "Startup settings"),
                         77, 76, 37, Text, 1200);
            for (int i = 0; i < PageCount; ++i) {
                const int x = 56 + i * 167;
                canvas.Fill(x, 102, 157, 42, i == current_page ? Selected : Panel);
                canvas.Label(Tabs[i].Get(chinese), x + 15, 131, 23, i == current_page ? Accent : Muted,
                             x + 150);
            }
            const int list_width = current_page == Controls ? 750 : 1168;
            canvas.Fill(56, 159, list_width, 428, Panel);
            for (int i = 0; i < VisibleRows && first + i < static_cast<int>(options.size()); ++i) {
                const auto& option = options[first + i];
                const int top = 168 + i * RowHeight;
                if (first + i == row) {
                    canvas.Fill(65, top, list_width - 23, RowHeight - 3, Selected);
                    canvas.Fill(65, top, 4, RowHeight - 3, Accent);
                }
                const int value_x = current_page == Controls ? 530 : 858;
                canvas.Label(option.name.Get(chinese), 85, top + 32, 24, Text, value_x - 15);
                canvas.Label(option.format(option.value, chinese), value_x, top + 32, 23, Accent,
                             56 + list_width - 25);
            }
            if (options.size() > VisibleRows) {
                const int size = static_cast<int>(options.size());
                const int track = RowHeight * VisibleRows - 3;
                const int thumb = std::max(18, track * VisibleRows / size);
                const int offset = (track - thumb) * first / (size - VisibleRows);
                canvas.Fill(1214, 168, 4, track, Border);
                canvas.Fill(1214, 168 + offset, 4, thumb, Accent);
            }
            if (current_page == Controls) {
                canvas.Fill(823, 159, 401, 428, Panel);
                canvas.Label(chinese ? "摇杆检测" : "Stick test", 844, 199, 25, Text, 1207);
                for (int i = 0; i < 2; ++i) {
                    const auto raw = padGetStickPos(&pad, i);
                    const auto [x, y] = NormalizeStick(raw.x, raw.y);
                    const int center = 927 + i * 190;
                    canvas.Fill(center - 67, 270, 134, 134, Background);
                    canvas.Fill(center - 61, 336, 122, 2, Border);
                    canvas.Fill(center - 1, 276, 2, 122, Border);
                    canvas.Fill(center + std::lround(x * 58) - 6, 331 - std::lround(y * 58), 12, 12, Accent);
                    canvas.Label(i == 0 ? (chinese ? "圆垫" : "Circle Pad")
                                        : (chinese ? "C 摇杆" : "C Stick"),
                                 center - 61, 448, 22, Text, center + 80);
                    canvas.Label(fmt::format("X {:+.2f}  Y {:+.2f}", x, y), center - 71, 481,
                                 17, Muted, center + 89);
                }
            }
            const auto effect = options[row].effect;
            const auto status = options[row].key == "stick_deadzone" ? TextPair{"即时生效", "Applies immediately"}
                                : !gameplay ? TextPair{"启动游戏时生效", "Applies when starting the game"}
                                : effect == Effect::NextLaunch ? TextPair{"下次启动生效", "Applies on next launch"}
                                : TextPair{"返回游戏即生效", "Applies when resuming"};
            canvas.Label(status.Get(chinese), 57, 625, 22, Muted, 1224);
            canvas.Fill(56, 647, 1168, 1, Border);
            canvas.Label(chinese ? "L / R  分类     上下  选择     左右 / A  调整     B  返回"
                                 : "L / R  Tabs     Up / Down  Select     Left / Right / A  Adjust     B  Back",
                         57, 684, 23, Text, 1224);
        }
        if (dirty || time_to_present) {
            display.Present(pixels, redraw);
            last_present = armGetSystemTick();
            dirty = false;
        }
        svcSleepThread(8'000'000);
    }

    display.Close();
    if (settings_changed) {
        std::string data;
        for (const auto& page : state->pages) {
            for (const auto& option : page) {
                data += fmt::format("{}={}\n", option.key, option.value);
            }
        }
        if (!SaveConfig(state->config_path, data)) {
            LOG_ERROR(Frontend, "Failed to save Switch settings to {}", state->config_path);
        }
    }
    LOG_INFO(Frontend, "Closed Switch settings (in-game: {})", gameplay);
    if (!gameplay) {
        for (const auto* option : edited) {
            option->set(option->value);
        }
    } else if (!edited.empty() && !stop.load(std::memory_order_relaxed)) {
        auto& gpu = system->GPU();
        gpu.WaitIdle();
        RuntimeEffects effects{};
        for (const auto* option : edited) {
            option->set(option->value);
            effects[static_cast<std::size_t>(option->effect)] = true;
        }
        ApplyRuntimeEffects(*system, effects);
        LOG_INFO(Frontend, "Applied {} settings when resuming", edited.size());
    }
}

} // namespace SwitchFrontend
