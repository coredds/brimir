# Bridge layer - adapts Ymir emulator to libretro API

add_library(brimir_bridge OBJECT
    bios_select.cpp
    cheat_engine.cpp
    game_start_gate.cpp
    widescreen.cpp
    core_wrapper.cpp
    lockstep.cpp
    peripheral_input.cpp
    ram_view.cpp
    savestate_codec.cpp
    stv/stv_315_5838.cpp
    stv/stv_315_5881.cpp
    stv/stv_bios.cpp
    stv/stv_7z.cpp
    stv/stv_archive.cpp
    stv/stv_cartridge.cpp
    stv/stv_detect.cpp
    stv/stv_game_db.cpp
    stv/stv_game_db_generated.cpp
    stv/stv_input.cpp
    stv/stv_io.cpp
    stv/stv_loader.cpp
    stv/stv_rom_source.cpp
    stv/stv_state.cpp
    stv/stv_system.cpp
    stv/stv_zip.cpp
)

# src/bridge itself: include/brimir/core_wrapper.hpp includes <stv/stv_detect.hpp>
target_include_directories(brimir_bridge PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(brimir_bridge PUBLIC cxx_std_20)

# Link with Brimir core and the SH-2 JIT (PUBLIC so consumers of the object
# library, such as tests and tools, link the JIT too)
target_link_libraries(brimir_bridge PUBLIC brimir-jit brimir::brimir-core)

# ST-V ROM sets are read from zip files (stv/stv_zip.cpp; zlibstatic is the zlib that libchdr builds) and 7z files
# (stv/stv_7z.cpp).
target_link_libraries(brimir_bridge PRIVATE zlibstatic lzma-7z)

# CoreWrapper installs a GPU VDP renderer through the API-neutral core type (brimir-gpu-common, which defines
# BRIMIR_GPU_RENDERER when either API is built); its InstallVulkanRenderer and InstallGlRenderer create the API's
# renderer, so the bridge also links the API libraries: brimir-gpu (defines BRIMIR_VULKAN) and brimir-gl (defines
# BRIMIR_OPENGL; links no GL library).
target_link_libraries(brimir_bridge PUBLIC brimir-gpu-common)
if(BRIMIR_VULKAN)
    target_link_libraries(brimir_bridge PUBLIC brimir-gpu)
endif()
if(BRIMIR_OPENGL)
    target_link_libraries(brimir_bridge PUBLIC brimir-gl)
endif()