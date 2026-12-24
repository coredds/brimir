# Headless frame benchmark: runs real content without a frontend and reports
# host ms/frame and the SH-2 share of emulation time. See tools/README.md.
add_executable(brimir_bench brimir_bench.cpp)

target_link_libraries(brimir_bench PRIVATE brimir_bridge brimir::brimir-core)

target_compile_features(brimir_bench PRIVATE cxx_std_20)
# Instruction and I/O traces (tools/bench_trace.hpp): test and diagnostic builds only
if(BRIMIR_TRACE OR BRIMIR_BUILD_TESTS)
    target_compile_definitions(brimir_bench PRIVATE BRIMIR_BENCH_TRACE)
endif()

# Field-level diff of the VDP renderer section of two save states, with the allowlist of fields the renderers may save
# differently (tools/state_diff.cpp; used by tests/vkhost_checks.cmake).
add_executable(brimir_state_diff state_diff.cpp)
target_link_libraries(brimir_state_diff PRIVATE brimir_bridge brimir::brimir-core)
target_compile_features(brimir_state_diff PRIVATE cxx_std_20)

# ST-V game table generator: parses MAME's stv.cpp (vendor/mame) into src/bridge/stv's generated game list.
add_subdirectory(stv_db_gen)

# Headless libretro host: loads brimir_libretro dynamically and records its frames (tools/README.md). Built with
# BRIMIR_VULKAN or BRIMIR_OPENGL because its context providers (hardware frames: --vulkan, --opengl) live here; each
# provider is built with its option (BRIMIR_VULKAN / BRIMIR_OPENGL reach the sources through brimir-gpu / brimir-gl).
if(BRIMIR_VULKAN OR BRIMIR_OPENGL)
    add_executable(brimir_vkhost
        vkhost/main.cpp
        vkhost/compare.cpp
        vkhost/host.cpp
        vkhost/run_core.cpp
    )
    target_include_directories(brimir_vkhost PRIVATE ${PROJECT_SOURCE_DIR}/include)
    target_compile_features(brimir_vkhost PRIVATE cxx_std_20)
    if(BRIMIR_VULKAN)
        # Its own headless device (volkInitialize) for the Vulkan context it hands the core.
        target_sources(brimir_vkhost PRIVATE vkhost/vulkan_provider.cpp)
        target_link_libraries(brimir_vkhost PRIVATE brimir-gpu)
    endif()
    if(BRIMIR_OPENGL)
        # Its own headless GL 4.3 core context (links opengl32 / loads libEGL) for the OpenGL context it hands the
        # core; the core itself links no GL library.
        target_sources(brimir_vkhost PRIVATE vkhost/gl_provider.cpp)
        target_link_libraries(brimir_vkhost PRIVATE brimir-gl-headless)
    endif()
    if(UNIX)
        target_link_libraries(brimir_vkhost PRIVATE ${CMAKE_DL_LIBS})
    endif()
    # The core is loaded at runtime, not linked: build it alongside.
    add_dependencies(brimir_vkhost brimir_libretro)
    # --compare-state runs brimir_state_diff from the same directory.
    add_dependencies(brimir_vkhost brimir_state_diff)
endif()
