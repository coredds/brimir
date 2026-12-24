#pragma once

// The GL functions the renderer uses, loaded per context through a get_proc_address-style callback (decision 4 of
// docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md). Types and PFN typedefs come from the vendored Khronos
// <GL/glcorearb.h> (vendor/OpenGL-Registry/BRIMIR_VENDOR.md) without prototypes: nothing can call GL directly, and the
// core links no GL library. The baseline is OpenGL 4.3 core, in two tiers: the functions of GL 3.3 and earlier are
// required for any use (a GL 3.3 context still presents the core's frames: the blit), the GL 4.x ones only for the
// compute passes (the VDP2 renderer and the frame output pass). A new function is one line in BRIMIR_GL_FUNCTIONS. The
// only file that includes <GL/glcorearb.h>.

#if defined(GL_GLEXT_PROTOTYPES)
#error "brimir-gl loads every GL function through GlFunctions: GL_GLEXT_PROTOTYPES must not be defined"
#endif

// Without APIENTRY, glcorearb.h includes <windows.h> on Windows for it; define it here instead (WINAPI's value) so
// <windows.h> does not leak into every user, and undefine it after so a later <windows.h> defines its own. Since
// APIENTRY may be gone, write GL callbacks (GLDEBUGPROC) and fakes of GL functions with BRIMIR_GL_APIENTRY:
// khrplatform.h's KHRONOS_APIENTRY, __stdcall on Windows and nothing elsewhere, the convention of the PFN typedefs.
#if defined(_WIN32) && !defined(APIENTRY)
#define APIENTRY __stdcall
#define BRIMIR_GL_APIENTRY_DEFINED
#endif
#include <GL/glcorearb.h>
#if defined(BRIMIR_GL_APIENTRY_DEFINED)
#undef APIENTRY
#undef BRIMIR_GL_APIENTRY_DEFINED
#endif
#define BRIMIR_GL_APIENTRY KHRONOS_APIENTRY

#include <string>

namespace brimir::gpu::gl {

// The frontend's (or a headless context's) get_proc_address: the address of a GL function by name, null if unknown.
using GlGetProcAddress = void *(*)(const char *name);

// X(PFN typedef, GL function name, tier), by area. The tier is the GL version the function needs: 33 for GL 3.3 or
// earlier (required), 43 for GL 4.0 to 4.3 (the compute tier). test_gl_functions.cpp checks both against glcorearb.h.
#define BRIMIR_GL_FUNCTIONS(X)                                                                                        \
    /* Queries: version, extensions, limits, errors */                                                               \
    X(PFNGLGETSTRINGPROC, glGetString, 33)                                                                           \
    X(PFNGLGETSTRINGIPROC, glGetStringi, 33)                                                                         \
    X(PFNGLGETINTEGERVPROC, glGetIntegerv, 33)                                                                       \
    X(PFNGLGETINTEGERI_VPROC, glGetIntegeri_v, 33)                                                                   \
    X(PFNGLGETINTEGER64VPROC, glGetInteger64v, 33)                                                                   \
    X(PFNGLGETERRORPROC, glGetError, 33)                                                                             \
    /* Shaders and programs: compile, link, logs, the push array (glProgramUniform4uiv), the blit's uniform */        \
    X(PFNGLCREATESHADERPROC, glCreateShader, 33)                                                                     \
    X(PFNGLSHADERSOURCEPROC, glShaderSource, 33)                                                                     \
    X(PFNGLCOMPILESHADERPROC, glCompileShader, 33)                                                                   \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv, 33)                                                                       \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog, 33)                                                             \
    X(PFNGLDELETESHADERPROC, glDeleteShader, 33)                                                                     \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram, 33)                                                                   \
    X(PFNGLATTACHSHADERPROC, glAttachShader, 33)                                                                     \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram, 33)                                                                       \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv, 33)                                                                     \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog, 33)                                                           \
    X(PFNGLDELETEPROGRAMPROC, glDeleteProgram, 33)                                                                   \
    X(PFNGLUSEPROGRAMPROC, glUseProgram, 33)                                                                         \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation, 33)                                                         \
    X(PFNGLPROGRAMUNIFORM4UIVPROC, glProgramUniform4uiv, 43)                                                         \
    X(PFNGLUNIFORM1IPROC, glUniform1i, 33)                                                                           \
    /* Buffers: storage buffers, uploads, readbacks, copies and clears */                                            \
    X(PFNGLGENBUFFERSPROC, glGenBuffers, 33)                                                                         \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers, 33)                                                                   \
    X(PFNGLBINDBUFFERPROC, glBindBuffer, 33)                                                                         \
    X(PFNGLBUFFERDATAPROC, glBufferData, 33)                                                                         \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData, 33)                                                                   \
    X(PFNGLMAPBUFFERRANGEPROC, glMapBufferRange, 33)                                                                 \
    X(PFNGLUNMAPBUFFERPROC, glUnmapBuffer, 33)                                                                       \
    X(PFNGLFLUSHMAPPEDBUFFERRANGEPROC, glFlushMappedBufferRange, 33)                                                 \
    X(PFNGLCOPYBUFFERSUBDATAPROC, glCopyBufferSubData, 33)                                                           \
    X(PFNGLCLEARBUFFERSUBDATAPROC, glClearBufferSubData, 43)                                                         \
    X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase, 33)                                                                 \
    X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange, 33)                                                               \
    /* Textures and images: storage, sampling, uploads, readbacks, image units, copies */                            \
    X(PFNGLGENTEXTURESPROC, glGenTextures, 33)                                                                       \
    X(PFNGLDELETETEXTURESPROC, glDeleteTextures, 33)                                                                 \
    X(PFNGLBINDTEXTUREPROC, glBindTexture, 33)                                                                       \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture, 33)                                                                   \
    X(PFNGLTEXSTORAGE2DPROC, glTexStorage2D, 43)                                                                     \
    X(PFNGLTEXSTORAGE3DPROC, glTexStorage3D, 43)                                                                     \
    X(PFNGLTEXPARAMETERIPROC, glTexParameteri, 33)                                                                   \
    X(PFNGLBINDSAMPLERPROC, glBindSampler, 33)                                                                       \
    X(PFNGLGETTEXPARAMETERIVPROC, glGetTexParameteriv, 33)                                                           \
    X(PFNGLTEXIMAGE2DPROC, glTexImage2D, 33)                                                                         \
    X(PFNGLTEXSUBIMAGE2DPROC, glTexSubImage2D, 33)                                                                   \
    X(PFNGLGETTEXIMAGEPROC, glGetTexImage, 33)                                                                       \
    X(PFNGLPIXELSTOREIPROC, glPixelStorei, 33)                                                                       \
    X(PFNGLBINDIMAGETEXTUREPROC, glBindImageTexture, 43)                                                             \
    X(PFNGLCOPYIMAGESUBDATAPROC, glCopyImageSubData, 43)                                                             \
    /* Compute and sync: dispatches, barriers, fences */                                                             \
    X(PFNGLDISPATCHCOMPUTEPROC, glDispatchCompute, 43)                                                               \
    X(PFNGLDISPATCHCOMPUTEINDIRECTPROC, glDispatchComputeIndirect, 43)                                               \
    X(PFNGLMEMORYBARRIERPROC, glMemoryBarrier, 43)                                                                   \
    X(PFNGLFENCESYNCPROC, glFenceSync, 33)                                                                           \
    X(PFNGLCLIENTWAITSYNCPROC, glClientWaitSync, 33)                                                                 \
    X(PFNGLDELETESYNCPROC, glDeleteSync, 33)                                                                         \
    X(PFNGLGETSYNCIVPROC, glGetSynciv, 33)                                                                           \
    X(PFNGLFLUSHPROC, glFlush, 33)                                                                                   \
    X(PFNGLFINISHPROC, glFinish, 33)                                                                                 \
    /* Timer queries: GPU timestamps (GlTimestamps, gl_timestamps.hpp: --probe diagnostics) */                       \
    X(PFNGLGENQUERIESPROC, glGenQueries, 33)                                                                         \
    X(PFNGLDELETEQUERIESPROC, glDeleteQueries, 33)                                                                   \
    X(PFNGLQUERYCOUNTERPROC, glQueryCounter, 33)                                                                     \
    X(PFNGLGETQUERYIVPROC, glGetQueryiv, 33)                                                                         \
    X(PFNGLGETQUERYOBJECTIVPROC, glGetQueryObjectiv, 33)                                                             \
    X(PFNGLGETQUERYOBJECTUI64VPROC, glGetQueryObjectui64v, 33)                                                       \
    /* Framebuffers and draws: the presentation pass into the frontend's framebuffer */                              \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers, 33)                                                               \
    X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers, 33)                                                         \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer, 33)                                                               \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D, 33)                                                     \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus, 33)                                                 \
    X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer, 33)                                                               \
    X(PFNGLVIEWPORTPROC, glViewport, 33)                                                                             \
    X(PFNGLSCISSORPROC, glScissor, 33)                                                                               \
    X(PFNGLENABLEPROC, glEnable, 33)                                                                                 \
    X(PFNGLDISABLEPROC, glDisable, 33)                                                                               \
    X(PFNGLCLEARBUFFERUIVPROC, glClearBufferuiv, 33)                                                                 \
    X(PFNGLCOLORMASKPROC, glColorMask, 33)                                                                           \
    X(PFNGLREADPIXELSPROC, glReadPixels, 33)                                                                         \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays, 33)                                                               \
    X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays, 33)                                                         \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray, 33)                                                               \
    X(PFNGLDRAWARRAYSPROC, glDrawArrays, 33)                                                                         \
    /* Debug: driver messages and object names (core in 4.3) */                                                      \
    X(PFNGLDEBUGMESSAGECALLBACKPROC, glDebugMessageCallback, 43)                                                     \
    X(PFNGLOBJECTLABELPROC, glObjectLabel, 43)

// One context's GL functions. Load before use; a table belongs to the context (share group) it was loaded on.
struct GlFunctions {
#define BRIMIR_GL_MEMBER(type, name, tier) type name = nullptr;
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_MEMBER)
#undef BRIMIR_GL_MEMBER

    // Loads every function through `get`, in two tiers. False when a function of tier 33 is missing (null, or one of
    // the values 1, 2, 3 and -1 that wglGetProcAddress answers for some missing functions): `missing` names the first.
    // A missing function of tier 43 fails nothing: `missing4x` names them all (", " between), and ComputeLoaded() is
    // false. The missing ones are null. `get` is asked first; on Windows a function it does not answer is then looked
    // up in opengl32.dll's exports (the GL 1.1 ones). A null `get`: false, every function null, and `missing` is
    // "get_proc_address".
    bool Load(GlGetProcAddress get, std::string &missing, std::string &missing4x);
    // Every function, both tiers: false when any is missing, `missing` naming one (the first of tier 33, else the
    // first of tier 43).
    bool Load(GlGetProcAddress get, std::string &missing);

    // Every function of tier 43 is loaded: the compute passes can run.
    bool ComputeLoaded() const;
};

} // namespace brimir::gpu::gl
