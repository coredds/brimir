# MSVC: the emulator's code is at the start of .text (ctest entry code_layout, tests/CMakeLists.txt).
#
#   cmake -DCORE=<brimir_libretro.dll> -DBENCH=<brimir_bench.exe> -P tests/code_layout_check.cmake
#
# Reads each binary's link map (<name>.map next to it, CMakeLists.txt /MAP) and requires the layout that
# BRIMIR_CORE_CODE_SECTION gives (src/core/CMakeLists.txt):
#   - .text starts with .text$a0 (the hot core sources) and .text$a1 (the rest of the core), ahead of .text$di,
#     .text$mn and every other contribution;
#   - every function below the end of .text$a1 comes from brimir-core;
#   - the SH-2 and 68000 interpreters, the scheduler, SCU DMA, VDP1 command processing, the VDP2 software renderer
#     and the SCSP are in .text$a0;
#   - the frontend (CoreWrapper::RunFrame; retro_run in the core) comes after the core.
# A map whose timestamp is not the binary's (a stale map, the binary linked without /MAP) fails too. Prints the hot
# functions' .text offsets and their offset mod 64.

cmake_minimum_required(VERSION 3.25)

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

function(check_binary binary frontend_names frontend_regex)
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
        list(APPEND order "${CMAKE_MATCH_3}")
        if(CMAKE_MATCH_3 STREQUAL ".text$a0")
            math(EXPR a0_start "0x${CMAKE_MATCH_1}")
            math(EXPR a0_end "0x${CMAKE_MATCH_1} + 0x${CMAKE_MATCH_2}")
        elseif(CMAKE_MATCH_3 STREQUAL ".text$a1")
            math(EXPR a1_end "0x${CMAKE_MATCH_1} + 0x${CMAKE_MATCH_2}")
        endif()
    endforeach()
    list(SUBLIST order 0 4 first)
    string(REPLACE ";" ", " first "${first}")
    list(LENGTH order count)
    if(count LESS 2 OR NOT order MATCHES "^\\.text\\$a0;\\.text\\$a1;" OR NOT a0_start EQUAL 0)
        fail("${name}: .text does not start with .text$a0 at offset 0 and .text$a1 (it starts with ${first})")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()

    # Functions (public and static); addresses are 8 hex digits, so they compare as strings
    file(STRINGS "${map}" funcs REGEX "^ 0001:[0-9a-f]+ +[^ ]+ +[0-9a-f]+ f ")
    math(EXPR a1_end_hex "${a1_end}" OUTPUT_FORMAT HEXADECIMAL)
    string(SUBSTRING "${a1_end_hex}" 2 -1 a1_end_hex)
    string(TOLOWER "${a1_end_hex}" a1_end_hex)
    string(REPEAT "0" 8 zeros)
    string(PREPEND a1_end_hex "${zeros}")
    string(LENGTH "${a1_end_hex}" len)
    math(EXPR len "${len} - 8")
    string(SUBSTRING "${a1_end_hex}" ${len} 8 a1_end_hex)
    # A function of another target there counts only when it is not folded (/OPT:ICF) into a core function: a folded
    # one shares that function's address and has no code of its own.
    set(core_addrs "")
    set(candidates "")
    foreach(line IN LISTS funcs)
        string(SUBSTRING "${line}" 6 8 addr)
        if(addr STRLESS a1_end_hex)
            if(line MATCHES " brimir-core:[^ ]+$")
                list(APPEND core_addrs "${addr}")
            else()
                list(APPEND candidates "${line}")
            endif()
        endif()
    endforeach()
    set(foreign "")
    set(foreign_count 0)
    foreach(line IN LISTS candidates)
        string(SUBSTRING "${line}" 6 8 addr)
        if(NOT addr IN_LIST core_addrs)
            math(EXPR foreign_count "${foreign_count} + 1")
            if(foreign_count LESS_EQUAL 5)
                string(APPEND foreign "\n   ${line}")
            endif()
        endif()
    endforeach()
    # Offsets of the hot and frontend functions: <index>:<offset>:<symbol>
    set(hot_offsets "")
    set(i 0)
    foreach(re IN LISTS hot_regex)
        string(REGEX REPLACE "^\\^" "^ 0001:[0-9a-f]+ +" line_re "${re}")
        set(matches "${funcs}")
        list(FILTER matches INCLUDE REGEX "${line_re}")
        foreach(line IN LISTS matches)
            string(REGEX MATCH "^ 0001:([0-9a-f]+) +([^ ]+)" _ "${line}")
            math(EXPR offset "0x${CMAKE_MATCH_1}")
            list(APPEND hot_offsets "${i}:${offset}:${CMAKE_MATCH_2}")
        endforeach()
        math(EXPR i "${i} + 1")
    endforeach()
    set(frontend_offsets "")
    set(i 0)
    foreach(re IN LISTS frontend_regex)
        string(REGEX REPLACE "^\\^" "^ 0001:[0-9a-f]+ +" line_re "${re}")
        string(REGEX REPLACE "\\$$" " " line_re "${line_re}")
        set(matches "${funcs}")
        list(FILTER matches INCLUDE REGEX "${line_re}")
        foreach(line IN LISTS matches)
            string(REGEX MATCH "^ 0001:([0-9a-f]+)" _ "${line}")
            math(EXPR offset "0x${CMAKE_MATCH_1}")
            list(APPEND frontend_offsets "${i}:${offset}")
        endforeach()
        math(EXPR i "${i} + 1")
    endforeach()
    math(EXPR a0_kb "${a0_end} / 1024")
    math(EXPR a1_kb "(${a1_end} - ${a0_end}) / 1024")
    message("${name}: .text$a0 ${a0_kb} KB, .text$a1 ${a1_kb} KB, then ${first}")
    if(foreign_count GREATER 0)
        fail("${name}: ${foreign_count} functions of other targets in the core's sections, e.g.:${foreign}")
    endif()

    # Each hot function: found, and every instance in .text$a0
    set(i 0)
    foreach(what IN LISTS hot_names)
        set(found 0)
        foreach(entry IN LISTS hot_offsets)
            if(entry MATCHES "^${i}:([0-9]+):(.*)$")
                set(offset "${CMAKE_MATCH_1}")
                set(sym "${CMAKE_MATCH_2}")
                math(EXPR found "${found} + 1")
                math(EXPR mod64 "${offset} % 64")
                math(EXPR hex "${offset}" OUTPUT_FORMAT HEXADECIMAL)
                string(SUBSTRING "${sym}" 0 60 short)
                message("  ${hex} (mod 64 = ${mod64})  ${short}")
                if(offset GREATER_EQUAL a0_end)
                    fail("${name}: ${what} (${sym}) at ${hex}, behind .text$a0")
                endif()
            endif()
        endforeach()
        if(found EQUAL 0)
            fail("${name}: no ${what} function in the map")
        endif()
        math(EXPR i "${i} + 1")
    endforeach()

    # Each frontend function: found, behind the core
    set(i 0)
    foreach(what IN LISTS frontend_names)
        set(found 0)
        foreach(entry IN LISTS frontend_offsets)
            if(entry MATCHES "^${i}:([0-9]+)$")
                math(EXPR found "${found} + 1")
                if(CMAKE_MATCH_1 LESS a1_end)
                    fail("${name}: ${what} inside the core's sections")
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

check_binary("${CORE}" "CoreWrapper::RunFrame;retro_run" "^\\?RunFrame@CoreWrapper@brimir@@;^retro_run$")
check_binary("${BENCH}" "CoreWrapper::RunFrame" "^\\?RunFrame@CoreWrapper@brimir@@")

if(failures)
    message(FATAL_ERROR "The emulator's code is not at the start of .text (src/core/CMakeLists.txt, "
                        "BRIMIR_CORE_CODE_SECTION):\n${failures}")
endif()
message("The emulator's code is at the start of .text in both binaries")
