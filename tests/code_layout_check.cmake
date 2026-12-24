# MSVC: the emulator's code is at the start of .text (ctest entry code_layout, tests/CMakeLists.txt).
#
#   cmake -DCORE=<brimir_libretro.dll> -DBENCH=<brimir_bench.exe> -DVULKAN=ON|OFF -DOPENGL=ON|OFF
#         -P tests/code_layout_check.cmake
#
# Reads each binary's link map (<name>.map next to it, CMakeLists.txt /MAP) and requires the layout that
# BRIMIR_CORE_CODE_SECTION gives (src/core/CMakeLists.txt):
#   - .text starts with .text$a0 (the hot core sources) and .text$a1 (the rest of the core), then .text$b0 (the
#     VDP front ends and brimir-gpu-common) and .text$b1 (brimir-gpu), ahead of .text$di, .text$mn and every other
#     contribution. The core with VULKAN=ON has both b sections, with OPENGL=ON (brimir-gl links the front ends and
#     brimir-gpu-common) at least .text$b0; without Vulkan there is no .text$b1. Only the libretro API installs a GPU
#     renderer: the bench and a core with neither API have the b sections of the GPU code they link, if any (the
#     bench: brimir-gpu-common's few functions the bridge calls);
#   - every function below the end of .text$a1 comes from brimir-core, every function from there to the end of the
#     last b section from brimir-vdp2-front, brimir-vdp1-front, brimir-gpu-common or brimir-gpu (so none from
#     brimir-gl, which stays in .text$mn);
#   - the SH-2 and 68000 interpreters, the scheduler, SCU DMA, VDP1 command processing, the VDP2 software renderer
#     and the SCSP are in .text$a0; in the core with VULKAN=ON or OPENGL=ON, the VDP2 and VDP1 front ends' per-line
#     and per-command work and the renderer's VDP1 recording are in .text$b0; with VULKAN=ON the Vulkan VDP2 and VDP1
#     recording in .text$b1;
#   - the frontend (CoreWrapper::RunFrame; retro_run in the core) comes after the last of these sections.
# A map whose timestamp is not the binary's (a stale map, the binary linked without /MAP) fails too. Prints the
# sections' sizes, the hot functions' .text offsets and their offset mod 64.

cmake_minimum_required(VERSION 3.25)

if(NOT VULKAN MATCHES "^(ON|OFF)$")
    message(FATAL_ERROR "code_layout_check.cmake: pass -DVULKAN=ON or -DVULKAN=OFF (BRIMIR_VULKAN)")
endif()
if(NOT OPENGL MATCHES "^(ON|OFF)$")
    message(FATAL_ERROR "code_layout_check.cmake: pass -DOPENGL=ON or -DOPENGL=OFF (BRIMIR_OPENGL)")
endif()

# Hot functions (MSVC decorated names): all their instances must be in .text$a0
set(hot_names "SH-2 interpreter" "scheduler" "SCU DMA" "VDP1 commands" "VDP2 renderer" "SCSP" "68000 interpreter")
set(hot_regex
    "^\\?\\?\\$Advance@.*@SH2@sh2@ymir@@"
    "^\\?\\?\\$Run@.*@Saturn@ymir@@"
    "^\\?RunDMA@SCU@scu@ymir@@"
    "^\\?VDP1ProcessCommand@VDP@vdp@ymir@@"
    "^\\?\\?\\$VDP2DrawLine@.*@SoftwareVDPRenderer@vdp@ymir@@"
    "^\\?SCSPThreadLoop@SCSP@scsp@ymir@@"
    "^\\?Execute@MC68EC000@m68k@ymir@@")
# The GPU libraries' hot functions, one per library, and their section (in the core only: the b0 ones with VULKAN=ON
# or OPENGL=ON, the b1 ones with VULKAN=ON)
set(gpu_hot_names "VDP2 front end lines" "VDP1 front end commands" "GPU renderer VDP1 recording"
                  "Vulkan VDP2 recording" "Vulkan VDP1 recording" "Vulkan VDP1 N x path")
# ClassifyNx (gpu/vdp1/vdp1_nx_path.hpp) is an inline function the OpenGL back half calls too: the linker keeps one
# copy, which must stay Vulkan's (not brimir-gl's in .text$mn)
set(gpu_hot_regex
    "^\\?RenderLine@Vdp2FrontEnd@vdp2@gpu@brimir@@"
    "^\\?ExecuteCommand@Vdp1FrontEnd@vdp1@gpu@brimir@@"
    "^\\?RecordVdp1Work@GpuVdpRendererCore@gpu@brimir@@"
    "^\\?Record@Vdp2VulkanBackend@vdp2@gpu@brimir@@"
    "^\\?Record@Vdp1VulkanBackend@vdp1@gpu@brimir@@"
    "^\\?ClassifyNx@vdp1@gpu@brimir@@")
set(gpu_hot_sections b0 b0 b0 b1 b1 b1)

set(failures "")
macro(fail msg)
    string(APPEND failures "  ${msg}\n")
endmacro()

# The PE header's TimeDateStamp as 8 lowercase hex digits
function(pe_timestamp binary out)
    file(READ "${binary}" lfanew LIMIT 4 OFFSET 60 HEX)
    string(REGEX REPLACE "^(..)(..)(..)(..)$" "\\4\\3\\2\\1" lfanew "${lfanew}")
    math(EXPR offset "0x${lfanew} + 8")
    file(READ "${binary}" stamp LIMIT 4 OFFSET ${offset} HEX)
    string(REGEX REPLACE "^(..)(..)(..)(..)$" "\\4\\3\\2\\1" stamp "${stamp}")
    set(${out} "${stamp}" PARENT_SCOPE)
endfunction()

# An offset as the map writes it: 8 lowercase hex digits (so offsets compare as strings)
function(hex8 value out)
    math(EXPR hex "${value}" OUTPUT_FORMAT HEXADECIMAL)
    string(SUBSTRING "${hex}" 2 -1 hex)
    string(TOLOWER "${hex}" hex)
    string(REPEAT "0" 8 zeros)
    string(PREPEND hex "${zeros}")
    string(LENGTH "${hex}" len)
    math(EXPR len "${len} - 8")
    string(SUBSTRING "${hex}" ${len} 8 hex)
    set(${out} "${hex}" PARENT_SCOPE)
endfunction()

# Prints the hot functions' offsets of one list (<index>:<offset>:<symbol> entries) in binary <name> and checks that
# each is found and every instance is in [start, end) of its section
function(check_hot name names offsets sections starts ends)
    set(i 0)
    foreach(what IN LISTS names)
        list(GET sections ${i} section)
        list(GET starts ${i} start)
        list(GET ends ${i} end)
        set(found 0)
        foreach(entry IN LISTS offsets)
            if(entry MATCHES "^${i}:([0-9]+):(.*)$")
                set(offset "${CMAKE_MATCH_1}")
                set(sym "${CMAKE_MATCH_2}")
                math(EXPR found "${found} + 1")
                math(EXPR mod64 "${offset} % 64")
                math(EXPR hex "${offset}" OUTPUT_FORMAT HEXADECIMAL)
                string(SUBSTRING "${sym}" 0 60 short)
                message("  ${hex} (mod 64 = ${mod64})  ${short}")
                if(offset LESS start OR offset GREATER_EQUAL end)
                    fail("${name}: ${what} (${sym}) at ${hex}, outside .text$${section}")
                endif()
            endif()
        endforeach()
        if(found EQUAL 0)
            fail("${name}: no ${what} function in the map")
        endif()
        math(EXPR i "${i} + 1")
    endforeach()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# Offsets of the functions matching a list of regexes: <index>:<offset>:<symbol>
function(find_offsets funcs regexes out)
    set(offsets "")
    set(i 0)
    foreach(re IN LISTS regexes)
        string(REGEX REPLACE "^\\^" "^ 0001:[0-9a-f]+ +" line_re "${re}")
        string(REGEX REPLACE "\\$$" " " line_re "${line_re}")
        set(matches "${funcs}")
        list(FILTER matches INCLUDE REGEX "${line_re}")
        foreach(line IN LISTS matches)
            string(REGEX MATCH "^ 0001:([0-9a-f]+) +([^ ]+)" _ "${line}")
            math(EXPR offset "0x${CMAKE_MATCH_1}")
            list(APPEND offsets "${i}:${offset}:${CMAKE_MATCH_2}")
        endforeach()
        math(EXPR i "${i} + 1")
    endforeach()
    set(${out} "${offsets}" PARENT_SCOPE)
endfunction()

# b_required: the b sections the binary must have (b0, b1); gpu_hot: the b sections whose GPU hot functions it must have
function(check_binary binary b_required gpu_hot frontend_names frontend_regex)
    get_filename_component(name "${binary}" NAME_WE)
    get_filename_component(dir "${binary}" DIRECTORY)
    set(map "${dir}/${name}.map")
    if(NOT EXISTS "${binary}" OR NOT EXISTS "${map}")
        fail("${name}: ${binary} or its map ${map} is missing (build brimir_libretro and brimir_bench first)")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()
    pe_timestamp("${binary}" stamp)
    file(STRINGS "${map}" map_stamp REGEX "^ Timestamp is [0-9a-f]+" LIMIT_COUNT 1)
    string(REGEX MATCH "[0-9a-f]+ " map_stamp "${map_stamp}")
    string(STRIP "${map_stamp}" map_stamp)
    if(NOT map_stamp STREQUAL stamp)
        fail("${name}: the map (timestamp ${map_stamp}) is not the binary's (${stamp}): stale, or linked without /MAP")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()

    # The section contributions of .text, in address order
    file(STRINGS "${map}" sections REGEX "^ 0001:[0-9a-f]+ [0-9a-f]+H +\\.text")
    set(order "")
    foreach(line IN LISTS sections)
        string(REGEX MATCH "^ 0001:([0-9a-f]+) ([0-9a-f]+)H +([^ ]+)" _ "${line}")
        set(start "${CMAKE_MATCH_1}")
        set(size "${CMAKE_MATCH_2}")
        list(APPEND order "${CMAKE_MATCH_3}")
        # <tag>_start and <tag>_end of .text$<tag>
        if(CMAKE_MATCH_3 MATCHES "^\\.text\\$(a0|a1|b0|b1)$")
            math(EXPR ${CMAKE_MATCH_1}_start "0x${start}")
            math(EXPR ${CMAKE_MATCH_1}_end "0x${start} + 0x${size}")
        endif()
    endforeach()
    list(LENGTH order count)
    if(count GREATER 6)
        list(SUBLIST order 0 6 first)
    else()
        set(first "${order}")
    endif()
    string(REPLACE ";" ", " first "${first}")
    if(count LESS 2 OR NOT order MATCHES "^\\.text\\$a0;\\.text\\$a1;" OR NOT a0_start EQUAL 0)
        fail("${name}: .text does not start with .text$a0 at offset 0 and .text$a1 (it starts with ${first})")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()
    # Then the b sections in order, each one present when required; none without Vulkan for .text$b1
    set(next 2)
    set(prev ".text$a1")
    set(b_end ${a1_end})
    foreach(tag IN ITEMS b0 b1)
        set(at "")
        if(next LESS count)
            list(GET order ${next} at)
        endif()
        if(at STREQUAL ".text$${tag}")
            math(EXPR next "${next} + 1")
            set(prev "${at}")
            set(b_end ${${tag}_end})
        elseif(tag IN_LIST b_required)
            set(msg "no .text$${tag} after ${prev}; it starts with ${first}")
            fail("${name}: .text does not continue with .text$${tag} (${msg})")
            set(failures "${failures}" PARENT_SCOPE)
            return()
        elseif(".text$${tag}" IN_LIST order)
            fail("${name}: .text$${tag} is not right after ${prev} (it starts with ${first})")
            set(failures "${failures}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    if(NOT VULKAN AND ".text$b1" IN_LIST order)
        fail("${name}: .text$b1 in a build without Vulkan")
    endif()

    # Functions (public and static); addresses are 8 hex digits, so they compare as strings
    file(STRINGS "${map}" funcs REGEX "^ 0001:[0-9a-f]+ +[^ ]+ +[0-9a-f]+ f ")
    hex8(${a1_end} a1_end_hex)
    hex8(${b_end} b_end_hex)
    # A function of another target there counts only when it is not folded (/OPT:ICF) into a function of the range's
    # own targets: a folded one shares that function's address and has no code of its own.
    set(core_addrs "")
    set(gpu_addrs "")
    set(core_candidates "")
    set(gpu_candidates "")
    foreach(line IN LISTS funcs)
        string(SUBSTRING "${line}" 6 8 addr)
        if(addr STRLESS a1_end_hex)
            if(line MATCHES " brimir-core:[^ ]+$")
                list(APPEND core_addrs "${addr}")
            else()
                list(APPEND core_candidates "${line}")
            endif()
        elseif(addr STRLESS b_end_hex)
            if(line MATCHES " brimir-(vdp2-front|vdp1-front|gpu-common|gpu):[^ ]+$")
                list(APPEND gpu_addrs "${addr}")
            else()
                list(APPEND gpu_candidates "${line}")
            endif()
        endif()
    endforeach()
    foreach(range IN ITEMS core gpu)
        set(foreign "")
        set(foreign_count 0)
        foreach(line IN LISTS ${range}_candidates)
            string(SUBSTRING "${line}" 6 8 addr)
            if(NOT addr IN_LIST ${range}_addrs)
                math(EXPR foreign_count "${foreign_count} + 1")
                if(foreign_count LESS_EQUAL 5)
                    string(APPEND foreign "\n   ${line}")
                endif()
            endif()
        endforeach()
        set(${range}_foreign "${foreign}")
        set(${range}_foreign_count ${foreign_count})
    endforeach()
    find_offsets("${funcs}" "${hot_regex}" hot_offsets)
    set(gpu_names "")
    set(gpu_regex "")
    set(gpu_sections "")
    set(i 0)
    foreach(tag IN LISTS gpu_hot_sections)
        if(tag IN_LIST gpu_hot)
            list(GET gpu_hot_names ${i} what)
            list(GET gpu_hot_regex ${i} re)
            list(APPEND gpu_names "${what}")
            list(APPEND gpu_regex "${re}")
            list(APPEND gpu_sections ${tag})
        endif()
        math(EXPR i "${i} + 1")
    endforeach()
    find_offsets("${funcs}" "${gpu_regex}" gpu_hot_offsets)
    find_offsets("${funcs}" "${frontend_regex}" frontend_offsets)
    math(EXPR a0_kb "${a0_end} / 1024")
    math(EXPR a1_kb "(${a1_end} - ${a0_end}) / 1024")
    set(sizes ".text$a0 ${a0_kb} KB, .text$a1 ${a1_kb} KB")
    foreach(tag IN ITEMS b0 b1)
        if(".text$${tag}" IN_LIST order)
            math(EXPR kb "(${${tag}_end} - ${${tag}_start}) / 1024")
            string(APPEND sizes ", .text$${tag} ${kb} KB")
        endif()
    endforeach()
    message("${name}: ${sizes}, then ${first}")
    if(core_foreign_count GREATER 0)
        fail("${name}: ${core_foreign_count} functions of other targets in the core's sections, e.g.:${core_foreign}")
    endif()
    if(gpu_foreign_count GREATER 0)
        set(msg "${gpu_foreign_count} functions of other targets in the GPU libraries' sections")
        fail("${name}: ${msg}, e.g.:${gpu_foreign}")
    endif()

    # Each hot function: found, and every instance in its section
    set(hot_sections "")
    set(starts "")
    set(ends "")
    foreach(what IN LISTS hot_names)
        list(APPEND hot_sections a0)
        list(APPEND starts 0)
        list(APPEND ends ${a0_end})
    endforeach()
    check_hot("${name}" "${hot_names}" "${hot_offsets}" "${hot_sections}" "${starts}" "${ends}")
    if(gpu_names)
        set(starts "")
        set(ends "")
        foreach(tag IN LISTS gpu_sections)
            list(APPEND starts ${${tag}_start})
            list(APPEND ends ${${tag}_end})
        endforeach()
        check_hot("${name}" "${gpu_names}" "${gpu_hot_offsets}" "${gpu_sections}" "${starts}" "${ends}")
    endif()

    # Each frontend function: found, behind the core's and the GPU libraries' sections
    set(i 0)
    foreach(what IN LISTS frontend_names)
        set(found 0)
        foreach(entry IN LISTS frontend_offsets)
            if(entry MATCHES "^${i}:([0-9]+):")
                math(EXPR found "${found} + 1")
                if(CMAKE_MATCH_1 LESS b_end)
                    fail("${name}: ${what} inside the core's or the GPU libraries' sections")
                endif()
            endif()
        endforeach()
        if(found EQUAL 0)
            fail("${name}: no ${what} function in the map")
        endif()
        math(EXPR i "${i} + 1")
    endforeach()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

if(VULKAN)
    set(core_b "b0;b1")
elseif(OPENGL)
    set(core_b "b0")
else()
    set(core_b "")
endif()
check_binary("${CORE}" "${core_b}" "${core_b}" "CoreWrapper::RunFrame;retro_run"
             "^\\?RunFrame@CoreWrapper@brimir@@;^retro_run$")
check_binary("${BENCH}" "" "" "CoreWrapper::RunFrame" "^\\?RunFrame@CoreWrapper@brimir@@")

if(failures)
    message(FATAL_ERROR "The emulator's code is not at the start of .text (src/core/CMakeLists.txt, "
                        "BRIMIR_CORE_CODE_SECTION):\n${failures}")
endif()
message("The emulator's code is at the start of .text in both binaries")
