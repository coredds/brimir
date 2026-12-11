# stv_db_gen: generates the ST-V game table from MAME's stv.cpp (vendor/mame). Plain C++20, no dependencies, so it
# builds on every host platform. The parser is a library so tests/unit/test_stv_db_gen.cpp can link it.
add_library(brimir_stv_db_gen_lib STATIC stv_db_parse.cpp)
target_include_directories(brimir_stv_db_gen_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(brimir_stv_db_gen_lib PUBLIC cxx_std_20)
