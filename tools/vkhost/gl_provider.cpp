// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "gl_provider.hpp"

#include "host.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/headless_gl_context.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <tuple>
#include <type_traits>
#include <utility>

namespace vkhost {

namespace {

using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::HeadlessGlContext;

GlProvider* g_provider = nullptr;

// One index per function of brimir-gl's list (the core loads exactly these through get_proc_address).
enum FunctionIndex : size_t {
#define VKHOST_GL_INDEX(type, name, tier) k_##name,
    BRIMIR_GL_FUNCTIONS(VKHOST_GL_INDEX)
#undef VKHOST_GL_INDEX
        kFunctionCount
};

constexpr const char* kNames[kFunctionCount] = {
#define VKHOST_GL_NAME(type, name, tier) #name,
    BRIMIR_GL_FUNCTIONS(VKHOST_GL_NAME)
#undef VKHOST_GL_NAME
};

// Each function's tier (33: GL 3.3 or earlier; 43: GL 4.0 to 4.3, the compute tier).
constexpr int kTiers[kFunctionCount] = {
#define VKHOST_GL_TIER(type, name, tier) tier,
    BRIMIR_GL_FUNCTIONS(VKHOST_GL_TIER)
#undef VKHOST_GL_TIER
};

// The current context's functions behind the wrappers (all null between contexts).
void* g_real[kFunctionCount] = {};

void SetReal(const GlFunctions* gl) {
#define VKHOST_GL_REAL(type, name, tier) g_real[k_##name] = gl != nullptr ? reinterpret_cast<void*>(gl->name) : nullptr;
    BRIMIR_GL_FUNCTIONS(VKHOST_GL_REAL)
#undef VKHOST_GL_REAL
}

// The name bound to an allocation's target (`binding`: the target's binding query; 0: none), read with the context's
// own glGetIntegerv (not a call of the core's).
GLuint BoundName(GLenum binding) {
    GLint name = 0;
    if (binding != 0) {
        reinterpret_cast<PFNGLGETINTEGERVPROC>(g_real[k_glGetIntegerv])(binding, &name);
    }
    return static_cast<GLuint>(name);
}

GLenum BufferBinding(GLenum target) {
    switch (target) {
    case GL_ARRAY_BUFFER: return GL_ARRAY_BUFFER_BINDING;
    case GL_ATOMIC_COUNTER_BUFFER: return GL_ATOMIC_COUNTER_BUFFER_BINDING;
    case GL_COPY_READ_BUFFER: return GL_COPY_READ_BUFFER_BINDING;
    case GL_COPY_WRITE_BUFFER: return GL_COPY_WRITE_BUFFER_BINDING;
    case GL_DISPATCH_INDIRECT_BUFFER: return GL_DISPATCH_INDIRECT_BUFFER_BINDING;
    case GL_DRAW_INDIRECT_BUFFER: return GL_DRAW_INDIRECT_BUFFER_BINDING;
    case GL_ELEMENT_ARRAY_BUFFER: return GL_ELEMENT_ARRAY_BUFFER_BINDING;
    case GL_PIXEL_PACK_BUFFER: return GL_PIXEL_PACK_BUFFER_BINDING;
    case GL_PIXEL_UNPACK_BUFFER: return GL_PIXEL_UNPACK_BUFFER_BINDING;
    case GL_SHADER_STORAGE_BUFFER: return GL_SHADER_STORAGE_BUFFER_BINDING;
    case GL_TRANSFORM_FEEDBACK_BUFFER: return GL_TRANSFORM_FEEDBACK_BUFFER_BINDING;
    case GL_UNIFORM_BUFFER: return GL_UNIFORM_BUFFER_BINDING;
    default: return 0;
    }
}

GLenum TextureBinding(GLenum target) {
    switch (target) {
    case GL_TEXTURE_2D: return GL_TEXTURE_BINDING_2D;
    case GL_TEXTURE_2D_ARRAY: return GL_TEXTURE_BINDING_2D_ARRAY;
    case GL_TEXTURE_3D: return GL_TEXTURE_BINDING_3D;
    case GL_TEXTURE_RECTANGLE: return GL_TEXTURE_BINDING_RECTANGLE;
    default: return 0;
    }
}

// The bytes of a width x height (x depth) texture: 4 a texel, one level (every format the core allocates).
uint64_t TextureBytes(GLsizei width, GLsizei height, GLsizei depth = 1) {
    return uint64_t{4} * static_cast<uint64_t>(std::max(width, 0)) * static_cast<uint64_t>(std::max(height, 0)) *
           static_cast<uint64_t>(std::max(depth, 0));
}

// The wrapper the core gets for function Index: counts and checks the call, then forwards it to the context's function.
template <typename Fn, size_t Index>
struct Wrapped;

template <typename R, typename... Args, size_t Index>
struct Wrapped<R(BRIMIR_GL_APIENTRY*)(Args...), Index> {
    using Fn = R(BRIMIR_GL_APIENTRY*)(Args...);

    static R BRIMIR_GL_APIENTRY Call(Args... args) {
        using Kind = GlProvider::CallKind;
        Kind kind = Kind::Other;
        if constexpr (Index == k_glDrawArrays || Index == k_glBlitFramebuffer || Index == k_glClearBufferuiv) {
            kind = Kind::Draw;
        } else if constexpr (Index == k_glDispatchCompute || Index == k_glDispatchComputeIndirect) {
            kind = Kind::Dispatch;
        } else if constexpr (Index == k_glClientWaitSync) {
            kind = Kind::SerializeWait;
        } else if constexpr (Index == k_glMapBufferRange) {
            kind = Kind::SerializeMap;
        } else if constexpr (Index == k_glGetSynciv || Index == k_glUnmapBuffer || Index == k_glBindBuffer ||
                             Index == k_glGetError) {
            kind = Kind::SerializeOther;
        }
        if constexpr (Index == k_glBindFramebuffer) {
            const GLuint framebuffer = std::get<1>(std::forward_as_tuple(args...));
            if (framebuffer != 0 && framebuffer == g_provider->Framebuffer()) {
                kind = Kind::FrontendBind;
            }
        }
        if (!g_provider->OnCoreCall(kNames[Index], kind, kTiers[Index] != 33)) {
            if constexpr (!std::is_void_v<R>) {
                return R{};
            } else {
                return;
            }
        }
        if constexpr (Index == k_glClientWaitSync) {
            if (g_provider->FailSerializeWait()) {
                return GL_WAIT_FAILED; // --fail-serialize-waits
            }
        }
        if constexpr (Index == k_glGetError) {
            if (g_provider->TakeInjectedOutOfMemory()) {
                return GL_OUT_OF_MEMORY; // a refused allocation's, before the context's own flags
            }
        }
        // --fail-alloc-above, --fail-alloc-total-above, --fail-output-images-above: a refused allocation is not made
        using Object = GlProvider::GlObject;
        if constexpr (Index == k_glBufferData) {
            const GLenum target = std::get<0>(std::forward_as_tuple(args...));
            const GLsizeiptr size = std::get<1>(std::forward_as_tuple(args...));
            if (!g_provider->OnAllocate(kNames[Index], Object::Buffer, BoundName(BufferBinding(target)),
                                        static_cast<uint64_t>(std::max<GLsizeiptr>(size, 0)), 0, 0)) {
                return;
            }
        } else if constexpr (Index == k_glTexStorage2D || Index == k_glTexImage2D) {
            // glTexStorage2D(target, levels, format, w, h); glTexImage2D(target, level, format, w, h, ...)
            const GLenum target = std::get<0>(std::forward_as_tuple(args...));
            const GLsizei width = std::get<3>(std::forward_as_tuple(args...));
            const GLsizei height = std::get<4>(std::forward_as_tuple(args...));
            if (!g_provider->OnAllocate(kNames[Index], Object::Texture, BoundName(TextureBinding(target)),
                                        TextureBytes(width, height), static_cast<uint32_t>(std::max(width, 0)),
                                        static_cast<uint32_t>(std::max(height, 0)))) {
                return;
            }
        } else if constexpr (Index == k_glTexStorage3D) {
            const GLenum target = std::get<0>(std::forward_as_tuple(args...));
            const GLsizei width = std::get<3>(std::forward_as_tuple(args...));
            const GLsizei height = std::get<4>(std::forward_as_tuple(args...));
            const GLsizei depth = std::get<5>(std::forward_as_tuple(args...));
            if (!g_provider->OnAllocate(kNames[Index], Object::Texture, BoundName(TextureBinding(target)),
                                        TextureBytes(width, height, depth), static_cast<uint32_t>(std::max(width, 0)),
                                        static_cast<uint32_t>(std::max(height, 0)))) {
                return;
            }
        }
        const Fn real = reinterpret_cast<Fn>(g_real[Index]);
        if constexpr (Index == k_glGetString) {
            const GLenum name = std::get<0>(std::forward_as_tuple(args...));
            if (name == GL_VERSION && g_provider->FakeVersion() != nullptr) {
                return reinterpret_cast<const GLubyte*>(g_provider->FakeVersion());
            }
        }
        if constexpr (std::is_void_v<R>) {
            real(args...);
            if constexpr (Index == k_glBindFramebuffer) {
                const auto [target, framebuffer] = std::forward_as_tuple(args...);
                g_provider->OnFramebufferBound(target, framebuffer);
            }
            if constexpr (Index == k_glDeleteFramebuffers) {
                const auto [count, framebuffers] = std::forward_as_tuple(args...);
                g_provider->OnFramebuffersDeleted(count, framebuffers);
            }
            if constexpr (Index == k_glDeleteBuffers || Index == k_glDeleteTextures) {
                const auto [count, objects] = std::forward_as_tuple(args...);
                g_provider->OnDelete(Index == k_glDeleteBuffers ? Object::Buffer : Object::Texture, count, objects);
            }
            if constexpr (Index == k_glGetIntegerv) {
                const auto [pname, data] = std::forward_as_tuple(args...);
                if (g_provider->FakeVersion() != nullptr && data != nullptr) {
                    if (pname == GL_MAJOR_VERSION) {
                        *data = static_cast<GLint>(g_provider->FakeMajor());
                    } else if (pname == GL_MINOR_VERSION) {
                        *data = static_cast<GLint>(g_provider->FakeMinor());
                    }
                }
            }
        } else {
            return real(args...);
        }
    }
};

void* const kWrappers[kFunctionCount] = {
#define VKHOST_GL_WRAPPER(type, name, tier) reinterpret_cast<void*>(&Wrapped<type, k_##name>::Call),
    BRIMIR_GL_FUNCTIONS(VKHOST_GL_WRAPPER)
#undef VKHOST_GL_WRAPPER
};

void BRIMIR_GL_APIENTRY DebugMessage(GLenum, GLenum type, GLuint id, GLenum severity, GLsizei, const GLchar* message,
                                     const void* user) {
    static_cast<GlProvider*>(const_cast<void*>(user))->OnDebugMessage(type, severity, id, message);
}

const char* PhaseName(CorePhase phase) {
    switch (phase) {
    case CorePhase::Serialize: return "retro_serialize";
    case CorePhase::Unserialize: return "retro_unserialize";
    case CorePhase::Run: return "retro_run";
    case CorePhase::Context: return "a context callback";
    default: return "neither retro_run nor a context callback";
    }
}

} // namespace

GlProvider::GlProvider(unsigned fakeMajor, unsigned fakeMinor, bool verbose, bool debug,
                       SerializeContext serializeContext)
    : m_serializeContext(serializeContext), m_fakeMajor(fakeMajor), m_fakeMinor(fakeMinor),
      m_fakeBelowCompute(fakeMajor != 0 && (fakeMajor < 4 || (fakeMajor == 4 && fakeMinor < 3))), m_verbose(verbose),
      m_debug(debug), m_thread(std::this_thread::get_id()) {
    if (g_provider != nullptr) {
        throw GlUnavailable("only one OpenGL provider per process");
    }
    std::string reason;
    if (m_serializeContext == SerializeContext::Other) {
        // First, so the host's context is the one left current (Create makes each new context current)
        m_otherContext = HeadlessGlContext::Create(reason, m_debug);
        if (!m_otherContext) {
            throw GlUnavailable("--serialize-context other: " + reason);
        }
    }
    m_context = HeadlessGlContext::Create(reason, m_debug);
    if (!m_context) {
        throw GlUnavailable(reason);
    }
    g_provider = this;
    const GlFunctions& gl = m_context->Gl();
    const auto text = [&](GLenum name) {
        const auto* value = reinterpret_cast<const char*>(gl.glGetString(name));
        return std::string(value != nullptr ? value : "?");
    };
    std::fprintf(stderr, "vkhost: opengl: %s, %s\n", text(GL_RENDERER).c_str(), text(GL_VERSION).c_str());
    if (m_fakeMajor != 0) {
        m_fakeVersion = std::to_string(m_fakeMajor) + "." + std::to_string(m_fakeMinor) +
                        " vkhost --fake-gl-version (the context's: " + text(GL_VERSION) + ")";
        std::fprintf(stderr, "vkhost: opengl: the core is told GL_VERSION \"%s\"\n", m_fakeVersion.c_str());
    }
    if (m_serializeContext == SerializeContext::Released) {
        std::fprintf(stderr, "vkhost: opengl: --serialize-context released: no context current in retro_serialize\n");
    } else if (m_serializeContext == SerializeContext::Other) {
        std::fprintf(stderr, "vkhost: opengl: --serialize-context other: a second context of the host's current in "
                             "retro_serialize\n");
    }
}

GlProvider::~GlProvider() {
    DestroyContext();
    if (g_provider == this) {
        g_provider = nullptr;
    }
}

bool GlProvider::CreateContext(unsigned width, unsigned height) {
    if (!m_context) {
        std::string reason;
        m_context = HeadlessGlContext::Create(reason, m_debug);
        if (!m_context) {
            AddProblem("creating an OpenGL context failed: " + reason);
            return false;
        }
    }
    const GlFunctions& gl = m_context->Gl();
    SetReal(&gl);

    GLint flags = 0;
    gl.glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    m_debugOutput = (flags & GL_CONTEXT_FLAG_DEBUG_BIT) != 0 && gl.glDebugMessageCallback != nullptr;
    if (m_debugOutput) {
        gl.glEnable(GL_DEBUG_OUTPUT);
        gl.glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS); // the message arrives inside the call that caused it
        gl.glDebugMessageCallback(&DebugMessage, this);
    }

    // The frontend's framebuffer (RetroArch: an RGBA8 texture of the maximum geometry), black at first.
    m_width = width;
    m_height = height;
    GLuint texture = 0;
    gl.glGenTextures(1, &texture);
    gl.glBindTexture(GL_TEXTURE_2D, texture);
    gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    const std::vector<uint32_t> black(static_cast<size_t>(width) * height, 0);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA,
                       GL_UNSIGNED_BYTE, black.data());
    gl.glBindTexture(GL_TEXTURE_2D, 0);
    GLuint framebuffer = 0;
    gl.glGenFramebuffers(1, &framebuffer);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const GLenum status = gl.glCheckFramebufferStatus(GL_FRAMEBUFFER);
    m_texture = texture;
    m_framebuffer = framebuffer;
    m_drawFramebuffer = framebuffer;
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        char text[96];
        std::snprintf(text, sizeof(text), "the frontend framebuffer (%ux%u) is incomplete (status 0x%04X)", width,
                      height, static_cast<unsigned>(status));
        AddProblem(text);
        DestroyContext();
        return false;
    }
    m_live = true;
    return true;
}

void GlProvider::DestroyContext() {
    if (!m_context) {
        return;
    }
    const GlFunctions& gl = m_context->Gl();
    if (m_framebuffer != 0) {
        const GLuint framebuffer = m_framebuffer;
        gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.glDeleteFramebuffers(1, &framebuffer);
    }
    if (m_texture != 0) {
        const GLuint texture = m_texture;
        gl.glDeleteTextures(1, &texture);
    }
    gl.glFinish();
    LoseContext();
}

void GlProvider::LoseContext() {
    SetReal(nullptr);
    m_context.reset(); // released, then deleted
    m_framebuffer = 0;
    m_texture = 0;
    m_drawFramebuffer = 0;
    m_live = false;
    // The context's objects and error flags went with it
    m_memory.clear();
    m_memoryBytes = 0;
    m_injectedOutOfMemory = false;
}

uintptr_t RETRO_CALLCONV GlProvider::CurrentFramebuffer() {
    return g_provider != nullptr ? g_provider->m_framebuffer : 0;
}

retro_proc_address_t RETRO_CALLCONV GlProvider::ProcAddress(const char* name) {
    if (g_provider == nullptr || name == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < kFunctionCount; ++i) {
        if (std::strcmp(name, kNames[i]) == 0) {
            // A function the context lacks stays null: the core must see it missing
            return g_real[i] != nullptr ? reinterpret_cast<retro_proc_address_t>(kWrappers[i]) : nullptr;
        }
    }
    // The current-context queries the core's context probe takes from get_proc_address (gl_context_probe.hpp): not GL
    // calls on the context, so handed out as the context's getter answers them, unwrapped
    for (const char* query : {"eglGetCurrentContext", "glXGetCurrentContext", "wglGetCurrentContext"}) {
        if (std::strcmp(name, query) == 0) {
            return g_provider->m_context
                       ? reinterpret_cast<retro_proc_address_t>(g_provider->m_context->ProcAddress()(name))
                       : nullptr;
        }
    }
    return g_provider->UnwrappedFunction(name);
}

retro_proc_address_t GlProvider::UnwrappedFunction(const char* name) {
    ++m_calls.unwrappedFunctions;
    AddProblem(std::string("get_proc_address(\"") + name +
               "\"): a function the host does not wrap (its calls are not checked; add it to brimir-gl's list)");
    return m_context ? reinterpret_cast<retro_proc_address_t>(m_context->ProcAddress()(name)) : nullptr;
}

void GlProvider::BeginRun() {
    if (m_live) {
        m_context->Gl().glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
        m_drawFramebuffer = m_framebuffer;
    }
    m_phase = CorePhase::Run;
    m_hiddenWork.BeginRun(m_videoEnabled, m_calls.runDispatches);
}

void GlProvider::EndRun() {
    m_hiddenWork.EndRun(m_calls.runDispatches);
    m_calls.hiddenFramesWithoutWork = m_hiddenWork.WithoutWork();
    m_phase = CorePhase::Other;
}

void GlProvider::BeginSerialize() {
    m_serializeSwitched = false;
    if (!m_live || m_serializeContext == SerializeContext::Current) {
        return;
    }
    if (m_serializeContext == SerializeContext::Released) {
        m_context->ReleaseCurrent();
    } else if (!m_otherContext->MakeCurrent()) {
        AddProblem("--serialize-context other: the second context could not be made current");
    }
    m_serializeSwitched = true;
}

void GlProvider::EndSerialize() {
    if (m_serializeSwitched && !m_context->MakeCurrent()) {
        AddProblem("--serialize-context: the host's context could not be made current again after retro_serialize");
    }
    m_serializeSwitched = false;
}

GlCallStats GlProvider::Calls() const {
    GlCallStats calls = m_calls;
    calls.outsideCalls += m_otherThreadCalls.load();
    return calls;
}

bool GlProvider::OnCoreCall(const char* name, CallKind kind, bool computeTier) {
    if (std::this_thread::get_id() != m_thread) {
        // The only path another thread takes: nothing but these atomics and AddProblem (locked)
        m_otherThreadCalls.fetch_add(1);
        if (!m_otherThreadReported.exchange(true)) {
            AddProblem(std::string("GL calls from another thread than the one with the context current (the first: ") +
                       name + ")");
        }
        return false;
    }
    if (!m_live) {
        ++m_calls.outsideCalls;
        if (!m_noContextReported) {
            m_noContextReported = true;
            AddProblem(std::string("GL calls with no context, after context_destroy or a lost context (the first: ") +
                       name + ")");
        }
        return false;
    }
    const auto phase = static_cast<size_t>(m_phase);
    if (!m_context->IsCurrent()) {
        // The host released its context or made another one current (--serialize-context): the call would reach no
        // context, or another context than the core's
        ++m_calls.outsideCalls;
        const bool none = !brimir::gpu::gl::GlContextCurrent();
        bool& reported = none ? m_notCurrentReported[phase] : m_otherCurrentReported[phase];
        if (!reported) {
            reported = true;
            AddProblem(std::string("GL calls with ") + (none ? "no context current" : "another context current") +
                       " (in " + PhaseName(m_phase) + "; the first: " + name + ")");
        }
        return false;
    }
    const bool serializeAllowed =
        kind == CallKind::SerializeWait || kind == CallKind::SerializeMap || kind == CallKind::SerializeOther;
    switch (m_phase) {
    case CorePhase::Run: ++m_calls.runCalls; break;
    case CorePhase::Context: ++m_calls.contextCalls; break;
    case CorePhase::Serialize:
        // Fence waits and readback maps on the core's context (a save after a run with VDP1 work); anything else would
        // be GPU work outside retro_run (a sync submit the core must have refused)
        if (serializeAllowed) {
            ++m_calls.serializeCalls;
            m_calls.serializeWaits += kind == CallKind::SerializeWait ? 1 : 0;
            m_calls.serializeMaps += kind == CallKind::SerializeMap ? 1 : 0;
            break;
        }
        [[fallthrough]];
    default:
        ++m_calls.outsideCalls;
        // Once per phase, naming the first call
        if (!m_outsideReported[phase]) {
            m_outsideReported[phase] = true;
            AddProblem(std::string("GL calls outside retro_run and the context callbacks (in ") + PhaseName(m_phase) +
                       "; the first: " + name + ")");
        }
        break;
    }
    if (computeTier && m_fakeBelowCompute) {
        // The pointer still works (real older drivers often hand them out too), but a core that believes the context
        // older must not call it: its draw-only and no-context paths use GL 3.3 alone.
        ++m_calls.fakedOutCalls;
        if (!m_fakedOutReported) {
            m_fakedOutReported = true;
            AddProblem("GL 4.x calls under an older fake version (--fake-gl-version " + std::to_string(m_fakeMajor) +
                       "." + std::to_string(m_fakeMinor) + "; the first: " + name + ")");
        }
    }
    if (m_phase == CorePhase::Run && kind == CallKind::Dispatch) {
        ++m_calls.runDispatches;
    }
    if (m_phase == CorePhase::Run && !m_videoEnabled) {
        // A draw counts when it lands in the frontend's framebuffer or the default one (the frontend's window); the
        // core's own framebuffers are its business
        const bool frontendTarget = m_drawFramebuffer == m_framebuffer || m_drawFramebuffer == 0;
        if (kind == CallKind::Draw && frontendTarget) {
            ++m_calls.hiddenDraws;
            AddProblem(std::string("draw (") + name + ") into " +
                       (m_drawFramebuffer == 0 ? "the default framebuffer" : "the frontend's framebuffer") +
                       " in a frame with video disabled");
        } else if (kind == CallKind::FrontendBind) {
            ++m_calls.hiddenFramebufferBinds;
            AddProblem("the frontend's framebuffer bound in a frame with video disabled");
        }
    }
    return true;
}

void GlProvider::OnFramebufferBound(unsigned target, unsigned framebuffer) {
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        m_drawFramebuffer = framebuffer;
    }
}

void GlProvider::OnFramebuffersDeleted(int count, const unsigned* framebuffers) {
    // Deleting the bound draw framebuffer binds the default one, as GL does
    for (int i = 0; framebuffers != nullptr && i < count; ++i) {
        if (framebuffers[i] != 0 && framebuffers[i] == m_drawFramebuffer) {
            m_drawFramebuffer = 0;
        }
    }
}

bool GlProvider::OnAllocate(const char* name, GlObject kind, unsigned object, uint64_t bytes, uint32_t width,
                            uint32_t height) {
    const auto key = std::make_pair(kind, object);
    const auto it = m_memory.find(key);
    const uint64_t replaced = it != m_memory.end() ? it->second : 0; // a re-specification replaces the object's store
    const uint64_t limit = m_failAllocFirst < 0 || m_failAllocArmed ? m_failAllocAbove : 0;
    bool refuseOutput = false;
    if (std::strcmp(name, "glTexImage2D") == 0) {
        refuseOutput = m_failOutputImagesFirst >= 0
                           ? m_failOutputImagesArmed &&
                                 (m_failOutputImagesAbove == 0 || width > 352 * m_failOutputImagesAbove)
                           : m_failOutputImagesAbove != 0 && width > 352 * m_failOutputImagesAbove;
    }
    if (refuseOutput) {
        std::fprintf(stderr, "vkhost: opengl: glTexImage2D of a %ux%u texture refused (--fail-output-images-above)\n",
                     width, height);
    } else if (limit != 0 && bytes > limit) {
        std::fprintf(stderr, "vkhost: opengl: %s of %llu MiB refused (--fail-alloc-above)\n", name,
                     static_cast<unsigned long long>(bytes >> 20));
    } else if (m_failAllocTotalAbove != 0 && m_memoryBytes - replaced + bytes > m_failAllocTotalAbove) {
        std::fprintf(stderr, "vkhost: opengl: %s of %llu MiB refused at %llu MiB live (--fail-alloc-total-above)\n",
                     name, static_cast<unsigned long long>(bytes >> 20),
                     static_cast<unsigned long long>(m_memoryBytes >> 20));
    } else {
        m_memory[key] = bytes;
        m_memoryBytes = m_memoryBytes - replaced + bytes;
        m_memoryPeak = std::max(m_memoryPeak, m_memoryBytes);
        ++m_memoryAllocations;
        return true;
    }
    ++m_failedAllocations;
    m_injectedOutOfMemory = true;
    return false;
}

void GlProvider::OnDelete(GlObject kind, int count, const unsigned* objects) {
    for (int i = 0; objects != nullptr && i < count; ++i) {
        // Names 0 are ignored, as GL does
        if (const auto it = m_memory.find(std::make_pair(kind, objects[i])); objects[i] != 0 && it != m_memory.end()) {
            m_memoryBytes -= it->second;
            m_memory.erase(it);
        }
    }
}

bool GlProvider::TakeInjectedOutOfMemory() {
    const bool outOfMemory = m_injectedOutOfMemory;
    m_injectedOutOfMemory = false;
    return outOfMemory;
}

void GlProvider::OnDebugMessage(unsigned type, unsigned severity, unsigned id, const char* message) {
    const bool error = type == GL_DEBUG_TYPE_ERROR || type == GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR;
    if (error) {
        ++m_debugErrors;
    }
    // Errors (the first 20) always, the rest with --verbose
    if ((error && m_debugErrors <= 20) || m_verbose) {
        std::fprintf(stderr, "vkhost: opengl: debug output (%s, type 0x%04X, severity 0x%04X, id %u, in %s): %s\n",
                     error ? "error" : "message", type, severity, id, PhaseName(m_phase),
                     message != nullptr ? message : "");
    }
}

void GlProvider::CheckFrameExtent(unsigned w, unsigned h) {
    if (w == 0 || h == 0 || w > m_width || h > m_height) {
        char text[128];
        std::snprintf(text, sizeof(text), "a hardware frame of %ux%u does not fit the frontend's framebuffer (%ux%u)", w,
                      h, m_width, m_height);
        AddProblem(text);
    }
}

bool GlProvider::ReadFrame(unsigned w, unsigned h, bool bottomLeftOrigin, HostFrame& out) {
    if (!m_live || w == 0 || h == 0 || w > m_width || h > m_height) {
        return false;
    }
    const GlFunctions& gl = m_context->Gl();
    // Inside the core's video_cb: everything the read changes is put back as it was.
    GLint readFramebuffer = 0;
    GLint packBuffer = 0;
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
    gl.glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
    static constexpr GLenum kPack[] = {GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
    static constexpr GLint kPackValues[] = {4, 0, 0, 0}; // rows tightly packed at 4 bytes per pixel
    GLint packState[std::size(kPack)] = {};
    for (size_t i = 0; i < std::size(kPack); ++i) {
        gl.glGetIntegerv(kPack[i], &packState[i]);
        gl.glPixelStorei(kPack[i], kPackValues[i]);
    }
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, m_framebuffer);
    gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
    // 0xAARRGGBB per pixel: XRGB8888 once alpha is masked (the software frames' X byte is 0)
    gl.glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                    pixels.data());
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFramebuffer));
    gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
    for (size_t i = 0; i < std::size(kPack); ++i) {
        gl.glPixelStorei(kPack[i], packState[i]);
    }

    out.w = w;
    out.h = h;
    out.xrgb.resize(pixels.size());
    for (unsigned y = 0; y < h; ++y) {
        // glReadPixels' first row is the framebuffer's bottom one
        const unsigned row = bottomLeftOrigin ? h - 1 - y : y;
        const uint32_t* src = pixels.data() + static_cast<size_t>(row) * w;
        uint32_t* dst = out.xrgb.data() + static_cast<size_t>(y) * w;
        for (unsigned x = 0; x < w; ++x) {
            dst[x] = src[x] & 0x00FFFFFFu;
        }
    }
    return true;
}

void GlProvider::AddProblem(const std::string& text) {
    // Each kind once; the counters carry the totals.
    std::lock_guard lock(m_problemMutex);
    for (const std::string& problem : m_problems) {
        if (problem == text) {
            return;
        }
    }
    m_problems.push_back(text);
    std::fprintf(stderr, "vkhost: problem: %s\n", text.c_str());
}

} // namespace vkhost
