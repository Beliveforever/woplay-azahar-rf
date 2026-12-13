# Use the same libnx-compatible WebRTC, TLS and x264 builds as melonDS.
set(cast_root "${PROJECT_SOURCE_DIR}/../woplay_melonDS")
set(cast_build "${cast_root}/build_core11_switch" CACHE PATH "melonDS Switch cast dependencies")
set(rtc "${cast_build}/_deps/woplay_datachannel-build")
set(tls "${cast_build}/cast-mbedtls")
if(NOT EXISTS "${rtc}/libdatachannel-static.a")
    message(FATAL_ERROR "Build the melonDS Switch cast dependencies first (cast_build)")
endif()
add_library(rf_cast STATIC woplay_cast.cpp
    "${cast_root}/core11/CastSwitchThreads.cpp" "${cast_root}/core11/CastSwitchNetwork.cpp")
add_library(rf_cast_service OBJECT "${cast_root}/core11/Cast.cpp" "${cast_root}/core11/MicIdentity.cpp")
foreach(target rf_cast rf_cast_service)
target_compile_definitions(${target} PRIVATE WOPLAY_CAST_3DS RTC_STATIC RTC_ENABLE_MEDIA=1 RTC_ENABLE_WEBSOCKET=0)
target_include_directories(${target} PRIVATE "${cast_root}/build/cast-switch-deps/include"
    "${cast_build}/cast-compat" "${cast_root}/build/cast-libdatachannel/include" "${native}"
    "$ENV{DEVKITPRO}/portlibs/switch/include/opus")
endforeach()
# The launch session uses portlibs mbedcrypto. WebRTC is built against WoPlay's
# DTLS-enabled mbedTLS. Resolve and hide its C symbols within the transport.
# Build only the two Switch-specific corrections against the pinned checkout.
# The mbedTLS receive callback must report the datagram length actually copied.
set(webrtc "${cast_root}/build/cast-libdatachannel")
set(dtls "${webrtc}/src/impl/dtlstransport.cpp")
set(random "${webrtc}/deps/libjuice/src/random.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dtls}" "${random}")
file(READ "${dtls}" source)
string(REPLACE "bufMin);\n\t\t\treturn int(len);" "bufMin);\n\t\t\treturn int(bufMin);" source "${source}")
if(NOT source MATCHES "return int\\(bufMin\\);")
    message(FATAL_ERROR "Check the pinned libdatachannel DTLS receive callback")
endif()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dtlstransport.cpp" CONTENT "${source}" @ONLY)
file(READ "${random}" source)
string(REPLACE "#if defined(__linux__) && !defined(__ANDROID__)"
    "#if defined(__SWITCH__)\n#include <switch.h>\nstatic int random_bytes(void *buf, size_t size) { randomGet(buf, size); return 0; }\n#elif defined(__linux__) && !defined(__ANDROID__)" source "${source}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/random.c" CONTENT "${source}" @ONLY)
add_library(rf_transport_objects OBJECT "${CMAKE_CURRENT_BINARY_DIR}/dtlstransport.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/random.c")
set_target_properties(rf_transport_objects PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF
    INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF POSITION_INDEPENDENT_CODE ON)
target_compile_options(rf_transport_objects PRIVATE -fno-lto)
target_compile_definitions(rf_transport_objects PRIVATE JUICE_STATIC RTC_ENABLE_MEDIA=1 RTC_ENABLE_WEBSOCKET=0
    RTC_EXPORTS RTC_STATIC RTC_SYSTEM_JUICE=0 RTC_SYSTEM_SRTP=0 USE_MBEDTLS=1 USE_NICE=0
    MBEDTLS_SSL_DTLS_SRTP MBEDTLS_USER_CONFIG_FILE="woplay_mbedtls_config.h")
target_include_directories(rf_transport_objects PRIVATE "${webrtc}/include" "${webrtc}/include/rtc"
    "${webrtc}/src" "${cast_build}/cast-compat" "${webrtc}/src/impl"
    "${webrtc}/deps/usrsctp/usrsctplib" "${webrtc}/deps/plog/include"
    "${webrtc}/deps/libsrtp/crypto/include" "${webrtc}/deps/libsrtp/include"
    "${native}/../../../third_party/mbedtls/include" "${native}/../../../platform/switch/include/tls"
    "${webrtc}/deps/libjuice/include" "${webrtc}/deps/libjuice/include/juice"
    "${webrtc}/deps/libjuice/src")
set(cast_libs "${rtc}/deps/libsrtp/libsrtp2.a"
    "${tls}/library/libmbedtls.a" "${tls}/library/libmbedx509.a"
    "${tls}/library/libmbedcrypto.a" "${tls}/3rdparty/everest/libeverest.a"
    "${tls}/3rdparty/p256-m/libp256m.a")
set(transport "${CMAKE_CURRENT_BINARY_DIR}/cast-transport.o")
add_custom_command(OUTPUT "${transport}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${rtc}/libdatachannel-static.a" cast-rtc.a
    COMMAND "${CMAKE_AR}" d cast-rtc.a dtlstransport.o
    COMMAND "${CMAKE_COMMAND}" -E copy "${rtc}/deps/libjuice/libjuice-static.a" cast-juice.a
    COMMAND "${CMAKE_AR}" d cast-juice.a random.o
    COMMAND "${CMAKE_LINKER}" -r --force-group-allocation --strip-debug
        $<TARGET_OBJECTS:rf_transport_objects> $<TARGET_OBJECTS:rf_cast_service>
        --whole-archive cast-rtc.a cast-juice.a ${cast_libs} --no-whole-archive -o cast-linked.o
    COMMAND "${CMAKE_OBJCOPY}" --redefine-sym getaddrinfo=rf_cast_getaddrinfo
        --redefine-sym _ZNSt6thread6detachEv=rf_cast_retain_thread
        --redefine-sym poll=rf_cast_poll
        --wildcard -L "mbedtls_*" -L "psa_*" cast-linked.o "${transport}"
    DEPENDS ${cast_libs} "${rtc}/libdatachannel-static.a" "${rtc}/deps/libjuice/libjuice-static.a"
        $<TARGET_OBJECTS:rf_transport_objects> rf_transport_objects
        $<TARGET_OBJECTS:rf_cast_service> rf_cast_service COMMAND_EXPAND_LISTS VERBATIM)
target_sources(citra_switch PRIVATE "${transport}")
# Resolve HTTPS against the same private TLS implementation as WebRTC before objcopy.
target_compile_definitions(rf_cast_service PRIVATE httplib=rf_cast_http
    MBEDTLS_USER_CONFIG_FILE="woplay_mbedtls_config.h" MBEDTLS_SSL_DTLS_SRTP)
target_include_directories(rf_cast_service BEFORE PRIVATE "${native}/../../../third_party/mbedtls/include"
    "${native}/../../../platform/switch/include/tls")
set_target_properties(rf_cast_service PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF
    INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF POSITION_INDEPENDENT_CODE ON)
target_compile_options(rf_cast_service PRIVATE -fno-lto)
target_link_libraries(citra_switch PRIVATE rf_cast "${cast_root}/build/cast-switch-deps/lib/libx264.a" opus)
target_link_options(citra_switch PRIVATE LINKER:--wrap=pthread_create LINKER:--wrap=getnameinfo)
set_property(SOURCE "${PROJECT_SOURCE_DIR}/src/core/hle/service/mic/mic_u.cpp"
    "${PROJECT_SOURCE_DIR}/src/core/frontend/emu_window.cpp"
    TARGET_DIRECTORY citra_core APPEND PROPERTY COMPILE_DEFINITIONS AZAHAR_WOPLAY_MODULE=1)
