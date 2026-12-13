# Khronos OpenGL headers (vendored)

- Downloaded: 2026-12-13, the `main` commit of each registry on that day.
- Used by: `brimir-gl` (`src/gpu/gl/`), only when `BRIMIR_OPENGL=ON`; included only through `src/gpu/gl/gl_functions.hpp`.

| File | Upstream | Commit | SHA-256 |
|---|---|---|---|
| `api/GL/glcorearb.h` | https://github.com/KhronosGroup/OpenGL-Registry | `6af574a14089ccfee87efe230ebcdd8742859813` | `65FAE555A8B3B5709099837001E0C14228B3E45651E2D0FA2AD22649833921E1` |
| `api/KHR/khrplatform.h` | https://github.com/KhronosGroup/EGL-Registry | `aa39a34729e6d20b0b982e279c351976a5c91075` | `7B1E01AAA7AD8F6FC34B5C7BDF79EBF5189BB09E2C4D2E79FC5D350623D11E83` |

Downloaded from:

- https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/6af574a14089ccfee87efe230ebcdd8742859813/api/GL/glcorearb.h
- https://raw.githubusercontent.com/KhronosGroup/EGL-Registry/aa39a34729e6d20b0b982e279c351976a5c91075/api/KHR/khrplatform.h

## Licences

- `glcorearb.h`: "Copyright 2013-2026 The Khronos Group Inc.", `SPDX-License-Identifier: MIT` (in the file's header).
- `khrplatform.h`: "Copyright (c) 2008-2018 The Khronos Group Inc.", the MIT-style Khronos "Materials" permission notice
  in the file's header (permission to use, copy, modify, merge, publish, distribute, sublicense and sell; the notice
  must be kept; no warranty).

## Contents

Both files unmodified, byte-identical to the download (LF; `-text` in `.gitattributes`, so git never converts them).
The directory layout is upstream's (`api/GL`, `api/KHR`): `glcorearb.h` includes `<KHR/khrplatform.h>`, so `brimir-gl`
adds `vendor/OpenGL-Registry/api` as a SYSTEM include directory.

## How Brimir uses them

Types and `PFNGL...PROC` typedefs only: `GL_GLEXT_PROTOTYPES` is never defined, so no GL function is declared and the
core links no GL library; every function is loaded into a per-context `GlFunctions` table through the frontend's
`get_proc_address` (`src/gpu/gl/gl_functions.hpp`). On Windows `gl_functions.hpp` defines `APIENTRY` before the include
(and undefines it after), so `glcorearb.h` does not include `<windows.h>`.

## Updating

```powershell
$gl  = (Invoke-RestMethod https://api.github.com/repos/KhronosGroup/OpenGL-Registry/commits/main).sha
$egl = (Invoke-RestMethod https://api.github.com/repos/KhronosGroup/EGL-Registry/commits/main).sha
Invoke-WebRequest "https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/$gl/api/GL/glcorearb.h" -OutFile vendor/OpenGL-Registry/api/GL/glcorearb.h
Invoke-WebRequest "https://raw.githubusercontent.com/KhronosGroup/EGL-Registry/$egl/api/KHR/khrplatform.h" -OutFile vendor/OpenGL-Registry/api/KHR/khrplatform.h
Get-FileHash vendor/OpenGL-Registry/api/GL/glcorearb.h, vendor/OpenGL-Registry/api/KHR/khrplatform.h
```

Then update the commits and hashes above, and build with `BRIMIR_OPENGL=ON`: every `PFNGL...PROC` in the
`BRIMIR_GL_FUNCTIONS` list must still exist.
