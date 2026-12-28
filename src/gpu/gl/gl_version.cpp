#include "gl_version.hpp"

#include "gl_program_list.hpp"

#include "gpu/vdp1/vdp1_bindings.hpp"
#include "gpu/vdp2/vdp2_bindings.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <system_error>

namespace brimir::gpu::gl {

// The minimums are the renderer programs' largest needs (their binding tables and workgroup sizes), and those are the
// values the research lists (docs/superpowers/research/2026-12-13-opengl-stage2-research.md §2.4).
static_assert(kRequiredGlStorageBuffers == kRendererGlUsage.storageBuffers && kRequiredGlStorageBuffers == 7);
static_assert(kRequiredGlImages == kRendererGlUsage.images && kRequiredGlImages == 2);
static_assert(kRequiredGlTextures == kRendererGlUsage.textures && kRequiredGlTextures == 5);
static_assert(kRequiredGlOutputResources == kRendererGlUsage.outputResources && kRequiredGlOutputResources == 7);
static_assert(kRequiredGlWorkgroupInvocations == kRendererGlUsage.invocations &&
              kRequiredGlWorkgroupInvocations == 128);
// Shared memory is not in the generated tables: the shaders' own constants (test_gl_programs.cpp sums the GLSL's).
static_assert(kRequiredGlSharedMemorySize ==
                  std::max(vdp2::kMaxComputeSharedMemorySize, vdp1::kMaxComputeSharedMemorySize) &&
              kRequiredGlSharedMemorySize == 14208);
static_assert(kRequiredGlStorageBlockSize == vdp2::kNBGCharBufferSize);

namespace {

// GL_VERSION begins with "<major>.<minor>" in a desktop GL context (vendor text follows after a space or a dot).
bool ParseVersion(const char *version, int &major, int &minor) {
    const char *end = version + std::strlen(version);
    auto [afterMajor, majorError] = std::from_chars(version, end, major);
    if (majorError != std::errc{} || afterMajor == end || *afterMajor != '.') {
        return false;
    }
    return std::from_chars(afterMajor + 1, end, minor).ec == std::errc{};
}

} // namespace

bool GlContextVersion(const GlFunctions &gl, int &major, int &minor) {
    const auto *versionString = reinterpret_cast<const char *>(gl.glGetString(GL_VERSION));
    return versionString != nullptr && ParseVersion(versionString, major, minor);
}

std::string UnmetGlRequirement(const GlFunctions &gl) {
    const auto *versionString = reinterpret_cast<const char *>(gl.glGetString(GL_VERSION));
    if (versionString == nullptr) {
        return "no GL_VERSION";
    }
    int major = 0;
    int minor = 0;
    if (!ParseVersion(versionString, major, minor)) {
        return std::string("OpenGL version \"") + versionString + "\" not understood";
    }
    if (major < kRequiredGlMajor || (major == kRequiredGlMajor && minor < kRequiredGlMinor)) {
        return "OpenGL " + std::to_string(major) + "." + std::to_string(minor) + " < " +
               std::to_string(kRequiredGlMajor) + "." + std::to_string(kRequiredGlMinor);
    }

    GLint profileMask = 0;
    gl.glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profileMask);
    if ((profileMask & GL_CONTEXT_CORE_PROFILE_BIT) == 0) {
        return "not a core profile context";
    }

    for (const RequiredGlLimit &limit : kRequiredGlLimits) {
        GLint64 value = 0;
        gl.glGetInteger64v(limit.pname, &value);
        if (value < limit.minimum) {
            return std::string(limit.name) + " " + std::to_string(value) + " < " + std::to_string(limit.minimum);
        }
    }
    return {};
}

uint32_t MaxInternalScaleForBlockSize(GLint64 bytes) {
    uint32_t scale = 1;
    for (uint32_t n = 2; n <= vdp2::kMaxRenderScale; ++n) {
        if (GLint64{vdp2::CompositeBufferSize(n)} <= bytes) {
            scale = n;
        }
    }
    return scale;
}

uint32_t GlMaxInternalScale(const GlFunctions &gl) {
    // A 64-bit state: glGetIntegerv would clamp it to the largest GLint.
    GLint64 bytes = 0;
    gl.glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &bytes);
    return MaxInternalScaleForBlockSize(bytes);
}

} // namespace brimir::gpu::gl
