// Brimir: force-included into every unit of the core and its precompiled header (src/core/CMakeLists.txt, MSVC only).
// Their code goes to .text$a1, behind the hot sources (code_seg/hot.h) and ahead of all other code.
#pragma code_seg(".text$a1")
