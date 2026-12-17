// Brimir: force-included into every unit of brimir-gpu (src/core/CMakeLists.txt, MSVC only). Their code goes to .text$b1,
// behind the API-neutral GPU code (code_seg/gpu_front.h) and ahead of all other code.
#pragma code_seg(".text$b1")
