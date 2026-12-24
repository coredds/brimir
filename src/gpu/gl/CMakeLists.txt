# Brimir OpenGL renderer (docs/superpowers/specs/2026-12-11-opengl-renderer-design.md); added when BRIMIR_OPENGL is on.
# GL is loaded at runtime through the frontend's get_proc_address: never link a GL library (opengl32, libGL, libEGL) here.

add_library(brimir-gl STATIC
    gl_functions.cpp
    gl_context_probe.cpp
    gl_version.cpp
    gl_program.cpp
    gl_resources.cpp
    vdp2_gl_backend.cpp
    vdp1_gl_backend.cpp
    gl_vdp_renderer.cpp
    gl_frame_output.cpp
    gl_blit.cpp
    gl_state.cpp
    gl_timestamps.cpp
)

# Consumers include "gpu/gl/...", and through gl_functions.hpp the Khronos <GL/glcorearb.h>
# (vendor/OpenGL-Registry/BRIMIR_VENDOR.md; types and PFN typedefs only, no prototypes). include/: the crosshair
# rectangle type (<brimir/peripheral_input.hpp>, header only: brimir-gl links nothing of the bridge).
target_include_directories(brimir-gl PUBLIC ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/include)
target_include_directories(brimir-gl SYSTEM PUBLIC ${PROJECT_SOURCE_DIR}/vendor/OpenGL-Registry/api)
target_compile_features(brimir-gl PUBLIC cxx_std_20)
target_link_libraries(brimir-gl PUBLIC brimir-gpu-common)
target_compile_definitions(brimir-gl PUBLIC BRIMIR_OPENGL=1)

# Keep everything in brimir-gl out of the core's dynamic symbol table on ELF/Mach-O.
set_target_properties(brimir-gl PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# GlContextCurrent() asks the process's EGL and GLX through dlsym.
if(UNIX)
    target_link_libraries(brimir-gl PRIVATE ${CMAKE_DL_LIBS})
endif()

if(MSVC)
    set_target_properties(brimir-gl PROPERTIES FOLDER "Brimir")
endif()

# Headless GL 4.3 core contexts for tests and tools (decision 5), never linked into the core: a hidden window with WGL
# on Windows (links opengl32), EGL surfaceless on Linux (libEGL.so.1 loaded with dlopen). Not in ALL: it is built as a
# dependency of what links it (brimir_tests, tools).
add_library(brimir-gl-headless STATIC EXCLUDE_FROM_ALL
    headless_gl_context.cpp
)
target_link_libraries(brimir-gl-headless PUBLIC brimir-gl)
if(WIN32)
    target_link_libraries(brimir-gl-headless PRIVATE opengl32 user32 gdi32)
elseif(UNIX)
    target_link_libraries(brimir-gl-headless PRIVATE ${CMAKE_DL_LIBS})
endif()
if(MSVC)
    set_target_properties(brimir-gl-headless PROPERTIES FOLDER "Brimir")
endif()
