#include "gl_version.hpp"

#include <charconv>
#include <cstring>
#include <system_error>

namespace brimir::gpu::gl {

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
        GLint value = 0;
        gl.glGetIntegerv(limit.pname, &value);
        if (value < limit.minimum) {
            return std::string(limit.name) + " " + std::to_string(value) + " < " + std::to_string(limit.minimum);
        }
    }
    return {};
}

} // namespace brimir::gpu::gl
