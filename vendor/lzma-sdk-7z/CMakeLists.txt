# The .7z reader of the LZMA SDK 24.05 (BRIMIR_VENDOR.md). Its LZMA decoder, filters and CPU detection are libchdr's
# `lzma` target, which is the same version.
add_library(lzma-7z STATIC
  include/7z.h
  include/7zBuf.h
  include/7zCrc.h
  include/Bcj2.h
  include/Lzma2Dec.h
  src/7zArcIn.c
  src/7zBuf.c
  src/7zCrc.c
  src/7zCrcOpt.c
  src/7zDec.c
  src/7zStream.c
  src/Bcj2.c
  src/Lzma2Dec.c
)
target_compile_definitions(lzma-7z PRIVATE Z7_ST)
target_include_directories(lzma-7z PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(lzma-7z PUBLIC lzma)
set_target_properties(lzma-7z PROPERTIES POSITION_INDEPENDENT_CODE ON)
