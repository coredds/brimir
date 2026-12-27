# brimir_vkhost checks of the libretro Vulkan context (ctest entry brimir_vkhost_vulkan, tests/CMakeLists.txt).
#
#   cmake -DVKHOST=<brimir_vkhost> -DBIOS=<US BIOS image> -P tests/vkhost_checks.cmake
#
# Runs the BIOS menu (no content) through the core loaded as a libretro core and compares the frame hashes of the
# software path with the Vulkan path (the Vulkan VDP2 renderer on the compute output, or the software renderer where
# the context does not allow it) in several frontend situations. Prints VKHOST_CHECKS_SKIPPED (ctest reports the test
# as skipped) when the BIOS or a Vulkan device is missing; with BRIMIR_REQUIRE_VULKAN=1 a missing device fails
# instead. Every run with a Vulkan device must have the validation layer on (install it, or set
# BRIMIR_VKHOST_ALLOW_NO_VALIDATION=1 to only warn).

cmake_minimum_required(VERSION 3.28)

if(NOT VKHOST OR NOT EXISTS "${VKHOST}")
    message(FATAL_ERROR "VKHOST (brimir_vkhost) not found: ${VKHOST}")
endif()
if(NOT BIOS OR NOT EXISTS "${BIOS}")
    message("VKHOST_CHECKS_SKIPPED: no BIOS image (${BIOS}); see tests/fixtures/README.md")
    return()
endif()

set(common_args --bios "${BIOS}" --warmup 60 --frames 300 --hash)

# Save states written and loaded by the runs below.
string(RANDOM LENGTH 8 run_id)
set(state_dir "${CMAKE_CURRENT_BINARY_DIR}/vkhost_checks_${run_id}")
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

# A --rollback run (RetroArch's single-instance run-ahead) loads the state it has just saved every frame: every load
# must take CoreWrapper's reuse path. `err` is the run's stderr, where vkhost reports both counts.
function(require_rollback_reuse label err)
    string(REGEX MATCH "vkhost: ([0-9]+) rollbacks" count_line "${err}")
    set(count "${CMAKE_MATCH_1}")
    string(REGEX MATCH "vkhost: ([0-9]+) state loads reused the state just saved" reused_line "${err}")
    set(reused "${CMAKE_MATCH_1}")
    if(count_line STREQUAL "" OR reused_line STREQUAL "" OR count EQUAL 0 OR NOT reused STREQUAL count)
        message(FATAL_ERROR "${label}: '${count_line}' but '${reused_line}': every rollback must reuse the state just "
                            "saved\n${err}")
    endif()
endfunction()

# The software renderer's VDP render threads: the core starts them and the option turns them off before the first
# frame, so a threaded run logs "Disabling ..." only at the unload (after the last frame) and an unthreaded one before
# frame 0. `out` is the run's stdout (frame lines and the debug log); `expected` is threaded or unthreaded.
function(require_vdp_threading label out expected)
    string(FIND "${out}" "frame 0 " frame_pos)
    if(frame_pos EQUAL -1)
        message(FATAL_ERROR "${label}: no frame 0 line in the output")
    endif()
    foreach(vdp IN ITEMS VDP1 VDP2)
        string(FIND "${out}" "Enabling threaded ${vdp} rendering" enable_pos)
        string(FIND "${out}" "Disabling threaded ${vdp} rendering" disable_pos)
        if(enable_pos EQUAL -1 OR enable_pos GREATER frame_pos)
            message(FATAL_ERROR "${label}: threaded ${vdp} rendering was never enabled before frame 0\n${out}")
        endif()
        if(expected STREQUAL "unthreaded")
            if(disable_pos EQUAL -1 OR disable_pos GREATER frame_pos)
                message(FATAL_ERROR "${label}: ${vdp} still threaded at frame 0 (expected the option to turn it off)\n${out}")
            endif()
        else()
            if(NOT disable_pos EQUAL -1 AND disable_pos LESS frame_pos)
                message(FATAL_ERROR "${label}: ${vdp} unthreaded at frame 0 (expected threaded)\n${out}")
            endif()
        endif()
    endforeach()
endfunction()

# A run with the host's Vulkan device: validation on, no validation errors, no queue-lock violations, no presentation
# in hidden frames, at most one submit per retro_run.
function(check_vulkan_counters name)
    if("${${name}_err}" MATCHES "validation off")
        if("$ENV{BRIMIR_VKHOST_ALLOW_NO_VALIDATION}" STREQUAL "1")
            message(WARNING "${name}: the Vulkan validation layer is not installed: 'validation errors 0' proves nothing")
        else()
            fail(${name} "the Vulkan validation layer is not installed (install it, or set BRIMIR_VKHOST_ALLOW_NO_VALIDATION=1)")
        endif()
    endif()
    require_log(${name} "queue-lock violations 0,")
    require_log(${name} "hidden-frame GPU calls 0,")
    require_log(${name} "validation errors 0,")
    require_log(${name} "max submits per retro_run [01]([^0-9]|$)")
    # GPU stage 2: no submit or wait outside the allowed list (sync submits and their waits in retro_run, fence waits
    # in retro_serialize, the context callbacks)
    require_log(${name} "submits: sync [0-9]+, context [0-9]+, refused [0-9]+, ops-only after refused [0-9]+, outside 0;")
    require_log(${name} "outside the allowed list 0")
    require_log(${name} "core device memory: [0-9.]+ MiB after the last frame, peak [0-9.]+ MiB, [0-9]+ allocations")
endfunction()

# VDP1 on the GPU: the sync submits vkhost saw (the core's logged sync fence) are the ones the core counted (reads,
# saves, detaches, dumps; the detach in context_destroy included), and none was for a read or a save.
function(check_sync_counts name)
    string(REGEX MATCH "VDP1 on the GPU: [0-9]+ ops-only submits, ([0-9]+) sync submits \\(reads 0, saves 0," core "${${name}_err}")
    if(core STREQUAL "")
        fail(${name} "no 'VDP1 on the GPU: ... sync submits (reads 0, saves 0, ...' line")
    endif()
    set(core_syncs "${CMAKE_MATCH_1}")
    string(REGEX MATCH "submits: sync ([0-9]+)," host "${${name}_err}")
    if(NOT host OR NOT CMAKE_MATCH_1 STREQUAL core_syncs)
        fail(${name} "vkhost saw '${host}', the core counted ${core_syncs} sync submits")
    endif()
endfunction()
# VDP2 ran on the GPU for the whole run (the Vulkan VDP2 renderer attached at every context, never reverted).
function(check_vdp2_renderer name)
    require_log(${name} "Vulkan VDP2 renderer active")
    require_log(${name} "peak [0-9.]*[1-9][0-9.]* MiB, [1-9][0-9]* allocations")
    forbid_log(${name} "Vulkan VDP2 renderer (unavailable|off)")
    forbid_log(${name} "Vulkan frame output failed")
endfunction()

# ... and the software renderer: the Vulkan VDP2 renderer was never installed.
function(check_software_renderer name)
    forbid_log(${name} "Vulkan VDP2 renderer active")
endfunction()

# check_run(name hardware [REFERENCE ref] [ALLOWED n] [FROM i] [FRAMES f]): exit code 0 and f (default 300) frames,
# `hardware` of them read back from set_image. Recorded frames FROM..f-1 (default 0) are compared with <ref>_hashes
# (default software); at most ALLOWED (default 0) of them may differ.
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

# An operational exception: recorded frame `index` repeats frame index - 1 exactly (a dupe: the frame was lost with
# its device or output) and every other frame is identical to software; 299 frames come from set_image.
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
set(vk_state "${state_dir}/vulkan.state")

run_vkhost(software --save-state-at 100 "${sw_state}")
check_software_reference(software)
if(NOT EXISTS "${sw_state}")
    fail(software "no state saved")
endif()
# The device report (src/libretro/device_report.hpp), once per content load: no Vulkan device seen.
set(device_report_software
    "Device report: renderer software; GPU \"none\"; Vulkan API none \\(renderer needs 1\\.2\\); host threads [1-9][0-9]*; fallback \"none\"")
require_log(software "${device_report_software}")
string(REGEX MATCHALL "Device report: " device_reports "${software_err}")
list(LENGTH device_reports device_report_count)
if(NOT device_report_count EQUAL 1)
    fail(software "${device_report_count} device report lines, expected 1")
endif()
string(REGEX MATCH "Device report: [^\r\n]*" software_device_report "${software_err}")
message(STATUS "software: ${software_device_report}")
# retro_get_system_info: an ST-V set is a .zip or .7z the core opens itself. Without block_extract RetroArch
# (need_fullpath) extracts an archive before loading it and fails on an ST-V set, which holds no file of a supported
# extension. The .info file, which RetroArch's file browser goes by, names the same extensions.
set(content_extensions "chd|cue|ccd|mds|iso|m3u|zip|7z")
string(REPLACE "|" "\\|" content_regex "${content_extensions}")
require_log(software "vkhost: content need_fullpath 1 block_extract 1 extensions ${content_regex}\n")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../resources/info/brimir_libretro.info" info_extensions
     REGEX "^supported_extensions = ")
if(NOT info_extensions STREQUAL "supported_extensions = \"${content_extensions}\"")
    message(FATAL_ERROR "resources/info/brimir_libretro.info: ${info_extensions}, not ${content_extensions}")
endif()

# ram_view: RETRO_MEMORY_SYSTEM_RAM is the 2 MiB Beetle-compatible work RAM view (Low at 0, High at 0x100000; the
# memory map's two descriptors point into it) and the core declares achievements. A frontend write into the view (as
# RetroArch's cheats and memory editor do) reaches work RAM: the view is republished from work RAM after every frame,
# so the bytes would be gone 200 frames later otherwise. The BIOS menu does not use these bytes. No Vulkan needed.
execute_process(
    COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 301
            --dump-view-at 99 0x1FFF00 4 --write-view-at 100 0x1FFF00 a1b2c3d4 --write-view-at 100 0x0FFF00 0102
            --dump-view-at 300 0x1FFF00 4 --dump-view-at 300 0x0FFF00 2
    OUTPUT_VARIABLE ram_view_out ERROR_VARIABLE ram_view_err RESULT_VARIABLE ram_view_code)
set(ram_view_expected
    "RETRO_MEMORY_SYSTEM_RAM 2097152 bytes, achievements supported, memory map 2 descriptors"
    "memory map 0: flags 0x4 start 0x00200000 len 0x100000 \\(WRAML\\) -> RETRO_MEMORY_SYSTEM_RAM \\+ 0x0[\r\n]"
    "memory map 1: flags 0x4 start 0x06000000 len 0x100000 \\(WRAMH\\) -> RETRO_MEMORY_SYSTEM_RAM \\+ 0x100000[\r\n]")
if(NOT ram_view_code EQUAL 0)
    message(FATAL_ERROR "ram_view: exit ${ram_view_code}\n${ram_view_err}")
endif()
foreach(regex IN LISTS ram_view_expected)
    if(NOT "${ram_view_err}" MATCHES "${regex}")
        message(FATAL_ERROR "ram_view: expected '${regex}' in the log\n${ram_view_err}")
    endif()
endforeach()
foreach(line IN ITEMS "view frame 99 offset 0x1fff00: 00 00 00 00" "view frame 300 offset 0x1fff00: a1 b2 c3 d4"
                      "view frame 300 offset 0x0fff00: 01 02")
    string(FIND "${ram_view_out}" "${line}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "ram_view: expected '${line}' on stdout\n${ram_view_out}")
    endif()
endforeach()
message(STATUS "ram_view: 2 MiB view, memory map into it, achievements declared, frontend writes reach work RAM")

# save_ram_without_content: a session without content (RetroArch: Load Core, Start Core) exposes no save RAM, so the
# frontend neither loads nor writes <core name>.srm (--save-dir models RetroArch's .srm handling). The Galaxy A56 got a
# Brimir.srm of 32 KiB of zeros (unformatted backup RAM) from such a session. No Vulkan needed.
set(srm_dir "${state_dir}/srm")
file(MAKE_DIRECTORY "${srm_dir}")
run_vkhost(save_ram_without_content --save-dir "${srm_dir}")
if(NOT save_ram_without_content_code EQUAL 0)
    fail(save_ram_without_content "exit ${save_ram_without_content_code}")
endif()
require_log(save_ram_without_content "vkhost: srm: the core exposes no save RAM after retro_load_game: [^\r\n]*Brimir\\.srm not loaded")
require_log(save_ram_without_content "vkhost: srm: the core exposes no save RAM: [^\r\n]*Brimir\\.srm not saved")
if(EXISTS "${srm_dir}/Brimir.srm")
    fail(save_ram_without_content "Brimir.srm was written")
endif()
message(STATUS "save_ram_without_content: no save RAM exposed, no Brimir.srm written")

# save_ram_with_content: a content session still exposes its formatted 32 KiB save RAM and the frontend saves it as
# <content name>.srm. The content is a generated audio CD: one second of raw CD audio (75 sectors of 2352 bytes, no NUL
# byte needed) behind a CUE sheet, which LoadGame accepts as a disc.
set(disc_dir "${state_dir}/disc")
file(MAKE_DIRECTORY "${disc_dir}")
string(REPEAT "A" 176400 audio_track)
file(WRITE "${disc_dir}/track.bin" "${audio_track}")
file(WRITE "${disc_dir}/test disc.cue" "FILE \"track.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n")
set(content_srm_dir "${state_dir}/srm_content")
file(MAKE_DIRECTORY "${content_srm_dir}")
run_vkhost(save_ram_with_content --game "${disc_dir}/test disc.cue" --save-dir "${content_srm_dir}" --autosave-every 100)
if(NOT save_ram_with_content_code EQUAL 0)
    fail(save_ram_with_content "exit ${save_ram_with_content_code}")
endif()
require_log(save_ram_with_content "vkhost: srm: save RAM after retro_load_game: 32768 bytes, formatted")
# The option holds for the disc being loaded, not only for the next one (0.17.1 and older read it after the load)
require_log(save_ram_with_content "Disc: copied into memory in the background")
run_vkhost(preload_off --game "${disc_dir}/test disc.cue" --option brimir_cd_preload=disabled)
if(NOT preload_off_code EQUAL 0)
    fail(preload_off "exit ${preload_off_code}")
endif()
require_log(preload_off "Disc: read from the file")
if(NOT preload_off_hashes STREQUAL save_ram_with_content_hashes)
    fail(preload_off "other frames than with the disc copied into memory")
endif()
message(STATUS "preload_off: Preload Disc to RAM = OFF is used for the disc being loaded")
require_log(save_ram_with_content "vkhost: srm: no [^\r\n]*test disc\\.srm")
require_log(save_ram_with_content "vkhost: srm: saved [^\r\n]*test disc\\.srm \\(32768 bytes, formatted")
set(content_srm "${content_srm_dir}/test disc.srm")
if(NOT EXISTS "${content_srm}")
    fail(save_ram_with_content "test disc.srm was not written")
endif()
file(SIZE "${content_srm}" content_srm_size)
file(READ "${content_srm}" content_srm_header LIMIT 16)
if(NOT content_srm_size EQUAL 32768 OR NOT content_srm_header STREQUAL "BackUpRam Format")
    fail(save_ram_with_content "test disc.srm: ${content_srm_size} bytes, header '${content_srm_header}'")
endif()
message(STATUS "save_ram_with_content: formatted 32 KiB save RAM exposed, test disc.srm saved formatted")

# av_info_region: the frame rate of the disc's region comes from retro_get_system_av_info after retro_load_game, with
# no SET_SYSTEM_AV_INFO (libretro.h: only from retro_run; vkhost reports one elsewhere as a problem). RetroArch 1.22.2
# built its drivers inside an in-load call and again after the load (at the 59.94 fps reported then), and its Vulkan
# driver failed the second time: exit 0xC0000005 with PAL content on every renderer. The content is a generated data
# disc: an ISO of 16 sectors of 2048 bytes holding only a Saturn header (area symbols E: Europe PAL, U: North America;
# no file system, the BIOS refuses it), which the core's region autodetection reads at the load.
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
    run_vkhost(${name} --game "${disc_dir}/region ${area}.iso")
    if(NOT ${name}_code EQUAL 0)
        fail(${name} "exit ${${name}_code}")
    endif()
    require_log(${name} "vkhost: av: retro_get_system_av_info after retro_load_game: 320x224 \\(max [0-9]+x[0-9]+\\) ${fps} fps, 44100 Hz")
    require_log(${name} "vkhost: av: SET_SYSTEM_AV_INFO calls 0,")
endforeach()
message(STATUS "av_info_region: PAL disc 50 fps, NTSC disc 59.94 fps from retro_get_system_av_info; no SET_SYSTEM_AV_INFO")

# cheat_pins_ram: Action Replay codes through retro_cheat_set (vkhost --cheat) write work RAM before every frame, read
# back at Saturn addresses (--dump-ram-at, Saturn byte order). On bytes the BIOS menu does not use: a 16-bit High RAM
# write, a conditional that sees the earlier cheat's write (true) and one that does not match (false), a Low RAM
# write, a master code (nothing). 0x0604DA90 is a BIOS animation countdown: pinned, it differs from the run without
# cheats. The same run without cheats shows none of the writes. No Vulkan needed.
set(cheat_codes --cheat 160FFF001234 --cheat "D60FFF00+1234+360FFF05+0077" --cheat "D60FFF00+FFFF+360FFF07+0066"
                --cheat "102FFF10 ABCD" --cheat "F6000924+C305+B6002800+0000" --cheat 1604DA900030)
foreach(mode IN ITEMS on off)
    set(extra "")
    if(mode STREQUAL "on")
        set(extra ${cheat_codes})
    endif()
    execute_process(
        COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 301 ${extra}
                --dump-ram-at 300 0x060FFF00 8 --dump-ram-at 300 0x002FFF10 2 --dump-ram-at 300 0x0604DA90 2
        OUTPUT_VARIABLE cheat_out ERROR_VARIABLE cheat_err RESULT_VARIABLE cheat_code)
    if(NOT cheat_code EQUAL 0)
        message(FATAL_ERROR "cheat_pins_ram (${mode}): exit ${cheat_code}\n${cheat_err}")
    endif()
    if(mode STREQUAL "on")
        set(cheat_expected "ram frame 300 0x060fff00: 12 34 00 00 00 77 00 00" "ram frame 300 0x002fff10: ab cd")
    else()
        set(cheat_expected "ram frame 300 0x060fff00: 00 00 00 00 00 00 00 00" "ram frame 300 0x002fff10: 00 00")
    endif()
    foreach(line IN LISTS cheat_expected)
        string(FIND "${cheat_out}" "${line}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "cheat_pins_ram (${mode}): expected '${line}' on stdout\n${cheat_out}\n${cheat_err}")
        endif()
    endforeach()
    string(REGEX MATCH "ram frame 300 0x0604da90: [0-9a-f][0-9a-f] [0-9a-f][0-9a-f]" cheat_counter_${mode} "${cheat_out}")
endforeach()
if(cheat_counter_on STREQUAL "" OR cheat_counter_on STREQUAL cheat_counter_off)
    message(FATAL_ERROR "cheat_pins_ram: the pinned BIOS countdown ('${cheat_counter_on}') must differ from the run "
                        "without cheats ('${cheat_counter_off}')")
endif()
message(STATUS "cheat_pins_ram: 16/8-bit writes, conditionals, Low RAM, master code; countdown "
               "'${cheat_counter_on}' vs '${cheat_counter_off}' without cheats")

# cheats_rollback_deterministic: with the same cheats, RetroArch's single-instance run-ahead (--rollback) emulates
# exactly the plain run (cheats apply before every retro_run, hidden frames included): frame i of the rollback run is
# frame i + 1 of the plain run, and the states after the same frames (every 60) match in every section.
foreach(mode IN ITEMS plain rollback)
    set(extra "")
    if(mode STREQUAL "rollback")
        set(extra --rollback)
    endif()
    execute_process(
        COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 300 --hash ${cheat_codes}
                --save-state-every 60 "${state_dir}/cheats_${mode}" ${extra}
        OUTPUT_VARIABLE crb_out ERROR_VARIABLE crb_err RESULT_VARIABLE crb_code)
    if(NOT crb_code EQUAL 0)
        message(FATAL_ERROR "cheats_rollback_deterministic (${mode}): exit ${crb_code}\n${crb_err}")
    endif()
    if(mode STREQUAL "rollback")
        require_rollback_reuse(cheats_rollback_deterministic "${crb_err}")
    endif()
    string(REGEX MATCHALL "frame [0-9]+ [0-9]+x[0-9]+ [0-9a-f]+" crb_lines "${crb_out}")
    set(crb_hashes "")
    foreach(line IN LISTS crb_lines)
        string(REGEX REPLACE "^frame [0-9]+ " "" line "${line}")
        list(APPEND crb_hashes "${line}")
    endforeach()
    set(crb_${mode} "${crb_hashes}")
endforeach()
list(LENGTH crb_plain crb_plain_count)
list(LENGTH crb_rollback crb_rollback_count)
if(NOT crb_plain_count EQUAL 300 OR NOT crb_rollback_count EQUAL 300)
    message(FATAL_ERROR "cheats_rollback_deterministic: expected 300 frames from each run, got ${crb_plain_count} and "
                        "${crb_rollback_count}")
endif()
foreach(i RANGE 0 298)
    math(EXPR next "${i} + 1")
    list(GET crb_rollback ${i} shown)
    list(GET crb_plain ${next} expected)
    if(NOT shown STREQUAL expected)
        message(FATAL_ERROR "cheats_rollback_deterministic: rollback frame ${i} (${shown}) differs from plain frame "
                            "${next} (${expected})")
    endif()
endforeach()
foreach(k RANGE 59 299 60)
    string(LENGTH "0000${k}" padded_length)
    math(EXPR start "${padded_length} - 5")
    string(SUBSTRING "0000${k}" ${start} 5 padded)
    execute_process(COMMAND "${STATE_DIFF}" --strict "${state_dir}/cheats_plain/state_${padded}.bin"
                            "${state_dir}/cheats_rollback/state_${padded}.bin"
        OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
    if(NOT sd_code EQUAL 0)
        message(FATAL_ERROR "cheats_rollback_deterministic: the states after frame ${k} differ (exit ${sd_code}):\n"
                            "${sd_out}${sd_err}")
    endif()
endforeach()
message(STATUS "cheats_rollback_deterministic: 300 frames with 6 cheats, --rollback emulates exactly the plain run "
               "(frames and 5 states)")

# peripherals_rollback_deterministic: every peripheral type on the two ports with scripted input (--input-pattern:
# buttons, sticks, triggers, mouse movement, light gun; the 3D pad's Select presses switch its mode, the Mission
# Stick's R3 presses latch its throttle).
# 1. The input reaches the emulation: the BIOS frames with the 3D pad and Mission Stick differ from a run without input.
# 2. --rollback (single-instance run-ahead) emulates exactly the plain run: the states after every 5th frame match in
#    every section (shown frames may be mispredicted when the input changes, as in RetroArch).
# 3. Second instance (netplay, a state loaded into a fresh core): plain states after frames 19, 59, 99 and 139 loaded
#    into a new vkhost run that continues with the input of the following frames (--input-offset) match the plain run
#    20 frames on. A load that dropped the bridge's edge state (previous buttons, 3D pad mode, throttle latch) fails
#    here: the fresh instance starts from its defaults.
# The BIOS reads the controllers through INTBACK only: the peripherals' TH/TR handshake fields in the state are not
# exercised here (unit test "peripherals: a TH/TR read in progress continues the same after a state load").
function(peripheral_states_equal label a b)
    execute_process(COMMAND "${STATE_DIFF}" --strict "${a}" "${b}"
        OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
    if(NOT sd_code EQUAL 0)
        message(FATAL_ERROR "peripherals_rollback_deterministic: ${label} (exit ${sd_code}):\n${sd_out}${sd_err}")
    endif()
endfunction()
function(padded_frame k out)
    string(LENGTH "0000${k}" padded_length)
    math(EXPR start "${padded_length} - 5")
    string(SUBSTRING "0000${k}" ${start} 5 padded)
    set(${out} "${padded}" PARENT_SCOPE)
endfunction()
# The Shuttle Mouse (Beetle-like movement: each read takes what was built up since the last one) runs at 35 %
# sensitivity, so reads leave fractions of a count built up, which the states must carry:
# 4. Its movement reaches the emulation: the same input at 5 % gives states that differ outside the extension.
# 5. Second instance as in 3 (with --input-offset), and a negative control: the plain state with the movement built up
#    dropped (brimir_state_diff --drop-mouse-movement, which fails when there was none to drop) does not continue as
#    the plain run, while the same state re-encoded with nothing dropped (--reencode) does.
foreach(devices IN ITEMS "3dpad;missionstick" "wheel;gun" "mouse;pad")
    list(GET devices 0 dev0)
    list(GET devices 1 dev1)
    set(pair_options "")
    if(dev0 STREQUAL "mouse")
        set(pair_options --option brimir_mouse_sensitivity=35)
    endif()
    foreach(mode IN ITEMS plain rollback noinput lowsens)
        set(extra --input-pattern 7 --save-state-every 5 "${state_dir}/peripherals_${dev0}_${mode}" ${pair_options})
        if(mode STREQUAL "rollback")
            list(APPEND extra --rollback)
        elseif(mode STREQUAL "noinput")
            if(NOT dev0 STREQUAL "3dpad")
                continue()
            endif()
            set(extra "")
        elseif(mode STREQUAL "lowsens")
            if(NOT dev0 STREQUAL "mouse")
                continue()
            endif()
            set(extra --input-pattern 7 --save-state-every 5 "${state_dir}/peripherals_${dev0}_${mode}"
                      --option brimir_mouse_sensitivity=5)
        endif()
        execute_process(
            COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 200 --hash --device 0 ${dev0}
                    --device 1 ${dev1} ${extra}
            OUTPUT_VARIABLE prb_out ERROR_VARIABLE prb_err RESULT_VARIABLE prb_code)
        if(NOT prb_code EQUAL 0)
            message(FATAL_ERROR "peripherals_rollback_deterministic (${dev0}+${dev1}, ${mode}): exit ${prb_code}\n${prb_err}")
        endif()
        if(mode STREQUAL "rollback")
            require_rollback_reuse("peripherals_rollback_deterministic (${dev0}+${dev1})" "${prb_err}")
        endif()
        string(REGEX MATCHALL "frame [0-9]+ [0-9]+x[0-9]+ [0-9a-f]+" prb_hashes_${mode} "${prb_out}")
    endforeach()
    if(dev0 STREQUAL "3dpad")
        list(LENGTH prb_hashes_plain plain_count)
        if(NOT plain_count EQUAL 200 OR "${prb_hashes_plain}" STREQUAL "${prb_hashes_noinput}")
            message(FATAL_ERROR "peripherals_rollback_deterministic: the scripted input does not reach the emulation "
                                "(${plain_count} frames, the same frames as without input)")
        endif()
    endif()
    foreach(k RANGE 4 199 5)
        padded_frame(${k} padded)
        peripheral_states_equal("${dev0}+${dev1}: the --rollback state after frame ${k} differs"
            "${state_dir}/peripherals_${dev0}_plain/state_${padded}.bin"
            "${state_dir}/peripherals_${dev0}_rollback/state_${padded}.bin")
    endforeach()
    if(dev0 STREQUAL "mouse")
        foreach(k IN ITEMS 99 199)
            padded_frame(${k} at)
            execute_process(COMMAND "${STATE_DIFF}" --strict "${state_dir}/peripherals_mouse_plain/state_${at}.bin"
                                    "${state_dir}/peripherals_mouse_lowsens/state_${at}.bin"
                OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
            string(REGEX MATCH "strict: [^\n]*" sd_strict "${sd_out}")
            if(NOT sd_code EQUAL 3 OR NOT sd_strict OR sd_strict MATCHES "^strict: brimir state differs")
                message(FATAL_ERROR "peripherals_rollback_deterministic: the mouse movement does not reach the emulation "
                                    "(35 % and 5 % sensitivity after frame ${k}: exit ${sd_code}, ${sd_strict})\n${sd_err}")
            endif()
        endforeach()
    endif()
    if(dev0 STREQUAL "3dpad" OR dev0 STREQUAL "mouse")
        foreach(k IN ITEMS 19 59 99 139)
            padded_frame(${k} from)
            math(EXPR offset "${k} + 1")
            execute_process(
                COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 20 --device 0 ${dev0}
                        --device 1 ${dev1} --input-pattern 7 --input-offset ${offset} ${pair_options}
                        --load-state "${state_dir}/peripherals_${dev0}_plain/state_${from}.bin"
                        --save-state-every 5 "${state_dir}/peripherals_${dev0}_from${k}"
                OUTPUT_VARIABLE prb_out ERROR_VARIABLE prb_err RESULT_VARIABLE prb_code)
            if(NOT prb_code EQUAL 0)
                message(FATAL_ERROR "peripherals_rollback_deterministic (second instance from ${k}): exit ${prb_code}\n"
                                    "${prb_err}")
            endif()
            foreach(j IN ITEMS 4 9 14 19)
                math(EXPR plain_frame "${k} + 1 + ${j}")
                padded_frame(${j} at)
                padded_frame(${plain_frame} expected)
                peripheral_states_equal("${dev0}+${dev1}: second instance from the state after frame ${k}: its state after frame ${plain_frame} differs from the plain run's"
                    "${state_dir}/peripherals_${dev0}_from${k}/state_${at}.bin"
                    "${state_dir}/peripherals_${dev0}_plain/state_${expected}.bin")
            endforeach()
        endforeach()
    endif()
    if(dev0 STREQUAL "mouse")
        foreach(k IN ITEMS 59 139)
            padded_frame(${k} from)
            math(EXPR offset "${k} + 1")
            set(dropped "${state_dir}/peripherals_mouse_dropped${k}.bin")
            execute_process(COMMAND "${STATE_DIFF}" --drop-mouse-movement
                                    "${state_dir}/peripherals_mouse_plain/state_${from}.bin" "${dropped}"
                OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
            if(NOT sd_code EQUAL 0)
                message(FATAL_ERROR "peripherals_rollback_deterministic: no mouse movement built up in the state after "
                                    "frame ${k} to drop (exit ${sd_code}): the negative control would prove nothing\n"
                                    "${sd_out}${sd_err}")
            endif()
            message(STATUS "peripherals_rollback_deterministic: negative control from the state after frame ${k}: "
                           "${sd_out}")
            # The control's control: the same state through the same decode and encode, nothing dropped, continues
            # exactly as the plain run (so the difference below comes from the dropped movement, not the rewrite).
            set(reencoded "${state_dir}/peripherals_mouse_reencoded${k}.bin")
            execute_process(COMMAND "${STATE_DIFF}" --reencode
                                    "${state_dir}/peripherals_mouse_plain/state_${from}.bin" "${reencoded}"
                OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
            if(NOT sd_code EQUAL 0)
                message(FATAL_ERROR "peripherals_rollback_deterministic: re-encoding the state after frame ${k} failed "
                                    "(exit ${sd_code})\n${sd_out}${sd_err}")
            endif()
            execute_process(
                COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 20 --device 0 ${dev0}
                        --device 1 ${dev1} --input-pattern 7 --input-offset ${offset} ${pair_options}
                        --load-state "${reencoded}" --save-state-every 5 "${state_dir}/peripherals_mouse_reencoded_from${k}"
                OUTPUT_VARIABLE prb_out ERROR_VARIABLE prb_err RESULT_VARIABLE prb_code)
            if(NOT prb_code EQUAL 0)
                message(FATAL_ERROR "peripherals_rollback_deterministic (re-encoded control from ${k}): exit ${prb_code}\n"
                                    "${prb_err}")
            endif()
            foreach(j IN ITEMS 4 9 14 19)
                math(EXPR plain_frame "${k} + 1 + ${j}")
                padded_frame(${j} at)
                padded_frame(${plain_frame} expected)
                peripheral_states_equal("mouse: the re-encoded state after frame ${k} (nothing dropped) does not continue as the plain run at frame ${plain_frame}"
                    "${state_dir}/peripherals_mouse_reencoded_from${k}/state_${at}.bin"
                    "${state_dir}/peripherals_mouse_plain/state_${expected}.bin")
            endforeach()
            execute_process(
                COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 20 --device 0 ${dev0}
                        --device 1 ${dev1} --input-pattern 7 --input-offset ${offset} ${pair_options}
                        --load-state "${dropped}" --save-state-every 5 "${state_dir}/peripherals_mouse_dropped_from${k}"
                OUTPUT_VARIABLE prb_out ERROR_VARIABLE prb_err RESULT_VARIABLE prb_code)
            if(NOT prb_code EQUAL 0)
                message(FATAL_ERROR "peripherals_rollback_deterministic (negative control from ${k}): exit ${prb_code}\n"
                                    "${prb_err}")
            endif()
            set(control_differs FALSE)
            foreach(j IN ITEMS 4 9 14 19)
                math(EXPR plain_frame "${k} + 1 + ${j}")
                padded_frame(${j} at)
                padded_frame(${plain_frame} expected)
                execute_process(COMMAND "${STATE_DIFF}" --strict
                                        "${state_dir}/peripherals_mouse_dropped_from${k}/state_${at}.bin"
                                        "${state_dir}/peripherals_mouse_plain/state_${expected}.bin"
                    OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
                if(sd_code EQUAL 3)
                    set(control_differs TRUE)
                elseif(NOT sd_code EQUAL 0)
                    message(FATAL_ERROR "peripherals_rollback_deterministic (negative control): state_diff exit ${sd_code}\n"
                                        "${sd_out}${sd_err}")
                endif()
            endforeach()
            if(NOT control_differs)
                message(FATAL_ERROR "peripherals_rollback_deterministic: a load without the mouse movement built up "
                                    "(state after frame ${k}) still continued as the plain run: the continuation check "
                                    "does not see the movement")
            endif()
        endforeach()
    endif()
endforeach()
message(STATUS "peripherals_rollback_deterministic: the input reaches the BIOS (mouse movement included); with all six "
               "peripherals and scripted input --rollback emulates exactly the plain run (40 states per device pair), "
               "and states loaded into a fresh instance continue identically (3D pad mode, Mission Stick throttle latch "
               "and the mouse movement built up included, 32 states), while dropping the mouse movement does not (the "
               "same states re-encoded without dropping it continue identically, 8 states). "
               "The TH/TR handshake fields rest on the unit tests (the BIOS reads through INTBACK).")

# accuracy_rollback_deterministic: with SH-2 cache emulation, SCSP step granularity 3 and CD Block LLE chosen without
# its ROM (high-level fallback, logged), --rollback emulates exactly the plain run: frame i of the rollback run is frame
# i + 1 of the plain run, and the states after every 60th frame match in every section. (LLE with a ROM: unit test
# "accuracy: options deterministic under rollback", with a stand-in ROM.)
set(accuracy_options --option brimir_sh2_cache=enabled --option brimir_scsp_granularity=3
                     --option brimir_cdblock_lle=enabled)
foreach(mode IN ITEMS plain rollback)
    set(extra "")
    if(mode STREQUAL "rollback")
        set(extra --rollback)
    endif()
    execute_process(
        COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 300 --hash ${accuracy_options}
                --save-state-every 60 "${state_dir}/accuracy_${mode}" ${extra}
        OUTPUT_VARIABLE arb_out ERROR_VARIABLE arb_err RESULT_VARIABLE arb_code)
    if(NOT arb_code EQUAL 0)
        message(FATAL_ERROR "accuracy_rollback_deterministic (${mode}): exit ${arb_code}\n${arb_err}")
    endif()
    if(mode STREQUAL "rollback")
        require_rollback_reuse(accuracy_rollback_deterministic "${arb_err}")
    endif()
    foreach(regex IN ITEMS "SH-2 cache emulation: on \\(option\\)" "CD Block: high-level"
                           "CD Block LLE needs the CD Block ROM \\(cdb106.bin, cdb105.bin or cdb104.bin")
        if(NOT "${arb_err}" MATCHES "${regex}")
            message(FATAL_ERROR "accuracy_rollback_deterministic (${mode}): expected '${regex}' in the log\n${arb_err}")
        endif()
    endforeach()
    string(REGEX MATCHALL "frame [0-9]+ [0-9]+x[0-9]+ [0-9a-f]+" arb_lines "${arb_out}")
    set(arb_hashes "")
    foreach(line IN LISTS arb_lines)
        string(REGEX REPLACE "^frame [0-9]+ " "" line "${line}")
        list(APPEND arb_hashes "${line}")
    endforeach()
    set(arb_${mode} "${arb_hashes}")
endforeach()
list(LENGTH arb_plain arb_plain_count)
list(LENGTH arb_rollback arb_rollback_count)
if(NOT arb_plain_count EQUAL 300 OR NOT arb_rollback_count EQUAL 300)
    message(FATAL_ERROR "accuracy_rollback_deterministic: expected 300 frames from each run, got ${arb_plain_count} "
                        "and ${arb_rollback_count}")
endif()
foreach(i RANGE 0 298)
    math(EXPR next "${i} + 1")
    list(GET arb_rollback ${i} shown)
    list(GET arb_plain ${next} expected)
    if(NOT shown STREQUAL expected)
        message(FATAL_ERROR "accuracy_rollback_deterministic: rollback frame ${i} (${shown}) differs from plain frame "
                            "${next} (${expected})")
    endif()
endforeach()
foreach(k RANGE 59 299 60)
    padded_frame(${k} padded)
    execute_process(COMMAND "${STATE_DIFF}" --strict "${state_dir}/accuracy_plain/state_${padded}.bin"
                            "${state_dir}/accuracy_rollback/state_${padded}.bin"
        OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
    if(NOT sd_code EQUAL 0)
        message(FATAL_ERROR "accuracy_rollback_deterministic: the states after frame ${k} differ (exit ${sd_code}):\n"
                            "${sd_out}${sd_err}")
    endif()
endforeach()
message(STATUS "accuracy_rollback_deterministic: SH-2 cache, SCSP granularity 3, CD Block LLE without ROM (high-level, "
               "logged): --rollback emulates exactly the plain run (frames and 5 states)")
run_vkhost(vulkan --vulkan --save-state-at 100 "${vk_state}")
if(vulkan_code EQUAL 4)
    file(REMOVE_RECURSE "${state_dir}")
    if("$ENV{BRIMIR_REQUIRE_VULKAN}" STREQUAL "1")
        message(FATAL_ERROR "vulkan: no usable Vulkan device and BRIMIR_REQUIRE_VULKAN=1\n${vulkan_err}")
    endif()
    message("VKHOST_CHECKS_SKIPPED: no usable Vulkan device\n${vulkan_err}")
    return()
endif()
check_run(vulkan 300)
check_vulkan_counters(vulkan)
check_vdp2_renderer(vulkan)
require_log(vulkan "device created through create_device2")
require_log(vulkan "Vulkan frame output ready")
# The device report: the host's GPU (lavapipe in CI: "llvmpipe (...)") at 1.2 or later, no fallback.
require_log(vulkan "Device report: renderer vulkan; GPU \"[^\"]+\"; Vulkan API 1\\.[2-9][0-9]*\\.[0-9]+ \\(renderer needs 1\\.2\\); host threads [1-9][0-9]*; fallback \"none\"")
string(REGEX MATCH "Device report: [^\r\n]*" vulkan_device_report "${vulkan_err}")
message(STATUS "vulkan: ${vulkan_device_report}")
# The two states' renderer sections may differ only in the line-local fetcher caches on brimir_state_diff's allowlist
# (tools/state_diff.cpp); anything carried from line to line or frame to frame must match, and so must the VDP1
# framebuffers (vdp.FBRAM, displayFB: compared strictly, the runs are at the same frame of the same content).
if(NOT STATE_DIFF OR NOT EXISTS "${STATE_DIFF}")
    fail(vulkan "STATE_DIFF (brimir_state_diff) not found: ${STATE_DIFF}")
endif()
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${vk_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(vulkan "the software- and Vulkan-saved states differ outside the allowlist (exit ${state_diff_code}):\n"
                "${state_diff_out}${state_diff_err}")
endif()
string(REGEX MATCH "[0-9]+ allowed and 0 unexpected" state_diff_summary "${state_diff_out}")
message(STATUS "vulkan: the state saved after frame 100 matches software's renderer section (${state_diff_summary})")

# A frontend on another video driver refuses SET_HW_RENDER: software, with the fallback logged.
run_vkhost(refused --vulkan --refuse-hw)
check_run(refused 0)
check_software_renderer(refused)
require_log(refused "Vulkan renderer unavailable, falling back to software")
require_log(refused "Device report: renderer software; GPU \"none\"; Vulkan API none [^\r\n]*; fallback \"the frontend refused a Vulkan context")

# A frontend on another video driver that would switch drivers: the core does not even ask.
run_vkhost(preferred_gl --vulkan --preferred-hw gl)
check_run(preferred_gl 0)
check_vulkan_counters(preferred_gl)
check_software_renderer(preferred_gl)
require_log(preferred_gl
    "Vulkan renderer selected but the frontend video driver is not Vulkan; using software")
require_log(preferred_gl "Device report: renderer software; GPU \"none\"; Vulkan API none [^\r\n]*; fallback \"the frontend's video driver is not Vulkan")
if(preferred_gl_err MATCHES "SET_HW_RENDER")
    fail(preferred_gl "the core called SET_HW_RENDER")
endif()

# The software renderer on the vulkan driver (the later --option wins over --vulkan's brimir_renderer=vulkan): the
# device report keeps its Vulkan form (plan 4c, D1: only an OpenGL video driver names OpenGL).
run_vkhost(software_vulkan_driver --vulkan --option brimir_renderer=software)
check_run(software_vulkan_driver 0)
check_vulkan_counters(software_vulkan_driver)
check_software_renderer(software_vulkan_driver)
require_log(software_vulkan_driver "Device report: renderer software; GPU \"none\"; Vulkan API none \\(renderer needs \
1\\.2\\); host threads [1-9][0-9]*; fallback \"none\"")

# A GPU without Vulkan 1.2 (as far as the core can tell): create_device2 still creates a device (refusing could leave
# RetroArch without a GPU), and the core uses the software renderer with the copy-only output, still through Vulkan.
run_vkhost(copy_only --vulkan --fake-api 1.1)
check_run(copy_only 300)
check_vulkan_counters(copy_only)
check_software_renderer(copy_only)
require_log(copy_only "device created through create_device2")
require_log(copy_only "no GPU meets the GPU renderer's baseline")
require_log(copy_only "using copy-only frame output")
# The device report: software (frames identical to the software run, checked above), the GPU at the faked 1.1 and the
# baseline check's rejection text.
require_log(copy_only "Device report: renderer software; GPU \"[^\"]+\"; Vulkan API 1\\.1\\.[0-9]+ \\(renderer needs 1\\.2\\); host threads [1-9][0-9]*; fallback \"[^\"]*Vulkan 1\\.1 < 1\\.2\"")
string(REGEX MATCH "Device report: [^\r\n]*" copy_only_device_report "${copy_only_err}")
message(STATUS "copy_only: ${copy_only_device_report}")

# ... with rotation (90 swaps the axes) and the medium overscan crop: the bridge's transformed frame, as in software.
set(transform_options --option brimir_rotation=90 --option brimir_overscan=2)
run_vkhost(software_transformed ${transform_options})
check_software_reference(software_transformed)
if("${software_transformed_hashes}" STREQUAL "${software_hashes}")
    fail(software_transformed "the rotation and overscan options did not change the frames")
endif()
run_vkhost(copy_only_transformed --vulkan --fake-api 1.1 ${transform_options})
check_run(copy_only_transformed 300 REFERENCE software_transformed)
check_vulkan_counters(copy_only_transformed)
require_log(copy_only_transformed "using copy-only frame output")

# ... and the Vulkan VDP2 renderer with the same transforms (the presenter crops and rotates the composite).
run_vkhost(vulkan_transformed --vulkan ${transform_options})
check_run(vulkan_transformed 300 REFERENCE software_transformed)
check_vulkan_counters(vulkan_transformed)
check_vdp2_renderer(vulkan_transformed)

# Every Vulkan run checks that the image of each set_image has exactly the extent of the frame reported to video_cb
# (vkhost's problem "set_image: image extent ... differs from the frame size": RetroArch samples the whole image as the
# frame). These runs change the output size mid-run (rotation 90, the medium overscan crop, rotation back to 0): new
# output images at the frame of the change, the old ones retired; compute output with the Vulkan VDP2 renderer at 1x
# and 2x, copy-only output, and a frontend reading the images late (the retired ones must stay alive until then).
set(size_changes --set-option-at 100 brimir_rotation=90 --set-option-at 150 brimir_overscan=2
                 --set-option-at 200 brimir_rotation=0)
run_vkhost(software_size_changes ${size_changes})
check_software_reference(software_size_changes)
run_vkhost(size_changes --vulkan ${size_changes})
run_vkhost(size_changes_copy_only --vulkan --fake-api 1.1 ${size_changes})
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(size_changes_deferred --vulkan --defer-image-read 2 ${size_changes})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
foreach(name IN ITEMS size_changes size_changes_copy_only size_changes_deferred)
    check_run(${name} 300 REFERENCE software_size_changes)
    check_vulkan_counters(${name})
    string(REGEX MATCHALL "SET_GEOMETRY [0-9]+x[0-9]+" geometries "${${name}_err}")
    if(NOT "${geometries}" STREQUAL "SET_GEOMETRY 320x224;SET_GEOMETRY 224x320;SET_GEOMETRY 192x288;SET_GEOMETRY 288x192")
        fail(${name} "SET_GEOMETRY sequence '${geometries}', expected 320x224, 224x320, 192x288, 288x192")
    endif()
endforeach()
check_vdp2_renderer(size_changes)
check_vdp2_renderer(size_changes_deferred)
require_log(size_changes_copy_only "using copy-only frame output")
# GPU stage 3 (presenter efficiency): a size change creates output images only, never a compute pipeline: the runs with
# size changes create as many pipelines as the run without (vkhost counts the core's vkCreateComputePipelines), with one
# presenter core (the core's count at context_destroy).
function(compute_pipelines name out)
    string(REGEX MATCH "core compute pipelines created ([0-9]+)" found "${${name}_err}")
    if(found STREQUAL "")
        fail(${name} "no 'core compute pipelines created' line")
    endif()
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()
compute_pipelines(vulkan pipelines_without_changes)
foreach(name IN ITEMS size_changes size_changes_deferred)
    compute_pipelines(${name} pipelines)
    if(NOT pipelines EQUAL pipelines_without_changes)
        fail(${name} "${pipelines} compute pipelines created, ${pipelines_without_changes} without size changes")
    endif()
    require_log(${name} "Vulkan frame output: presenter cores 1, output images created [0-9]+, reused [0-9]+, failed 0,")
endforeach()
# ... with a live 1x -> 2x change between them (rotated 90 from the start: --hash-sample maps the sample points through
# the --option rotation only).
set(scale_size_changes --option brimir_rotation=90 --set-option-at 180 brimir_overscan=2)
run_vkhost(software_scale_size_changes ${scale_size_changes})
check_software_reference(software_scale_size_changes)
run_vkhost(size_changes_scale2 --vulkan --hash-sample 1 ${scale_size_changes}
           --set-option-at 120 brimir_internal_resolution=2)
check_run(size_changes_scale2 300 REFERENCE software_scale_size_changes)
check_vulkan_counters(size_changes_scale2)
check_vdp2_renderer(size_changes_scale2)
string(REGEX MATCHALL "SET_GEOMETRY [0-9]+x[0-9]+" geometries "${size_changes_scale2_err}")
if(NOT "${geometries}" STREQUAL "SET_GEOMETRY 224x320;SET_GEOMETRY 448x640;SET_GEOMETRY 384x576")
    fail(size_changes_scale2 "SET_GEOMETRY sequence '${geometries}', expected 224x320, 448x640, 384x576")
endif()
message(STATUS "size_changes: output size changes mid-run (compute 1x and 2x, copy-only, late reads), every image "
               "exactly the frame size, frames identical to software")

# A driver reinit mid-run: context_destroy, a new device, context_reset; the renderer stays installed and is attached
# to the new device (everything uploaded again, the composite cleared).
run_vkhost(reset --vulkan --reset-at 120)
check_run(reset 300)
check_vulkan_counters(reset)
check_vdp2_renderer(reset)
require_log(reset "context resets 2,")
# One device report per content load, also with a second context_reset.
require_log(reset "Device report: renderer vulkan;")
string(REGEX MATCHALL "Device report: " device_reports "${reset_err}")
list(LENGTH device_reports device_report_count)
if(NOT device_report_count EQUAL 1)
    fail(reset "${device_report_count} device report lines, expected 1")
endif()

# The same from inside retro_run (as RetroArch reinits inside a SET_SYSTEM_AV_INFO from retro_run): the core
# gets context_destroy and context_reset while it holds its own lock.
run_vkhost(reset_in_run --vulkan --reset-in-run 150)
check_run(reset_in_run 300)
check_vulkan_counters(reset_in_run)
check_vdp2_renderer(reset_in_run)
require_log(reset_in_run "context resets 2,")

# ... after the frame was emulated (VDP2EndFrame) and before it is recorded. Operational exception: context destroyed
# during present. The frame is lost with the device, so recorded frame 90 (frame 150) repeats frame 89 exactly (a dupe);
# every other frame matches software.
run_vkhost(reset_in_present --vulkan --reset-in-present 150)
check_one_repeat(reset_in_present 90)

# ... and the new context only allows the copy-only output: the renderer reverts to software (with its state). The
# frame the renderer emulated is lost, so frame 90 repeats frame 89 rather than uploading the bridge's frame from before
# the install; the software frames after it match.
run_vkhost(reset_to_copy_only --vulkan --reset-in-present 150 --fail-compute-on-reset)
check_one_repeat(reset_to_copy_only 90)
check_vulkan_counters(reset_to_copy_only)
require_log(reset_to_copy_only "using copy-only frame output")
require_log(reset_to_copy_only "Vulkan VDP2 renderer off")
check_vulkan_counters(reset_in_present)
check_vdp2_renderer(reset_in_present)
# With VDP1 on the GPU (the default) the frame's VDP1 ops were pending at context_destroy: the detach's sync submit, the
# one vkhost tells by the fence the core logs for its sync context.
require_log(reset_in_present "submits: sync 1,")
require_log(reset_in_present "sync submits \\(reads 0, saves 0, detaches 1,")
require_log(reset_in_present "context resets 2,")

# The sync index mask grows mid-run (0b1 -> 0b111): the next shown frame re-creates the slots and the renderer gains
# frame contexts in place (its composite, the other field when weaving, is kept; scene "weave keeps the other field
# when the frame contexts grow" checks that on interlaced modes).
run_vkhost(grow --vulkan --grow-mask 100)
check_run(grow 300)
check_vulkan_counters(grow)
check_vdp2_renderer(grow)

# ... with the mask growing before a hidden frame (run 100 is hidden with --hide-every 2): the growth waits for the next
# shown frame (no presentation calls in hidden frames).
run_vkhost(software_hidden_grow --hide-every 2)
check_software_reference(software_hidden_grow)
run_vkhost(grow_hidden --vulkan --hide-every 2 --grow-mask 100)
check_run(grow_hidden 300 REFERENCE software_hidden_grow)
check_vulkan_counters(grow_hidden)
check_vdp2_renderer(grow_hidden)

# ... and re-creating the compute output fails: copy-only from then on and the renderer reverted to software (with
# its state). The frame of the growth was rendered for the lost output, so recorded frame 40 (frame 100) repeats
# frame 39 (a dupe); the copy-only output never uploads the bridge's stale pre-install frame.
run_vkhost(grow_fail --vulkan --grow-mask 100 --fail-compute-on-grow)
check_one_repeat(grow_fail 40)
check_vulkan_counters(grow_fail)
require_log(grow_fail "Vulkan frame output changed to copy-only")
require_log(grow_fail "Vulkan VDP2 renderer off")

# Hidden frames (video disabled: run-ahead, fast-forward): the renderer still submits their VDP2 work (no presenter,
# no set_image). Deinterlacing on (the default) and off (brimir_deinterlace_mode=none: brimir_deinterlacing=disabled
# alone is overridden by the mode option). The menu is progressive; weave across hidden frames on interlaced modes is
# the scene "weave across hidden frames recorded into hidden contexts".
foreach(deinterlacing IN ITEMS bob none)
    set(hide_args --hide-every 2 --option brimir_deinterlace_mode=${deinterlacing})
    run_vkhost(software_hidden_${deinterlacing} ${hide_args})
    check_software_reference(software_hidden_${deinterlacing})
    run_vkhost(hidden_${deinterlacing} --vulkan ${hide_args})
    check_run(hidden_${deinterlacing} 300 REFERENCE software_hidden_${deinterlacing})
    check_vulkan_counters(hidden_${deinterlacing})
    check_vdp2_renderer(hidden_${deinterlacing})
    require_log(hidden_${deinterlacing} "180 hidden frames")
    if("${hidden_${deinterlacing}_err}" MATCHES "hidden-frame submits 0,")
        fail(hidden_${deinterlacing} "the hidden frames submitted no VDP2 work")
    endif()
endforeach()

# Save states: a Vulkan run serializing and unserializing every 37 frames continues exactly.
run_vkhost(roundtrip --vulkan --state-roundtrip 37)
check_run(roundtrip 300)
check_vulkan_counters(roundtrip)
check_vdp2_renderer(roundtrip)
require_log(roundtrip "9 state round trips")

# Cross-renderer loads (the renderer section is the software renderer's in both): a software state loaded by the
# Vulkan renderer and a Vulkan state loaded by software, each against software's continuation of the software state;
# one frame of glitch is allowed (frames from 2 on are compared).
set(load_args --warmup 0)
run_vkhost(software_loaded ${load_args} --load-state "${sw_state}")
check_software_reference(software_loaded)
run_vkhost(vulkan_loads_software ${load_args} --vulkan --load-state "${sw_state}")
check_run(vulkan_loads_software 300 REFERENCE software_loaded FROM 2)
check_vulkan_counters(vulkan_loads_software)
check_vdp2_renderer(vulkan_loads_software)
run_vkhost(software_loads_vulkan ${load_args} --load-state "${vk_state}")
check_run(software_loads_vulkan 0 REFERENCE software_loaded FROM 2)

# Run-ahead: hidden frames (video disabled) and a second instance without a context. The hidden frames are not
# rolled back (see tools/vkhost/run_core.cpp), so the reference is a software run with the same pattern.
run_vkhost(software_runahead --runahead)
check_software_reference(software_runahead)
if("${software_runahead_hashes}" STREQUAL "${software_hashes}")
    fail(software_runahead "the hidden frames did not advance the emulation")
endif()
# The software renderer keeps RetroArch's second instance; with the Vulkan renderer it declines (the main instance
# holds the hardware context, RetroArch shows the second instance's frames), at load and when it is created again.
require_log(software_runahead "second instance ran 360 frames, 0 hardware frames, context none")
require_log(software_runahead "second instance declined to load 0 times")
run_vkhost(runahead --vulkan --runahead)
check_run(runahead 300 REFERENCE software_runahead)
check_vulkan_counters(runahead)
check_vdp2_renderer(runahead)
require_log(runahead "second instance ran 0 frames, 0 hardware frames, context none")
require_log(runahead "second instance declined to load 2 times")

# Internal resolution (brimir_internal_resolution). The Vulkan runs hash the sample points (--hash-sample: the native
# image of the N x frame's sample points, the scale followed from the core's "frames at Nx" log line); the menu is
# low-res and progressive, so no point is excluded and --hash-sample 1 of a software run is its plain hash.
run_vkhost(software_sampled --hash-sample 1)
check_software_reference(software_sampled)
if(NOT "${software_sampled_hashes}" STREQUAL "${software_hashes}")
    fail(software_sampled "--hash-sample 1 of the menu is not the plain hash")
endif()

# 2x from the start: N x the native size reported with SET_GEOMETRY (the maximum, 2816 square, declared at load). The
# menu has no sub-pixel content (no zoom, rotation or fine scroll), so --sharpness finds every 2 x 2 block constant.
run_vkhost(scale2 --vulkan --internal-resolution 2 --hash-sample 2 --sharpness 2)
check_run(scale2 300)
check_vulkan_counters(scale2)
check_vdp2_renderer(scale2)
require_log(scale2 "Internal resolution: frames at 2x")
require_log(scale2 "SET_GEOMETRY 640x448 \\(max 2816x2816, aspect 1.3333\\)")
forbid_log(scale2 "SET_GEOMETRY 320x224")
require_log(scale2 "SET_SYSTEM_AV_INFO calls 0,")
require_log(scale2 "hash-sample: sampled 21504000 of 21504000 points over 300 frames \\(100.0%\\)")
require_log(scale2 "sharpness: 300 frames \\(300 at more than 1x\\), mean non-constant blocks 0.00%, mean abs diff 0.0000")
# ... rotated and cropped: the presenter's crop (decided natively, offsets N * (crop / 2)) and rotation at 2x, the
# sample points mapped through the rotation by --hash-sample.
run_vkhost(scale2_transformed --vulkan --internal-resolution 2 --hash-sample 2 ${transform_options})
check_run(scale2_transformed 300 REFERENCE software_transformed)
check_vulkan_counters(scale2_transformed)
check_vdp2_renderer(scale2_transformed)
require_log(scale2_transformed "SET_GEOMETRY 384x576")

# Live changes 1x -> 2x -> 4x -> 1x (as from RetroArch's Quick Menu), with synchronization validation: each frame at its
# scale, only SET_GEOMETRY (never SET_SYSTEM_AV_INFO, which would reinit the frontend's video driver), one submit per
# retro_run. Deinterlacing on (the default) and off (weave: the composite keeps the other field through the rescale; the
# menu is progressive, the interlaced case is the scene "a live internal resolution change keeps the woven field").
run_vkhost(software_weave --option brimir_deinterlace_mode=none)
check_software_reference(software_weave)
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
foreach(deinterlacing IN ITEMS bob none)
    set(name live_${deinterlacing})
    set(reference software)
    if(deinterlacing STREQUAL "none")
        set(reference software_weave)
    endif()
    run_vkhost(${name} --vulkan --hash-sample 1 --option brimir_deinterlace_mode=${deinterlacing}
               --set-option-at 100 brimir_internal_resolution=2 --set-option-at 160 brimir_internal_resolution=4
               --set-option-at 220 brimir_internal_resolution=1)
    check_run(${name} 300 REFERENCE ${reference})
    check_vulkan_counters(${name})
    check_vdp2_renderer(${name})
    require_log(${name} "SET_SYSTEM_AV_INFO calls 0, SET_GEOMETRY calls 4")
    string(REGEX MATCHALL "SET_GEOMETRY [0-9]+x[0-9]+" geometries "${${name}_err}")
    if(NOT "${geometries}" STREQUAL "SET_GEOMETRY 320x224;SET_GEOMETRY 640x448;SET_GEOMETRY 1280x896;SET_GEOMETRY 320x224")
        fail(${name} "SET_GEOMETRY sequence '${geometries}', expected 320x224, 640x448, 1280x896, 320x224")
    endif()
    string(REGEX MATCHALL "frames at [0-9]x" scales "${${name}_err}")
    if(NOT "${scales}" STREQUAL "frames at 1x;frames at 2x;frames at 4x;frames at 1x")
        fail(${name} "presented scales '${scales}', expected 1x, 2x, 4x, 1x")
    endif()
    message(STATUS "${name}: live 1x -> 2x -> 4x -> 1x, SET_GEOMETRY N x native, no SET_SYSTEM_AV_INFO")
endforeach()
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})

# Hidden frames (video disabled) at 2x: recorded at the current scale (the next shown frame weaves against them).
run_vkhost(hidden_scale2 --vulkan --internal-resolution 2 --hash-sample 2 --hide-every 2
           --option brimir_deinterlace_mode=none)
check_run(hidden_scale2 300 REFERENCE software_hidden_none)
check_vulkan_counters(hidden_scale2)
check_vdp2_renderer(hidden_scale2)
require_log(hidden_scale2 "180 hidden frames")
require_log(hidden_scale2 "Internal resolution: frames at 2x")

# A driver reinit from inside retro_run at 2x: the requested scale is allocated again on the new device.
run_vkhost(reset_in_run_scale2 --vulkan --internal-resolution 2 --hash-sample 2 --reset-in-run 150)
check_run(reset_in_run_scale2 300)
check_vulkan_counters(reset_in_run_scale2)
check_vdp2_renderer(reset_in_run_scale2)
require_log(reset_in_run_scale2 "context resets 2,")
forbid_log(reset_in_run_scale2 "frames at 1x")

# The copy-only output ignores the option: native frames, identical to software.
run_vkhost(copy_only_scale4 --vulkan --fake-api 1.1 --internal-resolution 4 --hash-sample 4)
check_run(copy_only_scale4 300)
check_vulkan_counters(copy_only_scale4)
check_software_renderer(copy_only_scale4)
require_log(copy_only_scale4 "using copy-only frame output")
require_log(copy_only_scale4 "Internal resolution 4x needs the Vulkan VDP2 renderer; frames stay native")
require_log(copy_only_scale4 "Internal resolution: frames at 1x")
forbid_log(copy_only_scale4 "frames at [2-4]x")

# A GPU short of memory (the core's allocations above 64 MiB fail: 4x needs 154 MiB of layers and composite, 2x 39):
# 4x at load falls back to 1x, a live change to 2x works, a live change back to 4x keeps 2x; the frames stay correct.
run_vkhost(alloc_fail --vulkan --internal-resolution 4 --hash-sample 4 --fail-alloc-above 64
           --set-option-at 150 brimir_internal_resolution=2 --set-option-at 200 brimir_internal_resolution=4)
check_run(alloc_fail 300)
check_vulkan_counters(alloc_fail)
check_vdp2_renderer(alloc_fail)
require_log(alloc_fail "VDP2 internal resolution: requested 4x, using 1x")
require_log(alloc_fail "Internal resolution 4x could not be allocated; staying at 2x")
require_log(alloc_fail "SET_SYSTEM_AV_INFO calls 0,")
string(REGEX MATCHALL "frames at [0-9]x" alloc_scales "${alloc_fail_err}")
if(NOT "${alloc_scales}" STREQUAL "frames at 1x;frames at 2x")
    fail(alloc_fail "presented scales '${alloc_scales}', expected 1x then 2x")
endif()

# GPU stage 3 (low VRAM at 4x): the core's live device memory capped (--fail-alloc-total-above) relative to M, a 4x run's
# memory after its last frame with VDP1 upscaling off. M + 24 MiB: the N x VDP1 buffers do not fit; M + 100 MiB: they
# fit, VDP2's N x sprite layers do not. Both: VDP1 upscaling off at 4x (logged), the renderers and the scale stay.
# M - 40 MiB: 4x does not fit next to the VDP1 back half: a lower internal resolution with VDP1 still on the GPU. The
# frames stay correct at the sample points.
run_vkhost(lowvram_base --vulkan --internal-resolution 4 --hash-sample 4 --option brimir_vdp1_upscaling=disabled)
check_run(lowvram_base 300)
string(REGEX MATCH "core device memory: ([0-9]+)\\.[0-9] MiB after the last frame" ignored "${lowvram_base_err}")
set(lowvram_m "${CMAKE_MATCH_1}")
if(lowvram_m STREQUAL "")
    fail(lowvram_base "no core device memory line")
endif()
math(EXPR lowvram_cap_a "${lowvram_m} + 24")
math(EXPR lowvram_cap_b "${lowvram_m} + 100")
math(EXPR lowvram_cap_c "${lowvram_m} - 40")
foreach(cap IN ITEMS a b c)
    run_vkhost(lowvram_${cap} --vulkan --internal-resolution 4 --hash-sample 4 --fail-alloc-total-above ${lowvram_cap_${cap}})
    check_run(lowvram_${cap} 300)
    check_vulkan_counters(lowvram_${cap})
    check_vdp2_renderer(lowvram_${cap})
    require_log(lowvram_${cap} "Vulkan VDP1 renderer active")
endforeach()
require_log(lowvram_a "the 4x sprite surface could not be allocated")
require_log(lowvram_b "the 4x sprite layers \\([0-9]+ MiB\\) could not be allocated")
foreach(cap IN ITEMS a b)
    require_log(lowvram_${cap} "N x sprite frames shown 0, hidden 0")
    require_log(lowvram_${cap} "VDP1 upscaling off at this internal resolution")
    require_log(lowvram_${cap} "frames at 4x")
endforeach()
require_log(lowvram_c "VDP1 on the GPU unavailable at 4x; trying 3x")
require_log(lowvram_c "VDP2 internal resolution: requested 4x, using [123]x")
forbid_log(lowvram_c "frames at 4x")
# ... with VDP1 upscaling active at 4x when memory runs short (the cap 2 MiB above a 4x upscaling run's memory, then the
# overscan crop changes at run 100 and new output images are needed): upscaling goes off at 4x and the scale stays (not a
# lower scale with upscaling). At most one frame repeats (a frame whose VDP1 ops found no upload space).
set(overscan_at_100_300 --set-option-at 100 brimir_overscan=2)
run_vkhost(software_overscan_at_100_300 ${overscan_at_100_300})
check_software_reference(software_overscan_at_100_300)
run_vkhost(lowvram_on --vulkan --internal-resolution 4)
string(REGEX MATCH "core device memory: ([0-9]+)\\.[0-9] MiB after the last frame" ignored "${lowvram_on_err}")
math(EXPR lowvram_cap_on "${CMAKE_MATCH_1} + 2")
run_vkhost(lowvram_on_short --vulkan --internal-resolution 4 --hash-sample 4 --fail-alloc-total-above ${lowvram_cap_on}
           ${overscan_at_100_300})
check_run(lowvram_on_short 300 REFERENCE software_overscan_at_100_300 ALLOWED 1)
check_vulkan_counters(lowvram_on_short)
check_vdp2_renderer(lowvram_on_short)
require_log(lowvram_on_short "Vulkan VDP1 renderer active")
require_log(lowvram_on_short "VDP1 upscaling: sprite surface at 4x")
require_log(lowvram_on_short "VDP1 upscaling off at 4x: the GPU is short of memory")
forbid_log(lowvram_on_short "frames at [123]x")
message(STATUS "lowvram: M ${lowvram_m} MiB at 4x; caps M + 24 and M + 100: upscaling off at 4x; M - 40: a lower scale, "
               "VDP1 still on the GPU; short of memory with upscaling active: upscaling off, 4x kept")

# Memory pressure for one retro_run (allocations above 30 MiB fail in run 150) at a live 2x -> 4x: 4x does not fit, and
# the 2x layers (freed first) cannot be allocated again, so the VDP2 back half is lost. The output detaches the renderer
# and attaches it again in the same run (still under pressure: 1x, VDP1 in software) instead of freezing the picture:
# that one frame repeats, every other one equals software at the sample points.
run_vkhost(scale_restore_lost --vulkan --internal-resolution 2 --hash-sample 2
           --set-option-at 150 brimir_internal_resolution=4 --fail-alloc-above 30 --fail-alloc-runs 150 151)
check_one_repeat(scale_restore_lost 90)
check_vulkan_counters(scale_restore_lost)
require_log(scale_restore_lost "its layers could not be allocated again")
require_log(scale_restore_lost "VDP2 back half lost at the internal resolution change")
require_log(scale_restore_lost "VDP2 internal resolution: requested 4x, using 1x")
require_log(scale_restore_lost "Internal resolution: frames at 1x")
forbid_log(scale_restore_lost "Vulkan VDP2 renderer unavailable")
# ... and after the pressure: the requested 4x comes back with the scale restore (600 frames after the fallback), while
# VDP1 stays in software until the next attach (a context reset or a content load), as the README says.
run_vkhost(scale_restore_lost_later --vulkan --internal-resolution 2 --frames 800
           --set-option-at 150 brimir_internal_resolution=4 --fail-alloc-above 30 --fail-alloc-runs 150 151)
if(NOT "${scale_restore_lost_later_code}" STREQUAL "0")
    fail(scale_restore_lost_later "brimir_vkhost exited with ${scale_restore_lost_later_code}")
endif()
check_vulkan_counters(scale_restore_lost_later)
require_log(scale_restore_lost_later "VDP2 back half lost at the internal resolution change")
require_log(scale_restore_lost_later "Internal resolution: restored 4x")
require_log(scale_restore_lost_later "Internal resolution: frames at 4x")
require_log(scale_restore_lost_later "VDP1 on the GPU unavailable; VDP1 in software")
message(STATUS "scale_restore_lost: the lost back half is attached again (1x, VDP1 in software), 4x restored later")

# The output images (the ones handed to set_image) cannot be created above 3x: a live 2x -> 4x keeps the renderer and the
# output at 2x (the images are created before the renderer changes, so the two never differ); a live 3x then works.
run_vkhost(output_images_fail --vulkan --internal-resolution 2 --hash-sample 2 --fail-output-images-above 3
           --set-option-at 150 brimir_internal_resolution=4 --set-option-at 200 brimir_internal_resolution=3)
check_run(output_images_fail 300)
check_vulkan_counters(output_images_fail)
check_vdp2_renderer(output_images_fail)
require_log(output_images_fail "vkCreateImage of a 1280x896 output image refused")
require_log(output_images_fail
    "Internal resolution 4x: creating the 1280x896 output images failed: VK_ERROR_OUT_OF_DEVICE_MEMORY; staying at 2x")
string(REGEX MATCHALL "frames at [0-9]x" output_scales "${output_images_fail_err}")
if(NOT "${output_scales}" STREQUAL "frames at 2x;frames at 3x")
    fail(output_images_fail "presented scales '${output_scales}', expected 2x then 3x")
endif()
# ... and at load (4x requested, output images at most 2x wide): the attach tries 4x, 3x, then 2x for the output images
# and attaches the renderer at the output's scale.
run_vkhost(output_images_fail_load --vulkan --internal-resolution 4 --hash-sample 4 --fail-output-images-above 2)
check_run(output_images_fail_load 300)
check_vulkan_counters(output_images_fail_load)
check_vdp2_renderer(output_images_fail_load)
require_log(output_images_fail_load
    "Internal resolution 4x: creating the 1280x896 output images failed: VK_ERROR_OUT_OF_DEVICE_MEMORY; at most 2x")
require_log(output_images_fail_load "vkCreateImage of a 960x672 output image refused")
require_log(output_images_fail_load "VDP2 internal resolution: requested 4x, using 2x")
string(REGEX MATCHALL "frames at [0-9]x" load_scales "${output_images_fail_load_err}")
if(NOT "${load_scales}" STREQUAL "frames at 2x")
    fail(output_images_fail_load "presented scales '${load_scales}', expected 2x")
endif()
# ... and when the sync index mask grows at 4x (the output images are re-created for the larger ring, now at most 2x
# wide): the output steps down to 2x (3x is refused too) and the renderer falls back to it, instead of the copy-only
# output; the sample points stay identical to software, under synchronization validation.
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(output_images_fail_grow --vulkan --internal-resolution 4 --hash-sample 4 --grow-mask 100
           --fail-output-images-above 2 --fail-output-images-on-grow)
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(output_images_fail_grow 300)
check_vulkan_counters(output_images_fail_grow)
check_vdp2_renderer(output_images_fail_grow)
require_log(output_images_fail_grow "vkCreateImage of a 960x672 output image refused")
require_log(output_images_fail_grow
    "Internal resolution 4x: recreating the output images for the new sync index mask failed; using 2x")
forbid_log(output_images_fail_grow "copy-only")
string(REGEX MATCHALL "frames at [0-9]x" grow_scales "${output_images_fail_grow_err}")
if(NOT "${grow_scales}" STREQUAL "frames at 4x;frames at 2x")
    fail(output_images_fail_grow "presented scales '${grow_scales}', expected 4x then 2x")
endif()

# The renderer cannot be attached at any scale (allocations above 8 MiB fail: the 2x output images, 1.1 MiB each, are
# created, the renderer's resources at 2x and at 1x are not): software renderer with the GPU output, and the output
# images shrink back to 1x for its native frames (the memory left equals a 1x request's under the same limit).
run_vkhost(attach_fail --vulkan --internal-resolution 2 --fail-alloc-above 8)
check_run(attach_fail 300)
check_vulkan_counters(attach_fail)
check_software_renderer(attach_fail)
require_log(attach_fail "creating the VDP2 GPU resources failed")
forbid_log(attach_fail "creating the 640x448 output images failed")
run_vkhost(attach_fail_native --vulkan --internal-resolution 1 --fail-alloc-above 8)
check_run(attach_fail_native 300)
require_log(attach_fail_native "creating the VDP2 GPU resources failed")
string(REGEX MATCH "core device memory: [0-9.]+ MiB after the last frame" attach_memory "${attach_fail_err}")
string(REGEX MATCH "core device memory: [0-9.]+ MiB after the last frame" native_memory "${attach_fail_native_err}")
if(attach_memory STREQUAL "" OR NOT attach_memory STREQUAL native_memory)
    fail(attach_fail "'${attach_memory}' after a failed attach at 2x, '${native_memory}' at 1x: the 2x output images were kept")
endif()

# A frontend that reads each image two displayed frames after set_image (RetroArch's threaded video path keeps the
# published images; the latest legal read is before the core's next wait_sync_index for that sync index): live changes
# 1x -> 4x -> 2x under synchronization validation. The replaced output images must stay alive until then (the run fails
# if the core destroys an image or view before its read), and every frame read late is still the right one. Also with
# weave and hidden frames, and across a reinit from inside retro_run.
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
set(deferred_changes --set-option-at 100 brimir_internal_resolution=4 --set-option-at 160 brimir_internal_resolution=2)
run_vkhost(deferred_live --vulkan --defer-image-read 2 --hash-sample 1 ${deferred_changes})
check_run(deferred_live 300)
run_vkhost(deferred_hidden --vulkan --defer-image-read 2 --hash-sample 1 ${deferred_changes} --hide-every 2
           --option brimir_deinterlace_mode=none)
check_run(deferred_hidden 300 REFERENCE software_hidden_none)
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
run_vkhost(deferred_reset --vulkan --defer-image-read 1 --internal-resolution 2 --hash-sample 2 --reset-in-run 150)
check_run(deferred_reset 300)
require_log(deferred_reset "context resets 2,")
foreach(name IN ITEMS deferred_live deferred_hidden deferred_reset)
    check_vulkan_counters(${name})
    check_vdp2_renderer(${name})
endforeach()
foreach(name IN ITEMS deferred_live deferred_hidden)
    string(REGEX MATCHALL "frames at [0-9]x" deferred_scales "${${name}_err}")
    if(NOT "${deferred_scales}" STREQUAL "frames at 1x;frames at 4x;frames at 2x")
        fail(${name} "presented scales '${deferred_scales}', expected 1x, 4x, 2x")
    endif()
endforeach()

# The core's frame submit fails in the two runs of a live 1x -> 4x change (recorded frames 40 and 41): the frontend
# repeats the image it holds, which belongs to the replaced output images, and reads it again late (--defer-image-read 2:
# the second repeat after the next frame, i.e. after a retired image that stopped being current too early would be
# freed). The replaced images must stay alive until a full ring after they stop being current: the run fails if the core
# destroys one before its read. Frames 40 and 41 repeat frame 39, the other 298 frames match software, at 4x from 42 on.
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(repeat_after_change --vulkan --defer-image-read 2 --hash-sample 1 --set-option-at 100
           brimir_internal_resolution=4 --fail-submit-at 100 --fail-submits 2)
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_vulkan_counters(repeat_after_change)
require_log(repeat_after_change "recorded 300 frames \\(298 hardware\\)")
require_log(repeat_after_change "Vulkan frame output failed: vkQueueSubmit failed")
require_log(repeat_after_change "vkQueueSubmit refused")
forbid_log(repeat_after_change "Vulkan VDP2 renderer (unavailable|off)")
if(NOT "${repeat_after_change_code}" STREQUAL "0")
    fail(repeat_after_change "brimir_vkhost exited with ${repeat_after_change_code}")
endif()
list(LENGTH repeat_after_change_hashes repeat_count)
if(NOT repeat_count EQUAL 300)
    fail(repeat_after_change "${repeat_count} frames recorded, expected 300")
endif()
list(GET repeat_after_change_hashes 39 repeat_before)
string(REGEX REPLACE "^frame [0-9]+ " "" repeat_before "${repeat_before}")
foreach(i RANGE 299)
    list(GET repeat_after_change_hashes ${i} got)
    list(GET software_hashes ${i} want)
    if(i EQUAL 40 OR i EQUAL 41)
        string(REGEX REPLACE "^frame [0-9]+ " "" got_pixels "${got}")
        if(NOT got_pixels STREQUAL repeat_before)
            fail(repeat_after_change "recorded frame ${i} is not a repeat of frame 39 ('${got}')")
        endif()
    elseif(NOT got STREQUAL want)
        fail(repeat_after_change "recorded frame ${i} differs from software ('${got}' vs '${want}')")
    endif()
endforeach()
message(STATUS "repeat_after_change: frames 40 and 41 repeat frame 39 (failed submits right after a live change, "
               "late reads), the other 298 identical to software")

# GPU stage 3 (presenter efficiency). A size ping-pong (rotation 90 and back, every 30 frames) with a frontend reading
# each image two displayed frames late, under synchronization validation: the output images of the extent left are
# retired and, once the frontend is done with them (the retirement wait), cached; the way back takes them from the cache
# instead of creating new ones (2 extents created, 4 changes reused) and no compute pipeline is created. The run fails if
# the core destroys or rewrites an image before its late read, and every frame equals software.
set(pingpong --set-option-at 100 brimir_rotation=90 --set-option-at 130 brimir_rotation=0
             --set-option-at 160 brimir_rotation=90 --set-option-at 190 brimir_rotation=0
             --set-option-at 220 brimir_rotation=90)
run_vkhost(software_pingpong ${pingpong})
check_software_reference(software_pingpong)
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(pingpong_deferred --vulkan --defer-image-read 2 ${pingpong})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(pingpong_deferred 300 REFERENCE software_pingpong)
check_vulkan_counters(pingpong_deferred)
check_vdp2_renderer(pingpong_deferred)
require_log(pingpong_deferred "Vulkan frame output: presenter cores 1, output images created 2, reused 4, failed 0,")
compute_pipelines(pingpong_deferred pipelines)
if(NOT pipelines EQUAL pipelines_without_changes)
    fail(pingpong_deferred "${pipelines} compute pipelines created, ${pipelines_without_changes} without size changes")
endif()

# Retry backoff: every output image creation fails in runs 100 .. 159, and the rotation changes at run 100 (1x, so there
# is no lower internal resolution to fall back to): the frontend repeats its image while the core retries the new size
# after 1, 2, 4, 8, 16, 32 runs (tries in runs 100, 101, 103, 107, 115, 131 fail; 163 succeeds), not every run. Recorded
# frames 40 .. 102 (runs 100 .. 162) repeat frame 39; the other frames equal software.
set(rotate_at_100 --set-option-at 100 brimir_rotation=90)
run_vkhost(software_rotate_at_100 ${rotate_at_100})
check_software_reference(software_rotate_at_100)
run_vkhost(output_images_backoff --vulkan --fail-output-images-runs 100 160 ${rotate_at_100})
check_vulkan_counters(output_images_backoff)
require_log(output_images_backoff "Vulkan VDP2 renderer active")
forbid_log(output_images_backoff "Vulkan VDP2 renderer (unavailable|off)")
require_log(output_images_backoff "recorded 300 frames \\(237 hardware\\)")
require_log(output_images_backoff "Vulkan frame output: presenter cores 1, output images created 2, reused 0, failed 6, "
                                  "retries backed off 57;")
require_log(output_images_backoff "the same request is retried after a backoff")
list(GET output_images_backoff_hashes 39 backoff_before)
string(REGEX REPLACE "^frame [0-9]+ " "" backoff_before "${backoff_before}")
foreach(i RANGE 299)
    list(GET output_images_backoff_hashes ${i} got)
    list(GET software_rotate_at_100_hashes ${i} want)
    if(i GREATER_EQUAL 40 AND i LESS_EQUAL 102)
        string(REGEX REPLACE "^frame [0-9]+ " "" got_pixels "${got}")
        if(NOT got_pixels STREQUAL backoff_before)
            fail(output_images_backoff "recorded frame ${i} is not a repeat of frame 39 ('${got}')")
        endif()
    elseif(NOT got STREQUAL want)
        fail(output_images_backoff "recorded frame ${i} differs from software ('${got}' vs '${want}')")
    endif()
endforeach()

# Restore after a downgrade: at 4x the output images above 3x fail in runs 100 .. 399, and the overscan crop changes at
# run 100 (288 x 192 native: 1152 px wide at 4x): the output falls back to 3x for that frame (one hitch, the sample points
# unchanged), then 600 runs later (run 701) the requested 4x is tried again and restored. 800 frames.
set(overscan_at_100 --set-option-at 100 brimir_overscan=2 --frames 800)
run_vkhost(software_overscan_at_100 ${overscan_at_100})
list(LENGTH software_overscan_at_100_hashes restore_reference_count)
if(NOT restore_reference_count EQUAL 800)
    fail(software_overscan_at_100 "${restore_reference_count} frames recorded, expected 800")
endif()
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(restore_after_fallback --vulkan --internal-resolution 4 --hash-sample 4 --fail-output-images-above 3
           --fail-output-images-runs 100 400 ${overscan_at_100})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(restore_after_fallback 800 REFERENCE software_overscan_at_100 FRAMES 800)
check_vulkan_counters(restore_after_fallback)
check_vdp2_renderer(restore_after_fallback)
require_log(restore_after_fallback
    "Internal resolution 4x: creating the 1152x768 output images failed: VK_ERROR_OUT_OF_DEVICE_MEMORY; using 3x")
require_log(restore_after_fallback "Internal resolution: trying 4x again \\(attempt 1 of 3\\)")
require_log(restore_after_fallback "Internal resolution: restored 4x")
require_log(restore_after_fallback "internal resolution restores tried 1, succeeded 1")
require_log(restore_after_fallback "SET_SYSTEM_AV_INFO calls 0,")
string(REGEX MATCHALL "frames at [0-9]x" restore_scales "${restore_after_fallback_err}")
if(NOT "${restore_scales}" STREQUAL "frames at 4x;frames at 3x;frames at 4x")
    fail(restore_after_fallback "presented scales '${restore_scales}', expected 4x, 3x, 4x")
endif()

# GPU stage 3 Task 8 (fallback paths). A restore whose first attempt fails: at 4x the output images above 3x fail in runs
# 100 .. 299 and the overscan crop changes at run 100 (the fallback to 3x); the native size changes at runs 200 (no crop,
# 1280 px wide at 4x) and 350 (the crop again): the attempt at 200 fails (still inside the window, "staying at 3x"), the
# one at 350 restores 4x.
set(restore_retry --set-option-at 100 brimir_overscan=2 --set-option-at 200 brimir_overscan=0
                  --set-option-at 350 brimir_overscan=2 --frames 400)
run_vkhost(software_restore_retry ${restore_retry})
list(LENGTH software_restore_retry_hashes restore_retry_count)
if(NOT restore_retry_count EQUAL 400)
    fail(software_restore_retry "${restore_retry_count} frames recorded, expected 400")
endif()
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(restore_retry --vulkan --internal-resolution 4 --hash-sample 4 --fail-output-images-above 3
           --fail-output-images-runs 100 300 ${restore_retry})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(restore_retry 400 REFERENCE software_restore_retry FRAMES 400)
check_vulkan_counters(restore_retry)
check_vdp2_renderer(restore_retry)
require_log(restore_retry "Internal resolution: trying 4x again \\(attempt 1 of 3\\)")
require_log(restore_retry "Internal resolution: trying 4x again \\(attempt 2 of 3\\)")
require_log(restore_retry "Internal resolution: restored 4x")
require_log(restore_retry "internal resolution restores tried 2, succeeded 1")
require_log(restore_retry "SET_SYSTEM_AV_INFO calls 0,")
string(REGEX MATCHALL "frames at [0-9]x" restore_retry_scales "${restore_retry_err}")
if(NOT "${restore_retry_scales}" STREQUAL "frames at 4x;frames at 3x;frames at 4x")
    fail(restore_retry "presented scales '${restore_retry_scales}', expected 4x, 3x, 4x")
endif()

# ... the fallback of a failed size change is backed off too (each scale keeps its own backoff): at 4x every output
# image creation fails in runs 100 .. 159 and the overscan crop changes at run 100, so the new size fails at 4x and then in
# the fallback at 3x, 2x and 1x. Each scale is tried only in runs 100, 101, 103, 107, 115 and 131 (24 failures; the
# fallback waits for the output's work only in those runs), not every run; run 163 creates the 4x images. Recorded
# frames 40 .. 102 repeat frame 39, the others equal software at the sample points. VDP1 upscaling off (with it, its
# memory would first be freed at 4x and tried once more: lowvram_on_short).
run_vkhost(output_images_backoff_4x --vulkan --internal-resolution 4 --hash-sample 4 --fail-output-images-runs 100 160
           --option brimir_vdp1_upscaling=disabled
           ${overscan_at_100_300})
check_vulkan_counters(output_images_backoff_4x)
forbid_log(output_images_backoff_4x "Vulkan VDP2 renderer (unavailable|off)")
require_log(output_images_backoff_4x "recorded 300 frames \\(237 hardware\\)")
require_log(output_images_backoff_4x "output images created 3, reused 0, failed 24, ")
require_log(output_images_backoff_4x "waits for option changes [0-9]+, fallbacks 6")
list(GET output_images_backoff_4x_hashes 39 backoff_4x_before)
string(REGEX REPLACE "^frame [0-9]+ " "" backoff_4x_before "${backoff_4x_before}")
foreach(i RANGE 299)
    list(GET output_images_backoff_4x_hashes ${i} got)
    list(GET software_overscan_at_100_300_hashes ${i} want)
    if(i GREATER_EQUAL 40 AND i LESS_EQUAL 102)
        string(REGEX REPLACE "^frame [0-9]+ " "" got_pixels "${got}")
        if(NOT got_pixels STREQUAL backoff_4x_before)
            fail(output_images_backoff_4x "recorded frame ${i} is not a repeat of frame 39 ('${got}')")
        endif()
    elseif(NOT got STREQUAL want)
        fail(output_images_backoff_4x "recorded frame ${i} differs from software ('${got}' vs '${want}')")
    endif()
endforeach()

# ... a fast size ping-pong: the rotation changes every 1 to 3 frames (8 changes) with a frontend reading each image two
# displayed frames late, under synchronization validation. Images are retired while the frontend still holds them, so a
# change may find nothing reusable and create images; the run fails if the core destroys or rewrites an image before its
# late read, and every frame equals software.
set(fast_pingpong --set-option-at 100 brimir_rotation=90 --set-option-at 101 brimir_rotation=0
                  --set-option-at 103 brimir_rotation=90 --set-option-at 104 brimir_rotation=0
                  --set-option-at 106 brimir_rotation=90 --set-option-at 109 brimir_rotation=0
                  --set-option-at 110 brimir_rotation=90 --set-option-at 112 brimir_rotation=0)
run_vkhost(software_fast_pingpong ${fast_pingpong})
check_software_reference(software_fast_pingpong)
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(fast_pingpong_deferred --vulkan --defer-image-read 2 ${fast_pingpong})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(fast_pingpong_deferred 300 REFERENCE software_fast_pingpong)
check_vulkan_counters(fast_pingpong_deferred)
check_vdp2_renderer(fast_pingpong_deferred)
require_log(fast_pingpong_deferred "Vulkan frame output: presenter cores 1, output images created [0-9]+, reused [0-9]+, failed 0,")
string(REGEX MATCH "output images created ([0-9]+), reused ([0-9]+)" fast_counts "${fast_pingpong_deferred_err}")
message(STATUS "fallbacks: a restore retried after a failed first attempt, per-scale backoff of a fallback (24 tries in "
               "63 runs), a ping-pong every 1-3 frames with late reads (${fast_counts})")

# An internal resolution change and a size change in the same frame (2x and the overscan crop at run 120, rotated 90),
# with late reads under synchronization validation: both apply at that frame (one new set of images, 384 x 576).
set(scale_and_size --option brimir_rotation=90 --set-option-at 120 brimir_overscan=2)
run_vkhost(software_scale_and_size ${scale_and_size})
check_software_reference(software_scale_and_size)
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(scale_and_size --vulkan --hash-sample 1 --defer-image-read 2 ${scale_and_size}
           --set-option-at 120 brimir_internal_resolution=2)
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(scale_and_size 300 REFERENCE software_scale_and_size)
check_vulkan_counters(scale_and_size)
check_vdp2_renderer(scale_and_size)
string(REGEX MATCHALL "SET_GEOMETRY [0-9]+x[0-9]+" geometries "${scale_and_size_err}")
if(NOT "${geometries}" STREQUAL "SET_GEOMETRY 224x320;SET_GEOMETRY 384x576")
    fail(scale_and_size "SET_GEOMETRY sequence '${geometries}', expected 224x320, 384x576")
endif()
string(REGEX MATCHALL "frames at [0-9]x" scales "${scale_and_size_err}")
if(NOT "${scales}" STREQUAL "frames at 1x;frames at 2x")
    fail(scale_and_size "presented scales '${scales}', expected 1x, 2x")
endif()
message(STATUS "presenter: size ping-pong from the image cache (no new pipeline), retry backoff (6 tries in 63 runs), "
               "4x restored 600 runs after a fallback, scale and size change in one frame")

# VDP1 on the GPU (GPU stage 2): the default with the Vulkan VDP renderer (--gpu-vdp1 sets BRIMIR_VDP1_GPU=1 explicitly;
# --software-vdp1 sets the debug override BRIMIR_VDP1_GPU=0). The VDP1 ops go in the frame's submit, around its VDP2
# work, so the menu is identical to software with one submit per retro_run (with synchronization validation). Every
# submit ends with the readbacks of the framebuffer slices the GPU changed (the CPU shadow), so the save state of
# retro_serialize only waits for fences: no sync submit for reads or saves (the menu never reads the framebuffer).
require_log(vulkan "Vulkan VDP1 renderer active")
set(gpu_vdp1_state "${state_dir}/gpu_vdp1.state")
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(gpu_vdp1 --vulkan --gpu-vdp1 --save-state-at 100 "${gpu_vdp1_state}")
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(gpu_vdp1 300)
check_vulkan_counters(gpu_vdp1)
check_vdp2_renderer(gpu_vdp1)
require_log(gpu_vdp1 "Vulkan VDP1 renderer active")
require_log(gpu_vdp1 "VDP1 on the GPU: [0-9]+ ops-only submits, [0-9]+ sync submits \\(reads 0, saves 0,")
check_sync_counts(gpu_vdp1)
# The state saved with VDP1 on the GPU matches software's: the VDP1 framebuffers (from the shadow; compared strictly by
# brimir_state_diff) and the renderer section (mesh and doubleV from the GPU path).
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${gpu_vdp1_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(gpu_vdp1 "the software- and GPU-VDP1-saved states differ outside the allowlist (exit ${state_diff_code}):\n"
                  "${state_diff_out}${state_diff_err}")
endif()
# ... and the debug override: VDP1 in software inside the Vulkan VDP renderer (stage 1).
run_vkhost(software_vdp1 --vulkan --software-vdp1)
check_run(software_vdp1 300)
check_vulkan_counters(software_vdp1)
check_vdp2_renderer(software_vdp1)
forbid_log(software_vdp1 "Vulkan VDP1 renderer active")
# ... with hidden frames (their submits carry the VDP1 ops too).
run_vkhost(gpu_vdp1_hidden --vulkan --gpu-vdp1 --hide-every 2 --option brimir_deinterlace_mode=bob)
check_run(gpu_vdp1_hidden 300 REFERENCE software_hidden_bob)
check_vulkan_counters(gpu_vdp1_hidden)
check_vdp2_renderer(gpu_vdp1_hidden)
require_log(gpu_vdp1_hidden "180 hidden frames")
# ... and the ops-only submit: the present submit of run 100 is refused, its VDP1 ops are pending again and go alone in
# a second submit of that run (the one allowed ops-only submit, logged by the core); recorded frame 40 repeats frame 39
# (operational exception, as for any failed submit) and every later frame is identical to software, so no VDP1 op was
# lost.
run_vkhost(gpu_vdp1_ops_only --vulkan --gpu-vdp1 --fail-submit-at 100)
check_one_repeat(gpu_vdp1_ops_only 40)
check_vulkan_counters(gpu_vdp1_ops_only) # the refused submit is counted apart: one accepted submit per retro_run
require_log(gpu_vdp1_ops_only "vkQueueSubmit refused")
require_log(gpu_vdp1_ops_only "VDP1 ops-only submit after a refused frame submit")
require_log(gpu_vdp1_ops_only "refused 1, ops-only after refused 1,")
require_log(gpu_vdp1_ops_only "VDP1 on the GPU: [1-9][0-9]* ops-only submits, [0-9]+ sync submits \\(reads 0, saves 0,")
# ... save states: a serialize and unserialize after every frame (single-instance run-ahead's pattern) continues
# exactly; retro_serialize waits for the last submit's readbacks (fence waits only).
run_vkhost(gpu_vdp1_roundtrip --vulkan --gpu-vdp1 --state-roundtrip 1)
check_run(gpu_vdp1_roundtrip 300)
check_vulkan_counters(gpu_vdp1_roundtrip)
check_vdp2_renderer(gpu_vdp1_roundtrip)
require_log(gpu_vdp1_roundtrip "360 state round trips")
check_sync_counts(gpu_vdp1_roundtrip)
# ... run-ahead (hidden frames; the second instance declines to load, at load and half way, so it never runs).
run_vkhost(gpu_vdp1_runahead --vulkan --gpu-vdp1 --runahead)
check_run(gpu_vdp1_runahead 300 REFERENCE software_runahead)
check_vulkan_counters(gpu_vdp1_runahead)
check_vdp2_renderer(gpu_vdp1_runahead)
require_log(gpu_vdp1_runahead "second instance ran 0 frames, 0 hardware frames, context none")
require_log(gpu_vdp1_runahead "second instance declined to load 2 times")
# ... a driver reinit inside retro_run: the detach syncs the GPU framebuffers into software, the attach uploads them.
run_vkhost(gpu_vdp1_reset_in_run --vulkan --gpu-vdp1 --reset-in-run 150)
check_run(gpu_vdp1_reset_in_run 300)
check_vulkan_counters(gpu_vdp1_reset_in_run)
check_vdp2_renderer(gpu_vdp1_reset_in_run)
require_log(gpu_vdp1_reset_in_run "context resets 2,")
# ... and --compare of the two renderers, also at 2x through the sample points.
foreach(compare_case IN ITEMS "--gpu-vdp1" "--gpu-vdp1|--internal-resolution|2|--hash-sample|2")
    string(REPLACE "|" ";" compare_args "${compare_case}")
    execute_process(
        COMMAND "${VKHOST}" ${common_args} --compare ${compare_args}
        OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
    if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 300 frames identical")
        message(FATAL_ERROR "--compare ${compare_args}: exit ${compare_code}\n${compare_out}\n${compare_err}")
    endif()
endforeach()
message(STATUS "gpu_vdp1: VDP1 on the GPU identical to software (shown, hidden, after a refused submit, state round "
               "trips every frame, run-ahead, a reinit in retro_run, --compare at 1x and 2x); --software-vdp1 too")
# ... and the probe (diagnostics, synchronization validation on): the VDP1 times of the VDP2 probe line, with the GPU
# time from timestamp queries (the menu draws and erases every frame), or the core's line saying the queue has no
# timestamps.
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(gpu_vdp1_probe --vulkan --probe)
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(gpu_vdp1_probe 300)
check_vulkan_counters(gpu_vdp1_probe)
require_log(gpu_vdp1_probe "probe: vdp1_front_us +median [0-9.]+ max [0-9.]+ mean [0-9.]+")
if(NOT "${gpu_vdp1_probe_err}" MATCHES "VDP1 probe: no GPU timestamps on this queue")
    string(REGEX MATCH "probe: vdp1_gpu_us +median [0-9.]+ max [0-9.]+ mean ([0-9.]+)" ignored "${gpu_vdp1_probe_err}")
    if(NOT CMAKE_MATCH_1 OR CMAKE_MATCH_1 STREQUAL "0.0")
        fail(gpu_vdp1_probe "vdp1_gpu_us is not above 0 ('${CMAKE_MATCH_1}') and the core did not log missing timestamps")
    endif()
    message(STATUS "gpu_vdp1_probe: VDP1 GPU time mean ${CMAKE_MATCH_1} us per frame (timestamps)")
endif()

# VDP1 upscaling (GPU stage 3; brimir_vdp1_upscaling, Enabled by default): at an internal resolution above 1 the VDP1
# back half also draws the N x sprite surface, in the same submits (at most one per retro_run), and VDP2 decodes it (the
# N x sprite pass; compose reads its layers). The menu's VDP1 drawing is rect-path content, so its sample points stay
# identical to software (and every 2 x 2 block constant, scale2 above). Live changes 1x -> 2x -> 4x -> 1x reallocate the
# surface (free first, logged) under synchronization validation, and the state saved at 2x equals software's (native
# FBRAM); hidden frames draw and decode it too (the core's counts of N x passes in hidden submits).
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
set(nx_state "${state_dir}/vdp1_nx.state")
run_vkhost(vdp1_nx_live --vulkan --gpu-vdp1 --hash-sample 1 --save-state-at 100 "${nx_state}"
           --set-option-at 90 brimir_internal_resolution=2 --set-option-at 160 brimir_internal_resolution=4
           --set-option-at 220 brimir_internal_resolution=1)
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
run_vkhost(vdp1_nx_hidden --vulkan --gpu-vdp1 --internal-resolution 2 --hash-sample 2 --hide-every 2
           --option brimir_deinterlace_mode=bob)
check_run(vdp1_nx_live 300)
check_vulkan_counters(vdp1_nx_live)
check_vdp2_renderer(vdp1_nx_live)
check_sync_counts(vdp1_nx_live)
require_log(vdp1_nx_live "Vulkan VDP1 renderer active")
require_log(vdp1_nx_live "SET_SYSTEM_AV_INFO calls 0,")
string(REGEX MATCHALL "VDP1 upscaling: sprite surface at [0-9]x \\([0-9]+ MiB\\)" nx_surfaces "${vdp1_nx_live_err}")
if(NOT "${nx_surfaces}" STREQUAL "VDP1 upscaling: sprite surface at 2x (20 MiB);VDP1 upscaling: sprite surface at 4x (80 MiB)")
    fail(vdp1_nx_live "sprite surfaces '${nx_surfaces}', expected 2x (20 MiB) then 4x (80 MiB)")
endif()
require_log(vdp1_nx_live "VDP1 upscaling: N x sprite frames shown [1-9][0-9]*, hidden 0; N x VDP1 passes shown [1-9]")
execute_process(COMMAND "${STATE_DIFF}" "${sw_state}" "${nx_state}"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0)
    fail(vdp1_nx_live "the software- and VDP1-upscaling-saved states differ outside the allowlist (exit "
                      "${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()
check_run(vdp1_nx_hidden 300 REFERENCE software_hidden_bob)
check_vulkan_counters(vdp1_nx_hidden)
check_vdp2_renderer(vdp1_nx_hidden)
require_log(vdp1_nx_hidden "180 hidden frames")
require_log(vdp1_nx_hidden "VDP1 upscaling: sprite surface at 2x \\(20 MiB\\)")
# Every hidden submit carried the N x work: its VDP1 N x passes and the N x sprite pass (180 hidden frames, each with a
# VDP2 frame)
string(REGEX MATCH "N x sprite frames shown ([0-9]+), hidden ([0-9]+); N x VDP1 passes shown ([0-9]+), hidden ([0-9]+)"
       nx_counts "${vdp1_nx_hidden_err}")
if(nx_counts STREQUAL "" OR NOT CMAKE_MATCH_2 EQUAL 180 OR CMAKE_MATCH_4 LESS 180)
    fail(vdp1_nx_hidden "'${nx_counts}': expected 180 hidden N x sprite frames and at least 180 hidden VDP1 N x passes")
endif()
message(STATUS "vdp1_nx: VDP1 upscaling on, sample points identical to software (live 1x -> 2x -> 4x -> 1x, hidden "
               "frames: ${nx_counts}), one submit per retro_run, the state at 2x equal to software's")

# ... the option off: nothing N x (no surface, no N x pass), frames as with upscaling on (the menu is rect-path)
run_vkhost(vdp1_nx_off --vulkan --gpu-vdp1 --internal-resolution 2 --hash-sample 2 --option brimir_vdp1_upscaling=disabled)
check_run(vdp1_nx_off 300)
check_vulkan_counters(vdp1_nx_off)
check_vdp2_renderer(vdp1_nx_off)
forbid_log(vdp1_nx_off "sprite surface at")
require_log(vdp1_nx_off "N x sprite frames shown 0, hidden 0; N x VDP1 passes shown 0, hidden 0")

# ... state loads (run-ahead and netplay load one every frame; here a round trip after every frame): a main or mesh
# slice whose loaded bytes equal what the GPU holds is not uploaded, so its N x blocks keep their detail instead of
# being rebuilt from native FBRAM. In the menu nothing changes between the save and the load: every load keeps all six.
run_vkhost(vdp1_nx_roundtrip --vulkan --gpu-vdp1 --internal-resolution 2 --hash-sample 2 --state-roundtrip 1)
check_run(vdp1_nx_roundtrip 300)
check_vulkan_counters(vdp1_nx_roundtrip)
check_vdp2_renderer(vdp1_nx_roundtrip)
check_sync_counts(vdp1_nx_roundtrip)
require_log(vdp1_nx_roundtrip "360 state round trips")
require_log(vdp1_nx_roundtrip "VDP1 state loads 360: main and mesh slices uploaded 0, kept 2160")

# ... live option changes (as from RetroArch's Quick Menu), under synchronization validation: VDP1 upscaling off and on
# and the internal resolution, with weave (the composite keeps the other field) and with run-ahead (hidden frames and a
# second instance). Every frame at its sample points identical to software (no black field), only SET_GEOMETRY for the
# scale changes (never SET_SYSTEM_AV_INFO), one submit per retro_run; the surface follows each change (free first).
set(nx_toggles --internal-resolution 2 --set-option-at 80 brimir_vdp1_upscaling=disabled
               --set-option-at 120 brimir_vdp1_upscaling=enabled --set-option-at 160 brimir_internal_resolution=4
               --set-option-at 200 brimir_vdp1_upscaling=disabled --set-option-at 240 brimir_internal_resolution=3
               --set-option-at 260 brimir_vdp1_upscaling=enabled)
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(vdp1_nx_toggle_weave --vulkan --gpu-vdp1 --hash-sample 1 --option brimir_deinterlace_mode=none ${nx_toggles})
run_vkhost(vdp1_nx_toggle_runahead --vulkan --gpu-vdp1 --hash-sample 1 --runahead ${nx_toggles})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(vdp1_nx_toggle_weave 300 REFERENCE software_weave)
check_run(vdp1_nx_toggle_runahead 300 REFERENCE software_runahead)
foreach(name IN ITEMS vdp1_nx_toggle_weave vdp1_nx_toggle_runahead)
    check_vulkan_counters(${name})
    check_vdp2_renderer(${name})
    require_log(${name} "SET_SYSTEM_AV_INFO calls 0, SET_GEOMETRY calls 3")
    string(REGEX MATCHALL "VDP1 upscaling: sprite surface at [0-9]x \\([0-9]+ MiB\\)" nx_surfaces "${${name}_err}")
    if(NOT "${nx_surfaces}" STREQUAL
       "VDP1 upscaling: sprite surface at 2x (20 MiB);VDP1 upscaling: sprite surface at 2x (20 MiB);VDP1 upscaling: sprite surface at 4x (80 MiB);VDP1 upscaling: sprite surface at 3x (45 MiB)")
        fail(${name} "sprite surfaces '${nx_surfaces}', expected 2x, 2x (off and on), 4x, 3x (off, 3x, on)")
    endif()
    string(REGEX MATCHALL "frames at [0-9]x" scales "${${name}_err}")
    if(NOT "${scales}" STREQUAL "frames at 2x;frames at 4x;frames at 3x")
        fail(${name} "presented scales '${scales}', expected 2x, 4x, 3x")
    endif()
endforeach()
require_log(vdp1_nx_toggle_runahead "second instance ran 0 frames, 0 hardware frames, context none")
require_log(vdp1_nx_toggle_runahead "second instance declined to load 2 times")
require_log(vdp1_nx_toggle_runahead "N x sprite frames shown [1-9][0-9]*, hidden [1-9][0-9]*; N x VDP1 passes shown [1-9][0-9]*, hidden [1-9]")
message(STATUS "vdp1_nx_toggle: live VDP1 upscaling off/on and 2x -> 4x -> 3x with weave and run-ahead, identical to "
               "software at the sample points, no SET_SYSTEM_AV_INFO")
require_log(vdp1_nx_toggle_weave "waits for option changes [1-9]")
# ... VDP1 upscaling toggled at 1x: no N x resources either way, so the changes wait for nothing
run_vkhost(vdp1_nx_toggle_1x --vulkan --gpu-vdp1 --set-option-at 80 brimir_vdp1_upscaling=disabled
           --set-option-at 120 brimir_vdp1_upscaling=enabled --set-option-at 160 brimir_vdp1_upscaling=disabled)
check_run(vdp1_nx_toggle_1x 300)
check_vulkan_counters(vdp1_nx_toggle_1x)
forbid_log(vdp1_nx_toggle_1x "sprite surface at")
require_log(vdp1_nx_toggle_1x "waits for option changes 0, fallbacks 0")

# VDP1 crack fill (brimir_vdp1_crack_fill, disabled by default): its cover maps follow the option, VDP1 upscaling and
# the internal resolution (free first), under synchronization validation. The menu has no cracks, so every frame stays
# identical to software at its sample points; the state saved with it on equals software's (native FBRAM). At 1x it has
# no resources, so its changes wait for nothing.
set(fill_state "${state_dir}/vdp1_fill.state")
set(fill_toggles --internal-resolution 2 --set-option-at 70 brimir_vdp1_crack_fill=enabled
                 --set-option-at 110 brimir_vdp1_upscaling=disabled --set-option-at 130 brimir_vdp1_upscaling=enabled
                 --set-option-at 160 brimir_internal_resolution=4 --set-option-at 200 brimir_vdp1_crack_fill=disabled
                 --set-option-at 230 brimir_internal_resolution=3 --set-option-at 250 brimir_vdp1_crack_fill=enabled)
set(ENV{BRIMIR_VK_SYNC_VALIDATION} 1)
run_vkhost(vdp1_fill_toggle --vulkan --gpu-vdp1 --hash-sample 1 --save-state-at 100 "${fill_state}" ${fill_toggles})
run_vkhost(vdp1_fill_toggle_runahead --vulkan --gpu-vdp1 --hash-sample 1 --runahead ${fill_toggles})
unset(ENV{BRIMIR_VK_SYNC_VALIDATION})
check_run(vdp1_fill_toggle 300)
check_run(vdp1_fill_toggle_runahead 300 REFERENCE software_runahead)
foreach(name IN ITEMS vdp1_fill_toggle vdp1_fill_toggle_runahead)
    check_vulkan_counters(${name})
    check_vdp2_renderer(${name})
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
run_vkhost(vdp1_fill_toggle_1x --vulkan --gpu-vdp1 --set-option-at 80 brimir_vdp1_crack_fill=enabled
           --set-option-at 160 brimir_vdp1_crack_fill=disabled)
check_run(vdp1_fill_toggle_1x 300)
check_vulkan_counters(vdp1_fill_toggle_1x)
forbid_log(vdp1_fill_toggle_1x "VDP1 crack fill")
require_log(vdp1_fill_toggle_1x "waits for option changes 0, fallbacks 0([^0-9]|$)")
run_vkhost(vdp1_fill_default --vulkan --gpu-vdp1 --internal-resolution 2)
run_vkhost(vdp1_fill_off --vulkan --gpu-vdp1 --internal-resolution 2 --option brimir_vdp1_crack_fill=disabled)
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
set(corners_state "${state_dir}/vdp1_corners.state")
set(corners_toggles --internal-resolution 2 --set-option-at 70 brimir_vdp1_exact_corners=enabled
                    --set-option-at 130 brimir_internal_resolution=1 --set-option-at 160 brimir_internal_resolution=4
                    --set-option-at 200 brimir_vdp1_exact_corners=disabled
                    --set-option-at 220 brimir_vdp1_exact_corners=enabled
                    --set-option-at 240 brimir_vdp1_upscaling=disabled)
run_vkhost(vdp1_corners_toggle --vulkan --gpu-vdp1 --hash-sample 1 --save-state-at 100 "${corners_state}"
           ${corners_toggles})
run_vkhost(vdp1_corners_toggle_runahead --vulkan --gpu-vdp1 --hash-sample 1 --runahead ${corners_toggles})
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
run_vkhost(vdp1_corners_jit --vulkan --gpu-vdp1 --internal-resolution 2 --hash-sample 1
           --option brimir_vdp1_exact_corners=enabled --option brimir_sh2_jit=enabled
           --set-option-at 150 brimir_sh2_jit=disabled
           --set-option-at 200 brimir_sh2_jit=enabled)
check_run(vdp1_corners_jit 300)
check_corners_log(vdp1_corners_jit ${corners_jit} ${corners_on} ${corners_jit})
run_vkhost(vdp1_corners_jit_cache --vulkan --gpu-vdp1 --internal-resolution 2 --option brimir_vdp1_exact_corners=enabled
           --option brimir_sh2_jit=enabled --option brimir_sh2_cache=enabled)
check_run(vdp1_corners_jit_cache 300 ALLOWED 300)
check_corners_log(vdp1_corners_jit_cache ${corners_on})
run_vkhost(vdp1_corners_1x --vulkan --gpu-vdp1 --option brimir_vdp1_exact_corners=enabled)
run_vkhost(vdp1_corners_native --vulkan --gpu-vdp1 --internal-resolution 2 --hash-sample 1
           --option brimir_vdp1_exact_corners=enabled --option brimir_vdp1_upscaling=disabled)
run_vkhost(vdp1_corners_software --option brimir_vdp1_exact_corners=enabled)
run_vkhost(vdp1_corners_default --vulkan --gpu-vdp1 --internal-resolution 2)
run_vkhost(vdp1_corners_off --vulkan --gpu-vdp1 --internal-resolution 2 --option brimir_vdp1_exact_corners=disabled)
check_run(vdp1_corners_1x 300)
check_run(vdp1_corners_native 300)
check_run(vdp1_corners_software 0)
check_run(vdp1_corners_off 300 REFERENCE vdp1_corners_default)
foreach(name IN ITEMS vdp1_corners_1x vdp1_corners_native vdp1_corners_software vdp1_corners_default vdp1_corners_off)
    check_corners_log(${name})
endforeach()
message(STATUS "vdp1_corners: VDP1 exact corners off by default; on and off with the option, 2x -> 1x -> 4x, VDP1 "
               "upscaling and the SH-2 JIT, also with run-ahead; the state saved with them on equal")

# Deterministic runs: --fixed-date pins the RTC (BRIMIR_RTC_FIXED: the virtual clock at brimir_bench's lockstep date).
# Two software BIOS runs of 600 frames, started at different host times, are identical: every frame, and the states
# after the last frame in every section (brimir_state_diff --strict), the SMPC RTC fields included.
foreach(run IN ITEMS 1 2)
    run_vkhost(fixed_${run} --warmup 300 --fixed-date --save-state-at 599 "${state_dir}/fixed_${run}.state")
    check_software_reference(fixed_${run})
    require_log(fixed_${run} "RTC fixed to 1994-11-22 00:00:00 \\(virtual clock, guest time 1994-11-22 00:00:00\\)")
endforeach()
if(NOT "${fixed_1_hashes}" STREQUAL "${fixed_2_hashes}")
    fail(fixed_2 "the frames differ from the first --fixed-date run")
endif()
execute_process(COMMAND "${STATE_DIFF}" --strict "${state_dir}/fixed_1.state" "${state_dir}/fixed_2.state"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 0 OR NOT state_diff_out MATCHES "strict: every section identical" OR
   state_diff_out MATCHES "smpc\\.rtc")
    fail(fixed_2 "the two --fixed-date states differ (exit ${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()
# ... a negative control for the strict diff: two runs with different explicit dates must differ under --strict (exit 3,
# the SMPC RTC fields named), and the date must reach the guest: the BIOS copies the time into work RAM, whose bytes then
# differ too.
run_vkhost(fixed_a --fixed-date 2026-10-31T12:00:00 --save-state-at 299 "${state_dir}/fixed_a.state")
run_vkhost(fixed_b --fixed-date 2026-11-30T18:30:00 --save-state-at 299 "${state_dir}/fixed_b.state")
check_software_reference(fixed_a)
check_software_reference(fixed_b)
require_log(fixed_a "RTC fixed to 2026-10-31 12:00:00 \\(virtual clock, guest time 2026-10-31 12:00:00\\)")
require_log(fixed_b "RTC fixed to 2026-11-30 18:30:00 \\(virtual clock, guest time 2026-11-30 18:30:00\\)")
execute_process(COMMAND "${STATE_DIFF}" --strict "${state_dir}/fixed_a.state" "${state_dir}/fixed_b.state"
                OUTPUT_VARIABLE state_diff_out ERROR_VARIABLE state_diff_err RESULT_VARIABLE state_diff_code)
if(NOT state_diff_code EQUAL 3 OR NOT state_diff_out MATCHES "strict: [^\r\n]*NOT ALLOWED" OR
   NOT state_diff_out MATCHES "smpc\\.rtcTimestamp" OR NOT state_diff_out MATCHES "system\\.WRAM(Low|High): [0-9]+ bytes differ")
    fail(fixed_b "state_diff --strict on runs with different --fixed-date dates must exit 3 with the RTC and work RAM "
                 "differences (exit ${state_diff_code}):\n${state_diff_out}${state_diff_err}")
endif()
# ... a date given explicitly, and a malformed one (logged, the RTC left alone).
run_vkhost(fixed_date --frames 1 --warmup 1 --fixed-date 2026-10-31T12:34:56)
require_log(fixed_date "RTC fixed to 2026-10-31 12:34:56 \\(virtual clock, guest time 2026-10-31 12:34:56\\)")
run_vkhost(fixed_bad --frames 1 --warmup 1 --fixed-date 2026-02-30)
require_log(fixed_bad "BRIMIR_RTC_FIXED=2026-02-30 is not 1 or YYYY-MM-DD\\[THH:MM:SS\\]; RTC not fixed")
# ... and software vs Vulkan with the clock pinned: frames identical and every section of each state pair identical.
execute_process(
    COMMAND "${VKHOST}" ${common_args} --compare --fixed-date --compare-state 60
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 5 state pairs identical" OR
   NOT compare_out MATCHES "strict: every section")
    message(FATAL_ERROR "--compare --fixed-date --compare-state 60: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
message(STATUS "fixed_date: two --fixed-date runs identical (frames, every state section, SMPC RTC); software vs "
               "Vulkan identical with strict state compares")

file(REMOVE_RECURSE "${state_dir}")

# --compare: software and Vulkan in two child processes. Identical content passes; a Vulkan run that is rotated 180
# degrees (the menu has content after 400 frames) must exit 3 and report the first differing pixel.
execute_process(
    COMMAND "${VKHOST}" ${common_args} --compare
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR
   NOT compare_out MATCHES "compare: OK, 300 frames identical \\(software vs vulkan VDP2 renderer: 300 hardware frames, [1-9][0-9]* core submits, validation on, 0 validation errors\\)")
    message(FATAL_ERROR "--compare of identical runs: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
# ... with hidden frames and state round trips in both runs.
execute_process(
    COMMAND "${VKHOST}" ${common_args} --compare --hide-every 3 --state-roundtrip 50
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 300 frames identical")
    message(FATAL_ERROR "--compare --hide-every 3 --state-roundtrip 50: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
# ... with state compares: both runs save a state every 60 frames, each pair diffed by brimir_state_diff (VDP1
# framebuffers strictly, the renderer section with doubleV and mesh); a Vulkan run that emulates other frames (hidden
# frames in the Vulkan child only) must fail on the states too.
execute_process(
    COMMAND "${VKHOST}" ${common_args} --compare --compare-state 60
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 5 state pairs identical \\(every 60 frames\\)")
    message(FATAL_ERROR "--compare --compare-state 60: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
set(ENV{BRIMIR_VKHOST_COMPARE_VULKAN_ARGS} "--hide-every 2")
execute_process(
    COMMAND "${VKHOST}" --bios "${BIOS}" --warmup 60 --frames 120 --compare --compare-state 60
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
unset(ENV{BRIMIR_VKHOST_COMPARE_VULKAN_ARGS})
string(REGEX MATCH "work directory kept: ([^\r\n]*)\\)" ignored "${compare_out}")
if(CMAKE_MATCH_1)
    file(REMOVE_RECURSE "${CMAKE_MATCH_1}")
endif()
if(NOT compare_code EQUAL 3 OR NOT compare_out MATCHES "the states after recorded frame 59 differ" OR
   NOT compare_out MATCHES "2 of 2 state pairs differ, first after frame 59")
    message(FATAL_ERROR "--compare-state with differing runs: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
execute_process(
    COMMAND "${VKHOST}" --bios "${BIOS}" --warmup 400 --frames 3 --compare --compare-vulkan-option brimir_rotation=180
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
string(REGEX MATCH "work directory kept: ([^\r\n]*)\\)" ignored "${compare_out}")
if(CMAKE_MATCH_1)
    file(REMOVE_RECURSE "${CMAKE_MATCH_1}")
endif()
if(NOT compare_code EQUAL 3 OR NOT compare_out MATCHES "first at frame 0" OR
   NOT compare_out MATCHES "first differing pixel \\([0-9]+,[0-9]+\\): software 0x[0-9A-F]+, vulkan 0x[0-9A-F]+")
    message(FATAL_ERROR "--compare of different runs: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
# ... at internal resolution 2 against software at 1x, through the sample points.
execute_process(
    COMMAND "${VKHOST}" ${common_args} --compare --internal-resolution 2 --hash-sample 2
    OUTPUT_VARIABLE compare_out ERROR_VARIABLE compare_err RESULT_VARIABLE compare_code)
if(NOT compare_code EQUAL 0 OR NOT compare_out MATCHES "compare: OK, 300 frames identical" OR
   NOT compare_out MATCHES "vulkan: geometry: SET_GEOMETRY 640x448")
    message(FATAL_ERROR "--compare --internal-resolution 2 --hash-sample 2: exit ${compare_code}\n${compare_out}\n${compare_err}")
endif()
message(STATUS "--compare: identical runs pass (also with hidden frames and state round trips, with state compares, and "
               "at 2x through the sample points), a difference is reported (exit 3, first pixel; differing states)")

# --compare must not pass when the Vulkan run silently stayed on software or the copy-only output (the comparison
# would be vacuous). The environment hook adds arguments to the Vulkan child only.
foreach(case IN ITEMS "--refuse-hw|no \"Vulkan frame output ready\"" "--fake-api 1.1|using copy-only frame output"
                      "--fake-api 1.1|no \"Vulkan VDP2 renderer active\""
                      "--preferred-hw gl|read back 0 hardware frames")
    string(REPLACE "|" ";" case_parts "${case}")
    list(GET case_parts 0 case_args)
    list(GET case_parts 1 case_expect)
    set(ENV{BRIMIR_VKHOST_COMPARE_VULKAN_ARGS} "${case_args}")
    execute_process(
        COMMAND "${VKHOST}" --bios "${BIOS}" --warmup 30 --frames 30 --compare
        OUTPUT_VARIABLE vacuous_out ERROR_VARIABLE vacuous_err RESULT_VARIABLE vacuous_code)
    unset(ENV{BRIMIR_VKHOST_COMPARE_VULKAN_ARGS})
    string(REGEX MATCH "work directory kept: ([^\r\n]*)\\)" ignored "${vacuous_out}")
    if(CMAKE_MATCH_1)
        file(REMOVE_RECURSE "${CMAKE_MATCH_1}")
    endif()
    if(NOT vacuous_code EQUAL 3 OR NOT vacuous_out MATCHES "compare: FAILED" OR NOT vacuous_out MATCHES "${case_expect}")
        message(FATAL_ERROR "--compare with Vulkan child '${case_args}' must fail with '${case_expect}': exit "
                            "${vacuous_code}\n${vacuous_out}\n${vacuous_err}")
    endif()
endforeach()
# ... and the options that would make the Vulkan run leave the compute output are refused up front.
foreach(rejected IN ITEMS "--refuse-hw" "--fake-api;1.1" "--option;brimir_renderer=software"
                          "--compare-state;2" "--dump-dir;${CMAKE_CURRENT_BINARY_DIR}/vkhost_rejected_dump;--dump-every;2;--dump-frame;0")
    execute_process(
        COMMAND "${VKHOST}" --bios "${BIOS}" --warmup 1 --frames 1 --compare ${rejected}
        OUTPUT_QUIET ERROR_VARIABLE rejected_err RESULT_VARIABLE rejected_code)
    if(NOT rejected_code EQUAL 1)
        message(FATAL_ERROR "--compare ${rejected} must be a usage error (exit 1), got ${rejected_code}\n${rejected_err}")
    endif()
endforeach()
message(STATUS "--compare: vacuous Vulkan runs and conflicting options are rejected")

# rollback_deterministic: RetroArch's single-instance run-ahead (--rollback: a hidden frame, retro_serialize, the
# shown frame, retro_unserialize, every frame) must emulate exactly what a plain run does (run-ahead, rewind and
# netplay rely on it). The BIOS menu from boot with a fixed RTC date, software renderer, 600 frames:
# the rollback run's frame i is the plain run's frame i + 1 (it runs one frame ahead), and the states saved after the
# same frames (every 60) are identical in every section (brimir_state_diff --strict). The same with the VDP render
# threads off (the threaded default drains them at every save and load) and on the Vulkan renderer (VDP1 and VDP2 on
# the GPU, readbacks at every save).
foreach(variant IN ITEMS software unthreaded vulkan)
    set(variant_args "")
    set(label "rollback_deterministic")
    if(variant STREQUAL "unthreaded")
        set(variant_args --option brimir_threaded_vdp1=disabled --option brimir_threaded_vdp2=disabled)
        set(label "rollback_deterministic (unthreaded VDP)")
    elseif(variant STREQUAL "vulkan")
        set(variant_args --vulkan)
        set(label "rollback_deterministic (Vulkan)")
    endif()
    foreach(mode IN ITEMS plain rollback)
        set(extra "")
        if(mode STREQUAL "rollback")
            set(extra --rollback)
        endif()
        execute_process(
            COMMAND "${VKHOST}" --bios "${BIOS}" --fixed-date --warmup 0 --frames 600 --hash ${variant_args}
                    --save-state-every 60 "${state_dir}/rollback_${variant}_${mode}" ${extra}
            OUTPUT_VARIABLE rb_out ERROR_VARIABLE rb_err RESULT_VARIABLE rb_code)
        if(NOT rb_code EQUAL 0)
            message(FATAL_ERROR "${label} (${mode}): exit ${rb_code}\n${rb_err}")
        endif()
        if(variant STREQUAL "vulkan" AND NOT "${rb_err}" MATCHES "Vulkan VDP2 renderer active")
            message(FATAL_ERROR "${label} (${mode}): the Vulkan VDP2 renderer did not run\n${rb_err}")
        endif()
        if(variant STREQUAL "software")
            require_vdp_threading("${label} (${mode})" "${rb_out}" threaded)
        elseif(variant STREQUAL "unthreaded")
            require_vdp_threading("${label} (${mode})" "${rb_out}" unthreaded)
        endif()
        string(REGEX MATCHALL "frame [0-9]+ [0-9]+x[0-9]+ [0-9a-f]+" rb_lines "${rb_out}")
        set(rb_hashes "")
        foreach(line IN LISTS rb_lines)
            string(REGEX REPLACE "^frame [0-9]+ " "" line "${line}")
            list(APPEND rb_hashes "${line}")
        endforeach()
        set(rb_${mode} "${rb_hashes}")
        if(mode STREQUAL "rollback")
            require_rollback_reuse("${label}" "${rb_err}")
        endif()
    endforeach()
    list(LENGTH rb_plain plain_count)
    list(LENGTH rb_rollback rollback_count)
    if(NOT plain_count EQUAL 600 OR NOT rollback_count EQUAL 600)
        message(FATAL_ERROR "${label}: expected 600 frames from each run, got ${plain_count} and ${rollback_count}")
    endif()
    foreach(i RANGE 0 598)
        math(EXPR next "${i} + 1")
        list(GET rb_rollback ${i} shown)
        list(GET rb_plain ${next} expected)
        if(NOT shown STREQUAL expected)
            message(FATAL_ERROR "${label}: rollback frame ${i} (${shown}) differs from plain frame ${next} (${expected})")
        endif()
    endforeach()
    foreach(k RANGE 59 599 60)
        string(LENGTH "0000${k}" padded_length)
        math(EXPR start "${padded_length} - 5")
        string(SUBSTRING "0000${k}" ${start} 5 padded)
        execute_process(COMMAND "${STATE_DIFF}" --strict "${state_dir}/rollback_${variant}_plain/state_${padded}.bin"
                                "${state_dir}/rollback_${variant}_rollback/state_${padded}.bin"
            OUTPUT_VARIABLE sd_out ERROR_VARIABLE sd_err RESULT_VARIABLE sd_code)
        if(NOT sd_code EQUAL 0)
            message(FATAL_ERROR "${label}: the states after frame ${k} differ (exit ${sd_code}):\n${sd_out}${sd_err}")
        endif()
    endforeach()
    message(STATUS "${label}: 600 frames, --rollback emulates exactly the plain run (frames and 10 states)")
endforeach()

# The rollback runs above write their states after the earlier cleanup
file(REMOVE_RECURSE "${state_dir}")
message(STATUS "brimir_vkhost Vulkan checks passed")
