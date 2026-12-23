cmake_minimum_required(VERSION 3.25)

# ============================================================================
#  JasonPark Bridge - CMake build (Windows x64 + Win32 x86 helper)
#
#  Two configurations are used on CI:
#    cmake -S . -B build_x64 -A x64   -DJASONPARK_BUILD_TESTS=ON
#    cmake -S . -B build_x86 -A Win32
#
#  x64 configuration builds:
#    JasonParkBridge.vst3           (VST 3.8.0 wrapper template, x64)
#    JasonParkBridgeBuilder.exe     (Win32 GUI builder, x64)
#    JasonParkBridgeProbe64.exe     (x64 isolated probe / optional sandbox helper)
#    JasonParkBridgeTests.exe       (unit tests)
#  Win32 configuration builds:
#    JasonParkBridgeHelper32.exe    (Win32 x86 isolated bridge helper)
# ============================================================================

project(JasonPark_Bridge VERSION 1.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT (/MT): the .vst3 module is loaded by DAWs and their vst3scanner
# process, and Helper32.exe is spawned from the DAW. With the default /MD a
# missing VCRUNTIME140.dll / MSVCP140.dll makes LoadLibrary fail silently and
# the plug-in never appears in the host's list. Linking the CRT statically
# removes that entire failure mode.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "" FORCE)
endif()

option(JASONPARK_BUILD_TESTS "Build JasonPark Bridge unit tests" ON)

if(NOT WIN32)
    message(FATAL_ERROR "JasonPark Bridge targets are Windows-only (x64 + Win32 x86).")
endif()

# ---------------------------------------------------------------------------
#  Shared common sources (portable C++20, no Windows dependencies)
# ---------------------------------------------------------------------------
set(JPB_COMMON_SOURCES
    Source/BridgeConfig.cpp
    Source/Fuid.cpp
    Source/JsonUtil.cpp
    Source/ModuleInfo.cpp
    Source/PeUtil.cpp
)

set(JPB_COMMON_HEADERS
    Source/BridgeConfig.h
    Source/BridgeLog.h
    Source/BridgeProtocol.h
    Source/Fuid.h
    Source/JsonUtil.h
    Source/ModuleInfo.h
    Source/PeUtil.h
    Source/SehGuard.h
    Source/Vst2Abi.h
)

function(jpb_apply_common_options target)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Source)
    target_compile_definitions(${target} PRIVATE
        UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS RELEASE=1)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W3 /EHsc /MP)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    # =======================================================================
    #  x64 targets
    # =======================================================================

    # ---- VST 3.8.0 SDK (MIT) via FetchContent ----------------------------
    include(FetchContent)
    set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_AUV2_BUILDS OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_WAYLAND_SUPPORT OFF CACHE BOOL "" FORCE)
    set(SMTG_CREATE_MODULE_INFO OFF CACHE BOOL "" FORCE)
    set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
    set(SMTG_ADD_VST3_UTILITIES OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_VST3_EXAMPLES OFF CACHE BOOL "" FORCE)
    # The SDK adds /MD to its own compile options unless this is ON, which
    # clashes with our /MT objects (LNK2038 RuntimeLibrary mismatch).
    set(SMTG_USE_STATIC_CRT ON CACHE BOOL "" FORCE)

    FetchContent_Declare(
        vst3sdk
        GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
        GIT_TAG        v3.8.0_build_66
        GIT_SHALLOW    TRUE
        GIT_SUBMODULES "base;pluginterfaces;public.sdk;cmake"
        GIT_PROGRESS   TRUE
    )
    FetchContent_MakeAvailable(vst3sdk)

    # ---- VST3 wrapper template: JasonParkBridge.vst3 ---------------------
    # SingleComponentEffect is not part of the SDK's prebuilt `sdk` static
    # library; like the SDK's own "again" sample, the plug-in compiles
    # vstsinglecomponenteffect.cpp itself.
    add_library(JasonParkBridge MODULE
        Source/Wrapper/BridgeWrapper.cpp
        ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
        ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.h
        ${JPB_COMMON_SOURCES}
        ${JPB_COMMON_HEADERS}
    )
    jpb_apply_common_options(JasonParkBridge)
    set_target_properties(JasonParkBridge PROPERTIES
        OUTPUT_NAME "JasonParkBridge"
        PREFIX ""
        SUFFIX ".vst3"
    )
    target_link_libraries(JasonParkBridge PRIVATE sdk)
    if(MSVC)
        target_compile_options(JasonParkBridge PRIVATE /wd4100 /wd4996)
    endif()
    set_target_properties(JasonParkBridge PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    )

    # ---- Builder GUI: JasonParkBridgeBuilder.exe (x64) --------------------
    add_executable(JasonParkBridgeBuilder WIN32
        Source/Builder/BridgeBuilder.cpp
        Source/Builder/BuilderLayout.h
        ${JPB_COMMON_SOURCES}
        ${JPB_COMMON_HEADERS}
    )
    jpb_apply_common_options(JasonParkBridgeBuilder)
    target_link_libraries(JasonParkBridgeBuilder PRIVATE user32 gdi32 msimg32 ole32 shell32)
    set_target_properties(JasonParkBridgeBuilder PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    )

    # ---- Probe64 / sandbox helper: JasonParkBridgeProbe64.exe (x64) ------
    add_executable(JasonParkBridgeProbe64
        Source/Probe64/main_probe64.cpp
        ${JPB_COMMON_SOURCES}
        ${JPB_COMMON_HEADERS}
    )
    jpb_apply_common_options(JasonParkBridgeProbe64)
    target_link_libraries(JasonParkBridgeProbe64 PRIVATE shell32 ole32)
    set_target_properties(JasonParkBridgeProbe64 PROPERTIES
        OUTPUT_NAME "JasonParkBridgeProbe64"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    )

    # ---- Unit tests -------------------------------------------------------
    if(JASONPARK_BUILD_TESTS)
        enable_testing()
        add_executable(JasonParkBridgeTests
            tests/bridge_test.cpp
            ${JPB_COMMON_SOURCES}
            ${JPB_COMMON_HEADERS}
        )
        jpb_apply_common_options(JasonParkBridgeTests)
        set_target_properties(JasonParkBridgeTests PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
            RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
            RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
        )
        add_test(NAME JasonParkBridgeTests COMMAND JasonParkBridgeTests)
    endif()

else()
    # =======================================================================
    #  Win32 x86 target: JasonParkBridgeHelper32.exe
    # =======================================================================
    add_executable(JasonParkBridgeHelper32
        Source/Helper32/main_helper32.cpp
        Source/Helper/HelperCore.h
        ${JPB_COMMON_SOURCES}
        ${JPB_COMMON_HEADERS}
    )
    jpb_apply_common_options(JasonParkBridgeHelper32)
    target_link_libraries(JasonParkBridgeHelper32 PRIVATE shell32 ole32)
    set_target_properties(JasonParkBridgeHelper32 PROPERTIES
        OUTPUT_NAME "JasonParkBridgeHelper32"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    )
endif()
