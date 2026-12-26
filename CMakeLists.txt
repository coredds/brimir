# 3.25 is the oldest that builds the core (checked with 3.25.2); policies as of 3.28
cmake_minimum_required(VERSION 3.25...3.28)

# MSVC: the C and C++ runtimes linked in (/MT), so the core needs no Visual C++ Redistributable on the player's PC (the
# MinGW, Linux and Android cores link theirs in too). The policy default also covers vendored projects whose
# cmake_minimum_required predates CMP0091: every object of the DLL must use the same runtime.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Project information
project(Brimir
    VERSION 0.17.0
    DESCRIPTION "Sega Saturn emulation libretro core"
    LANGUAGES CXX C
)

# C++20 required
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile commands for IDE support
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Required for linking static libraries into shared libraries on Linux
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Options
option(BRIMIR_BUILD_TESTS "Build tests" OFF)
option(BRIMIR_TRACE "brimir_bench --trace-msh2/--trace-io (diagnostic builds only; also on with BRIMIR_BUILD_TESTS)" OFF)
option(BRIMIR_STATIC_LINK "Static linking" OFF)
option(BRIMIR_LTO "Enable Link-Time Optimization" OFF)
option(Brimir_AVX2 "Enable AVX2 instructions" OFF)
option(Brimir_EXTRA_INLINING "Enable more aggressive inlining (slower build)" OFF)
option(Brimir_DISABLE_FORCE_INLINE "Disable force-inline macros" OFF)
option(Brimir_ENABLE_IPO "Enable IPO/LTO for brimir-core" ${BRIMIR_LTO})
option(BRIMIR_JIT_X64 "Build the SH-2 JIT x64 native backend (asmjit; x86-64 targets only)" ON)
option(BRIMIR_JIT_A64 "Build the lean ARM64 SH-2 JIT (asmjit; ARM64 Android and Linux only)" ON)
option(BRIMIR_VDP1_PROBE "Count VDP1 work per frame for brimir_vkhost --probe (diagnostic builds only)" OFF)

# Vulkan GPU renderer (src/gpu). Default ON on the release targets (Windows x64, Linux x64/arm64, Android arm64-v8a), on
# Android x86_64 (built for emulator testing only) and on macOS arm64 (not built or released at present).
set(brimir_vulkan_default OFF)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(ANDROID AND ANDROID_ABI MATCHES "^(arm64-v8a|x86_64)$")
        set(brimir_vulkan_default ON)
    elseif(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|x64)$")
        set(brimir_vulkan_default ON)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
        set(brimir_vulkan_default ON)
    elseif(APPLE AND ("arm64" IN_LIST CMAKE_OSX_ARCHITECTURES
                      OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")))
        set(brimir_vulkan_default ON)
    endif()
endif()
option(BRIMIR_VULKAN "Build the Vulkan GPU renderer (vendored headers and volk; no Vulkan SDK needed)"
       ${brimir_vulkan_default})

# OpenGL renderer (src/gpu/gl). Default ON on Windows x64 and Linux x64/arm64; OFF elsewhere (Android, macOS, 32-bit).
set(brimir_opengl_default OFF)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|x64)$")
        set(brimir_opengl_default ON)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
        set(brimir_opengl_default ON)
    endif()
endif()
option(BRIMIR_OPENGL "Build the OpenGL renderer (vendored Khronos headers; links no GL library)"
       ${brimir_opengl_default})

# Use fmt as header-only to avoid DLL dependency
add_compile_definitions(FMT_HEADER_ONLY=1)

# Build type
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "MinSizeRel" "RelWithDebInfo")
endif()

# Output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Add cmake modules
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Include Visual Studio helpers (MSVC only)
if(MSVC)
    include(VSHelpers)
endif()

# Compiler configuration
if(MSVC)
    # MSVC warnings
    add_compile_options(/W4)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_compile_definitions(NOMINMAX)

    # Suppress common external library warnings
    set(EXTERNAL_WARNINGS
        /wd4244  # Type conversion (int to smaller type)
        /wd4100  # Unreferenced parameter
        /wd4201  # Nameless struct/union
        /wd4324  # Structure padding
        /wd4458  # Declaration hides class member
    )
else()
    # GCC/Clang warnings
    add_compile_options(
        -Wall -Wextra
        -Wno-unused-parameter
        -Wno-missing-field-initializers
        -Wno-sign-compare
        -Wno-unused-function
    )

    set(EXTERNAL_WARNINGS
        -Wno-conversion
        -Wno-unused-parameter
        -Wno-missing-field-initializers
        -Wno-sign-compare
    )
endif()

# Include directories
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

# Android: the core exports the libretro API only (RETRO_API in libretro.h is visibility("default")). Set before the
# subdirectories so every target, vendored ones included, compiles with hidden visibility.
if(ANDROID)
    set(CMAKE_C_VISIBILITY_PRESET hidden)
    set(CMAKE_CXX_VISIBILITY_PRESET hidden)
    set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
endif()

# Subdirectories - Core emulator library dependencies
include(cmake/YmirDeps.cmake)

# Set Brimir core version variables
set(Brimir_VERSION_MAJOR 0)
set(Brimir_VERSION_MINOR 15)
set(Brimir_VERSION_PATCH 0)
set(Brimir_VERSION_PRERELEASE "")
set(Brimir_VERSION_BUILD "")
set(Brimir_VERSION "0.17.0")
set(Brimir_DEV_BUILD OFF)
# The core's developer log, printed to stdout (RetroArch's log does not capture it, and formatting it costs time: Albert Odyssey
# fell to 4 fps on thousands of logged invalid VDP1 commands per frame). Off by default; on in test builds, so
# test_dev_log (logging must never throw, issue #7) runs. Developers can pass -DBrimir_ENABLE_DEVLOG=ON.
# The default is computed once: an existing build directory keeps its cached value when BRIMIR_BUILD_TESTS changes, so
# pass -DBrimir_ENABLE_DEVLOG=ON|OFF explicitly when reusing one (tools/android/build.sh does).
option(Brimir_ENABLE_DEVLOG "Print the core's developer log to stdout" ${BRIMIR_BUILD_TESTS})
set(Brimir_ENABLE_DEV_ASSERTIONS OFF)

# Add core emulator library
add_subdirectory(src/core)

# Suppress warnings for core and vendor libraries
if(TARGET brimir-core)
    target_compile_options(brimir-core PRIVATE ${EXTERNAL_WARNINGS})
endif()
if(TARGET xxhash)
    # xxHash creates 'xxhash' target (lowercase)
    target_compile_options(xxhash PRIVATE ${EXTERNAL_WARNINGS})
endif()
if(TARGET lz4_static)
    # lz4 creates 'lz4_static' target
    target_compile_options(lz4_static PRIVATE ${EXTERNAL_WARNINGS})
endif()
if(TARGET chdr-static)
    target_compile_options(chdr-static PRIVATE ${EXTERNAL_WARNINGS})
endif()

# SH-2 JIT x64 native backend (design/sh2-jit-m2.md): asmjit, only when targeting x86-64.
set(BRIMIR_JIT_X64_EFFECTIVE OFF)
if(BRIMIR_JIT_X64
   AND CMAKE_SIZEOF_VOID_P EQUAL 8
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|x64)$"
   AND NOT "arm64" IN_LIST CMAKE_OSX_ARCHITECTURES)
    set(BRIMIR_JIT_X64_EFFECTIVE ON)
endif()
if(BRIMIR_JIT_X64_EFFECTIVE)
    set(ASMJIT_STATIC ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_AARCH64 ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_FOREIGN ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_INSTALL ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_UJIT ON CACHE BOOL "" FORCE)
    add_subdirectory(vendor/asmjit EXCLUDE_FROM_ALL)
    target_compile_options(asmjit PRIVATE ${EXTERNAL_WARNINGS})
endif()

# Lean ARM64 SH-2 JIT (core option brimir_sh2_jit, off by default)
set(BRIMIR_JIT_A64_EFFECTIVE OFF)
if(BRIMIR_JIT_A64
   AND CMAKE_SYSTEM_NAME MATCHES "^(Android|Linux)$"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(BRIMIR_JIT_A64_EFFECTIVE ON)
    set(ASMJIT_STATIC ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_X86 ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_INSTALL ON CACHE BOOL "" FORCE)
    set(ASMJIT_NO_UJIT ON CACHE BOOL "" FORCE)
    add_subdirectory(vendor/asmjit EXCLUDE_FROM_ALL)
    target_compile_options(asmjit PRIVATE ${EXTERNAL_WARNINGS})
endif()

# SH-2 JIT library (design/sh2-jit.md)
add_subdirectory(src/jit)

# Vulkan-free front half of the VDP2 GPU renderer (brimir-vdp2-front), built with or without BRIMIR_VULKAN.
add_subdirectory(src/gpu/vdp2)

# Vulkan-free front half of the VDP1 GPU renderer (brimir-vdp1-front), built with or without BRIMIR_VULKAN.
add_subdirectory(src/gpu/vdp1)

# Vulkan-free shared layer of the GPU renderers (brimir-gpu-common), built with or without BRIMIR_VULKAN.
add_subdirectory(src/gpu/common)

# Vulkan GPU renderer library (brimir-gpu); consumers get BRIMIR_VULKAN=1 through it.
if(BRIMIR_VULKAN)
    add_subdirectory(src/gpu)
endif()

# OpenGL renderer library (brimir-gl); consumers get BRIMIR_OPENGL=1 through it.
if(BRIMIR_OPENGL)
    add_subdirectory(src/gpu/gl)
endif()

# Bridge layer - adapts core to libretro
add_subdirectory(src/bridge)

# Libretro API implementation
add_subdirectory(src/libretro)

# Tools (benchmarking, testing utilities)
add_subdirectory(tools)

# Main libretro core library
add_library(brimir_libretro SHARED
    $<TARGET_OBJECTS:brimir_bridge>
    $<TARGET_OBJECTS:brimir_libretro_api>
)

# Link with Brimir core
target_link_libraries(brimir_libretro PRIVATE brimir-jit brimir::brimir-core)
# The bridge's objects read .7z files (ST-V ROM sets)
target_link_libraries(brimir_libretro PRIVATE lzma-7z)
if(BRIMIR_VULKAN)
    target_link_libraries(brimir_libretro PRIVATE brimir-gpu)
endif()
# The bridge's objects create the OpenGL VDP renderer (CoreWrapper::InstallGlRenderer); brimir-gl links no GL library.
if(BRIMIR_OPENGL)
    target_link_libraries(brimir_libretro PRIVATE brimir-gl)
endif()

# Platform-specific link dependencies
# The libretro API's symbols (retro_*), the only ones the Android, Linux and macOS cores export
set(brimir_exports ${CMAKE_CURRENT_SOURCE_DIR}/src/libretro/libretro_exports.map)
if(ANDROID)
    # Bionic has the pthread functions in libc (the NDK ships no libpthread).
    target_link_libraries(brimir_libretro PRIVATE dl)
elseif(UNIX)
    target_link_libraries(brimir_libretro PRIVATE pthread dl)
    if(APPLE)
        # The libretro API is the only export, as on Linux and Android
        target_link_options(brimir_libretro PRIVATE "LINKER:-exported_symbol,_retro_*")
    else()
        # Linux: the libretro API is the only export (as on Android: a vendored library's symbols, zlib's say, would
        # otherwise bind to the frontend's copy), and the C++ and GCC runtimes are linked in, so the core needs only
        # the glibc of the system it was built on, not the libstdc++ of its compiler (libretro's buildbot builds Linux
        # cores with a newer GCC on an older distribution).
        set_property(TARGET brimir_libretro APPEND PROPERTY LINK_DEPENDS ${brimir_exports})
        target_link_options(brimir_libretro PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-undefined
                            -Wl,--exclude-libs,ALL -Wl,--version-script=${brimir_exports})
    endif()
elseif(MINGW)
    # The C++ and GCC runtimes and winpthreads linked in: the core imports only Windows DLLs (libretro's buildbot builds
    # Windows cores with MinGW; a MinGW toolchain may default to its runtime DLLs).
    target_link_options(brimir_libretro PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Set output name
if(ANDROID)
    # RetroArch for Android names its cores <name>_libretro_android.so. Segments aligned for 16 KB page devices. No
    # symbol of the static libraries (vendored, C++ runtime) is re-exported; the version script also hides what hidden
    # visibility cannot (libc++ marks its templates' typeinfo default, e.g. std::function's).
    set_target_properties(brimir_libretro PROPERTIES
        OUTPUT_NAME "brimir_libretro_android"
        SUFFIX ".so"
        PREFIX ""
        LINK_DEPENDS ${brimir_exports}
    )
    target_link_options(brimir_libretro PRIVATE -Wl,-z,max-page-size=16384 -Wl,--no-undefined -Wl,--exclude-libs,ALL
                        -Wl,--version-script=${brimir_exports})
elseif(WIN32)
    set_target_properties(brimir_libretro PROPERTIES
        OUTPUT_NAME "brimir_libretro"
        SUFFIX ".dll"
        PREFIX ""
    )
elseif(APPLE)
    # RetroArch for macOS lists cores by their .dylib extension
    set_target_properties(brimir_libretro PROPERTIES
        OUTPUT_NAME "brimir_libretro"
        SUFFIX ".dylib"
        PREFIX ""
    )
else()
    set_target_properties(brimir_libretro PROPERTIES
        OUTPUT_NAME "brimir_libretro"
        SUFFIX ".so"
        PREFIX ""
    )
endif()

# Tests
if(BRIMIR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    message(STATUS "Building with tests enabled")
else()
    message(STATUS "Building without tests (use -DBRIMIR_BUILD_TESTS=ON to enable)")
endif()

# Configure IPO after all consumers exist; never enable it globally for vendors.
set(brimir_ipo_targets)
if(BRIMIR_LTO OR Brimir_ENABLE_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error LANGUAGES CXX)
    if(ipo_supported)
        # Final consumers must also link IPO objects (notably MSVC /GL objects).
        list(APPEND brimir_ipo_targets brimir_libretro brimir_tests)
        if(BRIMIR_LTO)
            list(APPEND brimir_ipo_targets brimir_bridge brimir_libretro_api brimir-gpu brimir-vdp2-front brimir-vdp1-front)
        endif()
        if(Brimir_ENABLE_IPO)
            list(APPEND brimir_ipo_targets brimir-core brimir-jit brimir_bench)
        endif()
    else()
        message(WARNING "IPO/LTO requested but not supported: ${ipo_error}")
    endif()
endif()

foreach(target IN ITEMS brimir-core brimir-jit brimir-gpu brimir-vdp2-front brimir-vdp1-front brimir_bridge brimir_libretro_api brimir_libretro brimir_tests brimir_bench brimir_vkhost)
    if(TARGET ${target})
        set(enable_ipo FALSE)
        if(target IN_LIST brimir_ipo_targets)
            set(enable_ipo TRUE)
        endif()
        set_target_properties(${target} PROPERTIES
            INTERPROCEDURAL_OPTIMIZATION FALSE
            INTERPROCEDURAL_OPTIMIZATION_DEBUG FALSE
            INTERPROCEDURAL_OPTIMIZATION_RELEASE ${enable_ipo}
            INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ${enable_ipo}
            INTERPROCEDURAL_OPTIMIZATION_MINSIZEREL ${enable_ipo}
        )
    endif()
endforeach()

# MSVC: link maps of the core and the bench (bin/<name>.map) for tests/code_layout_check.cmake, which checks that the
# emulator's code is at the start of .text (src/core/CMakeLists.txt, BRIMIR_CORE_CODE_SECTION). /MAP leaves the image
# unchanged.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_link_options(brimir_libretro PRIVATE /MAP)
    target_link_options(brimir_bench PRIVATE /MAP)
endif()

# Installation
install(TARGETS brimir_libretro
    RUNTIME DESTINATION bin
)

install(FILES resources/info/brimir_libretro.info
    DESTINATION share/libretro/info
)

# Print configuration summary
message(STATUS "")
message(STATUS "Brimir Configuration:")
message(STATUS "  Version: ${PROJECT_VERSION}")
message(STATUS "  Platform: ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}")
message(STATUS "  Compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "  C++ Standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "  Build tests: ${BRIMIR_BUILD_TESTS}")
message(STATUS "  Static linking: ${BRIMIR_STATIC_LINK}")
message(STATUS "  LTO: ${BRIMIR_LTO}")
message(STATUS "  Core IPO: ${Brimir_ENABLE_IPO}")
message(STATUS "  AVX2: ${Brimir_AVX2}")
message(STATUS "  Extra inlining: ${Brimir_EXTRA_INLINING}")
message(STATUS "  Disable force inline: ${Brimir_DISABLE_FORCE_INLINE}")
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(STATUS "  Core code first in .text: ${BRIMIR_CORE_CODE_SECTION}")
endif()
message(STATUS "  SH-2 JIT x64 backend: ${BRIMIR_JIT_X64_EFFECTIVE}")
message(STATUS "  Vulkan GPU renderer: ${BRIMIR_VULKAN}")
message(STATUS "  OpenGL renderer: ${BRIMIR_OPENGL}")
message(STATUS "")
