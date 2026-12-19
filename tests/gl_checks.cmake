# brimir_vkhost checks of the libretro OpenGL context (ctest entry brimir_vkhost_opengl, tests/CMakeLists.txt).
#
#   cmake -DVKHOST=<brimir_vkhost> -DSTATE_DIFF=<brimir_state_diff> -DBIOS=<US BIOS image> [-DVULKAN=ON] -P tests/gl_checks.cmake
#
# Runs the BIOS menu (no content) through the core loaded as a libretro core on the host's OpenGL provider (--opengl: a
# GL 4.3 core debug context of its own, its framebuffer as the frontend's) and compares the frame hashes with the
# software path in the design's frontend situations: refused context, another video driver, an older context (draw-only
# frame output, no usable context), driver reinits and context loss, hidden frames, run-ahead, rollback, state round
# trips (and a save refused with no context or another context current in retro_serialize) and states loaded across
# renderers (Vulkan's too with -DVULKAN=ON and a Vulkan device, which also compares the frames with the Vulkan
# renderer's: --compare opengl-vulkan). The OpenGL VDP renderer runs VDP1 on the GPU (plan 3b;
# one run keeps VDP1 in software, --software-vdp1), and its statistics lines give the sync submits of each run. Every
# OpenGL run must end with the host's GL counters at 0 (debug-output errors, GL calls outside retro_run and the context
# callbacks, draws into and binds of the frontend's framebuffer in hidden frames, unwrapped functions, GL 4.x calls
# under an older fake version).
# Prints GL_CHECKS_SKIPPED (ctest reports the test as skipped) when the BIOS or a GL 4.3 core context is missing (the
# host exits 4); with BRIMIR_REQUIRE_GL=1 a missing context fails instead.

cmake_minimum_required(VERSION 3.28)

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
function(check_gl_renderer name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "SOFTWARE_VDP1" "" "")
    require_log(${name} "OpenGL frame output ready")
    require_log(${name} "OpenGL VDP2 renderer active")
    require_log(${name} "vkhost: opengl: [^\r\n]*hidden frames without GL work 0([^0-9]|$)")
    foreach(regex IN ITEMS "falling back to software" "frontend video driver is not OpenGL" "OpenGL context unusable"
                           "using draw-only frame output" "OpenGL frame output failed" "OpenGL context still live"
                           "OpenGL VDP2 renderer (unavailable|off)" "VDP1 on the GPU unavailable"
                           "OpenGL: a GPU fence wait failed")
        forbid_log(${name} "${regex}")
    endforeach()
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

# check_run(name hardware [REFERENCE ref] [ALLOWED n] [FROM i]): exit code 0 and 300 frames, `hardware` of them read
# back from the frontend's framebuffer. Recorded frames FROM..299 (default 0) are compared with <ref>_hashes (default
# software); at most ALLOWED (default 0) of them may differ.
function(check_run name hardware)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "REFERENCE;ALLOWED;FROM" "")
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
    if(NOT count EQUAL 300)
        fail(${name} "${count} frames recorded, expected 300")
    endif()
    set(differences 0)
    set(first_difference "")
    foreach(i RANGE ${from} 299)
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
    require_log(${name} "recorded 300 frames \\(${hardware} hardware\\)")
    message(STATUS "${name}: 300 frames, ${differences} of frames ${from}..299 different from ${reference} "
                   "(allowed ${allowed}), ${hardware} hardware")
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

file(REMOVE_RECURSE "${state_dir}")
