# Brimir Tests

# Use Catch2 amalgamated version (single-header)
# Downloaded from https://github.com/catchorg/Catch2/releases
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# Test executable
add_executable(brimir_tests
    catch_amalgamated.cpp
    main.cpp
    # Options metadata (compiled directly from libretro layer)
    ../src/libretro/options.cpp
    unit/test_options.cpp
    # One hardware context owner per process (run-ahead second instance)
    ../src/libretro/hw_context_owner.cpp
    unit/test_hw_context_owner.cpp
    # The device report line (renderer, GPU, Vulkan version, threads, fallback)
    ../src/libretro/device_report.cpp
    unit/test_device_report.cpp
    # Basic smoke tests
    unit/test_basic.cpp
    unit/test_bitmask_enum.cpp
    # devlog must never throw (issue #7: crash on Close Content in GUI frontends)
    unit/test_dev_log.cpp
    unit/test_cdblock_hle.cpp
    unit/test_cd_drive_lle.cpp
    unit/test_game_db.cpp
    # Ymir hardware-layer backport regressions (SMPC, VDP1, VDP2)
    unit/test_hw_backports.cpp
    # MC68EC000 sound CPU instructions
    unit/test_m68k.cpp
    # VDP1 line stepper: clip termination and explicit wrapping
    unit/test_vdp1_line_stepper.cpp
    # Threaded VDP1: the render thread sees the emulator thread's writes in order (matches unthreaded)
    unit/test_vdp1_threaded_events.cpp
    # VDP1 commands, erases and CPU framebuffer writes use TVMD as issued (threaded VDP1/VDP2 match unthreaded)
    unit/test_vdp1_tvmd_issue.cpp
    unit/test_dirty_bitmap.cpp
    # VDP color calculation tests
    unit/test_vdp_color_calc.cpp
    unit/test_vdp_composite.cpp
    unit/test_vdp_savestate.cpp
    unit/test_vdp_uninit_state.cpp
    unit/test_vdp_external_renderer.cpp
    # Core wrapper tests (audio volume, rotation, overscan crop)
    unit/test_core_wrapper.cpp
    # brimir_bios = auto: the BIOS of the disc's region
    unit/test_bios_select.cpp
    unit/test_savestate_fidelity.cpp
    unit/test_profiler.cpp
    # Beetle-compatible work RAM view (RETRO_MEMORY_SYSTEM_RAM, memory map)
    unit/test_ram_view.cpp
    # Action Replay cheats (retro_cheat_set); [.cheat-db] sweeps RetroArch's Saturn .cht files in $BRIMIR_CHT_DIR
    unit/test_cheat_engine.cpp
    # Cheats and widescreen hacks wait until the BIOS has started the game
    unit/test_game_start_gate.cpp
    # Widescreen hacks: the table and the guarded applier
    unit/test_widescreen.cpp
    unit/test_widescreen_core.cpp
    # Controller peripherals: libretro input mappings, device changes, peripheral state in save states
    unit/test_peripheral_input.cpp
    # Audio ring buffer tests
    unit/test_audio_ring_buffer.cpp
    # Media loader tests (CUE/CCD compressed audio, sparse tracks, sector alignment)
    unit/test_media_loader.cpp
    unit/test_media_preload.cpp
    unit/test_media_readahead.cpp
    # SRAM persistence tests
    unit/test_sram_persistence.cpp
    # Saturn hardware state via GetSaturn() (memory, CD tray, config/savestate round trips)
    unit/test_memory_components.cpp
    unit/test_cd_operations.cpp
    unit/test_system_integration.cpp
    # BIOS tests (integration cases SKIP when no real BIOS is in tests/fixtures/)
    unit/test_bios.cpp
    unit/test_bios_integration.cpp
    # SH-2 JIT (isolated SH-2 rig and differential tests)
    unit/sh2_test_rig.cpp
    unit/test_sh2_jit_iface.cpp
    unit/test_jit_ir.cpp
    unit/test_jit_ir_opt.cpp
    unit/test_jit_backend.cpp
    unit/test_jit_helpers.cpp
    unit/test_jit_diff.cpp
    unit/jit_opcode_specs.cpp
    unit/test_jit_opcodes.cpp
    unit/test_jit_executor.cpp
    unit/test_sh2_state_diff.cpp
    # SH-2 interpreter cycle-exact digests (timers, interrupts, DMAC, fetch across pages/remaps) for the speed-ups
    unit/test_sh2_exact.cpp
    unit/test_scsp_thread.cpp
    # The vertex tracker (VDP1 vertex fractions the games round away): what it recovers, and that it changes nothing
    unit/test_vertex_tracker.cpp
    # util::Event::SpinWait (threaded deinterlacer hand-off)
    unit/test_event_spinwait.cpp
    unit/test_jit_integration.cpp
    unit/test_jit_lockstep.cpp
    unit/jit_test_backend.cpp
    unit/jit_random_ir.cpp
    unit/jit_fuzz_programs.cpp
    unit/test_jit_x64.cpp
    unit/test_jit_worker.cpp
    unit/test_jit_a64.cpp
    # VDP2 GPU parameter structs vs the reflected shader layouts, 32-bit rotation math ([vdp2] runs without Vulkan;
    # the [gpu] case is compiled with BRIMIR_VULKAN only)
    unit/test_gpu_vdp2_params.cpp
    # The GPU renderers' output size, crop guard, retry backoff and scale restore policies (brimir-gpu-common; runs
    # without Vulkan)
    unit/test_gpu_output_policy.cpp
    # The VDP1 CPU shadow and its readback bookkeeping (brimir-gpu-common; runs without Vulkan)
    unit/test_gpu_vdp1_shadow.cpp
    # The API-neutral VDP renderer through a fake back half (brimir-gpu-common; runs without Vulkan)
    unit/test_gpu_vdp_renderer_core.cpp
    # The VDP1 statistics lines of a GPU output's detach (brimir-gpu-common; runs without Vulkan)
    unit/test_vdp1_sync_summary.cpp
    # VDP2 shaders on the Vulkan 1.2 baseline: SPIR-V checks ([vdp2] runs without Vulkan) and pipeline creation
    # ([gpu], compiled with BRIMIR_VULKAN only)
    unit/test_gpu_vdp2_pipelines.cpp
    # VDP1 GPU structs, accessors and bindings vs the reflected layouts of the layout probe ([vdp1] runs without
    # Vulkan; the [gpu] case is compiled with BRIMIR_VULKAN only)
    unit/test_gpu_vdp1_params.cpp
    # VDP2 front half (parameter packing, CRAM cache, batching, frame records) through the CPU scene harness
    unit/vdp2_scene.cpp
    # CPU reference of the VDP2 sub-pixel rules at internal resolution N (the coordinate-bitmap scenes)
    unit/vdp2_subpixel_reference.cpp
    unit/test_vdp2_subpixel_reference.cpp
    unit/test_vdp2_front.cpp
    # The software renderer's NBG character-run fast path against its per-dot path (seeded random scenes)
    unit/test_vdp2_nbg_fastpath.cpp
    # ... and its sprite layer and compose fast paths against upstream's per-dot code
    unit/test_vdp2_sprite_compose_fastpath.cpp
    unit/test_vdp2_compose_simd.cpp
    # CPU reference of the GPU VDP1 back half (keyed fragments, per-word ordered resolve, erase, CPU writes) fed by the
    # VDP1 front half, against software
    unit/vdp1_raster_reference.cpp
    unit/vdp1_scenario.cpp
    unit/test_vdp1_raster_reference.cpp
    # CPU reference of the N x VDP1 rasteriser (GPU stage 3: rect / quad / replicate spans, N x resolve) on the same
    # op lists, against the native reference; plus the render mode for captured frames ([.][nx-render])
    unit/vdp1_nx_reference.cpp
    unit/test_vdp1_nx_reference.cpp
    unit/test_vdp1_nx_render.cpp
    # VDP1 crack fill: the rule and its cover map in that reference, and the front half's CrackFill ops
    unit/test_vdp1_crack_fill.cpp
    # VDP1 exact corners: the fractions beside the front half's commands, and the corners placed from them
    unit/test_vdp1_exact_corners.cpp
    # The front half's N x span generator (vdp1_nx_front.hpp) against the reference generator
    unit/test_vdp1_nx_front.cpp
    # The N x sub-batch path of a draw batch (vdp1_nx_path.hpp, header-only; runs without Vulkan)
    unit/test_vdp1_nx_path.cpp
    # VDP1 shaders on the Vulkan 1.2 baseline: SPIR-V checks ([vdp1] runs without Vulkan) and pipeline creation
    # ([gpu], compiled with BRIMIR_VULKAN only)
    unit/test_gpu_vdp1_pipelines.cpp
    # VDP1 front half (commands, spans, op stream, batching, VRAM uploads)
    unit/test_vdp1_front.cpp
    # brimir_vkhost's sample-point mapping and sharpness metric (tools/vkhost/sample_points.hpp, header-only)
    unit/test_vkhost_sample_points.cpp
    # brimir_vkhost --compare's child command lines and log facts (tools/vkhost/compare_child.hpp, header-only)
    unit/test_vkhost_compare_child.cpp
    # brimir_vkhost's hidden frames without GPU work (tools/vkhost/provider_common.hpp, header-only)
    unit/test_vkhost_hidden_work.cpp
    # brimir_vkhost --opengl's allocation faults and GL memory (tools/vkhost/gl_allocations.hpp, header-only)
    unit/test_vkhost_gl_allocations.cpp
    # brimir_bench's --audio-hash and --save-state-every hashes (tools/stream_hash.hpp, header-only)
    unit/test_bench_stream_hash.cpp
    # brimir_bench's compatibility sweep options (tools/bench_sweep.hpp, header-only)
    unit/test_bench_sweep.cpp
    # brimir_bench's --trace-msh2 and --trace-io (tools/bench_trace.hpp, header-only)
    unit/test_bench_trace.cpp
    # ST-V: zip reader (stored/deflated entries, case-insensitive base names), I/O board, 93C46 EEPROM, protection state
    unit/test_stv_zip.cpp
    # ST-V: 7z reader (archives made by 7-Zip, damaged and unsupported ones), the reader a file name gets
    unit/test_stv_7z.cpp
    unit/test_stv_io.cpp
    unit/test_stv_detect.cpp
    unit/test_stv_loader.cpp
    unit/test_stv_bios.cpp
    unit/test_stv_core_hooks.cpp
    unit/test_stv_load.cpp
    unit/test_stv_input.cpp
    unit/test_stv_sram.cpp
    unit/test_stv_state.cpp
    unit/test_stv_5838.cpp
    unit/test_stv_games.cpp
    unit/test_stv_rotation.cpp
    # stv_db_gen: the parser, hand table and emitter of the ST-V game table (tools/stv_db_gen)
    unit/test_stv_db_gen.cpp
    # The ST-V game database: the generated table against the pinned stv.cpp and the hand-written tested games
    unit/test_stv_game_db.cpp
)

target_link_libraries(brimir_tests PRIVATE
    brimir_bridge
    brimir-jit
    brimir-core
    brimir-vdp2-front
    brimir-vdp1-front
    brimir-gpu-common
    brimir_stv_db_gen_lib
    zlibstatic
    lzma # tests/unit/stv_test_7z.hpp writes archives
)
if(ANDROID)
    # Catch2 writes its debug output to the Android log (__android_log_write).
    target_link_libraries(brimir_tests PRIVATE log)
endif()

# Vulkan GPU renderer (src/gpu)
if(BRIMIR_VULKAN)
    target_sources(brimir_tests PRIVATE
        unit/test_gpu_build.cpp
        # Headless device, owning/non-owning VulkanDevice, vk_util helpers (SKIP without a Vulkan device)
        unit/test_gpu_device.cpp
        # Frame output pass (convert, overscan crop, rotation) against the software bridge
        unit/test_gpu_frame_output.cpp
        # The VDP2 scene harness on a Vulkan device (scene_gpu.hpp VulkanSceneGpu)
        unit/scene_gpu_vulkan.cpp
        # VDP1 passes (raster, bucket, scatter, resolve, erase, CPU writes) on the device against the CPU reference
        unit/test_gpu_vdp1_passes.cpp
        # N x VDP1 passes (raster_nx, bucket chain, resolve_nx, erase_nx, fb_write_nx, rebuild_nx) against the N x
        # reference at N = 2, 3, 4
        unit/test_gpu_vdp1_nx_passes.cpp
        # CoreWrapper with the Vulkan VDP renderer: install, revert, VDP1 threading, device frames (no device needed)
        unit/test_core_wrapper_vulkan.cpp
    )
    target_link_libraries(brimir_tests PRIVATE brimir-gpu)
endif()

# OpenGL renderer (src/gpu/gl)
if(BRIMIR_OPENGL)
    target_sources(brimir_tests PRIVATE
        # The GL function loader with a fake get_proc_address, and the current-context probe (no GL needed)
        unit/test_gl_functions.cpp
        # Headless GL 4.3 core contexts ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1), the version and
        # limit check
        unit/test_gl_context.cpp
        # The generated GL programs: every one compiles and links ([gl]); binding tables, push arrays and the derived
        # limits ([gl-loader])
        unit/test_gl_programs.cpp
        # The shared GL helpers: error flags, the end on the own context, allocations
        unit/test_gl_resources.cpp
        # GPU timestamps (--probe): spans read once available, without waiting; none when off
        unit/test_gl_timestamps.cpp
        # The frame output pass on GL against the software bridge and the N x reference
        unit/test_gl_frame_output.cpp
        # GlVDPRenderer and its VDP2 back half: the attach (1x, VDP1 in software), the textures, no GL call without a
        # current context or after an abandon
        unit/test_gl_vdp_renderer.cpp
        # Presentation: the frame output into a texture, the blit into a framebuffer, crosshairs, the neutral GL state
        unit/test_gl_present.cpp
        # The native VDP1 raster and resolve passes on GL against the CPU reference (the Vulkan pass suite's inputs)
        unit/test_gl_vdp1_passes.cpp
        # The N x VDP1 passes on GL against the N x reference (the Vulkan N x pass suite's hand-made scenes, resolve
        # sets and consistency passes)
        unit/test_gl_vdp1_nx_passes.cpp
        # The VDP1 back half's resources: programs, zeroed buffers, the block size check, out of memory, no GL call
        # without its context or after an abandon; the VDP2 sprite framebuffer as an external buffer
        unit/test_gl_vdp1_backend.cpp
        # The VDP2 scene harness on a headless GL context (scene_gpu.hpp GlSceneGpu)
        unit/scene_gpu_gl.cpp
        # CoreWrapper with the OpenGL VDP renderer: install, revert, VDP1 threading, device frames (no context needed)
        unit/test_core_wrapper_gl.cpp
        # The libretro OpenGL frame output with a fake frontend (compiled directly from the libretro layer, as the
        # options): the request, the modes, the frames drawn, hidden frames, context loss, the neutral GL state
        ../src/libretro/libretro_gl.cpp
        unit/test_libretro_gl.cpp
    )
    target_link_libraries(brimir_tests PRIVATE brimir-gl brimir-gl-headless)
    # The loader test reads the vendored header the function list must stay within (GL 4.3 core).
    target_compile_definitions(brimir_tests PRIVATE
        BRIMIR_GLCOREARB_H="${PROJECT_SOURCE_DIR}/vendor/OpenGL-Registry/api/GL/glcorearb.h")
    # The program test's list must name every generated GL program: a new shader fails its build until it does.
    file(GLOB brimir_gl_program_headers CONFIGURE_DEPENDS
         "${PROJECT_SOURCE_DIR}/src/gpu/shaders/generated_gl/*.glsl.h")
    list(LENGTH brimir_gl_program_headers brimir_gl_program_count)
    target_compile_definitions(brimir_tests PRIVATE BRIMIR_GL_PROGRAM_COUNT=${brimir_gl_program_count})
endif()

# The GPU VDP2 scenes with either GPU renderer: the GPU renderer (VDP2 back half, software VDP1) against the software
# renderer, scene by scene, on the API BRIMIR_SCENE_API selects (scene_gpu.hpp; the Vulkan-only scenes with Vulkan)
if(BRIMIR_VULKAN OR BRIMIR_OPENGL)
    target_sources(brimir_tests PRIVATE
        unit/scene_gpu.cpp
        unit/test_gpu_vdp2_scenes.cpp
        # The GPU renderer with VDP1 on the GPU against the software renderer: FBRAM and frames, scene by scene
        unit/test_gpu_vdp1_scenes.cpp
        # The VDP1 parity fuzzer: seeded random programs, FBRAM after every op, GPU against software
        unit/test_gpu_vdp1_fuzz.cpp
        # The VDP1 pass suites' expectations, comparisons and inputs (test_gpu_vdp1_passes.cpp, test_gl_vdp1_passes.cpp)
        unit/vdp1_pass_checks.cpp
        # The N x VDP1 pass suite's runner-independent part (test_gpu_vdp1_nx_passes.cpp, test_gl_vdp1_nx_passes.cpp)
        unit/vdp1_nx_pass_suite.cpp
    )
endif()

target_include_directories(brimir_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/libretro
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge
)

target_compile_definitions(brimir_tests PRIVATE BRIMIR_BUILD_TESTS)
# The VDP1 fuzzer's long-run log header names the source tree's commit (tests/unit/test_gpu_vdp1_fuzz.cpp): the one at
# configure time here (stale after later commits until the next configure), the one at run time from git when it can run.
execute_process(COMMAND git -C "${PROJECT_SOURCE_DIR}" describe --always --dirty --abbrev=12
                OUTPUT_VARIABLE brimir_git_describe OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT brimir_git_describe)
    set(brimir_git_describe "unknown")
endif()
target_compile_definitions(brimir_tests PRIVATE BRIMIR_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                BRIMIR_GIT_DESCRIBE="${brimir_git_describe}")

# Register with CTest (enable_testing() is called from the top-level CMakeLists).
# The amalgamated Catch2 build has no catch_discover_tests, so the whole suite
# runs as a single CTest entry. Run with: ctest --test-dir build --output-on-failure
add_test(NAME brimir_tests
    COMMAND brimir_tests
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)

# With the x64 backend built, the default entry runs the JIT tests on x64; this one keeps the
# IR backend (RunBlock) covered too.
if(BRIMIR_JIT_X64_EFFECTIVE)
    add_test(NAME brimir_tests_jit_ir
        COMMAND brimir_tests "[jit]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_jit_ir PROPERTIES ENVIRONMENT "BRIMIR_JIT_BACKEND=ir")
endif()

# The stage 1 GPU scenes (VDP2 on the GPU) again with VDP1 on the GPU (vdp2_scene.hpp BRIMIR_VDP1_MODE): both VDP1
# modes must keep them passing.
if(BRIMIR_VULKAN)
    add_test(NAME brimir_tests_gpu_vdp1
        COMMAND brimir_tests "[gpu][vdp2][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    # Every case in this entry is [gpu]: without a Vulkan device they all SKIP and Catch2 exits with 4. The entry counts
    # as skipped only when Catch2's summary says no case passed or failed ("test cases: N |   0 passed | N skipped"; a
    # failed column would come between), so a run with four failed assertions (also exit 4) still fails. A missing
    # device fails instead only where BRIMIR_REQUIRE_VULKAN=1 makes the cases FAIL (the CI lavapipe job sets it and runs
    # brimir_tests directly rather than this entry).
    set_tests_properties(brimir_tests_gpu_vdp1 PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=vulkan;BRIMIR_VDP1_MODE=gpu"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
    # ... and with VDP1 upscaling at 2x (GPU stage 3): VDP2 decodes the N x VDP1 surface, compared at the sample points.
    # Not in the CI lavapipe job (which runs brimir_tests directly): it costs several minutes there.
    add_test(NAME brimir_tests_gpu_vdp1_upscaled
        COMMAND brimir_tests "[gpu][vdp2][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_gpu_vdp1_upscaled PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=vulkan;BRIMIR_VDP1_MODE=gpu;BRIMIR_VDP1_UPSCALING=1;BRIMIR_VDP2_SCALE=2"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
endif()

# The GPU VDP2 scenes on OpenGL (scene_gpu.hpp GlSceneGpu: 1x-4x, VDP1 in software); the Vulkan-only ones SKIP. Without
# a GL 4.3 context every case SKIPs (exit 4), counted as skipped as above; BRIMIR_REQUIRE_GL=1 makes them FAIL instead.
if(BRIMIR_OPENGL)
    add_test(NAME brimir_tests_gl_vdp2_scenes
        COMMAND brimir_tests "[gpu][vdp2][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_gl_vdp2_scenes PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=gl"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
    # ... and every VDP2 and VDP1 scene with VDP1 on the GPU (the GL VDP1 back half, stage 3a; the N x ones, stage 4b),
    # against software's FBRAM and frames; the Vulkan-only cases SKIP. Counted as skipped without a context, as above.
    add_test(NAME brimir_tests_gl_vdp1
        COMMAND brimir_tests "[gpu][vdp2][scene],[gpu][vdp1][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_gl_vdp1 PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=gl;BRIMIR_VDP1_MODE=gpu"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
    # ... and the VDP1 fuzz on the GL VDP1 back half (seeded random programs, and VDP1 upscaling's N x surface against
    # the N x reference), without the hidden long and one-seed runs. Counted as skipped without a context, as above;
    # these cases SKIP before any assertion, and with no assertion Catch2 leaves the zero "passed" column out too
    # ("test cases: 6 | 6 skipped" and a line end: a failed column would follow).
    add_test(NAME brimir_tests_gl_vdp1_fuzz
        COMMAND brimir_tests "[gpu][vdp1][fuzz]~[.]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_gl_vdp1_fuzz PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=gl;BRIMIR_VDP1_MODE=gpu"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +(0 passed [|] +)?[0-9]+ skipped[\r\n]")
    # ... the same pipelined (no glFinish after each frame: a frame's work may still run when the next one is issued),
    # as evidence for the back halves' barriers across frames (the N x ones too: plan 4b decision 5).
    add_test(NAME brimir_tests_gl_vdp1_pipelined
        COMMAND brimir_tests "[gpu][vdp2][scene],[gpu][vdp1][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_gl_vdp1_pipelined PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=gl;BRIMIR_VDP1_MODE=gpu;BRIMIR_SCENE_PIPELINED=1"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
    # ... and every VDP2 scene at internal resolution 2x with VDP1 on the GPU, pipelined: VDP2 composes the native GPU
    # FBRAM at 2x, compared at the sample points. Not in the CI gl-llvmpipe job (which runs brimir_tests directly): it
    # costs several minutes there.
    add_test(NAME brimir_tests_gl_vdp2_scaled
        COMMAND brimir_tests "[gpu][vdp2][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(brimir_tests_gl_vdp2_scaled PROPERTIES
        ENVIRONMENT "BRIMIR_SCENE_API=gl;BRIMIR_VDP1_MODE=gpu;BRIMIR_VDP2_SCALE=2;BRIMIR_SCENE_PIPELINED=1"
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
    # ... and the same with VDP1 upscaling (plan 4b, as brimir_tests_gpu_vdp1_upscaled on Vulkan): VDP2 decodes the N x
    # VDP1 surface, compared at the sample points. Not in the CI gl-llvmpipe job either.
    add_test(NAME brimir_tests_gl_vdp1_upscaled
        COMMAND brimir_tests "[gpu][vdp2][scene]"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_property(TEST brimir_tests_gl_vdp1_upscaled PROPERTY ENVIRONMENT
        BRIMIR_SCENE_API=gl BRIMIR_VDP1_MODE=gpu BRIMIR_VDP1_UPSCALING=1 BRIMIR_VDP2_SCALE=2 BRIMIR_SCENE_PIPELINED=1)
    set_tests_properties(brimir_tests_gl_vdp1_upscaled PROPERTIES
        SKIP_REGULAR_EXPRESSION "test cases: +[0-9]+ [|] +0 passed [|] +[0-9]+ skipped")
endif()

# The generated ST-V game table is the generator's output for the vendored stv.cpp and the hand table (tools/stv_db_gen):
# fails, naming the target to run, when a change to either was not regenerated or the file was edited by hand.
if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME stv_db_generated_current
        COMMAND brimir_stv_db_gen
            --input ${PROJECT_SOURCE_DIR}/vendor/mame/stv.cpp
            --commit-file ${PROJECT_SOURCE_DIR}/vendor/mame/COMMIT
            --output ${PROJECT_SOURCE_DIR}/src/bridge/stv/stv_game_db_generated.cpp
            --check
    )
    # ... and --check fails (exit 1) on a hand-edited copy of the file (tests/stv_db_check_stale.cmake).
    add_test(NAME stv_db_check_stale
        COMMAND ${CMAKE_COMMAND}
            -DGEN=$<TARGET_FILE:brimir_stv_db_gen>
            -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/stv_db_check_stale
            -P ${CMAKE_CURRENT_SOURCE_DIR}/stv_db_check_stale.cmake
    )
    # CI builds named targets only (brimir_tests among them), not ALL: building the tests builds the tool the entry runs.
    add_dependencies(brimir_tests brimir_stv_db_gen)
endif()

# The libretro Vulkan context through brimir_vkhost (tests/vkhost_checks.cmake): BIOS menu frames, software vs
# Vulkan, refused context, driver reinit, run-ahead. Skipped without the US BIOS fixture or a Vulkan device. The host
# is also built for OpenGL alone (--opengl): this entry needs its Vulkan provider.
if(TARGET brimir_vkhost AND BRIMIR_VULKAN)
    add_test(NAME brimir_vkhost_vulkan
        COMMAND ${CMAKE_COMMAND}
            -DVKHOST=$<TARGET_FILE:brimir_vkhost>
            -DSTATE_DIFF=$<TARGET_FILE:brimir_state_diff>
            -DBIOS=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mpr-17933.bin
            -P ${CMAKE_CURRENT_SOURCE_DIR}/vkhost_checks.cmake
    )
    set_tests_properties(brimir_vkhost_vulkan PROPERTIES SKIP_REGULAR_EXPRESSION "VKHOST_CHECKS_SKIPPED")
endif()

# The libretro OpenGL context through brimir_vkhost --opengl (tests/gl_checks.cmake): BIOS menu frames, software vs
# OpenGL, refused context, an older context, driver reinit and context loss, hidden frames, run-ahead, states across
# renderers (Vulkan's too when built), internal resolution 2x-4x (live changes, allocation faults, fallbacks and
# restores). Skipped without the US BIOS fixture or a GL 4.3 core context; BRIMIR_REQUIRE_GL=1 makes a missing context
# fail.
if(TARGET brimir_vkhost AND BRIMIR_OPENGL)
    if(BRIMIR_VULKAN)
        set(gl_checks_vulkan ON)
    else()
        set(gl_checks_vulkan OFF)
    endif()
    add_test(NAME brimir_vkhost_opengl
        COMMAND ${CMAKE_COMMAND}
            -DVKHOST=$<TARGET_FILE:brimir_vkhost>
            -DSTATE_DIFF=$<TARGET_FILE:brimir_state_diff>
            -DBIOS=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mpr-17933.bin
            -DVULKAN=${gl_checks_vulkan}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/gl_checks.cmake
    )
    set_tests_properties(brimir_vkhost_opengl PROPERTIES SKIP_REGULAR_EXPRESSION "GL_CHECKS_SKIPPED")
endif()

# MSVC: the emulator's code (the core's, then the GPU libraries') at the start of .text in the core and the bench
# (src/core/CMakeLists.txt, BRIMIR_CORE_CODE_SECTION), read from their link maps (tests/code_layout_check.cmake). Fails
# when the option is OFF.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    if(BRIMIR_VULKAN)
        set(code_layout_vulkan ON)
    else()
        set(code_layout_vulkan OFF)
    endif()
    if(BRIMIR_OPENGL)
        set(code_layout_opengl ON)
    else()
        set(code_layout_opengl OFF)
    endif()
    add_test(NAME code_layout
        COMMAND ${CMAKE_COMMAND}
            -DCORE=$<TARGET_FILE:brimir_libretro>
            -DBENCH=$<TARGET_FILE:brimir_bench>
            -DVULKAN=${code_layout_vulkan}
            -DOPENGL=${code_layout_opengl}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/code_layout_check.cmake
    )
endif()

# Copy test fixtures if they exist
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/fixtures
         DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
endif()


