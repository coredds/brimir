## Create the library target (STATIC for internal linking)
file(GLOB_RECURSE YMIR_HEADERS CONFIGURE_DEPENDS "include/ymir/*.hpp")
file(GLOB_RECURSE YMIR_SOURCES CONFIGURE_DEPENDS "src/ymir/*.cpp")

add_library(brimir-core STATIC
    ${YMIR_HEADERS}
    ${YMIR_SOURCES}

    src/vdp_profiling.cpp
    include/brimir/vdp_profiling.hpp

    src/util/cpu_features.cpp
    include/brimir/util/cpu_features.hpp
    include/brimir/util/benchmark.hpp
)
add_library(brimir::brimir-core ALIAS brimir-core)
set_target_properties(brimir-core PROPERTIES
                      VERSION ${Brimir_core_VERSION}
                      SOVERSION ${Brimir_core_VERSION_MAJOR})
target_include_directories(brimir-core
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    PRIVATE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
)
target_compile_features(brimir-core PUBLIC cxx_std_20)

## Add dependencies
target_link_libraries(brimir-core PUBLIC
    fmt::fmt
    mio
    concurrentqueue
    xxhash
    chdr-static
    lz4_static
    dr_libs
    stb
)
if (WIN32)
    target_link_libraries(brimir-core PUBLIC
        synchronization
    )
endif ()

# Build precompiled header
target_precompile_headers(brimir-core
    PUBLIC
        "$<$<COMPILE_LANGUAGE:CXX>:<algorithm$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<array$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<atomic$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<bit$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cassert$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<charconv$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cinttypes$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<climits$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cmath$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<concepts$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<condition_variable$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cstddef$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cstdint$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cstdlib$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<deque$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<filesystem$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<fstream$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<functional$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<initializer_list$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<iosfwd$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<iostream$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<iterator$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<limits$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<memory$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<mutex$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<new$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<numeric$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<optional$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<queue$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<set$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<span$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<sstream$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<string$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<thread$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<type_traits$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<unordered_map$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<unordered_set$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<utility$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<variant$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>"

        "$<$<COMPILE_LANGUAGE:CXX>:<fmt/format.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<fmt/std.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<fmt/xchar.h$<ANGLE-R>>"

        "$<$<COMPILE_LANGUAGE:CXX>:<mio/mmap.hpp$<ANGLE-R>>"
)

## Define version macros (Brimir + Ymir equivalents)
if (DEFINED Brimir_VERSION_PRERELEASE AND NOT Brimir_VERSION_PRERELEASE STREQUAL "")
    set(Brimir_VERSION "${Brimir_VERSION}-${Brimir_VERSION_PRERELEASE}")
endif ()
if (Brimir_DEV_BUILD)
    set(Brimir_VERSION "${Brimir_VERSION}-dev")
endif ()
if (DEFINED Brimir_VERSION_BUILD AND NOT Brimir_VERSION_BUILD STREQUAL "")
    set(Brimir_VERSION "${Brimir_VERSION}+${Brimir_VERSION_BUILD}")
endif ()
message(STATUS "Brimir core version string: ${Brimir_VERSION}")

# Brimir version macros (used by Brimir-specific code)
target_compile_definitions(brimir-core PUBLIC BRIMIR_VERSION="${Brimir_VERSION}")
target_compile_definitions(brimir-core PUBLIC BRIMIR_VERSION_MAJOR=${Brimir_VERSION_MAJOR})
target_compile_definitions(brimir-core PUBLIC BRIMIR_VERSION_MINOR=${Brimir_VERSION_MINOR})
target_compile_definitions(brimir-core PUBLIC BRIMIR_VERSION_PATCH=${Brimir_VERSION_PATCH})
target_compile_definitions(brimir-core PUBLIC BRIMIR_VERSION_PRERELEASE="${Brimir_VERSION_PRERELEASE}")
target_compile_definitions(brimir-core PUBLIC BRIMIR_VERSION_BUILD="${Brimir_VERSION_BUILD}")
if (DEFINED Brimir_BUILD_TIMESTAMP AND NOT Brimir_BUILD_TIMESTAMP STREQUAL "")
    target_compile_definitions(brimir-core PUBLIC BRIMIR_BUILD_TIMESTAMP="${Brimir_BUILD_TIMESTAMP}")
endif ()

# Ymir version macros (used by Ymir hardware layer)
target_compile_definitions(brimir-core PUBLIC Ymir_VERSION="${Brimir_VERSION}")
target_compile_definitions(brimir-core PUBLIC Ymir_VERSION_MAJOR=${Brimir_VERSION_MAJOR})
target_compile_definitions(brimir-core PUBLIC Ymir_VERSION_MINOR=${Brimir_VERSION_MINOR})
target_compile_definitions(brimir-core PUBLIC Ymir_VERSION_PATCH=${Brimir_VERSION_PATCH})
target_compile_definitions(brimir-core PUBLIC Ymir_VERSION_PRERELEASE="${Brimir_VERSION_PRERELEASE}")
target_compile_definitions(brimir-core PUBLIC Ymir_VERSION_BUILD="${Brimir_VERSION_BUILD}")
if (DEFINED Brimir_BUILD_TIMESTAMP AND NOT Brimir_BUILD_TIMESTAMP STREQUAL "")
    target_compile_definitions(brimir-core PUBLIC Ymir_BUILD_TIMESTAMP="${Brimir_BUILD_TIMESTAMP}")
endif ()

## Define additional macros (Brimir + Ymir equivalents)
target_compile_definitions(brimir-core PUBLIC "BRIMIR_ENABLE_DEVLOG=$<BOOL:${Brimir_ENABLE_DEVLOG}>")
target_compile_definitions(brimir-core PUBLIC "BRIMIR_DEV_ASSERTIONS=$<BOOL:${Brimir_ENABLE_DEV_ASSERTIONS}>")
target_compile_definitions(brimir-core PUBLIC "BRIMIR_DEV_BUILD=$<BOOL:${Brimir_DEV_BUILD}>")
target_compile_definitions(brimir-core PUBLIC "BRIMIR_EXTRA_INLINING=$<BOOL:${Brimir_EXTRA_INLINING}>")
# Brimir: VDP1 probe counters for brimir_vkhost --probe (ymir/hw/vdp/renderer/vdp1_probe.hpp)
target_compile_definitions(brimir-core PUBLIC "BRIMIR_VDP1_PROBE=$<BOOL:${BRIMIR_VDP1_PROBE}>")

target_compile_definitions(brimir-core PUBLIC "Ymir_ENABLE_DEVLOG=$<BOOL:${Brimir_ENABLE_DEVLOG}>")
target_compile_definitions(brimir-core PUBLIC "Ymir_DEV_ASSERTIONS=$<BOOL:${Brimir_ENABLE_DEV_ASSERTIONS}>")
target_compile_definitions(brimir-core PUBLIC "Ymir_DEV_BUILD=$<BOOL:${Brimir_DEV_BUILD}>")
target_compile_definitions(brimir-core PUBLIC "Ymir_EXTRA_INLINING=$<BOOL:${Brimir_EXTRA_INLINING}>")
# Brimir: inline.hpp tests `defined(Ymir_DISABLE_FORCE_INLINE)`, so define it only when the option is ON (defining it as
# 0 turned FORCE_INLINE, NO_INLINE and FLATTEN off in every build; BRIMIR_FORK.md, performance)
if (Brimir_DISABLE_FORCE_INLINE)
    target_compile_definitions(brimir-core PUBLIC Ymir_DISABLE_FORCE_INLINE)
endif ()
target_compile_definitions(brimir-core PUBLIC "TOML_EXCEPTIONS=0")

## Generate the export header for Ymir
include(GenerateExportHeader)
generate_export_header(brimir-core EXPORT_FILE_NAME include/ymir/export.h)
target_compile_definitions(brimir-core PUBLIC "$<$<NOT:$<BOOL:${BUILD_SHARED_LIBS}>>:Brimir_core_STATIC_DEFINE>")
target_include_directories(brimir-core PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>")

## Apply performance options
if (Brimir_AVX2)
    target_compile_definitions(brimir-core PUBLIC ${PROJECT_NAME}_AVX2=1)
    target_compile_definitions(brimir-core PUBLIC Ymir_AVX2=1)
    if (MSVC)
        target_compile_options(brimir-core PUBLIC "/arch:AVX2")
    else ()
        target_compile_options(brimir-core PUBLIC "-mavx2")
        target_compile_options(brimir-core PUBLIC "-mfma")
        target_compile_options(brimir-core PUBLIC "-mpopcnt")
        target_compile_options(brimir-core PUBLIC "-mlzcnt")
        target_compile_options(brimir-core PUBLIC "-mbmi")
        target_compile_options(brimir-core PUBLIC "-mbmi2")
    endif ()
endif ()

## ARM-specific compiler options
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    target_compile_options(brimir-core PRIVATE -Wno-error=attributes)
endif()

## MSVC: the core's and the GPU libraries' code at the start of .text (tools/perf/README.md, "Code layout")
# The linker sorts the .text$<x> sections by <x>: .text$a0, .text$a1, .text$b0 and .text$b1 come ahead of .text$di
# (static initializers) and .text$mn (all other code). So the emulator starts at the beginning of .text whatever the
# frontend, other renderers and the C++ runtime add ahead of it; before, the same machine code ran 1-2.7 % faster or
# slower with that code's size. The core's hot sources go first (.text$a0), the rest of the core next (.text$a1), then
# the GPU code a Vulkan frame runs: the VDP front ends and brimir-gpu-common (.text$b0), brimir-gpu (.text$b1). MSVC
# only: clang-cl, GCC and Clang keep their layout. tests/code_layout_check.cmake checks the result in the link maps.
option(BRIMIR_CORE_CODE_SECTION "MSVC: put the core's and the GPU libraries' code first in .text (tools/perf/README.md)"
       ON)
# Every unit of <target> in the section of code_seg/<header>, a #pragma code_seg forced into each one (PRIVATE)
function (brimir_code_section target header)
    if (BRIMIR_CORE_CODE_SECTION AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE "/FI${CMAKE_CURRENT_FUNCTION_LIST_DIR}/code_seg/${header}")
    endif ()
endfunction ()
if (BRIMIR_CORE_CODE_SECTION AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # Every unit, the precompiled header's included: .text$a1. The pragma is part of the PCH (cmake_pch.cxx gets this
    # /FI too), and with /Yu the compiler skips what comes before the PCH, so a per-source /FI would be dropped without
    # a warning. PRIVATE: the targets that build their own PCH from brimir-core's header list do not get it.
    brimir_code_section(brimir-core rest.h)
    # The per-frame code: SH-2 interpreter, scheduler (Saturn::Run), bus handlers, SCU, VDP1/VDP2 and the software
    # renderer, SCSP, 68000 interpreter (the linker orders them within .text$a0). Each is compiled through a generated
    # unit that switches to .text$a0 behind the PCH and includes the source (which stays in the target for IDEs, not
    # compiled itself).
    set(brimir_core_hot_sources
        src/ymir/hw/sh2/sh2.cpp
        src/ymir/sys/saturn.cpp
        src/ymir/sys/memory.cpp
        src/ymir/hw/scu/scu.cpp
        src/ymir/hw/scu/scu_dsp.cpp
        src/ymir/hw/vdp/vdp.cpp
        src/ymir/hw/vdp/renderer/vdp_renderer_sw.cpp
        src/ymir/hw/scsp/scsp.cpp
        src/ymir/hw/scsp/scsp_slot.cpp
        src/ymir/hw/scsp/scsp_dsp.cpp
        src/ymir/hw/m68k/m68k.cpp
    )
    foreach (src IN LISTS brimir_core_hot_sources)
        set(src_abs "${CMAKE_CURRENT_SOURCE_DIR}/${src}")
        if (NOT src_abs IN_LIST YMIR_SOURCES)
            message(FATAL_ERROR "brimir_core_hot_sources: ${src} is not a source of brimir-core")
        endif ()
        get_filename_component(src_name "${src}" NAME)
        set(hot_unit "${CMAKE_CURRENT_BINARY_DIR}/code_seg_hot/${src_name}")
        file(CONFIGURE OUTPUT "${hot_unit}" CONTENT
             "// Generated by src/core/CMakeLists.txt (BRIMIR_CORE_CODE_SECTION): ${src} in .text$a0\n#include \"${CMAKE_CURRENT_SOURCE_DIR}/code_seg/hot.h\"\n#include \"${src_abs}\"\n")
        set_source_files_properties("${src_abs}" PROPERTIES HEADER_FILE_ONLY ON)
        target_sources(brimir-core PRIVATE "${hot_unit}")
    endforeach ()
endif ()

if (MSVC)
    vs_set_filters(TARGET brimir-core)
    set_target_properties(brimir-core PROPERTIES FOLDER "Brimir")
endif ()
