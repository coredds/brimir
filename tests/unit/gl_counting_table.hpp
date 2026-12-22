// GL function tables for [gl] tests that count or fault: a counting table (CountingTable) forwards every call to the
// context's function and counts it, so a test can check that a back half made no GL call; a faulting table
// (FaultingTable) is a counting table that injects what Faults sets, as a driver would raise it, and records the names
// it saw created. The wrappers are global: one table at a time.
#pragma once

#include <gpu/gl/gl_functions.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>

namespace brimir::test {

// GL calls made through a counting table (CountingTable) since the last reset.
inline std::atomic<uint64_t> g_glCalls{0};

// A wrapper of one GL function that counts its calls and forwards them to `real` (one per function: Tag).
template <typename Pfn, typename Tag>
struct Counted;

template <typename R, typename... Args, typename Tag>
struct Counted<R(BRIMIR_GL_APIENTRY *)(Args...), Tag> {
    static inline R(BRIMIR_GL_APIENTRY *real)(Args...) = nullptr;
    static R BRIMIR_GL_APIENTRY Call(Args... args) {
        ++g_glCalls;
        return real(args...);
    }
};

#define BRIMIR_COUNTED_TAG(type, name, tier) struct name##Tag {};
BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_TAG)
#undef BRIMIR_COUNTED_TAG

// `real` with every function counted. The wrappers are global: one counting table at a time.
inline gpu::gl::GlFunctions CountingTable(const gpu::gl::GlFunctions &real) {
    gpu::gl::GlFunctions counting;
#define BRIMIR_COUNTED_ENTRY(type, name, tier)                                                                        \
    Counted<type, name##Tag>::real = real.name;                                                                       \
    counting.name = &Counted<type, name##Tag>::Call;
    BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_ENTRY)
#undef BRIMIR_COUNTED_ENTRY
    return counting;
}

// What a faulting table (FaultingTable) injects, as a driver would raise it, and the names it saw created. The calls
// themselves go to the context.
struct Faults {
    // An error flag glGetError answers before the context's (one a caller left set, or a fault below)
    GLenum error = GL_NO_ERROR;
    // GL_OUT_OF_MEMORY after every glTexStorage2D (the colour calculation window's allocation)
    bool texStorage2DOutOfMemory = false;
    // GL_OUT_OF_MEMORY after every glBufferData with GL_STREAM_DRAW (the arena's)
    bool arenaOutOfMemory = false;
    // GL_OUT_OF_MEMORY after every glBufferData with GL_DYNAMIC_COPY (the back halves' buffers)
    bool dynamicCopyOutOfMemory = false;
    // GL_OUT_OF_MEMORY after every glBufferData with GL_STREAM_READ (the VDP1 back half's readback buffers)
    bool streamReadOutOfMemory = false;
    // When not 0, a glBufferData, glTexStorage2D or glTexStorage3D of more bytes than this (4 a texel: every format the
    // core allocates) is not made and raises GL_OUT_OF_MEMORY (a GPU short of memory)
    GLsizeiptr allocationLimit = 0;
    // When not 0, what glGetInteger64v answers for GL_MAX_SHADER_STORAGE_BLOCK_SIZE
    GLint64 storageBlockSize = 0;
    // glClientWaitSync answers GL_TIMEOUT_EXPIRED at once (a fence that never signals: a hung GPU), without the call
    bool clientWaitTimeout = false;
    // glGenBuffers makes no name (answers 0s), without the call
    bool genBuffersFail = false;
    // When not 0, glGetProgramiv(GL_LINK_STATUS) answers GL_FALSE for the programs created (`programs`) from this
    // 1-based index on (a link the driver refuses)
    uint32_t failLinkFrom = 0;
    // When not -1, what glGetQueryiv answers for GL_QUERY_COUNTER_BITS of GL_TIMESTAMP (0: a context without
    // timestamps)
    GLint timestampBits = -1;
    // The glGetQueryiv and glQueryCounter calls (every use of GPU timestamps starts with one)
    uint32_t timestampCalls = 0;
    std::vector<GLuint> buffers, textures, programs;
    // The glGenBuffers and glGenTextures calls
    uint32_t genBuffersCalls = 0, genTexturesCalls = 0;
    // The fences created (glFenceSync), deleted (glDeleteSync) and asked about (glClientWaitSync), in call order
    std::vector<GLsync> syncs, deletedSyncs, waitedSyncs;
    // The buffers ('b') and textures ('t') deleted (glDeleteBuffers, glDeleteTextures; names 0 left out), in call order
    std::vector<std::pair<char, GLuint>> deletions;
};
inline Faults g_faults;

inline GLenum BRIMIR_GL_APIENTRY FaultingGetError() {
    ++g_glCalls;
    const GLenum fault = std::exchange(g_faults.error, GLenum{GL_NO_ERROR});
    return fault != GL_NO_ERROR ? fault : Counted<PFNGLGETERRORPROC, glGetErrorTag>::real();
}

// An allocation of `bytes` above Faults::allocationLimit: counted as a call, not made, and GL_OUT_OF_MEMORY raised.
inline bool RefusedAllocation(int64_t bytes) {
    if (g_faults.allocationLimit == 0 || bytes <= g_faults.allocationLimit) {
        return false;
    }
    ++g_glCalls;
    g_faults.error = GL_OUT_OF_MEMORY;
    return true;
}

inline void BRIMIR_GL_APIENTRY FaultingTexStorage2D(GLenum target, GLsizei levels, GLenum format, GLsizei width,
                                                    GLsizei height) {
    if (RefusedAllocation(int64_t{width} * height * 4)) {
        return;
    }
    Counted<PFNGLTEXSTORAGE2DPROC, glTexStorage2DTag>::Call(target, levels, format, width, height);
    if (g_faults.texStorage2DOutOfMemory) {
        g_faults.error = GL_OUT_OF_MEMORY;
    }
}

inline void BRIMIR_GL_APIENTRY FaultingTexStorage3D(GLenum target, GLsizei levels, GLenum format, GLsizei width,
                                                    GLsizei height, GLsizei depth) {
    if (RefusedAllocation(int64_t{width} * height * depth * 4)) {
        return;
    }
    Counted<PFNGLTEXSTORAGE3DPROC, glTexStorage3DTag>::Call(target, levels, format, width, height, depth);
}

inline void BRIMIR_GL_APIENTRY FaultingBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    if (RefusedAllocation(size)) {
        return;
    }
    Counted<PFNGLBUFFERDATAPROC, glBufferDataTag>::Call(target, size, data, usage);
    if ((g_faults.arenaOutOfMemory && usage == GL_STREAM_DRAW) ||
        (g_faults.dynamicCopyOutOfMemory && usage == GL_DYNAMIC_COPY) ||
        (g_faults.streamReadOutOfMemory && usage == GL_STREAM_READ)) {
        g_faults.error = GL_OUT_OF_MEMORY;
    }
}

inline void BRIMIR_GL_APIENTRY FaultingGetInteger64v(GLenum pname, GLint64 *data) {
    Counted<PFNGLGETINTEGER64VPROC, glGetInteger64vTag>::Call(pname, data);
    if (g_faults.storageBlockSize != 0 && pname == GL_MAX_SHADER_STORAGE_BLOCK_SIZE) {
        *data = g_faults.storageBlockSize;
    }
}

inline void BRIMIR_GL_APIENTRY FaultingGenBuffers(GLsizei n, GLuint *buffers) {
    ++g_faults.genBuffersCalls;
    if (g_faults.genBuffersFail) {
        ++g_glCalls;
        std::fill(buffers, buffers + n, GLuint{0});
        return;
    }
    Counted<PFNGLGENBUFFERSPROC, glGenBuffersTag>::Call(n, buffers);
    g_faults.buffers.insert(g_faults.buffers.end(), buffers, buffers + n);
}

inline void BRIMIR_GL_APIENTRY FaultingGenTextures(GLsizei n, GLuint *textures) {
    Counted<PFNGLGENTEXTURESPROC, glGenTexturesTag>::Call(n, textures);
    ++g_faults.genTexturesCalls;
    g_faults.textures.insert(g_faults.textures.end(), textures, textures + n);
}

inline void BRIMIR_GL_APIENTRY FaultingDeleteBuffers(GLsizei n, const GLuint *buffers) {
    for (GLsizei i = 0; i < n; ++i) {
        if (buffers[i] != 0) {
            g_faults.deletions.emplace_back('b', buffers[i]);
        }
    }
    Counted<PFNGLDELETEBUFFERSPROC, glDeleteBuffersTag>::Call(n, buffers);
}

inline void BRIMIR_GL_APIENTRY FaultingDeleteTextures(GLsizei n, const GLuint *textures) {
    for (GLsizei i = 0; i < n; ++i) {
        if (textures[i] != 0) {
            g_faults.deletions.emplace_back('t', textures[i]);
        }
    }
    Counted<PFNGLDELETETEXTURESPROC, glDeleteTexturesTag>::Call(n, textures);
}

inline GLuint BRIMIR_GL_APIENTRY FaultingCreateProgram() {
    const GLuint program = Counted<PFNGLCREATEPROGRAMPROC, glCreateProgramTag>::Call();
    g_faults.programs.push_back(program);
    return program;
}

inline void BRIMIR_GL_APIENTRY FaultingGetProgramiv(GLuint program, GLenum pname, GLint *params) {
    Counted<PFNGLGETPROGRAMIVPROC, glGetProgramivTag>::Call(program, pname, params);
    if (g_faults.failLinkFrom == 0 || pname != GL_LINK_STATUS) {
        return;
    }
    // The latest creation of the name (a deleted program's name may come back)
    const auto it = std::find(g_faults.programs.rbegin(), g_faults.programs.rend(), program);
    if (it != g_faults.programs.rend() &&
        static_cast<uint32_t>(g_faults.programs.rend() - it) >= g_faults.failLinkFrom) {
        *params = GL_FALSE;
    }
}

inline GLsync BRIMIR_GL_APIENTRY FaultingFenceSync(GLenum condition, GLbitfield flags) {
    const GLsync sync = Counted<PFNGLFENCESYNCPROC, glFenceSyncTag>::Call(condition, flags);
    g_faults.syncs.push_back(sync);
    return sync;
}

inline void BRIMIR_GL_APIENTRY FaultingDeleteSync(GLsync sync) {
    Counted<PFNGLDELETESYNCPROC, glDeleteSyncTag>::Call(sync);
    g_faults.deletedSyncs.push_back(sync);
}

inline GLenum BRIMIR_GL_APIENTRY FaultingClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    g_faults.waitedSyncs.push_back(sync);
    if (g_faults.clientWaitTimeout) {
        ++g_glCalls;
        return GL_TIMEOUT_EXPIRED;
    }
    return Counted<PFNGLCLIENTWAITSYNCPROC, glClientWaitSyncTag>::Call(sync, flags, timeout);
}

inline void BRIMIR_GL_APIENTRY FaultingGetQueryiv(GLenum target, GLenum pname, GLint *params) {
    ++g_faults.timestampCalls;
    Counted<PFNGLGETQUERYIVPROC, glGetQueryivTag>::Call(target, pname, params);
    if (g_faults.timestampBits >= 0 && target == GL_TIMESTAMP && pname == GL_QUERY_COUNTER_BITS) {
        *params = g_faults.timestampBits;
    }
}

inline void BRIMIR_GL_APIENTRY FaultingQueryCounter(GLuint id, GLenum target) {
    ++g_faults.timestampCalls;
    Counted<PFNGLQUERYCOUNTERPROC, glQueryCounterTag>::Call(id, target);
}

// CountingTable(real) with g_faults' faults (none yet: reset here).
inline gpu::gl::GlFunctions FaultingTable(const gpu::gl::GlFunctions &real) {
    g_faults = {};
    gpu::gl::GlFunctions faulting = CountingTable(real);
    faulting.glGetError = FaultingGetError;
    faulting.glTexStorage2D = FaultingTexStorage2D;
    faulting.glTexStorage3D = FaultingTexStorage3D;
    faulting.glBufferData = FaultingBufferData;
    faulting.glGetInteger64v = FaultingGetInteger64v;
    faulting.glGenBuffers = FaultingGenBuffers;
    faulting.glGenTextures = FaultingGenTextures;
    faulting.glDeleteBuffers = FaultingDeleteBuffers;
    faulting.glDeleteTextures = FaultingDeleteTextures;
    faulting.glCreateProgram = FaultingCreateProgram;
    faulting.glGetProgramiv = FaultingGetProgramiv;
    faulting.glFenceSync = FaultingFenceSync;
    faulting.glDeleteSync = FaultingDeleteSync;
    faulting.glClientWaitSync = FaultingClientWaitSync;
    faulting.glGetQueryiv = FaultingGetQueryiv;
    faulting.glQueryCounter = FaultingQueryCounter;
    return faulting;
}

} // namespace brimir::test
