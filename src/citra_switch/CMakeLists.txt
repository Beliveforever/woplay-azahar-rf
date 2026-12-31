enable_language(ASM)
set(AZAHAR_SWITCH_VERSION "1.1.24")
if (AZAHAR_WOPLAY_MODULE AND "$ENV{RF_RENDER_DIAG}" STREQUAL "1")
    string(APPEND AZAHAR_SWITCH_VERSION "-diag.4")
    add_compile_definitions(RF_RENDER_DIAGNOSTIC=1 RF_DUNGEON_DIAGNOSTIC=1)
    set_property(SOURCE
        "${PROJECT_SOURCE_DIR}/src/core/arm/dynarmic/arm_dynarmic.cpp"
        "${PROJECT_SOURCE_DIR}/src/core/core.cpp"
        "${PROJECT_SOURCE_DIR}/src/core/memory.cpp"
        "${PROJECT_SOURCE_DIR}/src/core/hle/service/fs/file.cpp"
        TARGET_DIRECTORY citra_core APPEND PROPERTY COMPILE_DEFINITIONS RF_DUNGEON_DIAGNOSTIC=1)
    set_property(SOURCE
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_shader_disk_cache.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/shader/generator/spv_fs_shader_gen.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/shader/generator/glsl_fs_shader_gen.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/gpu.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/frame_liveness.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/pica/pica_core.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/pica/list_repeat.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/work_rules/repeated_eye_rule.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/work_rules/repeated_run_rule.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/work_rules/twin_pass_rule.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_rasterizer.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_rasterizer_list_results.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_render_manager.cpp"
        TARGET_DIRECTORY video_core APPEND PROPERTY COMPILE_DEFINITIONS RF_RENDER_DIAGNOSTIC=1)
endif()
option(AZAHAR_WOPLAY_MODULE "Build the WoPlay Switch session host" OFF)

add_executable(citra_switch
    battery_state.cpp
    emu_window.cpp
    emu_window.h
    file_picker.cpp
    file_picker.h
    horizon_exception.cpp
    horizon_exception_entry.h
    horizon_exception_entry.S
    horizon_heap.cpp
    horizon_heap.h
    horizon_libc_compat.cpp
    horizon_sys_stubs.cpp
    input.cpp
    input.h
    main.cpp
    menu_canvas.cpp
    menu_canvas.h
    settings_menu.cpp
    settings_menu.h
)

set_source_files_properties(
    horizon_exception.cpp
    horizon_heap.cpp
    main.cpp
    settings_menu.cpp
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

target_link_libraries(citra_switch PRIVATE
    citra_core video_core audio_core network citra_common cryptopp)
target_compile_definitions(citra_switch PRIVATE AZAHAR_SWITCH_VERSION="${AZAHAR_SWITCH_VERSION}")

set(AZAHAR_SWITCH_NRO azahar-rf)
if (AZAHAR_WOPLAY_MODULE)
    if (NOT ENABLE_VULKAN)
        message(FATAL_ERROR "The Azahar-RF WoPlay module requires Vulkan")
    endif()
    set(native "${PROJECT_SOURCE_DIR}/woplay-sdk/tools/cores/native")
    include("${native}/switch_session.cmake")
    target_include_directories(citra_switch PRIVATE "${native}/../../../modules/common/include")
    woplay_link_switch_session(citra_switch PRIVATE)
    target_link_options(citra_switch PRIVATE "LINKER:-u,__wrap_envGetHeapOverrideAddr"
        "LINKER:--wrap=envGetHeapOverrideAddr" "LINKER:--wrap=envGetHeapOverrideSize"
        "LINKER:--wrap=sendmsg" "LINKER:--wrap=recvmsg")
    target_compile_definitions(citra_switch PRIVATE AZAHAR_WOPLAY_MODULE=1)
    target_sources(citra_switch PRIVATE woplay_menu.cpp woplay_lan.cpp "${WOPLAY_NATIVE_BUILD}/vulkan-menu.o")
    set_source_files_properties(woplay_menu.cpp woplay_lan.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    # Share the same Slang parser and multi-pass implementation as WoPlay SFC.
    # Keep its raw Vulkan prototypes out of RF's Vulkan-Hpp translation units.
    set(tico "${PROJECT_SOURCE_DIR}/woplay-sdk/graphics/tico")
    add_library(rf_slang STATIC "${PROJECT_SOURCE_DIR}/woplay-sdk/graphics/effects/woplay_effects.cpp"
        "${tico}/TicoShaderChain.cpp" "${tico}/TicoSlang.cpp"
        "${PROJECT_SOURCE_DIR}/woplay-sdk/host/tico/deps/SPIRV-Reflect/spirv_reflect.c")
    target_include_directories(rf_slang PRIVATE "${tico}" "${tico}/../libretro" "${PROJECT_SOURCE_DIR}/woplay-sdk/host/tico/deps/SPIRV-Reflect"
        "${native}" "${native}/../../../third_party/imgui" "${native}/../../../third_party/json/include")
    target_compile_definitions(rf_slang PRIVATE DISABLE_LOGGING TICO_STB_IMAGE_WRITE_EXTERNAL TICO_FIXED_QUAD_MVP
        TICO_SHADER_CACHE_DIR="sdmc:/WoPlay/system/azahar-rf/cache/slang/")
    target_link_libraries(rf_slang PRIVATE vulkan-headers glslang SPIRV glslang-default-resource-limits)
    set_property(SOURCE
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_pipeline_cache.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_shader_preset.cpp"
        "${PROJECT_SOURCE_DIR}/src/video_core/renderer_vulkan/renderer_vulkan.cpp"
        TARGET_DIRECTORY video_core APPEND PROPERTY COMPILE_DEFINITIONS AZAHAR_WOPLAY_MODULE=1)
    target_link_libraries(citra_switch PRIVATE expat zstd rf_slang)
    include(woplay_cast.cmake)
    set(AZAHAR_SWITCH_NRO woplay-azahar-rf)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SWITCH_FREETYPE REQUIRED IMPORTED_TARGET freetype2)
target_link_libraries(citra_switch PRIVATE PkgConfig::SWITCH_FREETYPE)

set(SWITCH_LTO_JOBS 8 CACHE STRING "Parallel GCC LTO jobs for the Switch executable")
if (ENABLE_LTO AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(citra_switch PRIVATE "-flto=${SWITCH_LTO_JOBS}")
endif()

if (ENABLE_VULKAN)
    target_link_libraries(citra_switch PRIVATE nxvk vulkan-headers tsl::robin_map)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/woplay-sdk/tools/cores/native/nvk_entrypoints.py"
        "${CMAKE_NM}" "${MESA_SWITCH_VULKAN}" "${CMAKE_CURRENT_BINARY_DIR}/nvk.rsp"
        COMMAND_ERROR_IS_FATAL ANY)
    target_link_options(citra_switch PRIVATE "@${CMAKE_CURRENT_BINARY_DIR}/nvk.rsp")
endif()

nx_generate_nacp(OUTPUT ${AZAHAR_SWITCH_NRO}.nacp
    NAME "Azahar-RF"
    AUTHOR "WoPlay"
    VERSION "${AZAHAR_SWITCH_VERSION}"
)

nx_create_nro(citra_switch
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${AZAHAR_SWITCH_NRO}.nro"
    NACP "${CMAKE_CURRENT_BINARY_DIR}/${AZAHAR_SWITCH_NRO}.nacp"
    ICON "${CMAKE_CURRENT_SOURCE_DIR}/icon.jpg"
)
