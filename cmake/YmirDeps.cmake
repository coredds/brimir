# Core library dependencies
# These were originally from Ymir but are now maintained locally

message(STATUS "Adding core library dependencies")

# fmt - formatting library
message(STATUS "==> fmt")
set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/fmt EXCLUDE_FROM_ALL)

# mio - memory mapped I/O
message(STATUS "==> mio")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/mio EXCLUDE_FROM_ALL)

# concurrentqueue - lock-free queue
message(STATUS "==> concurrentqueue")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/concurrentqueue EXCLUDE_FROM_ALL)

# xxHash - hashing library
message(STATUS "==> xxHash")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/xxHash/build/cmake EXCLUDE_FROM_ALL)

# lz4 - compression
message(STATUS "==> lz4")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/lz4/build/cmake EXCLUDE_FROM_ALL)

# libchdr - CHD support
message(STATUS "==> libchdr")
set(BUILD_FUZZER OFF)
set(WITH_LZMA_ASM OFF CACHE BOOL "" FORCE)  # Disable lzma assembly to avoid MASM issues
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/libchdr EXCLUDE_FROM_ALL)

# LZMA SDK - the .7z reader, on libchdr's lzma target
message(STATUS "==> lzma-sdk-7z")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/lzma-sdk-7z EXCLUDE_FROM_ALL)

# dr_libs - single-file audio decoding (dr_mp3)
message(STATUS "==> dr_libs")
add_library(dr_libs INTERFACE)
target_include_directories(dr_libs INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/vendor/dr_libs/include)

# stb - single-file audio decoding (stb_vorbis)
message(STATUS "==> stb")
add_library(stb INTERFACE)
target_include_directories(stb INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/vendor/stb)

message(STATUS "Done adding core library dependencies")

