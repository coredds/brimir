# LZMA SDK: the .7z reader (vendored)

- Upstream: https://github.com/ip7z/7zip (Igor Pavlov; the SDK is its `C` folder)
- Tag: `24.05`, commit `fc662341e6f85da78ada0e443f6116b978f79f22` (2024-05-14)
- License: public domain (see `../libchdr/deps/lzma-24.05/LICENSE`)
- Used by: `src/bridge/stv/stv_7z.cpp`, ST-V ROM sets in `.7z` files.

## Contents

Eight sources and five headers of `C/`, unmodified. Everything else they need (the LZMA decoder, the branch filters,
`CpuArch`, `7zTypes.h`) is libchdr's copy of the same version, `vendor/libchdr/deps/lzma-24.05`: keep the two at one
version. `CMakeLists.txt` is Brimir's.

Reads store, LZMA, LZMA2, BCJ2 and the branch filters. Not built in: PPMd (`Z7_PPMD_SUPPORT`). The SDK's C reader has
no encryption, BZip2 or Deflate.
