# brimir_vkhost checks of the libretro OpenGL context (ctest entry brimir_vkhost_opengl, tests/CMakeLists.txt).
#
#   cmake -DVKHOST=<brimir_vkhost> -DSTATE_DIFF=<brimir_state_diff> -DBIOS=<US BIOS image> [-DVULKAN=ON]
#         [-DSTAND_IN=ON] -P tests/gl_checks.cmake
#
# Runs the BIOS menu (no content) through the core loaded as a libretro core on the host's OpenGL provider (--opengl: a
# GL 4.3 core debug context of its own, its framebuffer as the frontend's) and compares the frame hashes with the
# software path in the design's frontend situations: refused context, another video driver, an older context (draw-only
# frame output, no usable context), driver reinits and context loss, hidden frames, run-ahead, rollback, state round
# trips (and a save refused with no context or another context current in retro_serialize) and states loaded across
# renderers (Vulkan's too with -DVULKAN=ON and a Vulkan device, which also compares the frames with the Vulkan
# renderer's: --compare opengl-vulkan), and internal resolution 2x-4x (plan 4a: the mirrors of vkhost_checks.cmake's
# internal resolution checks: live changes, allocation faults, fallbacks and restores), and VDP1 upscaling (plan 4b: the
# mirrors of vkhost_checks.cmake's VDP1 upscaling checks, and --probe's GPU times from GL timestamps, gl_probe). The
# OpenGL VDP renderer runs VDP1 on the GPU (plan 3b; one run keeps VDP1 in software, --software-vdp1), and its
# statistics lines give the sync submits and the N x work of each run. Every OpenGL run must end with the host's GL
# counters at 0 (debug-output errors, GL calls outside retro_run and the context callbacks, draws into and binds of the
# frontend's framebuffer in hidden frames, unwrapped functions, GL 4.x calls under an older fake version).
# STAND_IN=ON (CI's gl-llvmpipe-host): BIOS is tests/stub_ipl.py's stand-in, which draws no VDP1, so the counts only
# the menu's VDP1 drawing makes (the VDP1 N x passes of hidden frames) are not required; everything else is.
# Prints GL_CHECKS_SKIPPED (ctest reports the test as skipped) when the BIOS or a GL 4.3 core context is missing (the
# host exits 4); with BRIMIR_REQUIRE_GL=1 a missing context fails instead.

cmake_minimum_required(VERSION 3.28)

if(NOT DEFINED STAND_IN)
    set(STAND_IN OFF)
endif()

if(NOT VKHOST OR NOT EXISTS "${VKHOST}")
    message(FATAL_ERROR "VKHOST (brimir_vkhost) not found: ${VKHOST}")
endif()
if(NOT STATE_DIFF OR NOT EXISTS "${STATE_DIFF}")
    message(FATAL_ERROR "STATE_DIFF (brimir_state_diff) not found: ${STATE_DIFF}")
endif()
if(NOT BIOS OR NOT EXISTS "${BIOS}")
    message("GL_CHECKS_SKIPPED: no BIOS image (${BIOS}); see tests/fixtures/README.md")
    return()
endif()

set(common_args --bios "${BIOS}" --warmup 60 --frames 300 --hash)

# Save states written and loaded by the runs below.
string(RANDOM LENGTH 8 run_id)
set(state_dir "${CMAKE_CURRENT_BINARY_DIR}/gl_checks_${run_id}")
file(MAKE_DIRECTORY "${state_dir}")

# Runs brimir_vkhost with the common arguments plus ARGN. Sets <prefix>_code, <prefix>_hashes (the "frame ..."
# lines; Ymir also logs to stdout) and <prefix>_err in the caller.
function(run_vkhost prefix)
    execute_process(
        COMMAND "${VKHOST}" ${common_args} ${ARGN}
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        RESULT_VARIABLE code
    )
    string(REGEX MATCHALL "frame [0-9]+ [0-9]+x[0-9]+ [0-9a-f]+" hashes "${out}")
    set(${prefix}_code "${code}" PARENT_SCOPE)
    set(${prefix}_hashes "${hashes}" PARENT_SCOPE)
    set(${prefix}_err "${err}" PARENT_SCOPE)
endfunction()

function(fail name message_text)
    file(REMOVE_RECURSE "${state_dir}")
    message(FATAL_ERROR "${name}: ${message_text}\n--- vkhost stderr ---\n${${name}_err}")
endfunction()

function(require_log name regex)
    if(NOT "${${name}_err}" MATCHES "${regex}")
        fail(${name} "expected '${regex}' in the log")
    endif()
endfunction()

function(forbid_log name regex)
    if("${${name}_err}" MATCHES "${regex}")
        fail(${name} "unexpected '${regex}' in the log")
    endif()
endfunction()

# <name>'s log has `regex` exactly `count` times.
function(require_log_count name regex count)
    string(REGEX MATCHALL "${regex}" found "${${name}_err}")
    list(LENGTH found found_count)
    if(NOT found_count EQUAL count)
        fail(${name} "'${regex}' ${found_count} times in the log, expected ${count}")
    endif()
endfunction()

# The host's GL counters (tools/vkhost/gl_provider.cpp, the "vkhost: opengl:" summary lines), all 0 on every OpenGL run:
# no debug-output error, no draw, frontend framebuffer bind or hardware frame while video was disabled, no GL call
# outside retro_run and the context callbacks (or from another thread, or with no context: those are problems, exit 3),
# no function handed out unwrapped, no GL 4.x call while --fake-gl-version tells the core its context is older. With a
# context the debug output must be on (otherwise its errors were not counted) and the core must have made GL calls;
# NO_CONTEXT: the core never got one (refused, another video driver) and made no GL call. retro_serialize may only wait
# for the VDP1 readbacks' fences and map them, on the host's context (decision 9 of plan 3b; anything else there is an
# outside call): SAVES, a run whose saves succeed with VDP1 on the GPU, waited and mapped at least once (Review Focus
# 1); FAILED_WAITS, a run whose fence waits there fail (--fail-serialize-waits), waited once (no wait after the failed
# one: a hang costs one stall) and mapped nothing; every other run made no fence wait and no map in retro_serialize.
function(check_gl_counters name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "NO_CONTEXT;SAVES;FAILED_WAITS" "" "")
    foreach(field IN ITEMS "debug-output errors" "hidden-frame draws" "hidden-frame frontend framebuffer binds"
                           "hidden-frame presents" "GL calls outside retro_run and the context callbacks"
                           "unwrapped functions" "GL 4\\.x calls under an older fake version")
        require_log(${name} "vkhost: opengl: [^\r\n]*${field} 0([^0-9]|$)")
    endforeach()
    forbid_log(${name} "vkhost: problem:")
    # A GL error the core's own work left set would be taken as the frontend's in its next frame
    forbid_log(${name} "OpenGL: error flags the frontend left set")
    if(arg_NO_CONTEXT)
        require_log(${name} "vkhost: opengl: context resets 0 \\(0 without context_destroy\\), core GL calls 0 \\(retro_run 0, context callbacks 0\\), debug output off")
    else()
        require_log(${name} "vkhost: opengl: context resets [1-9][0-9]* \\([0-9]+ without context_destroy\\), core GL calls [1-9][0-9]* [^\r\n]*debug output on")
    endif()
    if(arg_SAVES)
        require_log(${name}
                    "vkhost: opengl: [^\r\n]*, serialize waits [1-9][0-9]*, serialize maps [1-9][0-9]*([^0-9]|$)")
    elseif(arg_FAILED_WAITS)
        require_log(${name} "vkhost: opengl: [^\r\n]*, serialize waits 1, serialize maps 0([^0-9]|$)")
    else()
        require_log(${name} "vkhost: opengl: [^\r\n]*, serialize waits 0, serialize maps 0([^0-9]|$)")
    endif()
endfunction()

# The core's GL calls in retro_serialize, into <out_var>: the summary's total less those in retro_run and the context
# callbacks. That is the allowed calls there (the outside calls being 0: check_gl_counters) only while the host's
# context is current in retro_serialize; with --serialize-context the host blocks a call there (no context or another
# one current) and counts it as an outside call instead, so the difference is 0 whatever the core did and the outside
# count is the check.
function(gl_serialize_calls name out_var)
    string(REGEX MATCH "core GL calls ([0-9]+) \\(retro_run ([0-9]+), context callbacks ([0-9]+)\\)" calls_line
           "${${name}_err}")
    if(calls_line STREQUAL "")
        fail(${name} "no 'core GL calls' summary")
    endif()
    math(EXPR in_serialize "${CMAKE_MATCH_1} - ${CMAKE_MATCH_2} - ${CMAKE_MATCH_3}")
    set(${out_var} ${in_serialize} PARENT_SCOPE)
endfunction()

# VDP2 ran on the GPU for the whole run (the OpenGL VDP2 renderer on the compute frame output at every context, never
# reverted): none of the lines of a degraded run. The renderer records every frame's VDP2 work, shown or not: no frame
# with video disabled went without a compute dispatch of the core in retro_run (the host's "hidden frames without GL
# work"). That assumes every retro_run ends a VDP2 frame, as the BIOS menu's do; with content whose retro_run can end
# without one, a hidden frame could count without work, and the check needs its own expectation there. VDP1 ran on
# the GPU in that renderer at every attach (plan 3b, decision 1), never dropped by a failed fence wait (decision 6);
# SOFTWARE_VDP1: a --software-vdp1 run, VDP1 in software inside the renderer (no VDP1 renderer, no statistics line).
# UNPRESENTED: a run with frames the frame output could not present (their output texture refused): the frame output's
# failure is logged once, as its own ("OpenGL frame output failed: ..."), never as a record's ("... failed (VDP1 ops)"
# or "(hidden frame)": FinishRun records such a frame with the run's VDP1 work, plan 4b Task 8b).
function(check_gl_renderer name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "SOFTWARE_VDP1;UNPRESENTED" "" "")
    require_log(${name} "OpenGL frame output ready")
    require_log(${name} "OpenGL VDP2 renderer active")
    require_log(${name} "vkhost: opengl: [^\r\n]*hidden frames without GL work 0([^0-9]|$)")
    foreach(regex IN ITEMS "falling back to software" "frontend video driver is not OpenGL" "OpenGL context unusable"
                           "using draw-only frame output" "OpenGL context still live"
                           "OpenGL VDP2 renderer (unavailable|off)" "VDP1 on the GPU unavailable"
                           "OpenGL: a GPU fence wait failed")
        forbid_log(${name} "${regex}")
    endforeach()
    if(arg_UNPRESENTED)
        require_log_count(${name} "OpenGL frame output failed: " 1)
        forbid_log(${name} "OpenGL frame output failed \\(")
    else()
        forbid_log(${name} "OpenGL frame output failed")
    endif()
    if(arg_SOFTWARE_VDP1)
        forbid_log(${name} "OpenGL VDP1 renderer active")
        forbid_log(${name} "VDP1 on the GPU: ")
    else()
        require_log(${name} "OpenGL VDP1 renderer active \\(VDP1 on the GPU\\)")
    endif()
endfunction()

# ... and the software renderer: the OpenGL VDP2 renderer was never installed (nor VDP1 on the GPU).
function(check_software_renderer name)
    forbid_log(${name} "OpenGL VDP2 renderer active")
    forbid_log(${name} "OpenGL VDP1 renderer active")
    forbid_log(${name} "VDP1 on the GPU: ")
endfunction()

# VDP1 on the GPU: the renderer's statistics line ("VDP1 on the GPU: N ops-only submits, M sync submits (reads, saves,
# detaches, dumps; ...), ..., refused R (output O), ...": gpu/common/vdp1_sync_summary.hpp), logged at every detach of
# a renderer with VDP1 on the GPU, the host's context_destroy at the end of the run included, and not when a context
# loss forgets it: `LINES` of them (default 1). Its sync submit counts are the renderer's since it was installed (it
# stays installed over context resets: the same in vkhost_checks.cmake's runs), so the last line holds the run's:
# `reads`, `saves` and `detaches` sync submits, no dump, and no sync submit refused in any line, the output's gate
# included (as vkhost_checks.cmake's check_sync_counts, without its count of the sync submits the host saw: the OpenGL
# host cannot tell a sync submit's GL calls from a frame's).
function(check_gl_sync_counts name reads saves detaches)
    cmake_parse_arguments(PARSE_ARGV 4 arg "" "LINES" "")
    set(want_lines 1)
    if(DEFINED arg_LINES)
        set(want_lines ${arg_LINES})
    endif()
    # The line's ';' would split the matches as a CMake list
    string(REPLACE ";" "," text "${${name}_err}")
    set(line_regex "VDP1 on the GPU: [0-9]+ ops-only submits, [0-9]+ sync submits \\(")
    string(APPEND line_regex "[^\r\n]*refused [0-9]+ \\(output [0-9]+\\)[^\r\n]*")
    string(REGEX MATCHALL "${line_regex}" lines "${text}")
    list(LENGTH lines count)
    if(NOT count EQUAL want_lines)
        fail(${name} "${count} 'VDP1 on the GPU: ...' statistics lines, expected ${want_lines}")
    endif()
    list(GET lines -1 last)
    if(NOT last MATCHES "sync submits \\(reads ([0-9]+), saves ([0-9]+), detaches ([0-9]+), dumps ([0-9]+),")
        fail(${name} "unparsable statistics line '${last}'")
    endif()
    if(NOT CMAKE_MATCH_1 EQUAL reads OR NOT CMAKE_MATCH_2 EQUAL saves OR NOT CMAKE_MATCH_3 EQUAL detaches OR
       NOT CMAKE_MATCH_4 EQUAL 0)
        fail(${name} "'${last}': expected sync submits (reads ${reads}, saves ${saves}, detaches ${detaches}, dumps 0")
    endif()
    foreach(line IN LISTS lines)
        string(REGEX MATCH "refused ([0-9]+) \\(output ([0-9]+)\\)" refused "${line}")
        if(NOT refused STREQUAL "refused 0 (output 0)")
            fail(${name} "'${line}': expected refused 0 (output 0)")
        endif()
    endforeach()
    string(REGEX MATCH "fence waits \\(reads ([0-9]+), saves ([0-9]+)," waits "${last}")
    set(waits "fence waits (reads ${CMAKE_MATCH_1}, saves ${CMAKE_MATCH_2})")
    string(REGEX MATCH "^VDP1 on the GPU: ([0-9]+) ops-only submits" ops "${last}")
    message(STATUS "${name}: ${count} VDP1 statistics line(s); sync submits (reads ${reads}, saves ${saves}, detaches "
                   "${detaches}), refused 0 (output 0); last line: ${CMAKE_MATCH_1} ops-only submits, ${waits}")
endfunction()

# One device report line per content load (src/libretro/device_report.hpp), matching `regex`.
function(check_device_report name regex)
    require_log(${name} "${regex}")
    require_log_count(${name} "Device report: " 1)
endfunction()

# A driver reinit or a context loss mid-run (`losses`: how many without context_destroy): two contexts, and on each the
# frame output ready and the renderer attached, with VDP1 on the GPU.
function(check_reattached name losses)
    require_log(${name} "context resets 2 \\(${losses} without context_destroy\\)")
    require_log_count(${name} "OpenGL frame output ready" 2)
    require_log_count(${name} "OpenGL VDP2 renderer active" 2)
    require_log_count(${name} "OpenGL VDP1 renderer active \\(VDP1 on the GPU\\)" 2)
endfunction()

# Decision 11 of plan 3b: a context loss forgets the VDP1 work of the runs whose readbacks had not been merged (the
# frame contexts' and the lost run's), so the recorded frames from the loss's (`first`) on may differ from
# <reference>'s: at most 4 of them, contiguous, from `first` to `first` + 3; every other frame is identical. The window
# measured is printed (frame indices and hashes).
function(check_loss_window name reference first)
    set(differing "")
    foreach(i RANGE 0 299)
        list(GET ${name}_hashes ${i} got)
        list(GET ${reference}_hashes ${i} want)
        if(NOT got STREQUAL want)
            list(APPEND differing ${i})
        endif()
    endforeach()
    list(LENGTH differing count)
    if(count EQUAL 0)
        message(STATUS "${name}: no recorded frame differs from ${reference} after the context loss (frame ${first})")
        return()
    endif()
    list(GET differing 0 low)
    list(GET differing -1 high)
    math(EXPR span "${high} - ${low} + 1")
    math(EXPR last_allowed "${first} + 3")
    if(low LESS first OR high GREATER last_allowed OR NOT span EQUAL count)
        fail(${name} "recorded frames ${differing} differ from ${reference}: expected at most 4 contiguous frames in \
${first}..${last_allowed} (the context loss's window)")
    endif()
    set(shown "")
    foreach(i IN LISTS differing)
        list(GET ${name}_hashes ${i} got)
        list(GET ${reference}_hashes ${i} want)
        string(APPEND shown " [${got} vs ${want}]")
    endforeach()
    message(STATUS "${name}: the context loss's window: recorded frames ${low}..${high} (${count}) differ from "
                   "${reference}, the loss at recorded frame ${first}; every other frame identical:${shown}")
endfunction()

# A --rollback run (RetroArch's single-instance run-ahead) loads the state it has just saved every frame: every load
# must take CoreWrapper's reuse path.
function(require_rollback_reuse name)
    string(REGEX MATCH "vkhost: ([0-9]+) rollbacks" count_line "${${name}_err}")
    set(count "${CMAKE_MATCH_1}")
    string(REGEX MATCH "vkhost: ([0-9]+) state loads reused the state just saved" reused_line "${${name}_err}")
    set(reused "${CMAKE_MATCH_1}")
    if(count_line STREQUAL "" OR reused_line STREQUAL "" OR count EQUAL 0 OR NOT reused STREQUAL count)
        fail(${name} "'${count_line}' but '${reused_line}': every rollback must reuse the state just saved")
    endif()
endfunction()

# check_run(name hardware [REFERENCE ref] [ALLOWED n] [FROM i] [FRAMES f]): exit code 0 and f (default 300) frames,
# `hardware` of them read back from the frontend's framebuffer. Recorded frames FROM..f-1 (default 0) are compared with
# <ref>_hashes (default software); at most ALLOWED (default 0) of them may differ.
function(check_run name hardware)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "REFERENCE;ALLOWED;FROM;FRAMES" "")
    set(frames 300)
    if(DEFINED arg_FRAMES)
        set(frames ${arg_FRAMES})
    endif()
    math(EXPR last "${frames} - 1")
    set(reference software)
    if(DEFINED arg_REFERENCE)
        set(reference ${arg_REFERENCE})
    endif()
    set(allowed 0)
    if(DEFINED arg_ALLOWED)
        set(allowed ${arg_ALLOWED})
    endif()
    set(from 0)
    if(DEFINED arg_FROM)
        set(from ${arg_FROM})
    endif()
    if(NOT "${${name}_code}" STREQUAL "0")
        fail(${name} "brimir_vkhost exited with ${${name}_code}")
    endif()
    list(LENGTH ${name}_hashes count)
    if(NOT count EQUAL frames)
        fail(${name} "${count} frames recorded, expected ${frames}")
    endif()
    set(differences 0)
    set(first_difference "")
    foreach(i RANGE ${from} ${last})
        list(GET ${name}_hashes ${i} got)
        list(GET ${reference}_hashes ${i} want)
        if(NOT got STREQUAL want)
            math(EXPR differences "${differences} + 1")
            if(first_difference STREQUAL "")
                set(first_difference "'${got}' vs '${want}'")
            endif()
        endif()
    endforeach()
    if(differences GREATER allowed)
        fail(${name} "${differences} frames differ from the ${reference} run (first: ${first_difference})")
    endif()
    require_log(${name} "recorded ${frames} frames \\(${hardware} hardware\\)")
    message(STATUS "${name}: ${frames} frames, ${differences} of frames ${from}..${last} different from ${reference} "
                   "(allowed ${allowed}), ${hardware} hardware")
endfunction()

# An operational exception (vkhost_checks.cmake's): recorded frame `index` repeats frame index - 1 exactly (a dupe: the
# frame was lost with its back half or output) and every other frame is identical to software; 299 frames come from the
# frontend's framebuffer.
function(check_one_repeat name index)
    check_run(${name} 299 ALLOWED 1)
    math(EXPR previous "${index} - 1")
    list(GET ${name}_hashes ${index} got)
    list(GET ${name}_hashes ${previous} before)
    string(REGEX REPLACE "^frame [0-9]+ " "" got_pixels "${got}")
    string(REGEX REPLACE "^frame [0-9]+ " "" before_pixels "${before}")
    if(NOT got_pixels STREQUAL before_pixels)
        fail(${name} "recorded frame ${index} is not a repeat of frame ${previous} ('${got}' vs '${before}')")
    endif()
    foreach(i RANGE 299)
        if(NOT i EQUAL index)
            list(GET ${name}_hashes ${i} got)
            list(GET software_hashes ${i} want)
            if(NOT got STREQUAL want)
                fail(${name} "recorded frame ${i} differs from software ('${got}' vs '${want}'); only ${index} may")
            endif()
        endif()
    endforeach()
    message(STATUS "${name}: frame ${index} repeats frame ${previous}, the other 299 frames identical to software")
endfunction()

# The presented scales: the core's "Internal resolution: frames at Nx" lines of <name>'s log, in order, are exactly
# the rest of the arguments (1x 4x 2x ...).
function(check_scales name)
    string(REGEX MATCHALL "frames at [0-9]x" lines "${${name}_err}")
    string(REPLACE "frames at " "" scales "${lines}")
    if(NOT "${scales}" STREQUAL "${ARGN}")
        fail(${name} "presented scales '${scales}', expected '${ARGN}'")
    endif()
endfunction()

# Recorded frames `first`..`last` of <name> repeat the frame before them (the frontend repeats its last frame while no
# output texture can be made); every other frame equals <reference>'s.
function(check_repeats name reference first last)
    math(EXPR previous "${first} - 1")
    list(GET ${name}_hashes ${previous} before)
    string(REGEX REPLACE "^frame [0-9]+ " "" before "${before}")
    list(LENGTH ${name}_hashes count)
    math(EXPR final "${count} - 1")
    foreach(i RANGE ${final})
        list(GET ${name}_hashes ${i} got)
        list(GET ${reference}_hashes ${i} want)
        if(i GREATER_EQUAL first AND i LESS_EQUAL last)
            string(REGEX REPLACE "^frame [0-9]+ " "" got_pixels "${got}")
            if(NOT got_pixels STREQUAL before)
                fail(${name} "recorded frame ${i} is not a repeat of frame ${previous} ('${got}')")
            endif()
        elseif(NOT got STREQUAL want)
            fail(${name} "recorded frame ${i} differs from ${reference} ('${got}' vs '${want}')")
        endif()
    endforeach()
endfunction()

# The core's GL memory after the last frame in tenths of a MiB (the host's "core device memory: X.Y MiB after the last
# frame" line), into <out_var>.
function(gl_memory_tenths name out_var)
    if(NOT "${${name}_err}" MATCHES "vkhost: opengl: core device memory: ([0-9]+)\\.([0-9]) MiB after the last frame")
        fail(${name} "no 'core device memory' line")
    endif()
    set(${out_var} "${CMAKE_MATCH_1}${CMAKE_MATCH_2}" PARENT_SCOPE)
endfunction()

function(check_software_reference name)
    if(NOT "${${name}_code}" STREQUAL "0")
        fail(${name} "brimir_vkhost exited with ${${name}_code}")
    endif()
    list(LENGTH ${name}_hashes count)
    if(NOT count EQUAL 300)
        fail(${name} "${count} frames recorded, expected 300")
    endif()
endfunction()

set(sw_state "${state_dir}/software.state")
set(gl_state "${state_dir}/opengl.state")

# The OpenGL renderer on the compute frame output, VDP1 on the GPU: frames identical to software, the state saved after
# frame 100 matching software's (Review Focus 1 of plan 3b: the save between two runs waits for the VDP1 readbacks'
# fences and maps them, with no sync submit). First, so a host without a GL 4.3 core context skips at once.
run_vkhost(opengl --opengl --save-state-at 100 "${gl_state}")
if(opengl_code EQUAL 4)
    file(REMOVE_RECURSE "${state_dir}")
    if("$ENV{BRIMIR_REQUIRE_GL}" STREQUAL "1")
        message(FATAL_ERROR "opengl: no OpenGL 4.3 core context and BRIMIR_REQUIRE_GL=1\n${opengl_err}")
    endif()
    message("GL_CHECKS_SKIPPED: no OpenGL 4.3 core context\n${opengl_err}")
    return()
endif()
run_vkhost(software --save-state-at 100 "${sw_state}")
check_software_reference(software)
if(NOT EXISTS "${sw_state}")
    fail(software "no state saved")
endif()
check_run(opengl 300)
check_gl_counters(opengl SAVES)
check_gl_renderer(opengl)
# Nothing reads the framebuffers in the menu, the save is between runs, and the end-of-run context_destroy finds every
# readback merged (as vkhost_checks.cmake's gpu_vdp1 run)
check_gl_sync_counts(opengl 0 0 0)
require_log(opengl "vkhost: SET_HW_RENDER OpenGL core 4\\.3 accepted \\(bottom_left_origin 1, depth 0, stencil 0\\)")
# The device report: the context's GL_RENDERER and its GL_VERSION, quoted (free text: llvmpipe's is
# "4.5 (Core Profile) Mesa 25.2.8"), no fallback.
check_device_report(opengl "Device report: renderer opengl; GPU \"[^\"]+\"; OpenGL \"(4\\.[3-9]|[5-9]\\.)[^\"]*\" \\(renderer needs 4\\.3\\); host threads [1-9][0-9]*; fallback \"none\"")
string(REGEX MATCH "Device report: [^\r\n]*" opengl_device_report "${opengl_err}")
message(STATUS "opengl: ${opengl_device_report}")
# The two states' renderer sections may differ only in the line-local fetcher caches on brimir_state_diff's allowlist;
# the VDP1 framebuffers are compared strictly.
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${gl_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(opengl "the software- and OpenGL-saved states differ outside the allowlist (exit ${state_diff_code}):\n\
${state_diff_out}${state_diff_err}")
endif()
string(REGEX MATCH "[0-9]+ allowed and 0 unexpected" state_diff_summary "${state_diff_out}")
message(STATUS "opengl: the state saved after frame 100 matches software's renderer section (${state_diff_summary})")

# --compare opengl: the same 1x frames through the host's compare (two children; it also requires the compute output and
# the OpenGL VDP2 renderer for every frame, core GL calls and the debug output on).
execute_process(COMMAND "${VKHOST}" ${common_args} --compare opengl
                OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 300 frames identical \\(software vs opengl")
    fail(compare "--compare opengl: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
string(REGEX MATCH "compare: OK[^\r\n]*" compare_line "${compare_out}")
message(STATUS "${compare_line}")

# --compare opengl-vulkan (decision 10 of plan 3b): the same frames against the Vulkan renderer's, the Vulkan run the
# reference (in the software run's place, also required on the compute output with the Vulkan VDP2 renderer), VDP1 on
# the GPU on both sides. Where this build has Vulkan and the host a Vulkan device (BRIMIR_REQUIRE_VULKAN=1 makes a
# missing device fail); a host built without Vulkan refuses it as a usage error (exit 1).
if(NOT VULKAN)
    run_vkhost(compare_unbuilt --compare opengl-vulkan)
    if(NOT compare_unbuilt_code EQUAL 1 OR compare_unbuilt_hashes)
        fail(compare_unbuilt "--compare opengl-vulkan without Vulkan: exit ${compare_unbuilt_code}, not a \
usage error")
    endif()
    require_log(compare_unbuilt "--compare opengl-vulkan needs a brimir_vkhost built with both Vulkan and OpenGL")
    message(STATUS "compare_vulkan: skipped (built without Vulkan); --compare opengl-vulkan is a usage error")
else()
    execute_process(COMMAND "${VKHOST}" ${common_args} --compare opengl-vulkan
                    OUTPUT_VARIABLE compare_vk_out ERROR_VARIABLE compare_vk_err
                    RESULT_VARIABLE compare_vk_code)
    if(compare_vk_code EQUAL 4)
        if("$ENV{BRIMIR_REQUIRE_VULKAN}" STREQUAL "1")
            fail(compare_vk "no usable Vulkan device and BRIMIR_REQUIRE_VULKAN=1\n${compare_vk_out}")
        endif()
        message(STATUS "compare_vulkan: skipped (no usable Vulkan device)")
    else()
        set(want "compare: OK, 300 frames identical \\(vulkan vs opengl VDP2 renderer: 300 hardware frames, ")
        string(APPEND want "[1-9][0-9]* core GL calls, debug output on, 0 debug-output errors; vulkan VDP2 renderer: ")
        string(APPEND want "300 hardware ")
        string(APPEND want "frames, [1-9][0-9]* core submits")
        if(NOT compare_vk_code EQUAL 0 OR NOT compare_vk_out MATCHES "${want}" OR
           NOT compare_vk_out MATCHES "compare: vulkan: [^\r\n]*Vulkan VDP1 renderer active \\(VDP1 on the GPU\\)" OR
           NOT compare_vk_out MATCHES "compare: opengl: [^\r\n]*OpenGL VDP1 renderer active \\(VDP1 on the GPU\\)")
            fail(compare_vk "--compare opengl-vulkan: exit ${compare_vk_code}\n${compare_vk_out}")
        endif()
        string(REGEX MATCH "compare: OK[^\r\n]*" compare_line "${compare_vk_out}")
        message(STATUS "${compare_line}")
        # ... and a Vulkan reference that silently stayed on software fails the comparison (it would only have
        # compared OpenGL with software). The environment hook adds arguments to the Vulkan child only.
        set(ENV{BRIMIR_VKHOST_COMPARE_VULKAN_ARGS} "--refuse-hw")
        execute_process(COMMAND "${VKHOST}" --bios "${BIOS}" --warmup 30 --frames 30 --compare opengl-vulkan
                        OUTPUT_VARIABLE compare_vacuous_out ERROR_VARIABLE compare_vacuous_err
                        RESULT_VARIABLE compare_vacuous_code)
        unset(ENV{BRIMIR_VKHOST_COMPARE_VULKAN_ARGS})
        string(REGEX MATCH "work directory kept: ([^\r\n]*)\\)" ignored "${compare_vacuous_out}")
        if(CMAKE_MATCH_1)
            file(REMOVE_RECURSE "${CMAKE_MATCH_1}")
        endif()
        if(NOT compare_vacuous_code EQUAL 3 OR
           NOT compare_vacuous_out MATCHES "compare: FAILED: no \"Vulkan frame output ready\" in the vulkan run's log")
            fail(compare_vacuous "--compare opengl-vulkan with a software Vulkan reference: exit \
${compare_vacuous_code}\n${compare_vacuous_out}")
        endif()
        message(STATUS "compare_vulkan: a Vulkan reference on software fails the comparison")
    endif()
endif()

# The debug override --software-vdp1 (BRIMIR_VDP1_GPU=0): VDP1 in software inside the OpenGL VDP renderer, as in
# stage 2, kept checked: frames identical to software, no VDP1 renderer and no statistics line.
run_vkhost(software_vdp1 --opengl --software-vdp1)
check_run(software_vdp1 300)
check_gl_counters(software_vdp1)
check_gl_renderer(software_vdp1 SOFTWARE_VDP1)

# --no-validation (a context without the debug flag, for timing) is refused with --compare opengl, which counts
# debug-output errors: a usage error (exit 1) before any run.
run_vkhost(compare_no_validation --compare opengl --no-validation)
if(NOT compare_no_validation_code EQUAL 1 OR compare_no_validation_hashes)
    fail(compare_no_validation "--compare opengl --no-validation: exit ${compare_no_validation_code}, not a usage error")
endif()
require_log(compare_no_validation "--no-validation cannot be combined with --compare opengl \\(it needs the debug output\\)")

# av_info_region (vkhost_checks.cmake's, on OpenGL): the frame rate of the disc's region comes from
# retro_get_system_av_info after retro_load_game, with no SET_SYSTEM_AV_INFO (a frontend on an OpenGL driver would build
# its drivers twice too). The content is a generated data disc holding only a Saturn header (area symbols E: Europe PAL,
# U: North America), which the core's region autodetection reads at the load.
set(disc_dir "${state_dir}/disc")
file(MAKE_DIRECTORY "${disc_dir}")
foreach(area IN ITEMS E U)
    set(header "SEGA SEGASATURN SEGA TP T-000   T-00000   V1.00020261215CD-1/1  ${area}")
    string(LENGTH "${header}" header_length)
    math(EXPR padding "16 * 2048 - ${header_length}")
    string(REPEAT " " ${padding} rest)
    file(WRITE "${disc_dir}/region ${area}.iso" "${header}${rest}")
endforeach()
foreach(case IN ITEMS "pal;E;50\\.00" "ntsc;U;59\\.94")
    list(GET case 0 standard)
    list(GET case 1 area)
    list(GET case 2 fps)
    set(name av_info_${standard})
    run_vkhost(${name} --opengl --warmup 0 --frames 30 --game "${disc_dir}/region ${area}.iso")
    if(NOT ${name}_code EQUAL 0)
        fail(${name} "exit ${${name}_code}")
    endif()
    check_gl_counters(${name})
    check_gl_renderer(${name})
    check_gl_sync_counts(${name} 0 0 0)
    require_log(${name} "vkhost: av: retro_get_system_av_info after retro_load_game: 320x224 \\(max [0-9]+x[0-9]+\\) ${fps} fps, 44100 Hz")
    require_log(${name} "vkhost: av: SET_SYSTEM_AV_INFO calls 0,")
endforeach()
message(STATUS "av_info_region: on OpenGL, PAL disc 50 fps, NTSC disc 59.94 fps from retro_get_system_av_info; no SET_SYSTEM_AV_INFO")

# A frontend on another video driver refuses SET_HW_RENDER: software, with the fallback logged.
run_vkhost(refused --opengl --refuse-hw)
check_run(refused 0)
check_gl_counters(refused NO_CONTEXT)
check_software_renderer(refused)
require_log(refused "OpenGL renderer unavailable, falling back to software: the frontend refused an OpenGL 4\\.3 core context")
check_device_report(refused "Device report: renderer software; GPU \"none\"; OpenGL \"none\" \\(renderer needs 4\\.3\\); host threads [1-9][0-9]*; fallback \"the frontend refused an OpenGL 4\\.3 core context")

# A frontend on the Vulkan video driver: the core does not even ask for a context.
run_vkhost(preferred_vulkan --opengl --preferred-hw vulkan)
check_run(preferred_vulkan 0)
check_gl_counters(preferred_vulkan NO_CONTEXT)
check_software_renderer(preferred_vulkan)
require_log(preferred_vulkan "OpenGL renderer selected but the frontend video driver is not OpenGL; using software")
check_device_report(preferred_vulkan "Device report: renderer software; GPU \"none\"; OpenGL \"none\" [^\r\n]*; fallback \"the frontend's video driver is not OpenGL")
forbid_log(preferred_vulkan "SET_HW_RENDER")

# The same at 2x: the no-op note names the renderer chosen (OpenGL's), not Vulkan's, whatever the video driver; the
# plain reason (the line ends there: the OpenGL renderer was never requested, so it is not "unavailable").
run_vkhost(noop_gl_chooser --opengl --preferred-hw vulkan --internal-resolution 2)
check_run(noop_gl_chooser 0)
check_software_renderer(noop_gl_chooser)
require_log(noop_gl_chooser "Internal resolution 2x needs the OpenGL VDP2 renderer; frames stay native with the \
software renderer[\r\n]")
forbid_log(noop_gl_chooser "needs the Vulkan VDP2 renderer")

# The software renderer on the glcore driver (the later --option wins over --opengl's brimir_renderer=opengl): no
# context asked for, and the device report's OpenGL form, as RetroArch's log shows it there (plan 4c, D1).
run_vkhost(software_gl_driver --opengl --option brimir_renderer=software)
check_run(software_gl_driver 0)
check_gl_counters(software_gl_driver NO_CONTEXT)
check_software_renderer(software_gl_driver)
check_device_report(software_gl_driver "Device report: renderer software; GPU \"none\"; OpenGL \"none\" \\(renderer \
needs 4\\.3\\); host threads [1-9][0-9]*; fallback \"none\"")
forbid_log(software_gl_driver "SET_HW_RENDER")
forbid_log(software_gl_driver "OpenGL renderer requested")
string(REGEX MATCH "Device report: [^\r\n]*" software_gl_driver_report "${software_gl_driver_err}")
message(STATUS "software_gl_driver: ${software_gl_driver_report}")

# The same on RetroArch's legacy gl driver (GET_PREFERRED_HW_RENDER answers OPENGL, not OPENGL_CORE).
run_vkhost(software_gl_legacy --opengl --preferred-hw gl --option brimir_renderer=software)
check_run(software_gl_legacy 0)
check_gl_counters(software_gl_legacy NO_CONTEXT)
check_software_renderer(software_gl_legacy)
check_device_report(software_gl_legacy "Device report: renderer software; GPU \"none\"; OpenGL \"none\" \\(renderer \
needs 4\\.3\\); host threads [1-9][0-9]*; fallback \"none\"")
forbid_log(software_gl_legacy "SET_HW_RENDER")
forbid_log(software_gl_legacy "OpenGL renderer requested")
string(REGEX MATCH "Device report: [^\r\n]*" software_gl_legacy_report "${software_gl_legacy_err}")
message(STATUS "software_gl_legacy: ${software_gl_legacy_report}")

# A Vulkan run switched to OpenGL mid-game (it applies at the next load), then to 2x: Vulkan's note and reason, true for
# this run (the copy-only frame output). Where this build has Vulkan and the host a Vulkan device, as vulkan_loads.
if(NOT VULKAN)
    message(STATUS "noop_vulkan_run: skipped (built without Vulkan)")
else()
    run_vkhost(noop_vulkan_run --vulkan --fake-api 1.1 --set-option-at 100 brimir_renderer=opengl
               --set-option-at 150 brimir_internal_resolution=2)
    if(noop_vulkan_run_code EQUAL 4)
        if("$ENV{BRIMIR_REQUIRE_VULKAN}" STREQUAL "1")
            fail(noop_vulkan_run "no usable Vulkan device and BRIMIR_REQUIRE_VULKAN=1")
        endif()
        message(STATUS "noop_vulkan_run: skipped (no usable Vulkan device)")
    else()
        check_run(noop_vulkan_run 300)
        require_log(noop_vulkan_run "using copy-only frame output")
        require_log(noop_vulkan_run "Renderer 'opengl' applies when content is next loaded")
        require_log(noop_vulkan_run "Internal resolution 2x needs the Vulkan VDP2 renderer; frames stay native with \
the copy-only frame output[\r\n]")
        forbid_log(noop_vulkan_run "needs the OpenGL VDP2 renderer")
        message(STATUS "noop_vulkan_run: a Vulkan run switched to OpenGL, then to 2x: Vulkan's note")
    endif()
endif()

# A software run switched to OpenGL mid-game (it applies at the next load), then to 2x: the note names the renderer
# chosen (OpenGL's), with the plain reason (the OpenGL renderer was never requested in this run).
run_vkhost(noop_software_switch --set-option-at 100 brimir_renderer=opengl
           --set-option-at 150 brimir_internal_resolution=2)
check_run(noop_software_switch 0)
check_software_renderer(noop_software_switch)
require_log(noop_software_switch "Renderer 'opengl' applies when content is next loaded")
require_log(noop_software_switch "Internal resolution 2x needs the OpenGL VDP2 renderer; frames stay native with the \
software renderer[\r\n]")
forbid_log(noop_software_switch "needs the Vulkan VDP2 renderer")
message(STATUS "noop_software_switch: a software run switched to OpenGL, then to 2x: OpenGL's note")

# A context older than 4.3 (the host's --fake-gl-version: GL_VERSION and GL_MAJOR/MINOR_VERSION answer 3.3 while its own
# context stays 4.3; MESA_GL_VERSION_OVERRIDE would take the host's 4.3 context away too). The GL 4.x functions are
# still handed out, as by a real 3.3 driver, and each call to one is counted (exit 3): the draw-only frame output, the
# software renderer's frames drawn with GL 3.3 alone, identical to software, logged with the reason.
run_vkhost(draw_only --opengl --fake-gl-version 3.3)
check_run(draw_only 300)
check_gl_counters(draw_only)
check_software_renderer(draw_only)
require_log(draw_only "OpenGL compute frame output unavailable \\(OpenGL 3\\.3 < 4\\.3\\); using draw-only frame output")
check_device_report(draw_only "Device report: renderer software; GPU \"[^\"]+\"; OpenGL \"3\\.3 vkhost --fake-gl-version \\(the context's: [^\"]+\\)\" \\(renderer needs 4\\.3\\); host threads [1-9][0-9]*; fallback \"OpenGL 3\\.3 < 4\\.3\"")
forbid_log(draw_only "OpenGL frame output (ready|failed)")

# Older still (2.1: below the 3.3 the blit needs): no usable context. The core cannot fall back to software frames any
# more (the frontend runs its OpenGL driver), so it presents nothing (video_cb(NULL): the frontend repeats its last
# frame; from the start there is none, so the host records 0 frames), logs why and makes no GL call in retro_run.
run_vkhost(no_context --opengl --fake-gl-version 2.1)
if(NOT no_context_code EQUAL 0)
    fail(no_context "brimir_vkhost exited with ${no_context_code}")
endif()
list(LENGTH no_context_hashes no_context_count)
if(NOT no_context_count EQUAL 0)
    fail(no_context "${no_context_count} frames recorded, expected 0 (no frames presented)")
endif()
require_log(no_context "recorded 0 frames \\(0 hardware\\)")
check_gl_counters(no_context)
check_software_renderer(no_context)
require_log(no_context "OpenGL context unusable, no frames presented: OpenGL 2\\.1 < 4\\.3; presenting needs OpenGL 3\\.3")
require_log(no_context "core GL calls [0-9]+ \\(retro_run 0, ")
check_device_report(no_context "Device report: renderer software; GPU \"[^\"]+\"; OpenGL \"2\\.1 vkhost --fake-gl-version [^\"]+\" \\(renderer needs 4\\.3\\); host threads [1-9][0-9]*; fallback \"OpenGL 2\\.1 < 4\\.3; presenting needs OpenGL 3\\.3")
message(STATUS "no_context: 0 frames presented, logged, no GL call in retro_run")

# A driver reinit mid-run: context_destroy, a new context, context_reset; the renderer stays installed and is attached
# to the new context (everything uploaded again). One device report per content load.
# With VDP1 on the GPU each context_destroy (Review Focus 3 of plan 3b) reads everything back first: glFinish, every
# readback merged, and one Detach sync submit only for VDP1 work no readback covers yet. Each detach logs a statistics
# line: two contexts, two lines.
run_vkhost(reset --opengl --reset-at 120)
check_run(reset 300)
check_gl_counters(reset)
check_gl_renderer(reset)
require_log(reset "vkhost: opengl: driver reinit \\(context_destroy, new context, context_reset\\)")
check_reattached(reset 0)
check_device_report(reset "Device report: renderer opengl;")
# The reinit comes between two runs, after the first one's FinishRun recorded every VDP1 op left (the ops-only record):
# nothing on the GPU is newer than the readbacks the destroy merges, so no detach sync (vkhost_checks.cmake's reset run
# has none either)
check_gl_sync_counts(reset 0 0 0 LINES 2)

# ... from inside retro_run (as RetroArch reinits inside a SET_SYSTEM_AV_INFO from retro_run).
run_vkhost(reset_in_run --opengl --reset-in-run 150)
check_run(reset_in_run 300)
check_gl_counters(reset_in_run)
check_gl_renderer(reset_in_run)
check_reattached(reset_in_run 0)
# The host reinits from the run's first environment call, before the emulation: no VDP1 op of that run yet and the
# previous run's all recorded, so no detach sync (as Vulkan's reset_in_run in vkhost_checks.cmake: detaches 0)
check_gl_sync_counts(reset_in_run 0 0 0 LINES 2)

# ... after the frame was emulated and before it is presented. Operational exception (as Vulkan's): context destroyed
# during present. The frame is lost with the context, so recorded frame 90 (frame 150) repeats frame 89 exactly; every
# other frame matches software.
run_vkhost(reset_in_present --opengl --reset-in-present 150)
check_run(reset_in_present 299 ALLOWED 1)
check_gl_counters(reset_in_present)
check_gl_renderer(reset_in_present)
check_reattached(reset_in_present 0)
# The frame's VDP1 ops were pending at context_destroy: the detach's sync submit takes them, so software continues with
# them (vkhost_checks.cmake's reset_in_present: detaches 1)
check_gl_sync_counts(reset_in_present 0 0 1 LINES 2)
# ... taken at that destroy: the first line (frame 150's destroy) already says so, not only the end-of-run one
string(REPLACE ";" "," reset_in_present_text "${reset_in_present_err}")
string(REGEX MATCH "VDP1 on the GPU: [0-9]+ ops-only submits, [0-9]+ sync submits \\([^\r\n]*" first_statistics
       "${reset_in_present_text}")
if(NOT first_statistics MATCHES "detaches 1,")
    fail(reset_in_present "the first statistics line '${first_statistics}' (the destroy at frame 150): expected \
detaches 1")
endif()
list(GET reset_in_present_hashes 90 got)
list(GET reset_in_present_hashes 89 before)
string(REGEX REPLACE "^frame [0-9]+ " "" got_pixels "${got}")
string(REGEX REPLACE "^frame [0-9]+ " "" before_pixels "${before}")
if(NOT got_pixels STREQUAL before_pixels)
    fail(reset_in_present "recorded frame 90 is not a repeat of frame 89 ('${got}' vs '${before}')")
endif()

# Context loss: context_reset without context_destroy (a new context that may reuse the old handle values). The core
# forgets the old context's objects without a GL call on them (a call with no context or on a stale name is a host
# problem or a debug-output error) and the renderer attaches again. VDP1 continues from the readbacks merged before the
# loss (an accepted operational exception: decision 11 of plan 3b), so the frames from the loss's on may differ for a
# few frames (check_loss_window), then continue identical to software. The loss forgets the renderer with no statistics
# line and no sync submit: one line, the end-of-run destroy's (no Vulkan counterpart: Vulkan's host loses no device).
run_vkhost(context_loss --opengl --reset-context-at 120)
check_run(context_loss 300 ALLOWED 4 FROM 60)
check_loss_window(context_loss software 60)
check_gl_counters(context_loss)
check_gl_renderer(context_loss)
require_log(context_loss "vkhost: opengl: context lost \\(a new context, context_reset without context_destroy\\)")
require_log(context_loss "OpenGL context reset without context_destroy: the lost context's objects are forgotten")
check_reattached(context_loss 1)
check_gl_sync_counts(context_loss 0 0 0)

# Hidden frames (video disabled: run-ahead, fast-forward): the renderer still records their VDP2 work (every hidden
# frame has GL calls of the core in retro_run: check_gl_renderer), but nothing is drawn into or bound as the frontend's
# framebuffer and no frame is presented (the counters). The reference is a software run with the same pattern.
run_vkhost(software_hidden --hide-every 2)
check_software_reference(software_hidden)
run_vkhost(hidden --opengl --hide-every 2)
check_run(hidden 300 REFERENCE software_hidden)
check_gl_counters(hidden)
check_gl_renderer(hidden)
require_log(hidden "vkhost: 180 hidden frames")
# Every VDP1 op recorded within its run, hidden or shown (Review Focus 5 of plan 3b): no sync submit, none refused (as
# Vulkan's hidden runs: detaches 0)
check_gl_sync_counts(hidden 0 0 0)

# ... and the context lost before a hidden frame (frame 101 follows one): the hidden frame is the first on the new
# context; recorded frame 41 (frame 101) is the first that may differ.
run_vkhost(context_loss_hidden --opengl --hide-every 2 --reset-context-at 101)
check_run(context_loss_hidden 300 REFERENCE software_hidden ALLOWED 4 FROM 41)
check_loss_window(context_loss_hidden software_hidden 41)
check_gl_counters(context_loss_hidden)
check_gl_renderer(context_loss_hidden)
check_reattached(context_loss_hidden 1)
check_gl_sync_counts(context_loss_hidden 0 0 0)

# ... the draw-only frame output with hidden frames and a context loss: draw-only again on the new context, no GL 4.x
# call. The software renderer emulates the hidden frames on the CPU and a hidden frame is not drawn, so the core makes
# no GL call in any of them (all 180 without GL work).
run_vkhost(draw_only_hidden --opengl --fake-gl-version 3.3 --hide-every 2 --reset-context-at 101)
check_run(draw_only_hidden 300 REFERENCE software_hidden)
check_gl_counters(draw_only_hidden)
check_software_renderer(draw_only_hidden)
require_log(draw_only_hidden "context resets 2 \\(1 without context_destroy\\)")
require_log_count(draw_only_hidden "using draw-only frame output" 2)
require_log(draw_only_hidden "vkhost: 180 hidden frames")
require_log(draw_only_hidden "vkhost: opengl: [^\r\n]*hidden frames without GL work 180([^0-9]|$)")

# Run-ahead: hidden frames and a second instance, which declines to load with the OpenGL renderer (the main instance
# holds the context), at load and when it is created again.
run_vkhost(software_runahead --runahead)
check_software_reference(software_runahead)
run_vkhost(runahead --opengl --runahead)
check_run(runahead 300 REFERENCE software_runahead)
# The main instance never saves here (the second instance declines to load, so no state goes to it)
check_gl_counters(runahead)
check_gl_renderer(runahead)
require_log(runahead "second instance ran 0 frames, 0 hardware frames, context none")
require_log(runahead "second instance declined to load 2 times")
# As the hidden run (Vulkan's gpu_vdp1_runahead: detaches 0)
check_gl_sync_counts(runahead 0 0 0)

# Rollback (RetroArch's single-instance run-ahead): a hidden frame, retro_serialize, the shown frame and
# retro_unserialize every frame; every load reuses the state just saved. Each save follows a run that recorded all its
# VDP1 work, so it only waits for fences (Review Focus 5): no sync submit, none refused.
run_vkhost(software_rollback --rollback)
check_software_reference(software_rollback)
run_vkhost(rollback --opengl --rollback)
check_run(rollback 300 REFERENCE software_rollback)
check_gl_counters(rollback SAVES)
check_gl_renderer(rollback)
require_rollback_reuse(rollback)
check_gl_sync_counts(rollback 0 0 0)

# Save states: a serialize and unserialize after every frame continues exactly (Review Focus 1: each save waits for
# the readbacks of the run before it and maps them, with no sync submit; as Vulkan's gpu_vdp1_roundtrip).
run_vkhost(roundtrip --opengl --state-roundtrip 1)
check_run(roundtrip 300)
check_gl_counters(roundtrip SAVES)
check_gl_renderer(roundtrip)
require_log(roundtrip "vkhost: 360 state round trips")
check_gl_sync_counts(roundtrip 0 0 0)
gl_serialize_calls(roundtrip roundtrip_serialize_calls)
if(roundtrip_serialize_calls LESS_EQUAL 0)
    fail(roundtrip "no core GL call in retro_serialize: the saves did not wait for the VDP1 readbacks")
endif()
message(STATUS "roundtrip: ${roundtrip_serialize_calls} core GL calls in retro_serialize (fence waits, readback maps "
               "and the calls allowed with them)")

# ... with no context current, or a second context of the host's, in retro_serialize (--serialize-context: a threaded
# frontend's shared context; Review Focus 2 of plan 3b): the save after frame 100 is refused. Between the runs the
# VDP1 readbacks are still pending (nothing on the GPU is newer than them, so no sync submit is asked for, and none
# refused) and the core cannot wait for their fences off its context: retro_serialize answers false (the run's one host
# failure, exit 3) with the core's line once, no GL call (one there is blocked and counted as an outside call naming
# it) and no fence wait or map reaching GL; the emulation goes on, every frame identical to software.
foreach(mode IN ITEMS released other)
    set(name serialize_${mode})
    set(refused_state "${state_dir}/serialize_${mode}.state")
    run_vkhost(${name} --opengl --save-state-at 100 "${refused_state}" --serialize-context ${mode})
    if(NOT "${${name}_code}" STREQUAL "3")
        fail(${name} "brimir_vkhost exited with ${${name}_code}, expected 3 (the refused save)")
    endif()
    string(REGEX MATCHALL "vkhost: FAILED: [^\r\n]*" failures "${${name}_err}")
    if(NOT failures STREQUAL "vkhost: FAILED: --save-state-at: cannot save the state to ${refused_state}")
        fail(${name} "host failures '${failures}', expected only the refused save")
    endif()
    set(${name}_code 0) # the refusal checked: the rest as for a run that exits 0
    check_run(${name} 300)
    check_gl_counters(${name})
    check_gl_renderer(${name})
    check_gl_sync_counts(${name} 0 0 0)
    require_log(${name} "vkhost: opengl: --serialize-context ${mode}: ")
    require_log(${name} "vkhost: state: 1 retro_serialize calls")
    require_log_count(${name} "VDP1: the GPU framebuffers could not be read back before a save" 1)
    # Redundant with the outside count here (gl_serialize_calls): its weight is in the round-trip runs above, where the
    # host's context is current in retro_serialize
    gl_serialize_calls(${name} in_serialize)
    if(NOT in_serialize EQUAL 0)
        fail(${name} "${in_serialize} core GL calls in retro_serialize, expected 0")
    endif()
endforeach()
message(STATUS "serialize_released, serialize_other: the save with no context or another one current refused, logged "
               "once, no core GL call in retro_serialize; every frame identical to software")

# A save whose fence wait fails (--fail-serialize-waits: glClientWaitSync answers GL_WAIT_FAILED in retro_serialize, as
# a hung GPU's fence; decision 6 of plan 3b): the save after frame 100 fails (the run's one host failure, exit 3), the
# output drops the renderer at the next run's start (logged once) and the core switches to the software renderer with
# the frame output before that run's emulation, so every frame is presented (300 hardware: none repeated). The drop
# forgets the VDP1 readbacks not merged, as a context loss does, so the frames from the drop's (recorded frame 41) may
# differ for a few (check_loss_window); an abandoned renderer logs no statistics line, and none is installed at the end.
set(failed_state "${state_dir}/fence_failed.state")
run_vkhost(fence_failed --opengl --save-state-at 100 "${failed_state}" --fail-serialize-waits)
if(NOT "${fence_failed_code}" STREQUAL "3")
    fail(fence_failed "brimir_vkhost exited with ${fence_failed_code}, expected 3 (the failed save)")
endif()
string(REGEX MATCHALL "vkhost: FAILED: [^\r\n]*" failures "${fence_failed_err}")
if(NOT failures STREQUAL "vkhost: FAILED: --save-state-at: cannot save the state to ${failed_state}")
    fail(fence_failed "host failures '${failures}', expected only the failed save")
endif()
set(fence_failed_code 0) # the failed save checked: the rest as for a run that exits 0
check_run(fence_failed 300 ALLOWED 4 FROM 41)
check_loss_window(fence_failed software 41)
check_gl_counters(fence_failed FAILED_WAITS)
require_log(fence_failed "vkhost: opengl: --fail-serialize-waits: ")
# (up to the line's ';', which would split the matches as a CMake list)
require_log_count(fence_failed "OpenGL: a GPU fence wait failed or timed out" 1)
require_log_count(fence_failed "OpenGL VDP2 renderer off" 1)
forbid_log(fence_failed "OpenGL frame output failed")
forbid_log(fence_failed "OpenGL VDP2 renderer unavailable")
forbid_log(fence_failed "VDP1 on the GPU: ")

# Cross-renderer loads (the renderer section is the software renderer's in every renderer): a software state loaded on
# OpenGL and an OpenGL state loaded by software, against software's continuation of the software state, every frame.
set(load_args --warmup 0)
run_vkhost(software_loaded ${load_args} --load-state "${sw_state}")
check_software_reference(software_loaded)
run_vkhost(opengl_loads_software ${load_args} --opengl --load-state "${sw_state}")
check_run(opengl_loads_software 300 REFERENCE software_loaded)
check_gl_counters(opengl_loads_software)
check_gl_renderer(opengl_loads_software)
check_gl_sync_counts(opengl_loads_software 0 0 0)
run_vkhost(software_loads_opengl ${load_args} --load-state "${gl_state}")
check_run(software_loads_opengl 0 REFERENCE software_loaded)

# ... and Vulkan <-> OpenGL where this build has Vulkan and the host a Vulkan device (otherwise only this part is
# skipped; BRIMIR_REQUIRE_VULKAN=1 makes a missing device fail).
if(NOT VULKAN)
    message(STATUS "vulkan_loads: skipped (built without Vulkan)")
else()
    set(vk_state "${state_dir}/vulkan.state")
    run_vkhost(vulkan_saves --vulkan --save-state-at 100 "${vk_state}")
    if(vulkan_saves_code EQUAL 4)
        if("$ENV{BRIMIR_REQUIRE_VULKAN}" STREQUAL "1")
            fail(vulkan_saves "no usable Vulkan device and BRIMIR_REQUIRE_VULKAN=1")
        endif()
        message(STATUS "vulkan_loads: skipped (no usable Vulkan device)")
    else()
        # VDP1 on the GPU on both sides (the OpenGL state above was saved with it too)
        check_run(vulkan_saves 300)
        require_log(vulkan_saves "Vulkan VDP2 renderer active")
        require_log(vulkan_saves "Vulkan VDP1 renderer active \\(VDP1 on the GPU\\)")
        run_vkhost(opengl_loads_vulkan ${load_args} --opengl --load-state "${vk_state}")
        check_run(opengl_loads_vulkan 300 REFERENCE software_loaded)
        check_gl_counters(opengl_loads_vulkan)
        check_gl_renderer(opengl_loads_vulkan)
        check_gl_sync_counts(opengl_loads_vulkan 0 0 0)
        run_vkhost(vulkan_loads_opengl ${load_args} --vulkan --load-state "${gl_state}")
        check_run(vulkan_loads_opengl 300 REFERENCE software_loaded)
        require_log(vulkan_loads_opengl "Vulkan VDP2 renderer active")
        require_log(vulkan_loads_opengl "Vulkan VDP1 renderer active \\(VDP1 on the GPU\\)")
        message(STATUS "vulkan_loads: a Vulkan state loaded on OpenGL and an OpenGL state on Vulkan, identical to software")
    endif()
endif()

# Internal resolution on OpenGL (plan 4a): the mirrors of vkhost_checks.cmake's internal resolution checks, each named
# after the Vulkan check it mirrors, with the differences stated. The runs hash the sample points (--hash-sample: the
# native image of the N x frame's sample points, the scale followed from the core's "frames at Nx" line); the menu is
# low-res and progressive, so --hash-sample 1 of a software run is its plain hash. VDP1 upscaling stays at its default
# (enabled; plan 4b) unless a run states otherwise, so VDP1 is drawn on the GPU at the internal resolution.
run_vkhost(software_sampled --hash-sample 1)
check_software_reference(software_sampled)
if(NOT "${software_sampled_hashes}" STREQUAL "${software_hashes}")
    fail(software_sampled "--hash-sample 1 of the menu is not the plain hash")
endif()

# scale2 (Vulkan's scale2): 2x from the start, N x the native size reported with SET_GEOMETRY (the maximum, 2816
# square, declared at load), every 2 x 2 block constant (--sharpness: the menu has no sub-pixel content). VDP1
# upscaling at 2x (plan 4b): the 2x sprite surface logged, nothing turned off. D12: no "needs the OpenGL VDP2
# renderer" note with the renderer attached.
run_vkhost(scale2 --opengl --internal-resolution 2 --hash-sample 2 --sharpness 2)
check_run(scale2 300)
check_gl_counters(scale2)
check_gl_renderer(scale2)
require_log(scale2 "Internal resolution: frames at 2x")
require_log(scale2 "SET_GEOMETRY 640x448 \\(max 2816x2816, aspect 1.3333\\)")
forbid_log(scale2 "SET_GEOMETRY 320x224")
require_log(scale2 "SET_SYSTEM_AV_INFO calls 0,")
require_log(scale2 "hash-sample: sampled 21504000 of 21504000 points over 300 frames \\(100.0%\\)")
require_log(scale2
    "sharpness: 300 frames \\(300 at more than 1x\\), mean non-constant blocks 0.00%, mean abs diff 0.0000")
require_log(scale2 "VDP1 upscaling: sprite surface at 2x \\(20 MiB\\)")
forbid_log(scale2 "VDP1 upscaling off")
forbid_log(scale2 "Internal resolution [2-4]x needs the OpenGL VDP2 renderer")

# scale2_transformed (Vulkan's): rotated 90 and cropped, the output's crop (decided natively, offsets N * (crop / 2))
# and rotation at 2x, the sample points mapped through the rotation. scale4_transformed (no Vulkan check; Review Focus
# 3): the same at 4x, the rotated frame of a 2816 x 2816 framebuffer.
set(transform_options --option brimir_rotation=90 --option brimir_overscan=2)
run_vkhost(software_transformed ${transform_options})
check_software_reference(software_transformed)
if("${software_transformed_hashes}" STREQUAL "${software_hashes}")
    fail(software_transformed "the rotation and overscan options did not change the frames")
endif()
foreach(case IN ITEMS "2;384x576" "4;768x1152")
    list(GET case 0 n)
    list(GET case 1 geometry)
    set(name scale${n}_transformed)
    run_vkhost(${name} --opengl --internal-resolution ${n} --hash-sample ${n} ${transform_options})
    check_run(${name} 300 REFERENCE software_transformed)
    check_gl_counters(${name})
    check_gl_renderer(${name})
    require_log(${name} "SET_GEOMETRY ${geometry}")
    check_scales(${name} ${n}x)
endforeach()

# live_bob, live_none (Vulkan's): live changes 1x -> 2x -> 4x -> 1x (as from RetroArch's Quick Menu), each frame at its
# scale, only SET_GEOMETRY (never SET_SYSTEM_AV_INFO), deinterlacing on and off (weave: the composite keeps the other
# field through the rescale; the menu is progressive, so the rescale in weave is pinned by the scene "Scene: a live
# internal resolution change keeps the woven field at the sample points" and the pipelined GL pins "Scene (GL,
# pipelined): the rescale's writes come before the frame's compose writes" and "Scene (GL, pipelined): the rescale
# comes before a pending composite clear"). OpenGL's debug output stands in for Vulkan's synchronization validation,
# and each change is applied with one glFinish (D5): 3 waits, no fallback.
run_vkhost(software_weave --option brimir_deinterlace_mode=none)
check_software_reference(software_weave)
foreach(deinterlacing IN ITEMS bob none)
    set(name live_${deinterlacing})
    set(reference software)
    if(deinterlacing STREQUAL "none")
        set(reference software_weave)
    endif()
    run_vkhost(${name} --opengl --hash-sample 1 --option brimir_deinterlace_mode=${deinterlacing}
               --set-option-at 100 brimir_internal_resolution=2 --set-option-at 160 brimir_internal_resolution=4
               --set-option-at 220 brimir_internal_resolution=1)
    check_run(${name} 300 REFERENCE ${reference})
    check_gl_counters(${name})
    check_gl_renderer(${name})
    require_log(${name} "SET_SYSTEM_AV_INFO calls 0, SET_GEOMETRY calls 4")
    string(REGEX MATCHALL "SET_GEOMETRY [0-9]+x[0-9]+" geometries "${${name}_err}")
    if(NOT "${geometries}" STREQUAL
       "SET_GEOMETRY 320x224;SET_GEOMETRY 640x448;SET_GEOMETRY 1280x896;SET_GEOMETRY 320x224")
        fail(${name} "SET_GEOMETRY sequence '${geometries}', expected 320x224, 640x448, 1280x896, 320x224")
    endif()
    check_scales(${name} 1x 2x 4x 1x)
    require_log(${name} "waits for option changes 3, fallbacks 0([^0-9]|$)")
endforeach()

# live_hidden (Vulkan's deferred_hidden, without the late reads, which OpenGL has no counterpart of; Review Focus 1):
# hidden frames (run 100 is one) and weave, live changes 1x -> 4x -> 2x. A change waits for a shown frame; the hidden
# frames record at the old scale and the next shown frame weaves against them.
set(hide_none --hide-every 2 --option brimir_deinterlace_mode=none)
run_vkhost(software_hidden_none ${hide_none})
check_software_reference(software_hidden_none)
run_vkhost(live_hidden --opengl --hash-sample 1 ${hide_none}
           --set-option-at 100 brimir_internal_resolution=4 --set-option-at 160 brimir_internal_resolution=2)
check_run(live_hidden 300 REFERENCE software_hidden_none)
check_gl_counters(live_hidden)
check_gl_renderer(live_hidden)
require_log(live_hidden "vkhost: 180 hidden frames")
check_scales(live_hidden 1x 4x 2x)

# runahead_scale2 (no Vulkan check): run-ahead at 2x (hidden frames, the second instance declining to load).
run_vkhost(runahead_scale2 --opengl --runahead --internal-resolution 2 --hash-sample 2)
check_run(runahead_scale2 300 REFERENCE software_runahead)
check_gl_counters(runahead_scale2)
check_gl_renderer(runahead_scale2)
require_log(runahead_scale2 "second instance declined to load 2 times")
check_scales(runahead_scale2 2x)

# hidden_scale2 (Vulkan's): hidden frames at 2x, recorded at the current scale (the next shown frame weaves against
# them).
run_vkhost(hidden_scale2 --opengl --internal-resolution 2 --hash-sample 2 ${hide_none})
check_run(hidden_scale2 300 REFERENCE software_hidden_none)
check_gl_counters(hidden_scale2)
check_gl_renderer(hidden_scale2)
require_log(hidden_scale2 "vkhost: 180 hidden frames")
require_log(hidden_scale2 "Internal resolution: frames at 2x")
forbid_log(hidden_scale2 "frames at 1x")

# reset_in_run_scale2 (Vulkan's): a driver reinit from inside retro_run at 2x, the requested scale allocated again on
# the new context.
run_vkhost(reset_in_run_scale2 --opengl --internal-resolution 2 --hash-sample 2 --reset-in-run 150)
check_run(reset_in_run_scale2 300)
check_gl_counters(reset_in_run_scale2)
check_gl_renderer(reset_in_run_scale2)
check_reattached(reset_in_run_scale2 0)
require_log(reset_in_run_scale2 "Internal resolution: frames at 2x")
forbid_log(reset_in_run_scale2 "frames at 1x")

# reset_in_run_live (no Vulkan check; Review Focus 2): a live 1x -> 4x change in the run of a driver reinit: every
# frame equal at the sample points, 4x from the change on. The host reinits inside the run's GET_VARIABLE_UPDATE, before
# the core reads the change, so the new context attaches at 1x and the change is then applied live with its one wait;
# the order of Review Focus 2 (the change read first, then the reset's attach at 4x with no wait) is pinned only by the
# [gl] case "GL output: a scale change before a context reset applies at the attach, without a wait".
run_vkhost(reset_in_run_live --opengl --hash-sample 1 --set-option-at 150 brimir_internal_resolution=4
           --reset-in-run 150)
check_run(reset_in_run_live 300)
check_gl_counters(reset_in_run_live)
check_gl_renderer(reset_in_run_live)
check_reattached(reset_in_run_live 0)
check_scales(reset_in_run_live 1x 4x)
require_log(reset_in_run_live "waits for option changes 1, fallbacks 0([^0-9]|$)")

# vdp1_nx_context_loss (OpenGL only, as context_loss above: Vulkan's host loses no device; Review Focus 2 of plan 4b;
# plan 4a's context_loss_scale2, the same run): a context lost at 2x with VDP1 upscaling live keeps 2x on the new
# context, with the N x sprite surface made again there (the lost one forgotten); the frames from the loss's on may
# differ for a few (the VDP1 work forgotten with the context, decision 11 of plan 3b), the rest are identical at the
# sample points.
run_vkhost(vdp1_nx_context_loss --opengl --internal-resolution 2 --hash-sample 2 --reset-context-at 120)
check_run(vdp1_nx_context_loss 300 ALLOWED 4 FROM 60)
check_loss_window(vdp1_nx_context_loss software 60)
check_gl_counters(vdp1_nx_context_loss)
check_gl_renderer(vdp1_nx_context_loss)
check_reattached(vdp1_nx_context_loss 1)
require_log_count(vdp1_nx_context_loss "VDP1 upscaling: sprite surface at 2x \\(20 MiB\\)" 2)
require_log(vdp1_nx_context_loss "Internal resolution: frames at 2x")
forbid_log(vdp1_nx_context_loss "frames at 1x")

# draw_only_scale4 (Vulkan's copy_only_scale4): the draw-only output ignores the option: native frames, identical to
# software, and the reason logged (D12).
run_vkhost(draw_only_scale4 --opengl --fake-gl-version 3.3 --internal-resolution 4 --hash-sample 4)
check_run(draw_only_scale4 300)
check_gl_counters(draw_only_scale4)
check_software_renderer(draw_only_scale4)
require_log(draw_only_scale4 "using draw-only frame output")
require_log(draw_only_scale4
    "Internal resolution 4x needs the OpenGL VDP2 renderer; frames stay native with the draw-only frame output")
require_log(draw_only_scale4 "Internal resolution: frames at 1x")
forbid_log(draw_only_scale4 "frames at [2-4]x")

# alloc_fail (Vulkan's): a GPU short of memory (the core's allocations above 64 MiB refused: 4x needs 154 MiB of
# layers and composite, 2x 39): 4x at load falls back to 1x, a live change to 2x works, a live change back to 4x keeps
# 2x; the frames stay correct, and a refused allocation leaves no GL error behind (the counters' debug output).
run_vkhost(alloc_fail --opengl --internal-resolution 4 --hash-sample 4 --fail-alloc-above 64
           --set-option-at 150 brimir_internal_resolution=2 --set-option-at 200 brimir_internal_resolution=4)
check_run(alloc_fail 300)
check_gl_counters(alloc_fail)
check_gl_renderer(alloc_fail)
require_log(alloc_fail "vkhost: opengl: glTexStorage3D of 132 MiB refused \\(--fail-alloc-above\\)")
require_log(alloc_fail "VDP2 internal resolution: requested 4x, using 1x")
require_log(alloc_fail "Internal resolution 4x could not be allocated; staying at 2x")
require_log(alloc_fail "SET_SYSTEM_AV_INFO calls 0,")
check_scales(alloc_fail 1x 2x)

# lowvram_base, lowvram_a, lowvram_b, lowvram_c (Vulkan's): the core's live GL memory capped
# (--fail-alloc-total-above) relative to M, a 4x run's memory after its last frame with VDP1 upscaling off. M + 24 MiB
# (plan 4b): the VDP1 N x buffers (80.25 MiB) do not fit; M + 100 MiB: they fit, VDP2's N x sprite layers (88 MiB) do
# not. Both: VDP1 upscaling off at 4x (logged; the N x line counts no N x sprite frame), the renderers and the scale
# stay. M - 40 MiB: 4x does not fit next to the VDP1 back half: a lower internal resolution with VDP1 still on the
# GPU. The frames stay correct at the sample points. Every refused allocation leaves no GL error behind (the
# counters' debug output).
run_vkhost(lowvram_base --opengl --internal-resolution 4 --hash-sample 4 --option brimir_vdp1_upscaling=disabled)
check_run(lowvram_base 300)
check_gl_counters(lowvram_base)
check_gl_renderer(lowvram_base)
check_scales(lowvram_base 4x)
string(REGEX MATCH "core device memory: ([0-9]+)\\.[0-9] MiB after the last frame" ignored "${lowvram_base_err}")
set(lowvram_m "${CMAKE_MATCH_1}")
if(lowvram_m STREQUAL "")
    fail(lowvram_base "no core device memory line")
endif()
math(EXPR lowvram_cap_a "${lowvram_m} + 24")
math(EXPR lowvram_cap_b "${lowvram_m} + 100")
foreach(cap IN ITEMS a b)
    set(name lowvram_${cap})
    run_vkhost(${name} --opengl --internal-resolution 4 --hash-sample 4 --fail-alloc-total-above ${lowvram_cap_${cap}})
    check_run(${name} 300)
    check_gl_counters(${name})
    check_gl_renderer(${name})
    require_log(${name} "N x sprite frames shown 0, hidden 0")
    require_log(${name} "VDP1 upscaling off at this internal resolution")
    check_scales(${name} 4x)
endforeach()
require_log(lowvram_a "the 4x sprite surface could not be allocated")
require_log(lowvram_b "the 4x sprite layers \\(88 MiB\\) could not be allocated")
math(EXPR lowvram_cap_c "${lowvram_m} - 40")
run_vkhost(lowvram_c --opengl --internal-resolution 4 --hash-sample 4 --fail-alloc-total-above ${lowvram_cap_c})
check_run(lowvram_c 300)
check_gl_counters(lowvram_c)
require_log(lowvram_c "OpenGL VDP2 renderer active")
forbid_log(lowvram_c "OpenGL VDP2 renderer (unavailable|off)")
require_log(lowvram_c "OpenGL VDP1 renderer active \\(VDP1 on the GPU\\)")
require_log(lowvram_c "VDP1 on the GPU unavailable at 4x; trying 3x")
require_log(lowvram_c "VDP2 internal resolution: requested 4x, using [123]x")
forbid_log(lowvram_c "frames at 4x")
# memory_scale4 (no Vulkan check): 4x costs the scaled VDP2 resources (144.4 MiB) and the 4x output texture (4.1 MiB)
# over 1x: M minus the 1x run's memory (the opengl run's) is 147-150 MiB.
gl_memory_tenths(lowvram_base memory_scale4)
gl_memory_tenths(opengl memory_scale1)
math(EXPR memory_extra "${memory_scale4} - ${memory_scale1}")
if(memory_extra LESS 1470 OR memory_extra GREATER 1500)
    set(memory_scale4_err "${lowvram_base_err}") # fail() prints the 4x run's log
    fail(memory_scale4 "4x takes ${memory_extra} tenths of a MiB more than 1x (the opengl run), expected 1470-1500")
endif()
message(STATUS "lowvram: M ${lowvram_m} MiB at 4x; caps M + 24 and M + 100: upscaling off at 4x; M - 40: a lower "
               "scale, VDP1 still on the GPU; memory_scale4: 4x takes ${memory_extra} tenths of a MiB more than 1x")
# vdp1_nx_memory (no Vulkan check; plan 4b): VDP1 upscaling at 4x costs VDP1's N x buffers (80.25 MiB: the 80 MiB
# surface and its unit buffers) and VDP2's N x sprite layers (88 MiB) over M: 1680-1685 tenths of a MiB (1682
# measured on AMD).
run_vkhost(vdp1_nx_memory --opengl --internal-resolution 4 --hash-sample 4)
check_run(vdp1_nx_memory 300)
check_gl_counters(vdp1_nx_memory)
check_gl_renderer(vdp1_nx_memory)
require_log(vdp1_nx_memory "VDP1 upscaling: sprite surface at 4x \\(80 MiB\\)")
forbid_log(vdp1_nx_memory "VDP1 upscaling off")
gl_memory_tenths(vdp1_nx_memory memory_nx4)
math(EXPR memory_nx "${memory_nx4} - ${memory_scale4}")
if(memory_nx LESS 1680 OR memory_nx GREATER 1685)
    fail(vdp1_nx_memory "VDP1 upscaling at 4x takes ${memory_nx} tenths of a MiB over lowvram_base, expected \
1680-1685")
endif()
message(STATUS "vdp1_nx_memory: VDP1 upscaling at 4x takes ${memory_nx} tenths of a MiB over lowvram_base")

# scale_restore_lost (Vulkan's): memory pressure for one retro_run (allocations above 30 MiB refused in run 150) at a
# live 2x -> 4x: 4x does not fit and the 2x layers (freed first) cannot be allocated again, so the VDP2 back half is
# lost. The output detaches the renderer and attaches it again in the same run (still under pressure: 1x, VDP1 in
# software) instead of freezing the picture: that one frame repeats, every other one equals software at the sample
# points.
set(restore_lost_args --internal-resolution 2 --set-option-at 150 brimir_internal_resolution=4 --fail-alloc-above 30
                      --fail-alloc-runs 150 151)
run_vkhost(scale_restore_lost --opengl --hash-sample 2 ${restore_lost_args})
check_one_repeat(scale_restore_lost 90)
check_gl_counters(scale_restore_lost)
require_log(scale_restore_lost "its layers could not be allocated again")
require_log(scale_restore_lost "VDP2 back half lost at the internal resolution change")
require_log(scale_restore_lost "VDP2 internal resolution: requested 4x, using 1x")
require_log(scale_restore_lost "Internal resolution: frames at 1x")
forbid_log(scale_restore_lost "OpenGL VDP2 renderer unavailable")
# ... and after the pressure (scale_restore_lost_later): the requested 4x comes back with the scale restore (600 frames
# after the fallback), while VDP1 stays in software until the next attach.
run_vkhost(scale_restore_lost_later --opengl --frames 800 ${restore_lost_args})
if(NOT "${scale_restore_lost_later_code}" STREQUAL "0")
    fail(scale_restore_lost_later "brimir_vkhost exited with ${scale_restore_lost_later_code}")
endif()
check_gl_counters(scale_restore_lost_later)
require_log(scale_restore_lost_later "VDP2 back half lost at the internal resolution change")
require_log(scale_restore_lost_later "Internal resolution: restored 4x")
require_log(scale_restore_lost_later "Internal resolution: frames at 4x")
require_log(scale_restore_lost_later "VDP1 on the GPU unavailable; VDP1 in software")

# output_images_fail (Vulkan's; OpenGL's frame output has one texture where Vulkan has output images): the texture
# cannot be made above 3x, so a live 2x -> 4x keeps the renderer and the output at 2x (the texture is made before the
# renderer changes, D4); a live 3x then works.
run_vkhost(output_images_fail --opengl --internal-resolution 2 --hash-sample 2 --fail-output-images-above 3
           --set-option-at 150 brimir_internal_resolution=4 --set-option-at 200 brimir_internal_resolution=3)
check_run(output_images_fail 300)
check_gl_counters(output_images_fail)
check_gl_renderer(output_images_fail)
require_log(output_images_fail "vkhost: opengl: glTexImage2D of a 1280x896 texture refused")
require_log(output_images_fail
    "Internal resolution 4x: creating the 1280x896 output texture failed: GL_OUT_OF_MEMORY; staying at 2x")
check_scales(output_images_fail 2x 3x)
# ... and at load (output_images_fail_load: 4x requested, the texture at most 2x wide): the attach tries 4x, 3x, then
# 2x for the texture and attaches the renderer at the output's scale. Vulkan's output_images_fail_grow has no
# counterpart (OpenGL has no sync index ring).
run_vkhost(output_images_fail_load --opengl --internal-resolution 4 --hash-sample 4 --fail-output-images-above 2)
check_run(output_images_fail_load 300)
check_gl_counters(output_images_fail_load)
check_gl_renderer(output_images_fail_load)
require_log(output_images_fail_load
    "Internal resolution 4x: creating the 1280x896 output texture failed: GL_OUT_OF_MEMORY; at most 2x")
require_log(output_images_fail_load "vkhost: opengl: glTexImage2D of a 960x672 texture refused")
require_log(output_images_fail_load "VDP2 internal resolution: requested 4x, using 2x")
check_scales(output_images_fail_load 2x)

# output_images_backoff (Vulkan's): every output texture fails in runs 100 .. 159 and the rotation changes at run 100
# (1x: no lower scale to fall back to): the frontend repeats its frame while the core retries the new size after 1, 2,
# 4, 8, 16, 32 runs (tries in runs 100, 101, 103, 107, 115, 131 fail; 163 succeeds). Recorded frames 40 .. 102 (runs
# 100 .. 162) repeat frame 39; the other frames equal software. The frames not presented log the frame output's
# failure once (check_gl_renderer's UNPRESENTED).
set(rotate_at_100 --set-option-at 100 brimir_rotation=90)
run_vkhost(software_rotate_at_100 ${rotate_at_100})
check_software_reference(software_rotate_at_100)
run_vkhost(output_images_backoff --opengl --fail-output-images-runs 100 160 ${rotate_at_100})
check_gl_counters(output_images_backoff)
check_gl_renderer(output_images_backoff UNPRESENTED)
require_log(output_images_backoff "recorded 300 frames \\(237 hardware\\)")
require_log(output_images_backoff "OpenGL frame output: output textures created 2, failed 6, retries backed off 57;")
require_log(output_images_backoff "the same request is retried after a backoff")
if(NOT "${output_images_backoff_code}" STREQUAL "0")
    fail(output_images_backoff "brimir_vkhost exited with ${output_images_backoff_code}")
endif()
check_repeats(output_images_backoff software_rotate_at_100 40 102)
# ... output_images_backoff_4x (Vulkan's): the fallback of a failed size change is backed off too (each scale keeps
# its own backoff): at 4x every output texture fails in runs 100 .. 159 and the overscan crop changes at run 100, so
# the new size fails at 4x and then in the fallback at 3x, 2x and 1x, each scale tried only in runs 100, 101, 103, 107,
# 115 and 131 (24 failures, 6 fallbacks); run 163 makes the 4x texture.
set(overscan_at_100_300 --set-option-at 100 brimir_overscan=2)
run_vkhost(software_overscan_at_100_300 ${overscan_at_100_300})
check_software_reference(software_overscan_at_100_300)
run_vkhost(output_images_backoff_4x --opengl --internal-resolution 4 --hash-sample 4 --fail-output-images-runs 100 160
           --option brimir_vdp1_upscaling=disabled ${overscan_at_100_300})
check_gl_counters(output_images_backoff_4x)
check_gl_renderer(output_images_backoff_4x UNPRESENTED)
require_log(output_images_backoff_4x "recorded 300 frames \\(237 hardware\\)")
# Vulkan's created 3: its context reset makes 1x output images before the attach makes the 4x ones; OpenGL's frame
# output makes its one texture only at the attach's fit, at 4x (then the 1152 x 768 one in run 163)
require_log(output_images_backoff_4x "output textures created 2, failed 24, ")
require_log(output_images_backoff_4x "waits for option changes [0-9]+, fallbacks 6([^0-9]|$)")
if(NOT "${output_images_backoff_4x_code}" STREQUAL "0")
    fail(output_images_backoff_4x "brimir_vkhost exited with ${output_images_backoff_4x_code}")
endif()
check_repeats(output_images_backoff_4x software_overscan_at_100_300 40 102)
# lowvram_on_short (Vulkan's): VDP1 upscaling active at 4x when the output texture of a size change (the overscan crop
# at run 100) cannot be made: FallBackOutput's suspend (SuspendVdp1Upscaling, after the texture's refusal) turns
# upscaling off at 4x, its memory first, and the scale stays (not a lower scale with upscaling). Not the suspend before
# a frame after VDP1 ops that could not be recorded (a late GL_OUT_OF_MEMORY; Review Focus 3), which Task 7's [gl] case
# pins. Vulkan's trigger (a memory cap 2 MiB above a 4x upscaling run's) cannot fire on OpenGL: GlFrameOutput::Fit
# deletes the old texture first and the cropped one is smaller (correction 6). The texture refused for two runs reaches
# the same fallback: run 100's turns upscaling off and then finds no scale's texture, run 101 tries 4x and, in a second
# fallback, the lower scales once more (each backed off to run 101 by run 100's failure), run 102 is backed off, run 103
# makes the 4x texture: two fallbacks, nine textures refused, and recorded frames 40-42 (runs 100-102) repeat frame 39
# (Vulkan's allows one frame anywhere: it keeps its old images). The frames not presented log the frame output's
# failure once (check_gl_renderer's UNPRESENTED; Vulkan's present never fails here).
run_vkhost(lowvram_on_short --opengl --internal-resolution 4 --hash-sample 4 --fail-output-images-runs 100 102
           ${overscan_at_100_300})
if(NOT "${lowvram_on_short_code}" STREQUAL "0")
    fail(lowvram_on_short "brimir_vkhost exited with ${lowvram_on_short_code}")
endif()
check_gl_counters(lowvram_on_short)
check_gl_renderer(lowvram_on_short UNPRESENTED)
require_log(lowvram_on_short "recorded 300 frames \\(297 hardware\\)")
require_log(lowvram_on_short "VDP1 upscaling: sprite surface at 4x")
require_log(lowvram_on_short "VDP1 upscaling off at 4x: the GPU is short of memory")
require_log(lowvram_on_short "output textures created 2, failed 9, retries backed off 1;")
require_log(lowvram_on_short "waits for option changes [0-9]+, fallbacks 2([^0-9]|$)")
check_scales(lowvram_on_short 4x)
check_repeats(lowvram_on_short software_overscan_at_100_300 40 42)
# ... restore_after_fallback (Vulkan's): at 4x the textures above 3x fail in runs 100 .. 399 and the overscan crop
# changes at run 100 (288 x 192 native: 1152 px wide at 4x): the output falls back to 3x for that frame, then 600 runs
# later (run 701) the requested 4x is tried again and restored. 800 frames.
set(overscan_at_100 --set-option-at 100 brimir_overscan=2 --frames 800)
run_vkhost(software_overscan_at_100 ${overscan_at_100})
list(LENGTH software_overscan_at_100_hashes restore_reference_count)
if(NOT restore_reference_count EQUAL 800)
    fail(software_overscan_at_100 "${restore_reference_count} frames recorded, expected 800")
endif()
run_vkhost(restore_after_fallback --opengl --internal-resolution 4 --hash-sample 4 --fail-output-images-above 3
           --fail-output-images-runs 100 400 ${overscan_at_100})
check_run(restore_after_fallback 800 REFERENCE software_overscan_at_100 FRAMES 800)
check_gl_counters(restore_after_fallback)
check_gl_renderer(restore_after_fallback)
require_log(restore_after_fallback
    "Internal resolution 4x: creating the 1152x768 output texture failed: GL_OUT_OF_MEMORY; using 3x")
require_log(restore_after_fallback "Internal resolution: trying 4x again \\(attempt 1 of 3\\)")
require_log(restore_after_fallback "Internal resolution: restored 4x")
require_log(restore_after_fallback "internal resolution restores tried 1, succeeded 1;")
require_log(restore_after_fallback "SET_SYSTEM_AV_INFO calls 0,")
check_scales(restore_after_fallback 4x 3x 4x)

# attach_fail, attach_fail_native (Vulkan's): the renderer cannot be attached at any scale (allocations above 8 MiB
# refused: the 2x texture, 1.1 MiB, is made, the renderer's resources at 2x and at 1x are not): the software renderer
# with the GPU output, and the reason the option has no effect logged (D12). The texture follows each software frame,
# so equal memory at 2x and at 1x pins that the failed attach left no renderer object behind.
run_vkhost(attach_fail --opengl --internal-resolution 2 --fail-alloc-above 8)
check_run(attach_fail 300)
check_gl_counters(attach_fail)
check_software_renderer(attach_fail)
require_log(attach_fail "OpenGL VDP2 renderer unavailable")
set(noop "Internal resolution 2x needs the OpenGL VDP2 renderer; frames stay native with the software renderer ")
string(APPEND noop "\\(the OpenGL VDP2 renderer is unavailable\\)")
require_log(attach_fail "${noop}")
forbid_log(attach_fail "creating the 640x448 output texture failed")
run_vkhost(attach_fail_native --opengl --internal-resolution 1 --fail-alloc-above 8)
check_run(attach_fail_native 300)
check_gl_counters(attach_fail_native)
check_software_renderer(attach_fail_native)
require_log(attach_fail_native "OpenGL VDP2 renderer unavailable")
forbid_log(attach_fail_native "needs the OpenGL VDP2 renderer") # 1x requested: nothing to note (D12)
string(REGEX MATCH "core device memory: [0-9.]+ MiB after the last frame" attach_memory "${attach_fail_err}")
string(REGEX MATCH "core device memory: [0-9.]+ MiB after the last frame" native_memory "${attach_fail_native_err}")
if(attach_memory STREQUAL "" OR NOT attach_memory STREQUAL native_memory)
    fail(attach_fail "'${attach_memory}' after a failed attach at 2x, '${native_memory}' at 1x: objects were kept")
endif()

# state_scale4 (Review Focus 4 of plan 4a and 5 of plan 4b; Vulkan saves at 1x only): neither the 4x composite nor the
# VDP1 N x sprite surface (VDP1 upscaling on) is saved, so the state after frame 100 at 4x matches software's (within
# brimir_state_diff's allowlist) and software loads it, every frame as from software's own state; opengl_loads_scale4
# (plan 4b): so does OpenGL at 1x (upscaling at 1x: no surface).
set(gl4_state "${state_dir}/opengl_scale4.state")
run_vkhost(state_scale4 --opengl --internal-resolution 4 --hash-sample 4 --save-state-at 100 "${gl4_state}")
check_run(state_scale4 300)
check_gl_counters(state_scale4 SAVES)
check_gl_renderer(state_scale4)
check_scales(state_scale4 4x)
require_log(state_scale4 "VDP1 upscaling: sprite surface at 4x \\(80 MiB\\)")
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${gl4_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(state_scale4 "the software- and OpenGL-saved (4x) states differ outside the allowlist (exit \
${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()
run_vkhost(software_loads_scale4 ${load_args} --load-state "${gl4_state}")
check_run(software_loads_scale4 0 REFERENCE software_loaded)
run_vkhost(opengl_loads_scale4 ${load_args} --opengl --load-state "${gl4_state}")
check_run(opengl_loads_scale4 300 REFERENCE software_loaded)
check_gl_counters(opengl_loads_scale4)
check_gl_renderer(opengl_loads_scale4)
check_gl_sync_counts(opengl_loads_scale4 0 0 0)
forbid_log(opengl_loads_scale4 "sprite surface at")

# VDP1 upscaling (plan 4b; brimir_vdp1_upscaling, enabled by default): the mirrors of vkhost_checks.cmake's VDP1
# upscaling checks, each named after the Vulkan check it mirrors, with the differences stated. At an internal
# resolution above 1 the VDP1 back half also draws the N x sprite surface, in the same record calls, and VDP2 decodes
# it (the N x sprite pass; compose reads its layers). The menu's VDP1 drawing is rect-path content, so its sample
# points stay identical to software. The N x line ("VDP1 upscaling: N x sprite frames shown S, hidden H; N x VDP1
# passes shown s, hidden h": gpu/common/vdp1_sync_summary.hpp, D13) counts the record calls since the attach, as
# Vulkan's counts its submits. OpenGL's hidden VDP1 N x passes also count FinishRun's ops-only records of shown runs,
# when there are any (OpenGL records every run's VDP1 work within the run; Vulkan's ops after a run's submit wait for
# the next one); those decode no sprite surface, so the hidden N x sprite frames are Vulkan's. In the menu every count
# equals Vulkan's (vdp1_nx_hidden on both: frames shown 360, hidden 180; passes shown 607, hidden 302). OpenGL's debug
# output stands in for Vulkan's synchronization validation.
#
# vdp1_nx_live (Vulkan's): live changes 1x -> 2x -> 4x -> 1x reallocate the surface (free first, logged), and the state
# saved at 2x equals software's (native FBRAM; Review Focus 5).
set(nx_state "${state_dir}/vdp1_nx.state")
run_vkhost(vdp1_nx_live --opengl --hash-sample 1 --save-state-at 100 "${nx_state}"
           --set-option-at 90 brimir_internal_resolution=2 --set-option-at 160 brimir_internal_resolution=4
           --set-option-at 220 brimir_internal_resolution=1)
check_run(vdp1_nx_live 300)
check_gl_counters(vdp1_nx_live SAVES)
check_gl_renderer(vdp1_nx_live)
check_gl_sync_counts(vdp1_nx_live 0 0 0)
require_log(vdp1_nx_live "SET_SYSTEM_AV_INFO calls 0,")
string(REGEX MATCHALL "VDP1 upscaling: sprite surface at [0-9]x \\([0-9]+ MiB\\)" nx_surfaces "${vdp1_nx_live_err}")
if(NOT "${nx_surfaces}" STREQUAL
   "VDP1 upscaling: sprite surface at 2x (20 MiB);VDP1 upscaling: sprite surface at 4x (80 MiB)")
    fail(vdp1_nx_live "sprite surfaces '${nx_surfaces}', expected 2x (20 MiB) then 4x (80 MiB)")
endif()
check_scales(vdp1_nx_live 1x 2x 4x 1x)
require_log(vdp1_nx_live "VDP1 upscaling: N x sprite frames shown [1-9][0-9]*, hidden 0; N x VDP1 passes shown [1-9]")
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${nx_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(vdp1_nx_live "the software- and VDP1-upscaling-saved states differ outside the allowlist (exit \
${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()

# vdp1_nx_hidden (Vulkan's): hidden frames draw and decode the surface too: every hidden record call carries the N x
# sprite pass (180 hidden frames, each with a VDP2 frame) and, with the BIOS's VDP1 drawing (not STAND_IN), VDP1 N x
# passes.
run_vkhost(software_hidden_bob --hide-every 2 --option brimir_deinterlace_mode=bob)
check_software_reference(software_hidden_bob)
run_vkhost(vdp1_nx_hidden --opengl --internal-resolution 2 --hash-sample 2 --hide-every 2
           --option brimir_deinterlace_mode=bob)
check_run(vdp1_nx_hidden 300 REFERENCE software_hidden_bob)
check_gl_counters(vdp1_nx_hidden)
check_gl_renderer(vdp1_nx_hidden)
require_log(vdp1_nx_hidden "vkhost: 180 hidden frames")
require_log(vdp1_nx_hidden "VDP1 upscaling: sprite surface at 2x \\(20 MiB\\)")
string(REGEX MATCH "N x sprite frames shown ([0-9]+), hidden ([0-9]+); N x VDP1 passes shown ([0-9]+), hidden ([0-9]+)"
       nx_counts "${vdp1_nx_hidden_err}")
if(nx_counts STREQUAL "" OR NOT CMAKE_MATCH_2 EQUAL 180)
    fail(vdp1_nx_hidden "'${nx_counts}': expected 180 hidden N x sprite frames")
endif()
if(NOT STAND_IN AND CMAKE_MATCH_4 LESS 180)
    fail(vdp1_nx_hidden "'${nx_counts}': expected at least 180 hidden VDP1 N x passes")
endif()
message(STATUS "vdp1_nx: VDP1 upscaling on, sample points identical to software (live 1x -> 2x -> 4x -> 1x, hidden "
               "frames: ${nx_counts}), the state at 2x equal to software's")

# vdp1_nx_off (Vulkan's): the option off: nothing N x (no surface, no N x pass), frames as with upscaling on (the menu
# is rect-path).
run_vkhost(vdp1_nx_off --opengl --internal-resolution 2 --hash-sample 2 --option brimir_vdp1_upscaling=disabled)
check_run(vdp1_nx_off 300)
check_gl_counters(vdp1_nx_off)
check_gl_renderer(vdp1_nx_off)
forbid_log(vdp1_nx_off "sprite surface at")
require_log(vdp1_nx_off "N x sprite frames shown 0, hidden 0; N x VDP1 passes shown 0, hidden 0")

# vdp1_nx_roundtrip (Vulkan's): a state round trip after every frame at 2x: a main or mesh slice whose loaded bytes
# equal what the GPU holds is not uploaded, so its N x blocks keep their detail instead of being rebuilt from native
# FBRAM. In the menu nothing changes between the save and the load: every load keeps all six.
run_vkhost(vdp1_nx_roundtrip --opengl --internal-resolution 2 --hash-sample 2 --state-roundtrip 1)
check_run(vdp1_nx_roundtrip 300)
check_gl_counters(vdp1_nx_roundtrip SAVES)
check_gl_renderer(vdp1_nx_roundtrip)
check_gl_sync_counts(vdp1_nx_roundtrip 0 0 0)
require_log(vdp1_nx_roundtrip "vkhost: 360 state round trips")
require_log(vdp1_nx_roundtrip "VDP1 state loads 360: main and mesh slices uploaded 0, kept 2160")

# vdp1_nx_toggle_weave, vdp1_nx_toggle_runahead (Vulkan's; Review Focus 4 of plan 4b): live option changes (as from
# RetroArch's Quick Menu): VDP1 upscaling off and on and the internal resolution, with weave (the composite keeps the
# other field) and with run-ahead (hidden frames and a second instance). Every frame at its sample points identical to
# software (no black field), only SET_GEOMETRY for the scale changes (never SET_SYSTEM_AV_INFO); the surface follows
# each change (free first). Run-ahead's hidden frames record at the old setting and the next shown frame applies the
# change: hidden N x sprite frames, and with the BIOS's VDP1 drawing (not STAND_IN) hidden VDP1 N x passes.
set(nx_toggles --internal-resolution 2 --set-option-at 80 brimir_vdp1_upscaling=disabled
               --set-option-at 120 brimir_vdp1_upscaling=enabled --set-option-at 160 brimir_internal_resolution=4
               --set-option-at 200 brimir_vdp1_upscaling=disabled --set-option-at 240 brimir_internal_resolution=3
               --set-option-at 260 brimir_vdp1_upscaling=enabled)
run_vkhost(vdp1_nx_toggle_weave --opengl --hash-sample 1 --option brimir_deinterlace_mode=none ${nx_toggles})
run_vkhost(vdp1_nx_toggle_runahead --opengl --hash-sample 1 --runahead ${nx_toggles})
check_run(vdp1_nx_toggle_weave 300 REFERENCE software_weave)
check_run(vdp1_nx_toggle_runahead 300 REFERENCE software_runahead)
foreach(name IN ITEMS vdp1_nx_toggle_weave vdp1_nx_toggle_runahead)
    check_gl_counters(${name})
    check_gl_renderer(${name})
    require_log(${name} "SET_SYSTEM_AV_INFO calls 0, SET_GEOMETRY calls 3")
    string(REGEX MATCHALL "VDP1 upscaling: sprite surface at [0-9]x \\([0-9]+ MiB\\)" nx_surfaces "${${name}_err}")
    set(want "VDP1 upscaling: sprite surface at 2x (20 MiB);VDP1 upscaling: sprite surface at 2x (20 MiB);")
    string(APPEND want "VDP1 upscaling: sprite surface at 4x (80 MiB);VDP1 upscaling: sprite surface at 3x (45 MiB)")
    if(NOT "${nx_surfaces}" STREQUAL "${want}")
        fail(${name} "sprite surfaces '${nx_surfaces}', expected 2x, 2x (off and on), 4x, 3x (off, 3x, on)")
    endif()
    check_scales(${name} 2x 4x 3x)
endforeach()
require_log(vdp1_nx_toggle_weave "waits for option changes [1-9]")
require_log(vdp1_nx_toggle_runahead "second instance ran 0 frames, 0 hardware frames, context none")
require_log(vdp1_nx_toggle_runahead "second instance declined to load 2 times")
set(hidden_passes "[1-9]")
if(STAND_IN)
    set(hidden_passes "[0-9]")
endif()
set(want "N x sprite frames shown [1-9][0-9]*, hidden [1-9][0-9]*; N x VDP1 passes shown [1-9][0-9]*, ")
string(APPEND want "hidden ${hidden_passes}")
require_log(vdp1_nx_toggle_runahead "${want}")
message(STATUS "vdp1_nx_toggle: live VDP1 upscaling off/on and 2x -> 4x -> 3x with weave and run-ahead, identical to "
               "software at the sample points, no SET_SYSTEM_AV_INFO")

# vdp1_nx_toggle_1x (Vulkan's): VDP1 upscaling toggled at 1x: no N x resources either way, so the changes wait for
# nothing.
run_vkhost(vdp1_nx_toggle_1x --opengl --set-option-at 80 brimir_vdp1_upscaling=disabled
           --set-option-at 120 brimir_vdp1_upscaling=enabled --set-option-at 160 brimir_vdp1_upscaling=disabled)
check_run(vdp1_nx_toggle_1x 300)
check_gl_counters(vdp1_nx_toggle_1x)
check_gl_renderer(vdp1_nx_toggle_1x)
forbid_log(vdp1_nx_toggle_1x "sprite surface at")
require_log(vdp1_nx_toggle_1x "waits for option changes 0, fallbacks 0([^0-9]|$)")

# vdp1_fill_* (Vulkan's): VDP1 crack fill (brimir_vdp1_crack_fill, disabled by default): its cover maps follow the
# option, VDP1 upscaling and the internal resolution (free first). The menu has no cracks, so every frame stays
# identical to software at its sample points; the state saved with it on equals software's (native FBRAM). At 1x it has
# no resources, so its changes wait for nothing.
set(fill_state "${state_dir}/gl_vdp1_fill.state")
set(fill_toggles --internal-resolution 2 --set-option-at 70 brimir_vdp1_crack_fill=enabled
                 --set-option-at 110 brimir_vdp1_upscaling=disabled --set-option-at 130 brimir_vdp1_upscaling=enabled
                 --set-option-at 160 brimir_internal_resolution=4 --set-option-at 200 brimir_vdp1_crack_fill=disabled
                 --set-option-at 230 brimir_internal_resolution=3 --set-option-at 250 brimir_vdp1_crack_fill=enabled)
run_vkhost(vdp1_fill_toggle --opengl --hash-sample 1 --save-state-at 100 "${fill_state}" ${fill_toggles})
run_vkhost(vdp1_fill_toggle_runahead --opengl --hash-sample 1 --runahead ${fill_toggles})
check_run(vdp1_fill_toggle 300)
check_run(vdp1_fill_toggle_runahead 300 REFERENCE software_runahead)
check_gl_counters(vdp1_fill_toggle SAVES)
check_gl_counters(vdp1_fill_toggle_runahead)
foreach(name IN ITEMS vdp1_fill_toggle vdp1_fill_toggle_runahead)
    check_gl_renderer(${name})
    forbid_log(${name} "VDP1 crack fill off")
    string(REGEX MATCHALL "VDP1 crack fill: cover maps at [0-9]x \\([0-9]+ MiB\\)" fill_maps "${${name}_err}")
    set(want "VDP1 crack fill: cover maps at 2x (16 MiB);VDP1 crack fill: cover maps at 2x (16 MiB);")
    string(APPEND want "VDP1 crack fill: cover maps at 4x (64 MiB);VDP1 crack fill: cover maps at 3x (36 MiB)")
    if(NOT "${fill_maps}" STREQUAL "${want}")
        fail(${name} "cover maps '${fill_maps}', expected 2x, 2x (upscaling off and on), 4x, 3x (off, 3x, on)")
    endif()
endforeach()
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${fill_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(vdp1_fill_toggle "the software- and VDP1-crack-fill-saved states differ outside the allowlist (exit "
                          "${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()
run_vkhost(vdp1_fill_toggle_1x --opengl --set-option-at 80 brimir_vdp1_crack_fill=enabled
           --set-option-at 160 brimir_vdp1_crack_fill=disabled)
check_run(vdp1_fill_toggle_1x 300)
check_gl_counters(vdp1_fill_toggle_1x)
forbid_log(vdp1_fill_toggle_1x "VDP1 crack fill")
require_log(vdp1_fill_toggle_1x "waits for option changes 0, fallbacks 0([^0-9]|$)")
run_vkhost(vdp1_fill_default --opengl --internal-resolution 2)
run_vkhost(vdp1_fill_off --opengl --internal-resolution 2 --option brimir_vdp1_crack_fill=disabled)
check_run(vdp1_fill_off 300 REFERENCE vdp1_fill_default)
forbid_log(vdp1_fill_default "VDP1 crack fill")
forbid_log(vdp1_fill_off "VDP1 crack fill")
message(STATUS "vdp1_fill: VDP1 crack fill off by default; live changes with upscaling off/on and 2x -> 4x -> 3x, also "
               "with run-ahead, identical to software at the sample points; the state saved with it on equal")

# vdp1_corners_*: VDP1 exact corners (brimir_vdp1_exact_corners, disabled by default) follow the option, the internal
# resolution, VDP1 upscaling and the SH-2 JIT, whose instructions the tracker doesn't see. Shapes may move by parts of
# a pixel; the menu has none that do at the sample points, so every frame stays identical to software there. The state
# saved with them on equals software's.
function(check_corners_log name)
    string(REGEX MATCHALL "VDP1 exact corners [^\r\n]*" corners "${${name}_err}")
    if(NOT "${corners}" STREQUAL "${ARGN}")
        fail(${name} "log lines '${corners}', expected '${ARGN}'")
    endif()
endfunction()
set(corners_on "VDP1 exact corners on")
set(corners_off "VDP1 exact corners off")
set(corners_jit "VDP1 exact corners have no effect with the SH-2 JIT")
set(corners_state "${state_dir}/gl_vdp1_corners.state")
set(corners_toggles --internal-resolution 2 --set-option-at 70 brimir_vdp1_exact_corners=enabled
                    --set-option-at 130 brimir_internal_resolution=1 --set-option-at 160 brimir_internal_resolution=4
                    --set-option-at 200 brimir_vdp1_exact_corners=disabled
                    --set-option-at 220 brimir_vdp1_exact_corners=enabled
                    --set-option-at 240 brimir_vdp1_upscaling=disabled)
run_vkhost(vdp1_corners_toggle --opengl --hash-sample 1 --save-state-at 100 "${corners_state}" ${corners_toggles})
run_vkhost(vdp1_corners_toggle_runahead --opengl --hash-sample 1 --runahead ${corners_toggles})
check_run(vdp1_corners_toggle 300)
check_run(vdp1_corners_toggle_runahead 300 REFERENCE software_runahead)
foreach(name IN ITEMS vdp1_corners_toggle vdp1_corners_toggle_runahead)
    check_corners_log(${name} ${corners_on} ${corners_off} ${corners_on} ${corners_off} ${corners_on} ${corners_off})
endforeach()
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${corners_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(vdp1_corners_toggle "the software- and VDP1-exact-corners-saved states differ outside the allowlist (exit "
                             "${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()
run_vkhost(vdp1_corners_jit --opengl --internal-resolution 2 --hash-sample 1
           --option brimir_vdp1_exact_corners=enabled --option brimir_sh2_jit=enabled
           --set-option-at 150 brimir_sh2_jit=disabled
           --set-option-at 200 brimir_sh2_jit=enabled)
check_run(vdp1_corners_jit 300)
check_corners_log(vdp1_corners_jit ${corners_jit} ${corners_on} ${corners_jit})
run_vkhost(vdp1_corners_jit_cache --opengl --internal-resolution 2 --option brimir_vdp1_exact_corners=enabled
           --option brimir_sh2_jit=enabled --option brimir_sh2_cache=enabled)
check_run(vdp1_corners_jit_cache 300 ALLOWED 300)
check_corners_log(vdp1_corners_jit_cache ${corners_on})
run_vkhost(vdp1_corners_1x --opengl --option brimir_vdp1_exact_corners=enabled)
run_vkhost(vdp1_corners_native --opengl --internal-resolution 2 --hash-sample 1
           --option brimir_vdp1_exact_corners=enabled --option brimir_vdp1_upscaling=disabled)
run_vkhost(vdp1_corners_software --option brimir_vdp1_exact_corners=enabled)
run_vkhost(vdp1_corners_default --opengl --internal-resolution 2)
run_vkhost(vdp1_corners_off --opengl --internal-resolution 2 --option brimir_vdp1_exact_corners=disabled)
check_run(vdp1_corners_1x 300)
check_run(vdp1_corners_native 300)
check_run(vdp1_corners_software 0)
check_run(vdp1_corners_off 300 REFERENCE vdp1_corners_default)
foreach(name IN ITEMS vdp1_corners_1x vdp1_corners_native vdp1_corners_software vdp1_corners_default vdp1_corners_off)
    check_corners_log(${name})
endforeach()
message(STATUS "vdp1_corners: VDP1 exact corners off by default; on and off with the option, 2x -> 1x -> 4x, VDP1 "
               "upscaling and the SH-2 JIT, also with run-ahead; the state saved with them on equal")

# runahead_live (no Vulkan check; plan 4a's final review, M5): a live 1x -> 2x during run-ahead (hidden frames, the
# second instance declining to load across the change), VDP1 upscaling on from the change. Vulkan's
# vdp1_nx_toggle_runahead combines run-ahead with live changes too.
run_vkhost(runahead_live --opengl --runahead --hash-sample 1 --set-option-at 100 brimir_internal_resolution=2)
check_run(runahead_live 300 REFERENCE software_runahead)
check_gl_counters(runahead_live)
check_gl_renderer(runahead_live)
require_log(runahead_live "second instance declined to load 2 times")
require_log(runahead_live "VDP1 upscaling: sprite surface at 2x \\(20 MiB\\)")
check_scales(runahead_live 1x 2x)

# gl_probe (vkhost_checks.cmake's gpu_vdp1_probe; plan 4b, D9): --probe at 2x with VDP1 upscaling. The VDP1 times of
# the VDP2 probe line, VDP1's GPU time from GL timestamps around its record calls, and the shown frames' GPU time
# (GlOutput's frame probe, "OpenGL probe: frame_gpu_us" lines the host collects into the summary's frame_gpu_us). Both
# means above 0 unless the context has no timestamps (the core's "VDP1 probe: no GPU timestamps" line, with the
# output's own and no frame_gpu_us). Under STAND_IN too: the stand-in draws no VDP1, but VDP1's record calls (the
# FBRAM upload, the readbacks, the N x rebuild) still do GPU work (1548.4 us on llvmpipe, plan 4b Task 9).
run_vkhost(gl_probe --opengl --probe --internal-resolution 2 --hash-sample 2)
check_run(gl_probe 300)
check_gl_counters(gl_probe)
check_gl_renderer(gl_probe)
require_log(gl_probe "probe: vdp1_front_us +median [0-9.]+ max [0-9.]+ mean [0-9.]+")
if("${gl_probe_err}" MATCHES "VDP1 probe: no GPU timestamps")
    require_log(gl_probe "OpenGL probe: no GPU timestamps on this context")
    forbid_log(gl_probe "probe: frame_gpu_us")
    message(STATUS "gl_probe: no GPU timestamps on this context (logged); vdp1_gpu_us and frame_gpu_us not measured")
else()
    forbid_log(gl_probe "OpenGL probe: no GPU timestamps")
    string(REGEX MATCH "probe: vdp1_gpu_us +median [0-9.]+ max [0-9.]+ mean ([0-9.]+)" ignored "${gl_probe_err}")
    set(vdp1_gpu_mean "${CMAKE_MATCH_1}")
    if(vdp1_gpu_mean STREQUAL "" OR vdp1_gpu_mean STREQUAL "0.0")
        fail(gl_probe "vdp1_gpu_us is not above 0 ('${vdp1_gpu_mean}') and the core did not log missing timestamps")
    endif()
    string(REGEX MATCH "vkhost: probe: frame_gpu_us   median [0-9.]+ max [0-9.]+ mean ([0-9.]+) p99 [0-9.]+"
           ignored "${gl_probe_err}")
    set(frame_gpu_mean "${CMAKE_MATCH_1}")
    if(frame_gpu_mean STREQUAL "" OR frame_gpu_mean STREQUAL "0.0")
        fail(gl_probe "frame_gpu_us is not above 0 ('${frame_gpu_mean}') and the core did not log missing timestamps")
    endif()
    message(STATUS "gl_probe: GPU time means (timestamps) at 2x: VDP1 ${vdp1_gpu_mean} us, frame ${frame_gpu_mean} us")
endif()

# compare_scale2 (vkhost_checks.cmake's --compare at 2x): the host's compare at 2x through the sample points, the
# OpenGL run required to present every frame at 2x. compare_vulkan_scale2: OpenGL's 2x frames against Vulkan's, whole
# frames, VDP1 upscaling at its default (enabled) on both sides (D8, plan 4b); skipped as compare_vk is.
execute_process(COMMAND "${VKHOST}" ${common_args} --compare opengl --internal-resolution 2 --hash-sample 2
                OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 300 frames identical")
    fail(compare_scale2 "--compare opengl --internal-resolution 2: exit \
${compare_code}\n${compare_out}\n${compare_err}")
endif()
string(REGEX MATCH "compare: OK[^\r\n]*" compare_line "${compare_out}")
message(STATUS "compare_scale2: ${compare_line}")
if(NOT VULKAN)
    message(STATUS "compare_vulkan_scale2: skipped (built without Vulkan)")
else()
    execute_process(COMMAND "${VKHOST}" ${common_args} --compare opengl-vulkan --internal-resolution 2
                    OUTPUT_VARIABLE compare_vk_out ERROR_VARIABLE compare_vk_err RESULT_VARIABLE compare_vk_code)
    if(compare_vk_code EQUAL 4)
        if("$ENV{BRIMIR_REQUIRE_VULKAN}" STREQUAL "1")
            fail(compare_vulkan_scale2 "no usable Vulkan device and BRIMIR_REQUIRE_VULKAN=1\n${compare_vk_out}")
        endif()
        message(STATUS "compare_vulkan_scale2: skipped (no usable Vulkan device)")
    elseif(NOT compare_vk_code EQUAL 0 OR NOT compare_vk_out MATCHES "compare: OK, 300 frames identical")
        fail(compare_vulkan_scale2 "--compare opengl-vulkan --internal-resolution 2: exit \
${compare_vk_code}\n${compare_vk_out}\n${compare_vk_err}")
    else()
        string(REGEX MATCH "compare: OK[^\r\n]*" compare_line "${compare_vk_out}")
        message(STATUS "compare_vulkan_scale2: ${compare_line}")
    endif()
endif()

file(REMOVE_RECURSE "${state_dir}")
