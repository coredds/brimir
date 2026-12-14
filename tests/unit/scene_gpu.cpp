#include "scene_gpu.hpp"

#include "catch_amalgamated.hpp"

#if BRIMIR_VULKAN
    #include "gpu_test_device.hpp"
#endif
#if BRIMIR_OPENGL
    #include "gl_test_context.hpp"
#endif

#include <cstdlib>
#include <string>

namespace brimir::test {

SceneApi SelectedSceneApi() {
    const char *env = std::getenv("BRIMIR_SCENE_API");
    if (env == nullptr || *env == '\0') {
#if BRIMIR_VULKAN
        return SceneApi::Vulkan;
#else
        return SceneApi::Gl;
#endif
    }
    const std::string value = env;
    if (value == "vulkan") {
        return SceneApi::Vulkan;
    }
    if (value == "gl") {
        return SceneApi::Gl;
    }
    FAIL("BRIMIR_SCENE_API=" << value << ": not vulkan or gl");
    return SceneApi::Vulkan; // not reached (FAIL throws)
}

std::unique_ptr<SceneGpu> OpenSceneGpu() {
    if (SelectedSceneApi() == SceneApi::Vulkan) {
#if BRIMIR_VULKAN
        return std::make_unique<VulkanSceneGpu>(OpenDevice());
#else
        SKIP("BRIMIR_SCENE_API=vulkan: the Vulkan renderer is not built");
#endif
    }
#if BRIMIR_OPENGL
    return std::make_unique<GlSceneGpu>(OpenGlContext());
#else
    SKIP("BRIMIR_SCENE_API=gl: the OpenGL renderer is not built");
    return nullptr; // not reached (SKIP throws)
#endif
}

} // namespace brimir::test
