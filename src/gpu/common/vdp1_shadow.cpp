#include "vdp1_shadow.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace brimir::gpu {

namespace {

constexpr uint32_t kSliceSize = vdp1::kFbramSliceSize;
static_assert(sizeof(ymir::vdp::SpriteFB) == kSliceSize);

} // namespace

Vdp1Shadow::Vdp1Shadow(ymir::vdp::VDPState &state)
    : m_state(state)
    , m_mesh(std::make_unique<MeshFBRAM>())
    , m_alt(std::make_unique<AltFBRAM>()) {
    for (auto &alt : *m_mesh) {
        for (auto &fb : alt) {
            fb.fill(0);
        }
    }
}

uint32_t Vdp1Shadow::ShadowedSlices(bool deinterlace) {
    return kMainSlices | kMeshSlices | (deinterlace ? kAltSlices : 0u);
}

void Vdp1Shadow::ClearPending(SliceSync &s) {
    for (PendingReadback &p : s.pending) {
        if (p.mask) {
            if (p.mask->any) {
                p.mask->bits.fill(0);
                p.mask->any = false;
            }
            m_maskPool.push_back(std::move(p.mask));
        }
    }
    s.pending.clear();
}

void Vdp1Shadow::Reset() {
    for (SliceSync &s : m_slices) {
        ClearPending(s);
        s.lastTouch = s.lastWrite = s.valid = m_seq;
    }
    m_submittedSeq = m_seq;
    m_proposed = {};
}

void Vdp1Shadow::MarkValid(uint32_t mask) {
    for (uint32_t slice = 0; slice < 8; ++slice) {
        if ((mask >> slice) & 1u) {
            SliceSync &s = m_slices[slice];
            s.valid = m_seq;
            ClearPending(s);
        }
    }
}

bool Vdp1Shadow::Valid(uint32_t slice) const {
    const SliceSync &s = m_slices[slice];
    return s.valid >= s.lastTouch;
}

void Vdp1Shadow::Touch(uint32_t slice) {
    m_slices[slice].lastTouch = m_seq;
}

void Vdp1Shadow::CpuWrite(uint32_t fb, uint32_t address, uint32_t bytes, bool mirrorAlt) {
    ++m_seq;
    SliceSync &s = m_slices[vdp1::Vdp1MainSlice(fb)];
    s.lastWrite = m_seq;
    // Every committed readback that is not merged yet lacks this write: its merge keeps the CPU's bytes.
    for (PendingReadback &p : s.pending) {
        for (uint32_t i = 0; i < bytes; ++i) {
            const uint32_t byte = (address + i) & (kSliceSize - 1);
            p.mask->bits[byte >> 6] |= uint64_t{1} << (byte & 63);
        }
        p.mask->any = true;
    }
    if (mirrorAlt) {
        Touch(vdp1::Vdp1AltSlice(fb)); // the mirror (software's VDP1WriteFB), an op on the GPU
    }
}

bool Vdp1Shadow::NeedsReadback(uint32_t slice, uint64_t covered) const {
    const SliceSync &s = m_slices[slice];
    const uint64_t known = std::max(s.valid, s.pending.empty() ? 0 : s.pending.back().seq);
    // Every op and CPU write into the slice must be in the command buffer (the readback holds the writes so far).
    return s.lastTouch > known && s.lastTouch <= covered && s.lastWrite <= covered;
}

uint32_t Vdp1Shadow::ReadbackMask(uint32_t shadowedSlices, uint32_t extra, uint64_t covered) const {
    uint32_t mask = 0;
    for (uint32_t slice = 0; slice < 8; ++slice) {
        const bool shadowed = (shadowedSlices >> slice) & 1u;
        const bool wanted = (extra >> slice) & 1u;
        const SliceSync &s = m_slices[slice];
        if ((shadowed && NeedsReadback(slice, covered)) ||
            (wanted && s.lastTouch <= covered && s.lastWrite <= covered)) {
            mask |= 1u << slice;
        }
    }
    return mask;
}

void Vdp1Shadow::BeginProposal(uint32_t context, uint64_t covered) {
    m_proposed.context = static_cast<int32_t>(context);
    m_proposed.covered = covered;
}

void Vdp1Shadow::ProposeReadback(uint32_t mask) {
    m_proposed.mask = mask;
    for (uint32_t slice = 0; slice < 8; ++slice) {
        m_proposed.seq[slice] = m_slices[slice].lastTouch;
    }
}

void Vdp1Shadow::Commit(uint32_t context) {
    if (m_proposed.context != static_cast<int32_t>(context)) {
        return;
    }
    m_submittedSeq = std::max(m_submittedSeq, m_proposed.covered);
    for (uint32_t slice = 0; slice < 8; ++slice) {
        if (((m_proposed.mask >> slice) & 1u) == 0) {
            continue;
        }
        ++m_stats.readbackSlices;
        SliceSync &s = m_slices[slice];
        // A context holds one readback: an older entry of it was merged when the context began this command buffer.
        PendingReadback entry;
        entry.seq = m_proposed.seq[slice];
        entry.context = context;
        if (slice < 2) {
            if (m_maskPool.empty()) {
                entry.mask = std::make_unique<WriteMask>();
            } else {
                entry.mask = std::move(m_maskPool.back());
                m_maskPool.pop_back();
            }
        }
        s.pending.push_back(std::move(entry));
    }
    m_proposed = {};
}

void Vdp1Shadow::MergeEntry(uint32_t slice, size_t index, const ReadbackSource &source) {
    SliceSync &s = m_slices[slice];
    const PendingReadback &p = s.pending[index];
    const uint8_t *src = source && p.seq > s.valid ? source(p.context, slice) : nullptr;
    if (src != nullptr) {
        const auto start = std::chrono::steady_clock::now();
        if (slice < 2) {
            // Main: bytes the CPU wrote since the readback was committed keep the CPU's value.
            uint8_t *dst = m_state.mem1.FBRAM[slice].data();
            const WriteMask &mask = *p.mask;
            if (!mask.any) {
                std::memcpy(dst, src, kSliceSize);
            } else {
                for (uint32_t block = 0; block < kSliceSize / 64; ++block) {
                    const uint64_t bits = mask.bits[block];
                    const uint32_t base = block * 64;
                    if (bits == 0) {
                        std::memcpy(dst + base, src + base, 64);
                        continue;
                    }
                    for (uint32_t i = 0; i < 64; ++i) {
                        if (((bits >> i) & 1u) == 0) {
                            dst[base + i] = src[base + i];
                        }
                    }
                }
            }
        } else if (slice < 4) {
            std::memcpy((*m_alt)[slice - vdp1::Vdp1AltSlice(0)].data(), src, kSliceSize);
        } else {
            const uint32_t mesh = slice - vdp1::Vdp1MeshSlice(0, 0);
            std::memcpy((*m_mesh)[mesh >> 1][mesh & 1].data(), src, kSliceSize);
        }
        s.valid = p.seq;
        ++m_stats.mergedSlices;
        m_stats.mergeSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }
    // It and every older readback are done with (the older ones are behind it).
    for (size_t i = 0; i <= index; ++i) {
        PendingReadback &old = s.pending[i];
        if (old.mask) {
            if (old.mask->any) {
                old.mask->bits.fill(0);
                old.mask->any = false;
            }
            m_maskPool.push_back(std::move(old.mask));
        }
    }
    s.pending.erase(s.pending.begin(), s.pending.begin() + static_cast<std::ptrdiff_t>(index + 1));
}

void Vdp1Shadow::MergeContext(uint32_t context, const ReadbackSource &source) {
    for (uint32_t slice = 0; slice < 8; ++slice) {
        SliceSync &s = m_slices[slice];
        for (size_t i = s.pending.size(); i-- > 0;) {
            if (s.pending[i].context == context) {
                MergeEntry(slice, i, source);
                break;
            }
        }
    }
}

void Vdp1Shadow::MergeNewest(const ReadbackSource &source) {
    for (uint32_t slice = 0; slice < 8; ++slice) {
        if (!m_slices[slice].pending.empty()) {
            MergeEntry(slice, m_slices[slice].pending.size() - 1, source);
        }
    }
}

void Vdp1Shadow::MergeCompleted(const std::function<bool(uint32_t context)> &completed,
                                const ReadbackSource &source) {
    for (uint32_t slice = 0; slice < 8; ++slice) {
        SliceSync &s = m_slices[slice];
        for (size_t i = s.pending.size(); i-- > 0;) {
            if (completed(s.pending[i].context)) {
                MergeEntry(slice, i, source); // the newest completed one
                break;
            }
        }
    }
}

uint32_t Vdp1Shadow::Behind(uint32_t mask, bool &needSubmit) const {
    uint32_t behind = 0;
    needSubmit = false;
    for (uint32_t slice = 0; slice < 8; ++slice) {
        const SliceSync &s = m_slices[slice];
        if (((mask >> slice) & 1u) == 0 || s.valid >= s.lastTouch) {
            continue;
        }
        behind |= 1u << slice;
        needSubmit = needSubmit || s.pending.empty() || s.pending.back().seq < s.lastTouch;
    }
    return behind;
}

int32_t Vdp1Shadow::CoveringContext(uint32_t slice) const {
    const SliceSync &s = m_slices[slice];
    if (!s.pending.empty() && s.pending.back().seq >= s.lastTouch) {
        return static_cast<int32_t>(s.pending.back().context);
    }
    return -1;
}

} // namespace brimir::gpu
