#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
export DEVKITA64=${DEVKITA64:-$DEVKITPRO/devkitA64}
export PATH="$DEVKITPRO/tools/bin:$DEVKITA64/bin:/usr/bin:$PATH"
mesa=${MESA_SDK_DIR:-$repo/../mesa-switch/mesa-unified-install-26.3.1/opt/devkitpro/portlibs/switch}
vulkan=${MESA_SWITCH_VULKAN:-$mesa/lib/libvulkan.a}
build=${BUILD_DIR:-$repo/build/switch}
if [[ ${RF_RENDER_DIAG:-0} == 1 ]]; then
    build=${BUILD_DIR:-$repo/build/switch-render-diag}
fi
jobs=${JOBS:-8}
python=${PYTHON3:-$(command -v python3 || command -v /mingw64/bin/python3.exe)}
cross=(-G Ninja "-DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake" -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
sdk=${WOPLAY_NATIVE_BUILD:-$repo/../GBAStationEX/build/native-switch}
# The menu object is consumed by the final LTO link. Finish it before starting RF.
if [[ ${AZAHAR_WOPLAY_MODULE:-ON} == ON ]]; then
    /usr/bin/cmake --build "$sdk" --target woplay_vulkan_menu_bundle -j"$jobs"
fi
/usr/bin/cmake -S "$repo" -B "$build" "${cross[@]}" "-DPython3_EXECUTABLE=$python" "-DAZAHAR_WOPLAY_MODULE=${AZAHAR_WOPLAY_MODULE:-ON}" "-DWOPLAY_NATIVE_BUILD=$sdk" -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON "-DMESA_SWITCH_VULKAN=$vulkan" "-DCMAKE_PREFIX_PATH=$mesa"
if [[ -n ${MSYSTEM:-} ]]; then "$python" "$repo/gbastation/msys-archives.py" "$build"; fi
/usr/bin/cmake --build "$build" --target citra_switch_nro -j"$jobs"
