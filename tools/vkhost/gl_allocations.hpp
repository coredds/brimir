// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// The OpenGL host's allocation faults and the core's GL memory (GlProvider's, gl_provider.hpp; header-only and without
// GL, so the unit tests check it): what the wrapped glBufferData, glTexStorage2D, glTexStorage3D and glTexImage2D
// decide under the Vulkan host's fault options, and the live bytes of the objects they made.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>

namespace vkhost {

class GlAllocations {
public:
    enum class Object { Buffer, Texture };

    // --fail-alloc-above: allocations larger than `bytes` are refused (0: never).
    void SetFailAllocAbove(uint64_t bytes) { m_failAllocAbove = bytes; }
    // --fail-alloc-runs A B: --fail-alloc-above applies only in runs A .. B - 1 (armed by the host per run).
    void SetFailAllocRuns(int first, int end) {
        m_failAllocFirst = first;
        m_failAllocEnd = end;
    }
    void ArmAllocFailure(int run) { m_failAllocArmed = run >= m_failAllocFirst && run < m_failAllocEnd; }
    // --fail-alloc-total-above: those that would take the live bytes (Live) above `bytes`.
    void SetFailAllocTotalAbove(uint64_t bytes) { m_failAllocTotalAbove = bytes; }
    // --fail-output-images-above N: the frame output's texture (glTexImage2D, the set_image images' counterpart) wider
    // than 352 * N (0: never): the widest low-res frame at internal resolution N.
    void SetFailOutputImagesAbove(uint32_t scale) { m_failOutputImagesAbove = scale; }
    // --fail-output-images-runs A B: those textures fail only in runs A .. B - 1 (armed by the host per run): those
    // wider than the --fail-output-images-above limit, or all of them without one.
    void SetFailOutputImagesRuns(int first, int end) {
        m_failOutputImagesFirst = first;
        m_failOutputImagesEnd = end;
    }
    void ArmOutputImagesFailure(int run) {
        m_failOutputImagesArmed = run >= m_failOutputImagesFirst && run < m_failOutputImagesEnd;
    }

    // An allocation of the core (`name`, the GL function) of `bytes` for `object` (the name bound to the call's
    // target), about to reach GL; width x height: the texture's (0 x 0 for a buffer); outputTexture: a glTexImage2D,
    // the one --fail-output-images-above refuses. Checked in the Vulkan host's order: the output texture,
    // --fail-alloc-above, --fail-alloc-total-above (a re-specification of a live object replaces its bytes). Empty:
    // made and tracked (the object's latest bytes). Otherwise the host's line for the refusal: counted, the object
    // keeps its old store and the next TakeInjectedOutOfMemory answers true.
    std::string Allocate(const char* name, Object kind, unsigned object, uint64_t bytes, uint32_t width,
                         uint32_t height, bool outputTexture) {
        const auto key = std::make_pair(kind, object);
        const auto it = m_memory.find(key);
        const uint64_t replaced = it != m_memory.end() ? it->second : 0;
        const uint64_t limit = m_failAllocFirst < 0 || m_failAllocArmed ? m_failAllocAbove : 0;
        bool refuseOutput = false;
        if (outputTexture) {
            refuseOutput = m_failOutputImagesFirst >= 0
                               ? m_failOutputImagesArmed &&
                                     (m_failOutputImagesAbove == 0 || width > 352 * m_failOutputImagesAbove)
                               : m_failOutputImagesAbove != 0 && width > 352 * m_failOutputImagesAbove;
        }
        char line[256];
        if (refuseOutput) {
            std::snprintf(line, sizeof(line),
                          "vkhost: opengl: glTexImage2D of a %ux%u texture refused (--fail-output-images-above)", width,
                          height);
        } else if (limit != 0 && bytes > limit) {
            std::snprintf(line, sizeof(line), "vkhost: opengl: %s of %llu MiB refused (--fail-alloc-above)", name,
                          static_cast<unsigned long long>(bytes >> 20));
        } else if (m_failAllocTotalAbove != 0 && m_memoryBytes - replaced + bytes > m_failAllocTotalAbove) {
            std::snprintf(line, sizeof(line),
                          "vkhost: opengl: %s of %llu MiB refused at %llu MiB live (--fail-alloc-total-above)", name,
                          static_cast<unsigned long long>(bytes >> 20),
                          static_cast<unsigned long long>(m_memoryBytes >> 20));
        } else {
            m_memory[key] = bytes;
            m_memoryBytes = m_memoryBytes - replaced + bytes;
            m_memoryPeak = std::max(m_memoryPeak, m_memoryBytes);
            ++m_memoryAllocations;
            return {};
        }
        ++m_failedAllocations;
        m_injectedOutOfMemory = true;
        return line;
    }
    // A glDeleteBuffers / glDeleteTextures of the core that reached GL: their memory is no longer live (names 0 and
    // names never allocated are ignored, as GL does).
    void Delete(Object kind, int count, const unsigned* objects) {
        for (int i = 0; objects != nullptr && i < count; ++i) {
            if (const auto it = m_memory.find(std::make_pair(kind, objects[i]));
                objects[i] != 0 && it != m_memory.end()) {
                m_memoryBytes -= it->second;
                m_memory.erase(it);
            }
        }
    }
    // The context is gone (destroyed or lost): its objects and error flags went with it. The peak, the allocation and
    // the refusal counts stay (the run's).
    void ForgetContext() {
        m_memory.clear();
        m_memoryBytes = 0;
        m_injectedOutOfMemory = false;
    }
    // Whether a refused allocation left GL_OUT_OF_MEMORY for the core's glGetError to answer (cleared).
    bool TakeInjectedOutOfMemory() {
        const bool outOfMemory = m_injectedOutOfMemory;
        m_injectedOutOfMemory = false;
        return outOfMemory;
    }

    // The core's GL memory over every context of the run: live bytes, the peak, the successful allocation calls (each
    // re-specification of an upload arena counts) and the refused ones.
    uint64_t Live() const { return m_memoryBytes; }
    uint64_t Peak() const { return m_memoryPeak; }
    uint64_t Allocations() const { return m_memoryAllocations; }
    uint64_t Failed() const { return m_failedAllocations; }

private:
    uint64_t m_failAllocAbove = 0;
    int m_failAllocFirst = -1;
    int m_failAllocEnd = -1;
    bool m_failAllocArmed = false;
    uint64_t m_failAllocTotalAbove = 0;
    uint32_t m_failOutputImagesAbove = 0;
    int m_failOutputImagesFirst = -1;
    int m_failOutputImagesEnd = -1;
    bool m_failOutputImagesArmed = false;
    uint64_t m_failedAllocations = 0;
    bool m_injectedOutOfMemory = false;
    std::map<std::pair<Object, unsigned>, uint64_t> m_memory; // live core objects of the context -> bytes
    uint64_t m_memoryBytes = 0;
    uint64_t m_memoryPeak = 0;
    uint64_t m_memoryAllocations = 0;
};

} // namespace vkhost
