// Brimir: included first by the generated units of the core's hot sources (src/core/CMakeLists.txt, MSVC only),
// behind the precompiled header. Their code goes to .text$a0, the start of .text, ahead of the rest of the core
// (code_seg/rest.h) and of all other code.
#pragma code_seg(".text$a0")
