// Brimir: force-included into every unit of the VDP front ends and brimir-gpu-common (src/core/CMakeLists.txt, MSVC
// only). Their code goes to .text$b0, behind the core's (code_seg/rest.h) and ahead of brimir-gpu's (gpu_vulkan.h).
#pragma code_seg(".text$b0")
