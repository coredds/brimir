# stv_db_gen: generates the ST-V game table from MAME's stv.cpp (vendor/mame). Plain C++20, no dependencies, so it
# builds on every host platform. The parser, hand table and emitter are a library so tests/unit/test_stv_db_gen.cpp can
# link them.
add_library(brimir_stv_db_gen_lib STATIC stv_db_parse.cpp stv_db_table.cpp stv_db_emit.cpp)
target_include_directories(brimir_stv_db_gen_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(brimir_stv_db_gen_lib PUBLIC cxx_std_20)

add_executable(brimir_stv_db_gen main.cpp)
target_link_libraries(brimir_stv_db_gen PRIVATE brimir_stv_db_gen_lib)

# Writes src/bridge/stv/stv_game_db_generated.cpp (committed; the ctest entry stv_db_generated_current checks it is
# current). Run after changing the hand table or updating vendor/mame/stv.cpp:
#   cmake --build build --target stv_db_generate
add_custom_target(stv_db_generate
    COMMAND brimir_stv_db_gen
        --input ${PROJECT_SOURCE_DIR}/vendor/mame/stv.cpp
        --commit-file ${PROJECT_SOURCE_DIR}/vendor/mame/COMMIT
        --output ${PROJECT_SOURCE_DIR}/src/bridge/stv/stv_game_db_generated.cpp
    COMMENT "Generating src/bridge/stv/stv_game_db_generated.cpp from vendor/mame/stv.cpp"
    VERBATIM
)
