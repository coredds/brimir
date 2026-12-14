#pragma once

// The GL functions the renderer uses, loaded per context through a get_proc_address-style callback (decision 4 of
// docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md). Types and PFN typedefs come from the vendored Khronos
// <GL/glcorearb.h> (vendor/OpenGL-Registry/BRIMIR_VENDOR.md) without prototypes: nothing can call GL directly, and the
// core links no GL library. The baseline is OpenGL 4.3 core: every function of the list is required. A new function is
// one line in BRIMIR_GL_FUNCTIONS. The only file that includes <GL/glcorearb.h>.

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

// X(PFN typedef, GL function name), by area.
#define BRIMIR_GL_FUNCTIONS(X)                                                                                        \
    /* Queries: version, extensions, limits, errors */                                                               \
    X(PFNGLGETSTRINGPROC, glGetString)                                                                               \
    X(PFNGLGETSTRINGIPROC, glGetStringi)                                                                             \
    X(PFNGLGETINTEGERVPROC, glGetIntegerv)                                                                           \
    X(PFNGLGETINTEGERI_VPROC, glGetIntegeri_v)                                                                       \
    X(PFNGLGETINTEGER64VPROC, glGetInteger64v)                                                                       \
    X(PFNGLGETERRORPROC, glGetError)                                                                                 \
    /* Shaders and programs: compile, link, logs, the push array (glProgramUniform4uiv), the blit's uniform */        \
    X(PFNGLCREATESHADERPROC, glCreateShader)                                                                         \
    X(PFNGLSHADERSOURCEPROC, glShaderSource)                                                                         \
    X(PFNGLCOMPILESHADERPROC, glCompileShader)                                                                       \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv)                                                                           \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog)                                                                 \
    X(PFNGLDELETESHADERPROC, glDeleteShader)                                                                         \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram)                                                                       \
    X(PFNGLATTACHSHADERPROC, glAttachShader)                                                                         \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram)                                                                           \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv)                                                                         \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog)                                                               \
    X(PFNGLDELETEPROGRAMPROC, glDeleteProgram)                                                                       \
    X(PFNGLUSEPROGRAMPROC, glUseProgram)                                                                             \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                                                             \
    X(PFNGLPROGRAMUNIFORM4UIVPROC, glProgramUniform4uiv)                                                             \
    X(PFNGLUNIFORM1IPROC, glUniform1i)                                                                               \
    /* Buffers: storage buffers, uploads, readbacks, copies and clears */                                            \
    X(PFNGLGENBUFFERSPROC, glGenBuffers)                                                                             \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers)                                                                       \
    X(PFNGLBINDBUFFERPROC, glBindBuffer)                                                                             \
    X(PFNGLBUFFERDATAPROC, glBufferData)                                                                             \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData)                                                                       \
    X(PFNGLMAPBUFFERRANGEPROC, glMapBufferRange)                                                                     \
    X(PFNGLUNMAPBUFFERPROC, glUnmapBuffer)                                                                           \
    X(PFNGLFLUSHMAPPEDBUFFERRANGEPROC, glFlushMappedBufferRange)                                                     \
    X(PFNGLCOPYBUFFERSUBDATAPROC, glCopyBufferSubData)                                                               \
    X(PFNGLCLEARBUFFERSUBDATAPROC, glClearBufferSubData)                                                             \
    X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase)                                                                     \
    X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange)                                                                   \
    /* Textures and images: storage, sampling, uploads, readbacks, image units, copies */                            \
    X(PFNGLGENTEXTURESPROC, glGenTextures)                                                                           \
    X(PFNGLDELETETEXTURESPROC, glDeleteTextures)                                                                     \
    X(PFNGLBINDTEXTUREPROC, glBindTexture)                                                                           \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture)                                                                       \
    X(PFNGLTEXSTORAGE2DPROC, glTexStorage2D)                                                                         \
    X(PFNGLTEXSTORAGE3DPROC, glTexStorage3D)                                                                         \
    X(PFNGLTEXPARAMETERIPROC, glTexParameteri)                                                                       \
    X(PFNGLBINDSAMPLERPROC, glBindSampler)                                                                           \
    X(PFNGLGETTEXPARAMETERIVPROC, glGetTexParameteriv)                                                               \
    X(PFNGLTEXIMAGE2DPROC, glTexImage2D)                                                                             \
    X(PFNGLTEXSUBIMAGE2DPROC, glTexSubImage2D)                                                                       \
    X(PFNGLGETTEXIMAGEPROC, glGetTexImage)                                                                           \
    X(PFNGLPIXELSTOREIPROC, glPixelStorei)                                                                           \
    X(PFNGLBINDIMAGETEXTUREPROC, glBindImageTexture)                                                                 \
    X(PFNGLCOPYIMAGESUBDATAPROC, glCopyImageSubData)                                                                 \
    /* Compute and sync: dispatches, barriers, fences */                                                             \
    X(PFNGLDISPATCHCOMPUTEPROC, glDispatchCompute)                                                                   \
    X(PFNGLMEMORYBARRIERPROC, glMemoryBarrier)                                                                       \
    X(PFNGLFENCESYNCPROC, glFenceSync)                                                                               \
    X(PFNGLCLIENTWAITSYNCPROC, glClientWaitSync)                                                                     \
    X(PFNGLDELETESYNCPROC, glDeleteSync)                                                                             \
    X(PFNGLGETSYNCIVPROC, glGetSynciv)                                                                               \
    X(PFNGLFLUSHPROC, glFlush)                                                                                       \
    X(PFNGLFINISHPROC, glFinish)                                                                                     \
    /* Framebuffers and draws: the presentation pass into the frontend's framebuffer */                              \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers)                                                                   \
    X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers)                                                             \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer)                                                                   \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D)                                                         \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus)                                                     \
    X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer)                                                                   \
    X(PFNGLVIEWPORTPROC, glViewport)                                                                                 \
    X(PFNGLSCISSORPROC, glScissor)                                                                                   \
    X(PFNGLENABLEPROC, glEnable)                                                                                     \
    X(PFNGLDISABLEPROC, glDisable)                                                                                   \
    X(PFNGLCLEARBUFFERUIVPROC, glClearBufferuiv)                                                                     \
    X(PFNGLCOLORMASKPROC, glColorMask)                                                                               \
    X(PFNGLREADPIXELSPROC, glReadPixels)                                                                             \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays)                                                                   \
    X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays)                                                             \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)                                                                   \
    X(PFNGLDRAWARRAYSPROC, glDrawArrays)                                                                             \
    /* Debug: driver messages and object names (core in 4.3) */                                                      \
    X(PFNGLDEBUGMESSAGECALLBACKPROC, glDebugMessageCallback)                                                         \
    X(PFNGLOBJECTLABELPROC, glObjectLabel)

// One context's GL functions. Load before use; a table belongs to the context (share group) it was loaded on.
struct GlFunctions {
#define BRIMIR_GL_MEMBER(type, name) type name = nullptr;
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_MEMBER)
#undef BRIMIR_GL_MEMBER

    // Loads every function through `get`. False when any is missing (null, or one of the values 1, 2, 3 and -1 that
    // wglGetProcAddress answers for some missing functions): `missing` names the first, and the missing ones are null.
    // `get` is asked first; on Windows a function it does not answer is then looked up in opengl32.dll's exports (the
    // GL 1.1 ones). A null `get`: false, every function null, and `missing` is "get_proc_address".
    bool Load(GlGetProcAddress get, std::string &missing);
};

} // namespace brimir::gpu::gl
