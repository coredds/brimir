# The failing path of brimir_stv_db_gen --check (ctest entry stv_db_check_stale, tests/CMakeLists.txt).
#
#   cmake -DGEN=<brimir_stv_db_gen> -DSOURCE_DIR=<project source dir> -DWORK_DIR=<dir> -P tests/stv_db_check_stale.cmake
#
# Copies the committed generated table into WORK_DIR, edits the copy by hand and requires --check to report it out of
# date: exit code 1 (not 2, which is a usage, read or parse error) and the message naming the target to run.

cmake_minimum_required(VERSION 3.28)

if(NOT GEN OR NOT EXISTS "${GEN}")
    message(FATAL_ERROR "GEN (brimir_stv_db_gen) not found: ${GEN}")
endif()

set(generated "${SOURCE_DIR}/src/bridge/stv/stv_game_db_generated.cpp")
set(copy "${WORK_DIR}/stv_game_db_generated_altered.cpp")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(COPY_FILE "${generated}" "${copy}")
file(APPEND "${copy}" "// edited by hand\n")

execute_process(
    COMMAND "${GEN}"
        --input "${SOURCE_DIR}/vendor/mame/stv.cpp"
        --commit-file "${SOURCE_DIR}/vendor/mame/COMMIT"
        --output "${copy}"
        --check
    RESULT_VARIABLE code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
)
file(REMOVE "${copy}")

if(NOT code EQUAL 1)
    message(FATAL_ERROR "--check on an edited copy exited ${code}, expected 1\nstdout: ${out}\nstderr: ${err}")
endif()
if(NOT err MATCHES "is out of date; run: cmake --build build --target stv_db_generate")
    message(FATAL_ERROR "--check on an edited copy did not report it out of date\nstderr: ${err}")
endif()
message("--check reported the edited copy out of date (exit 1)")
