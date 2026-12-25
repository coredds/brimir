#include "vdp2_scene.hpp"

#include "vdp1_nx_reference.hpp"

#include <ymir/hw/vdp/renderer/vdp_renderer_sw.hpp>
#include <ymir/util/data_ops.hpp>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <memory>
#include <sstream>

namespace brimir::test {

using namespace ymir;
using namespace ymir::vdp;

Vdp2SceneWriter::Vdp2SceneWriter(const config::Enhancements &enhancements)
    : m_enhancements(enhancements) {}

void Vdp2SceneWriter::Attach(VDPState &state, IVDPRenderer &renderer) {
    // VDP::InstallRenderer (vdp.cpp:54-81)
    renderer.ConfigureEnhancements(m_enhancements);
    renderer.VDP2SetResolution(m_HRes, m_VRes, m_exclusiveMonitor);
    renderer.VDP2SetField(state.regs2.TVSTAT.ODD);
    renderer.PostLoadStateSync();
    m_targets.push_back({&state, &renderer});
}

void Vdp2SceneWriter::Reg(uint32_t address, uint16_t value) {
    // VDP::VDP2WriteReg (vdp.cpp:490-506)
    for (Target &t : m_targets) {
        t.state->VDP2WriteReg<false>(address, value,
                                     [&](uint32 address, uint16 value) { t.renderer->VDP2WriteReg(address, value); });
    }
}

void Vdp2SceneWriter::VRAM16(uint32_t address, uint16_t value) {
    // VDP::VDP2WriteVRAM (vdp.cpp:460-464)
    for (Target &t : m_targets) {
        t.state->mem2.WriteVRAM<uint16>(address, value,
                                        [&](uint32 address, uint16 value) { t.renderer->VDP2WriteVRAM(address, value); });
    }
}

void Vdp2SceneWriter::VRAM32(uint32_t address, uint32_t value) {
    // 32-bit bus writes are two 16-bit writes, high word first (vdp.cpp MapMemory)
    VRAM16(address + 0, static_cast<uint16_t>(value >> 16u));
    VRAM16(address + 2, static_cast<uint16_t>(value >> 0u));
}

void Vdp2SceneWriter::CRAM16(uint32_t address, uint16_t value) {
    // VDP::VDP2WriteCRAM (vdp.cpp:475-483)
    for (Target &t : m_targets) {
        t.state->mem2.WriteCRAM<uint16>(address, value,
                                        [&](uint32 address, uint16 value) { t.renderer->VDP2WriteCRAM(address, value); });
    }
}

void Vdp2SceneWriter::VDP1Reg(uint32_t address, uint16_t value) {
    // VDP::VDP1WriteReg (vdp.cpp:410-413)
    for (Target &t : m_targets) {
        t.state->VDP1WriteReg<false>(address, value,
                                     [&](uint32 address, uint16 value) { t.renderer->VDP1WriteReg(address, value); });
    }
}

void Vdp2SceneWriter::FBRAM16(uint32_t fb, uint32_t address, uint16_t value) {
    for (Target &t : m_targets) {
        // The display framebuffer is written as the draw framebuffer of a swap, then swapped back (the index only).
        const bool display = (fb & 1) != t.state->fbIndex.draw;
        if (display) {
            t.state->fbIndex.Flip();
        }
        // VDP::VDP1WriteFB (vdp.cpp:400-402)
        t.state->VDP1WriteFB<uint16>(address, value,
                                     [&](uint32 address, uint16 value) { t.renderer->VDP1WriteFB(address, value); });
        if (display) {
            t.state->fbIndex.Flip();
        }
    }
}

void Vdp2SceneWriter::FBRAM8(uint32_t fb, uint32_t address, uint8_t value) {
    for (Target &t : m_targets) {
        const bool display = (fb & 1) != t.state->fbIndex.draw;
        if (display) {
            t.state->fbIndex.Flip();
        }
        t.state->VDP1WriteFB<uint8>(address, value,
                                    [&](uint32 address, uint8 value) { t.renderer->VDP1WriteFB(address, value); });
        if (display) {
            t.state->fbIndex.Flip();
        }
    }
}

void Vdp2SceneWriter::VDP1VRAMBytes(uint32_t address, std::span<const uint8_t> bytes) {
    for (size_t i = 0; i < bytes.size(); i += 2) {
        const uint8_t lo = i + 1 < bytes.size() ? bytes[i + 1] : 0;
        VDP1VRAM16(address + static_cast<uint32_t>(i), static_cast<uint16_t>((bytes[i] << 8) | lo));
    }
}

void Vdp2SceneWriter::VDP1Command(uint32_t address, const Vdp1Cmd &cmd) {
    for (uint32_t i = 0; i < 16; ++i) {
        VDP1VRAM16(address + i * 2, cmd.w[i]);
    }
}

void Vdp2SceneWriter::VDP1Gouraud(uint32_t address, const std::array<uint16_t, 4> &colors) {
    for (uint32_t i = 0; i < 4; ++i) {
        VDP1VRAM16(address + i * 2, colors[i]);
    }
}

void Vdp2SceneWriter::VDP1LUT(uint32_t address, const std::array<uint16_t, 16> &colors) {
    for (uint32_t i = 0; i < 16; ++i) {
        VDP1VRAM16(address + i * 2, colors[i]);
    }
}

bool Vdp2SceneWriter::DrawVDP1Partial(uint32_t first, uint32_t count) {
    bool ended = false;
    for (Target &t : m_targets) {
        if (first == 0) {
            t.state->regs1.returnAddress = kVDP1NoReturn;
            t.state->regs1.nextCommandAddress = 0;
            t.state->regs1.currFrameEnded = false;
            t.renderer->VDP1BeginFrame();
        }
        ended = false;
        for (uint32_t slot = first; slot < first + count && slot * 0x20 < kVDP1VRAMSize; ++slot) {
            const uint32_t address = slot * 0x20;
            const VDP1Command::Control control{.u16 = t.state->mem1.ReadVRAM<uint16>(address)};
            if (control.end) {
                ended = true;
                break;
            }
            if (!control.skip && control.IsValid()) {
                t.state->regs1.currCommandAddress = address;
                if (commandObserver) {
                    commandObserver(address, *t.state);
                }
                t.renderer->VDP1ExecuteCommand(address, control);
            }
        }
        if (ended) {
            t.state->regs1.currFrameEnded = true;
            t.renderer->VDP1EndFrame();
        }
    }
    return ended;
}

std::vector<uint16_t> Vdp2SceneWriter::ReadFB16(uint32_t address) {
    std::vector<uint16_t> values;
    for (Target &t : m_targets) {
        // VDP::VDP1ReadFB (vdp.cpp:389-397)
        t.renderer->VDP1SyncFB();
        values.push_back(t.state->VDP1ReadFB<uint16>(address));
    }
    return values;
}

std::vector<uint8_t> Vdp2SceneWriter::ReadFB8(uint32_t address) {
    std::vector<uint8_t> values;
    for (Target &t : m_targets) {
        t.renderer->VDP1SyncFB();
        values.push_back(t.state->VDP1ReadFB<uint8>(address));
    }
    return values;
}

std::vector<std::unique_ptr<savestate::VDPSaveState>> Vdp2SceneWriter::SaveStates() {
    std::vector<std::unique_ptr<savestate::VDPSaveState>> saved;
    for (Target &t : m_targets) {
        // VDP::SaveState (vdp.cpp:512-523)
        auto state = std::make_unique<savestate::VDPSaveState>();
        t.renderer->PreSaveStateSync();
        t.state->SaveState(*state);
        t.renderer->SaveState(state->renderer);
        saved.push_back(std::move(state));
    }
    return saved;
}

void Vdp2SceneWriter::CrossLoad() {
    auto saved = SaveStates();
    for (size_t i = 0; i < m_targets.size(); ++i) {
        // VDP::LoadState (vdp.cpp:536-547)
        const savestate::VDPSaveState &state = *saved[(i + 1) % saved.size()];
        Target &t = m_targets[i];
        t.renderer->PreLoadState();
        t.state->LoadState(state);
        t.renderer->LoadState(state.renderer);
        t.renderer->PostLoadStateSync();
    }
}

void Vdp2SceneWriter::RoundTrip() {
    LoadStates(SaveStates());
}

void Vdp2SceneWriter::LoadStates(const std::vector<std::unique_ptr<savestate::VDPSaveState>> &saved) {
    for (size_t i = 0; i < m_targets.size(); ++i) {
        // VDP::LoadState (vdp.cpp:536-547)
        Target &t = m_targets[i];
        t.renderer->PreLoadState();
        t.state->LoadState(*saved[i]);
        t.renderer->LoadState(saved[i]->renderer);
        t.renderer->PostLoadStateSync();
    }
}

void Vdp2SceneWriter::SaveLoadMidFrame() {
    for (Target &t : m_targets) {
        // VDP::SaveState then VDP::LoadState (vdp.cpp:512-546), with a blank renderer section loaded in between
        auto saved = std::make_unique<savestate::VDPSaveState>();
        t.renderer->PreSaveStateSync();
        t.state->SaveState(*saved);
        t.renderer->SaveState(saved->renderer);
        auto blank = std::make_unique<savestate::VDPSaveState::VDPRendererSaveState>();
        t.renderer->LoadState(*blank);
        t.state->LoadState(*saved);
        t.renderer->LoadState(saved->renderer);
        t.renderer->PostLoadStateSync();
    }
}

// -----------------------------------------------------------------------------
// VDP1 command tables

namespace {

uint16_t U16(int v) {
    return static_cast<uint16_t>(v);
}

} // namespace

Vdp1Cmd Vdp1Cmd::Normal(uint16_t pmod, uint16_t colr, uint16_t srca, uint16_t size, int x, int y) {
    return {{0x0000, 0, pmod, colr, srca, size, U16(x), U16(y), 0, 0, 0, 0, 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::Scaled(uint16_t pmod, uint16_t colr, uint16_t srca, uint16_t size, int ax, int ay, int cx, int cy) {
    return {{0x0001, 0, pmod, colr, srca, size, U16(ax), U16(ay), 0, 0, U16(cx), U16(cy), 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::ScaledZoom(uint16_t zp, uint16_t pmod, uint16_t colr, uint16_t srca, uint16_t size, int ax, int ay,
                            int width, int height) {
    return {{static_cast<uint16_t>(0x0001 | ((zp & 0xF) << 8)), 0, pmod, colr, srca, size, U16(ax), U16(ay), U16(width),
             U16(height), 0, 0, 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::Distorted(uint16_t pmod, uint16_t colr, uint16_t srca, uint16_t size, int ax, int ay, int bx, int by,
                           int cx, int cy, int dx, int dy) {
    return {{0x0002, 0, pmod, colr, srca, size, U16(ax), U16(ay), U16(bx), U16(by), U16(cx), U16(cy), U16(dx), U16(dy),
             0, 0}};
}

Vdp1Cmd Vdp1Cmd::Polygon(uint16_t pmod, uint16_t colr, int ax, int ay, int bx, int by, int cx, int cy, int dx,
                         int dy) {
    return {{0x0004, 0, pmod, colr, 0, 0, U16(ax), U16(ay), U16(bx), U16(by), U16(cx), U16(cy), U16(dx), U16(dy), 0, 0}};
}

Vdp1Cmd Vdp1Cmd::Polyline(uint16_t pmod, uint16_t colr, int ax, int ay, int bx, int by, int cx, int cy, int dx,
                          int dy) {
    return {{0x0005, 0, pmod, colr, 0, 0, U16(ax), U16(ay), U16(bx), U16(by), U16(cx), U16(cy), U16(dx), U16(dy), 0, 0}};
}

Vdp1Cmd Vdp1Cmd::Line(uint16_t pmod, uint16_t colr, int ax, int ay, int bx, int by) {
    return {{0x0006, 0, pmod, colr, 0, 0, U16(ax), U16(ay), U16(bx), U16(by), 0, 0, 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::UserClip(int x0, int y0, int x1, int y1) {
    return {{0x0008, 0, 0, 0, 0, 0, U16(x0), U16(y0), 0, 0, U16(x1), U16(y1), 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::SystemClip(int x1, int y1) {
    return {{0x0009, 0, 0, 0, 0, 0, 0, 0, 0, 0, U16(x1), U16(y1), 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::Local(int x, int y) {
    return {{0x000A, 0, 0, 0, 0, 0, U16(x), U16(y), 0, 0, 0, 0, 0, 0, 0, 0}};
}

Vdp1Cmd Vdp1Cmd::End() {
    return {{0x8000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
}

Vdp1Cmd &Vdp1Cmd::Flip(bool h, bool v) {
    w[0] = static_cast<uint16_t>((w[0] & ~0x0030) | (h ? 0x0010 : 0) | (v ? 0x0020 : 0));
    return *this;
}

Vdp1Cmd &Vdp1Cmd::Skip() {
    w[0] |= 0x4000;
    return *this;
}

Vdp1Cmd &Vdp1Cmd::Gouraud(uint16_t grda) {
    w[14] = grda;
    return *this;
}

void Vdp2SceneWriter::SetResolution(uint32_t h, uint32_t v, bool exclusive) {
    m_HRes = h;
    m_VRes = v;
    m_exclusiveMonitor = exclusive;
    for (Target &t : m_targets) {
        t.renderer->VDP2SetResolution(h, v, exclusive);
    }
}

void Vdp2SceneWriter::ResetVDP(bool hard) {
    // VDP::Reset (vdp.cpp:83-100)
    for (Target &t : m_targets) {
        t.state->Reset(hard);
        t.renderer->Reset(hard);
    }
    m_HRes = kDefaultResH;
    m_VRes = kDefaultResV;
    m_exclusiveMonitor = false;
    UpdateResolution();
    m_restartFrame = true;
}

void Vdp2SceneWriter::ConfigureEnhancements(const config::Enhancements &enhancements) {
    // VDP::SetEnhancements (vdp.hpp:176-179)
    m_enhancements = enhancements;
    for (Target &t : m_targets) {
        t.renderer->ConfigureEnhancements(enhancements);
    }
}

void Vdp2SceneWriter::Field(bool odd) {
    for (Target &t : m_targets) {
        t.state->regs2.TVSTAT.ODD = odd;
        t.renderer->VDP2SetField(odd);
    }
}

void Vdp2SceneWriter::SwapFramebuffers() {
    // VDP::VDP1SwapFramebuffer (vdp.cpp:980-999), the parts the renderers see
    for (Target &t : m_targets) {
        t.state->regs1.LatchEraseParameters();
        t.renderer->VDP1SwapFramebuffer();
        t.state->fbIndex.Flip();
    }
}

void Vdp2SceneWriter::EraseFramebuffer(uint64_t cycles) {
    for (Target &t : m_targets) {
        t.renderer->VDP1EraseFramebuffer(cycles);
    }
}

void Vdp2SceneWriter::VDP1VRAM16(uint32_t address, uint16_t value) {
    // VDP::VDP1WriteVRAM (vdp.cpp:379-386)
    for (Target &t : m_targets) {
        t.state->mem1.WriteVRAM<uint16>(
            address, value, [&](uint32 address, uint16 value) { t.renderer->VDP1WriteVRAM(address, value); });
    }
}

void Vdp2SceneWriter::DrawVDP1() {
    // VDP::VDP1BeginFrame, VDP1ProcessCommand and VDP1EndFrame (vdp.cpp:1005-1080), without timing or jumps.
    for (Target &t : m_targets) {
        t.state->regs1.returnAddress = kVDP1NoReturn;
        t.state->regs1.nextCommandAddress = 0;
        t.state->regs1.currFrameEnded = false;
        t.renderer->VDP1BeginFrame();
        for (uint32_t address = 0; address < kVDP1VRAMSize; address += 0x20) {
            const VDP1Command::Control control{.u16 = t.state->mem1.ReadVRAM<uint16>(address)};
            if (control.end) {
                break;
            }
            if (!control.skip && control.IsValid()) {
                t.state->regs1.currCommandAddress = address;
                if (commandObserver) {
                    commandObserver(address, *t.state);
                }
                t.renderer->VDP1ExecuteCommand(address, control);
            }
        }
        t.state->regs1.currFrameEnded = true;
        t.renderer->VDP1EndFrame();
    }
}

uint32_t Vdp2SceneWriter::DrawFramebuffer() const {
    return m_targets.empty() ? 0 : m_targets[0].state->fbIndex.draw;
}

uint32_t Vdp2SceneWriter::FieldLines() const {
    const bool interlaced = !m_exclusiveMonitor && m_VRes > kMaxNormalResV;
    return interlaced ? m_VRes >> 1u : m_VRes;
}

void Vdp2SceneWriter::UpdateResolution() {
    // VDP::UpdateResolution (vdp.cpp:594-616, 773), the resolution part. All targets hold the same registers.
    if (m_targets.empty() || !m_targets[0].state->regs2.TVMDDirty) {
        return;
    }
    const VDP2Regs &regs2 = m_targets[0].state->regs2;

    static constexpr uint32 hRes[] = {320, 352, 640, 704};
    static constexpr uint32 vRes[] = {224, 240, 256, 256};

    const bool exclusiveMonitor = regs2.TVMD.HRESOn & 4;
    const bool interlaced = regs2.TVMD.IsInterlaced();
    uint32_t h = hRes[regs2.TVMD.HRESOn & 3];
    uint32_t v = exclusiveMonitor ? 480 : vRes[regs2.TVMD.VRESOn & (regs2.TVSTAT.PAL ? 3 : 1)];
    if (!exclusiveMonitor && interlaced) {
        v *= 2;
    }
    for (Target &t : m_targets) {
        t.state->regs2.TVMDDirty = false;
        t.state->regs2.VCNTShift = t.state->regs2.TVMD.LSMDn == InterlaceMode::DoubleDensity ? 1 : 0;
    }
    SetResolution(h, v, exclusiveMonitor);
}

void Vdp2SceneWriter::RunFrame(const std::function<void(Vdp2SceneWriter &, uint32_t)> &onLine, uint32_t firstLine,
                               uint32_t endLine, const std::function<void(Vdp2SceneWriter &)> &blanking) {
    if (firstLine == 0) {
        // Top border (vdp.cpp:955-965)
        UpdateResolution();
        for (Target &t : m_targets) {
            t.state->regs2.LatchTVMD();
            t.renderer->VDP2LatchTVMD();
        }

        // Last line: VBlank OUT (vdp.cpp:967-978)
        for (Target &t : m_targets) {
            t.renderer->VDP2BeginFrame();
            t.state->regs2.TVSTAT.VBLANK = 0;
        }
    }

    // Active display (vdp.cpp:812-821); writes for line y land between RenderLine(y-1) and RenderLine(y)
    const uint32_t lines = FieldLines();
    for (uint32_t y = firstLine; y < std::min(lines, endLine); ++y) {
        for (Target &t : m_targets) {
            t.state->regs2.VCNT = static_cast<uint16>(y);
        }
        if (onLine) {
            onLine(*this, y);
        }
        if (m_restartFrame) {
            // VDP::Reset renders line 0 at once (BeginHPhaseActiveDisplay with VCNT 0)
            m_restartFrame = false;
            y = 0;
            for (Target &t : m_targets) {
                t.state->regs2.VCNT = 0;
            }
        }
        if (lineObserver && !m_targets.empty()) {
            lineObserver(*this, *m_targets[0].state, y);
        }
        for (Target &t : m_targets) {
            t.renderer->VDP2RenderLine(y);
        }
    }

    if (endLine < lines) {
        return;
    }

    // VBlank IN at the right border of the first bottom-border line switches fields (vdp.cpp:823-853). The frame
    // ends when blanking starts (vdp.cpp:933-947): one line later for 224-line NTSC and every PAL and exclusive mode,
    // on the same line, before the field switch, for 240-line NTSC (whose bottom border has no lines).
    auto switchField = [&] {
        for (Target &t : m_targets) {
            VDP2Regs &regs2 = t.state->regs2;
            regs2.TVSTAT.VBLANK = 1;
            if (regs2.TVMD.LSMDn != InterlaceMode::None) {
                regs2.TVSTAT.ODD ^= 1;
                t.renderer->VDP2SetField(regs2.TVSTAT.ODD);
            } else if (regs2.TVSTAT.ODD != 1) {
                regs2.TVSTAT.ODD = 1;
                t.renderer->VDP2SetField(regs2.TVSTAT.ODD);
            }
        }
    };
    auto endFrame = [&] {
        for (Target &t : m_targets) {
            t.renderer->VDP2EndFrame();
        }
    };
    const bool pal = !m_targets.empty() && m_targets[0].state->regs2.TVSTAT.PAL;
    const bool endBeforeFieldSwitch = !pal && !m_exclusiveMonitor && lines == 240;
    if (endBeforeFieldSwitch) {
        endFrame();
        switchField();
    } else {
        switchField();
        endFrame();
    }
    if (blanking) {
        blanking(*this);
    }
}

void Vdp2SceneWriter::ForEachState(const std::function<void(VDPState &)> &fn) {
    for (Target &t : m_targets) {
        fn(*t.state);
    }
}

void Vdp2SceneWriter::Run(const Vdp2Scene &scene) {
    if (scene.setup) {
        scene.setup(*this);
    }
    for (uint32_t frame = 0; frame < scene.frames; ++frame) {
        RunFrame(scene.onLine, 0, UINT32_MAX, scene.blanking);
    }
}

std::vector<uint32_t> RenderSoftware(const Vdp2Scene &scene, uint32_t *outWidth, uint32_t *outHeight) {
    struct Capture {
        std::vector<uint32_t> pixels;
        uint32_t width = 0;
        uint32_t height = 0;
    } capture;

    auto state = std::make_unique<VDPState>();
    config::VDP2DebugRender debug{};
    config::VDP2AccessPatternsConfig access{};
    auto renderer = std::make_unique<SoftwareVDPRenderer>(*state, debug, access);
    renderer->SwCallbacks.FrameComplete.Rebind(&capture, [](uint32 *fb, uint32 w, uint32 h, void *context) {
        auto &out = *static_cast<Capture *>(context);
        out.pixels.assign(fb, fb + static_cast<size_t>(w) * h);
        out.width = w;
        out.height = h;
    });

    Vdp2SceneWriter writer{scene.enhancements};
    writer.Attach(*state, *renderer);
    writer.Run(scene);

    if (outWidth != nullptr) {
        *outWidth = capture.width;
    }
    if (outHeight != nullptr) {
        *outHeight = capture.height;
    }
    return std::move(capture.pixels);
}

std::string SceneResult::Describe() const {
    std::ostringstream out;
    if (!error.empty()) {
        out << "harness error: " << error;
        return out.str();
    }
    out << "frame " << frame << " (" << comparedFrames << " compared), " << width << "x" << height << ", "
        << distinctColors << " distinct software colours, ";
    if (scale > 1) {
        out << "internal resolution " << scale << "x (" << comparedPixels << " GPU pixels compared, " << skippedPixels
            << " sample points skipped), ";
    }
    if (identical) {
        out << "identical";
    } else {
        out << diffCount << " pixels differ; first at (" << diffX << ", " << diffY << "): software 0x" << std::hex
            << std::setw(6) << std::setfill('0') << (softwarePixel & 0xFFFFFF) << ", gpu 0x" << std::setw(6)
            << (gpuPixel & 0xFFFFFF) << " (XBGR)";
    }
    return out.str();
}

void LatticeForLine(const Vdp2SceneWriter &writer, const VDPState &state, uint32_t y, bool deinterlace,
                    const std::function<void(uint32_t row, SampleLatticeRow flags)> &set, bool nxSpriteLayers) {
    const VDP2Regs &regs2 = state.regs2;
    const bool rbg = regs2.bgEnabled[4] || regs2.bgEnabled[5];
    const bool nbg = regs2.bgEnabled[0] || regs2.bgEnabled[1] || regs2.bgEnabled[2] || regs2.bgEnabled[3];
    const bool hiRes = writer.HRes() >= 640;
    // The composite doubles the rows in interlaced modes (not in exclusive monitor modes), as FieldLines.
    const bool interlaced = !writer.ExclusiveMonitor() && writer.VRes() > kMaxNormalResV;
    const bool singleDensity = regs2.TVMD.LSMDn == InterlaceMode::SingleDensity;
    // VDP1 upscaling: a doubled sprite output (hi-res, 16-bit framebuffer; the sprite pass's outHalfResH) is smooth
    // across each pair, so the odd column's sample point reads sub-texel N / 2
    const bool doubledSprites = nxSpriteLayers && !state.regs1.tvmr.hdtvEnable && !state.regs1.tvmr.pixel8Bits &&
                                (regs2.TVMD.HRESOn & 0b110) == 0b010;
    SampleLatticeRow flags{.skipOddColumns = (rbg && hiRes) || doubledSprites};
    if (!interlaced) {
        set(y, flags);
        return;
    }
    // Odd rows: RBGs, deinterlaced or woven (both rows are the RBG line, from the same rotation bases), NBGs in single
    // density (both fields show the same line, deinterlaced or woven).
    SampleLatticeRow odd = flags;
    odd.skipRow = rbg || (nbg && singleDensity);
    if (deinterlace) {
        set(y * 2, flags);
        set(y * 2 + 1, odd);
    } else if (regs2.TVSTAT.ODD) {
        set(y * 2 + 1, odd);
    } else {
        set(y * 2, flags);
    }
}

namespace {

// The software frame's distinct RGB colours (up to 64).
uint32_t DistinctColors(const std::vector<uint32_t> &software) {
    std::vector<uint32_t> colors;
    for (const uint32_t pixel : software) {
        const uint32_t sw = pixel & 0xFFFFFF;
        if (colors.size() < 64 && std::find(colors.begin(), colors.end(), sw) == colors.end()) {
            colors.push_back(sw);
        }
    }
    return static_cast<uint32_t>(colors.size());
}

bool CheckScaledSizes(const std::vector<uint32_t> &software, uint32_t width, uint32_t height,
                      const std::vector<uint32_t> &scaled, uint32_t n, SceneResult &result) {
    if (n < 1 || width == 0 || height == 0 || software.size() != static_cast<size_t>(width) * height ||
        scaled.size() != static_cast<size_t>(width) * height * n * n) {
        result.error = "scaled comparison: " + std::to_string(software.size()) + " software pixels (" +
                       std::to_string(width) + "x" + std::to_string(height) + "), " + std::to_string(scaled.size()) +
                       " GPU pixels at " + std::to_string(n) + "x";
        return false;
    }
    return true;
}

// Records native pixel (x, y) as differing (gpu: the differing GPU pixel).
void MarkDiff(SceneResult &result, uint32_t x, uint32_t y, uint32_t gpu) {
    const size_t i = static_cast<size_t>(y) * result.width + x;
    result.gpu[i] = gpu;
    if (result.diffCount++ == 0) {
        result.diffX = x;
        result.diffY = y;
        result.softwarePixel = result.software[i];
        result.gpuPixel = gpu;
    }
}

void StartScaled(const std::vector<uint32_t> &software, uint32_t width, uint32_t height,
                 std::vector<uint32_t> &&scaled, uint32_t n, SceneResult &result) {
    result.width = width;
    result.height = height;
    result.scale = n;
    result.software = software;
    result.gpu = software; // differing pixels are replaced
    result.gpuScaled = std::move(scaled);
    result.diffCount = 0;
    result.comparedPixels = 0;
    result.skippedPixels = 0;
    result.distinctColors = DistinctColors(software);
}

} // namespace

bool CompareNearestPixels(const std::vector<uint32_t> &software, uint32_t width, uint32_t height,
                          std::vector<uint32_t> scaled, uint32_t n, SceneResult &result) {
    if (!CheckScaledSizes(software, width, height, scaled, n, result)) {
        return false;
    }
    StartScaled(software, width, height, std::move(scaled), n, result);
    const uint32_t pitch = width * n;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t sw = software[static_cast<size_t>(y) * width + x] & 0xFFFFFF;
            bool differs = false;
            for (uint32_t j = 0; j < n; ++j) {
                for (uint32_t i = 0; i < n; ++i) {
                    const uint32_t gpu = result.gpuScaled[static_cast<size_t>(y * n + j) * pitch + x * n + i];
                    ++result.comparedPixels;
                    if (!differs && (gpu & 0xFFFFFF) != sw) {
                        differs = true;
                        MarkDiff(result, x, y, gpu);
                    }
                }
            }
        }
    }
    if (result.comparedPixels != static_cast<uint64_t>(width) * height * n * n) {
        result.error = "nearest comparison compared " + std::to_string(result.comparedPixels) + " pixels";
        return false;
    }
    result.identical = result.diffCount == 0;
    return true;
}

bool CompareSamplePointPixels(const std::vector<uint32_t> &software, uint32_t width, uint32_t height,
                              std::vector<uint32_t> scaled, uint32_t n, const std::vector<SampleLatticeRow> &lattice,
                              SceneResult &result) {
    if (!CheckScaledSizes(software, width, height, scaled, n, result)) {
        return false;
    }
    StartScaled(software, width, height, std::move(scaled), n, result);
    const uint32_t pitch = width * n;
    for (uint32_t y = 0; y < height; ++y) {
        const SampleLatticeRow row = y < lattice.size() ? lattice[y] : SampleLatticeRow{};
        for (uint32_t x = 0; x < width; ++x) {
            if (row.skipRow || (row.skipOddColumns && (x & 1) != 0)) {
                ++result.skippedPixels;
                continue;
            }
            const size_t i = static_cast<size_t>(y) * width + x;
            const uint32_t gpu = result.gpuScaled[static_cast<size_t>(y * n) * pitch + x * n];
            ++result.comparedPixels;
            if ((gpu & 0xFFFFFF) != (software[i] & 0xFFFFFF)) {
                MarkDiff(result, x, y, gpu);
            }
        }
    }
    // The lattice excludes at most odd columns and odd rows: three quarters of the frame are compared, or one quarter
    // with both.
    if (result.comparedPixels == 0 || result.comparedPixels * 4 < static_cast<uint64_t>(width) * height) {
        result.error = "sample-point comparison compared only " + std::to_string(result.comparedPixels) + " of " +
                       std::to_string(static_cast<uint64_t>(width) * height) + " native pixels";
        return false;
    }
    result.identical = result.diffCount == 0;
    return true;
}

} // namespace brimir::test

#include "catch_amalgamated.hpp"

#include <gpu/common/gpu_vdp_renderer_core.hpp>
#include <gpu/vdp1/vdp1_hw_params.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>

#if BRIMIR_VULKAN
    #include <gpu/vdp/vulkan_vdp_renderer.hpp>
#endif

namespace brimir::test {

namespace {

// The N x reference of RenderBothOptions::vdp1Upscaling: native FBRAM and (while the renderer has one) the N x surface,
// following what the GPU replayed (GpuVdpRendererCore::Vdp1WorkEvent). Without a surface it replays at N = 1 so the
// native FBRAM (and VDP1 VRAM) stay current for the next surface.
class NxModel {
public:
    NxModel()
        : m_native(std::make_unique<vdp1ref::Fbram>()) {
        Rescale(0);
    }
    void OnEvent(const gpu::GpuVdpRendererCore::Vdp1WorkEvent &e) {
        using Kind = gpu::GpuVdpRendererCore::Vdp1WorkEvent::Kind;
        switch (e.kind) {
        case Kind::Ops: m_ref->Replay(*e.ops); break;
        case Kind::Upload:
            for (uint32_t slice = 0; slice < 8; ++slice) {
                if (((e.sliceMask >> slice) & 1u) == 0) {
                    continue;
                }
                std::memcpy(Slice(slice).data(), e.fbram.data() + size_t{slice} * kVDP1FBRAMSize, kVDP1FBRAMSize);
                ReplicateSlice(slice);
            }
            break;
        case Kind::Rescale: Rescale(e.scale); break;
        case Kind::CrackFill:
            m_cover = e.scale != 0 ? std::make_unique<vdp1nx::NxCover>(e.scale) : nullptr;
            m_ref->SetCover(m_cover.get());
            break;
        }
    }
    const vdp1nx::NxCover *Cover() const {
        return m_cover.get();
    }
    void SetCoverId(uint32_t next) {
        m_ref->SetCoverIdForTesting(next);
    }
    uint32_t Scale() const {
        return m_scale;
    }
    // Commands drawn at N x with exact corners
    uint64_t ExactCommands() const {
        using Counts = vdp1nx::CommandCounts;
        const auto &counts = m_ref->GetStats().commands.counts;
        return m_exactBefore + (m_scale > 1 ? counts[Counts::ExactQuad] + counts[Counts::ExactThin] : 0);
    }
    const vdp1nx::NxFbram &Surface() const {
        return *m_surface;
    }
    SpriteFB &Slice(uint32_t slice) {
        vdp1ref::Fbram &f = *m_native;
        switch (slice) {
        case 0: return f.main[0];
        case 1: return f.main[1];
        case 2: return f.alt[0];
        case 3: return f.alt[1];
        default: return f.mesh[(slice - 4) >> 1][slice & 1];
        }
    }

private:
    void Rescale(uint32_t n) {
        std::vector<uint8> vram;
        if (m_ref) {
            m_exactBefore = ExactCommands();
            vram.assign(m_ref->Vram().begin(), m_ref->Vram().end());
        }
        m_ref.reset();
        m_cover.reset();
        m_scale = n;
        m_surface = std::make_unique<vdp1nx::NxFbram>(std::max(n, 1u));
        m_surface->ReplicateFrom(*m_native);
        vdp1nx::Options o;
        o.scale = std::max(n, 1u);
        m_ref = std::make_unique<vdp1nx::ReferenceNx>(*m_native, *m_surface, o, vram);
    }
    void ReplicateSlice(uint32_t slice) {
        if (m_cover && slice < 4) {
            m_cover->SetSlice(slice);
        }
        const uint32_t sub = m_surface->Sub();
        uint16 *out = m_surface->slices[slice].data();
        const SpriteFB &s = Slice(slice);
        for (uint32_t w = 0; w < kVDP1FBRAMSize / 2; ++w) {
            const uint16 v = static_cast<uint16>((s[2 * w] << 8) | s[2 * w + 1]);
            for (uint32_t i = 0; i < sub; ++i) {
                *out++ = v;
            }
        }
    }

    std::unique_ptr<vdp1ref::Fbram> m_native;
    std::unique_ptr<vdp1nx::NxFbram> m_surface;
    std::unique_ptr<vdp1nx::NxCover> m_cover;
    std::unique_ptr<vdp1nx::ReferenceNx> m_ref;
    uint32_t m_scale = 0;
    uint64_t m_exactBefore = 0; // of the references before
};

// RenderBothOptions::vdp1ExactCorners: what the tracker knows about a coordinate, by its value and axis
sint16 MadeUpFraction(uint16 value, bool y) {
    const uint32_t h = ((value * 2u + y + 1u) * 0x9E3779B1u) >> 8;
    if (h % 5 == 0) {
        return ymir::sh2::VertexTracker::kFractionUnknown;
    }
    const sint32 range = h % 16 == 1 ? 28671 : 4095;
    return static_cast<sint16>(static_cast<sint32>((h >> 4) % (2 * range + 1)) - range);
}

// RenderBoth's VDP1 mode: options.vdp1, else BRIMIR_VDP1_MODE=gpu (every scene with VDP1 on the GPU), else Software;
// FBRAM checkpoints (RenderBothFBRAM) need it on the GPU.
bool GpuVdp1Requested(const RenderBothOptions &options) {
    if (options.fbram != nullptr) {
        return true;
    }
    if (options.vdp1 != Vdp1Path::Default) {
        return options.vdp1 == Vdp1Path::Gpu;
    }
    const char *mode = std::getenv("BRIMIR_VDP1_MODE");
    return mode != nullptr && std::string(mode) == "gpu";
}

} // namespace

void SkipVulkanOnlyOptions(const SceneGpu &sceneGpu, const RenderBothOptions &options) {
    if (sceneGpu.Api() == SceneApi::Vulkan) {
        return;
    }
    const char *poison = std::getenv("BRIMIR_VDP2_POISON");
    bool poisonImages = poison != nullptr && std::string(poison) == "1";
#if BRIMIR_VULKAN
    poisonImages = poisonImages || options.poisonImages;
#endif
    if (poisonImages) {
        SKIP("poison images: Vulkan only (no glClearTexImage in GL 4.3)");
    }
    std::string option;
#if BRIMIR_VULKAN
    if (options.dropFrame != UINT32_MAX) {
        option = "dropFrame";
    } else if (options.beforeFrame) {
        option = "beforeFrame";
    } else if (options.afterFrame) {
        option = "afterFrame";
    } else if (options.gpuMilliseconds != nullptr) {
        option = "gpuMilliseconds";
    }
#endif
    if (!option.empty()) {
        SKIP("the scene uses " << option << ", which is Vulkan-only (scene API " << SceneApiName(sceneGpu.Api())
                               << ")");
    }
}

namespace {

// Compares the software frame with the composite (RGB) into result, at the renderer's internal resolution (N > 1:
// `compare` with `lattice`). False (result.error set) when the harness failed.
bool CompareFrame(SceneGpu &sceneGpu, gpu::GpuVdpRendererCore &renderer, const std::vector<uint32_t> &software,
                  uint32_t width, uint32_t height, uint32_t gpuWidth, uint32_t gpuHeight, uint32_t frame,
                  ScaleCompare compare, const std::vector<SampleLatticeRow> &lattice, SceneResult &result) {
    result.frame = frame;
    if (software.empty() || gpuWidth != width || gpuHeight != height) {
        result.error = "frame " + std::to_string(frame) + " size mismatch: software " + std::to_string(width) + "x" +
                       std::to_string(height) + ", gpu " + std::to_string(gpuWidth) + "x" + std::to_string(gpuHeight);
        return false;
    }
    if (!renderer.Attached()) {
        result.error = "no device attached after frame " + std::to_string(frame);
        return false;
    }
    const uint32_t n = renderer.InternalScale();
    if (sceneGpu.BackHalfScale(renderer) != n) {
        result.error = "frame " + std::to_string(frame) + ": the back half renders at " +
                       std::to_string(sceneGpu.BackHalfScale(renderer)) + "x, the renderer reports " +
                       std::to_string(n) + "x";
        return false;
    }
    if (n > 1) {
        std::vector<uint32_t> scaled = sceneGpu.ReadComposite(renderer, width * height * n * n);
        return compare == ScaleCompare::Nearest
                   ? CompareNearestPixels(software, width, height, std::move(scaled), n, result)
                   : CompareSamplePointPixels(software, width, height, std::move(scaled), n, lattice, result);
    }
    result.scale = 1;
    result.gpuScaled.clear();
    result.comparedPixels = static_cast<uint64_t>(width) * height;
    result.skippedPixels = 0;
    result.width = width;
    result.height = height;
    result.software = software;
    result.gpu = sceneGpu.ReadComposite(renderer, width * height);
    if (result.gpu.size() != result.software.size()) {
        result.error = "composite readback failed";
        return false;
    }

    std::vector<uint32_t> colors;
    result.diffCount = 0;
    for (size_t i = 0; i < result.software.size(); ++i) {
        const uint32_t sw = result.software[i] & 0xFFFFFF;
        const uint32_t gpu = result.gpu[i] & 0xFFFFFF;
        if (colors.size() < 64 && std::find(colors.begin(), colors.end(), sw) == colors.end()) {
            colors.push_back(sw);
        }
        if (sw != gpu) {
            if (result.diffCount++ == 0) {
                result.diffX = static_cast<uint32_t>(i % width);
                result.diffY = static_cast<uint32_t>(i / width);
                result.softwarePixel = result.software[i];
                result.gpuPixel = result.gpu[i];
            }
        }
    }
    result.distinctColors = static_cast<uint32_t>(colors.size());
    result.identical = result.diffCount == 0;
    return true;
}

} // namespace

SceneResult RenderBoth(const Vdp2Scene &scene, SceneGpu &sceneGpu, const RenderBothOptions &options) {
    SkipVulkanOnlyOptions(sceneGpu, options);
    // BRIMIR_VDP2_SCALE=N runs every scene at internal resolution N.
    const uint32_t scale = options.scale != 0 ? options.scale : EnvScale();
    // A scale no renderer has (above kMaxRenderScale) is the scene's mistake: it fails at SetInternalScale below.
    if (scale > sceneGpu.MaxScale() && scale <= gpu::vdp2::kMaxRenderScale) {
        SKIP("internal resolution " << scale << "x: " << SceneApiName(sceneGpu.Api()) << " renders at most "
                                    << sceneGpu.MaxScale() << "x");
    }
    SceneResult result;

    struct Capture {
        std::vector<uint32_t> pixels;
        uint32_t width = 0;
        uint32_t height = 0;
    } capture;

    // Separate states: the front half maintains per-line VDPState fields that the software renderer also maintains.
    auto swState = std::make_unique<VDPState>();
    auto gpuState = std::make_unique<VDPState>();
    config::VDP2DebugRender swDebug{}, gpuDebug{};
    config::VDP2AccessPatternsConfig access{};
    auto software = std::make_unique<SoftwareVDPRenderer>(*swState, swDebug, access);
    software->SwCallbacks.FrameComplete.Rebind(&capture, [](uint32 *fb, uint32 w, uint32 h, void *context) {
        auto &out = *static_cast<Capture *>(context);
        out.pixels.assign(fb, fb + static_cast<size_t>(w) * h);
        out.width = w;
        out.height = h;
    });
    std::unique_ptr<ymir::sh2::VertexTracker> tracker; // must outlive the renderer
    std::unique_ptr<gpu::GpuVdpRendererCore> renderer = sceneGpu.CreateRenderer(*gpuState, gpuDebug, access);
    uint32_t gpuWidth = 0, gpuHeight = 0;
    renderer->FrameReady = [&](uint32_t w, uint32_t h) {
        gpuWidth = w;
        gpuHeight = h;
    };
    const bool gpuVdp1 = GpuVdp1Requested(options);
    renderer->SetVdp1Mode(gpuVdp1 ? gpu::Vdp1Mode::Gpu : gpu::Vdp1Mode::Software);
    bool nxSpriteLayersShown = false; // the lattice's: VDP2 shows the N x VDP1 surface
#if BRIMIR_VULKAN
    // The Vulkan-only options (SkipVulkanOnlyOptions SKIPped a scene with one under another API) use these.
    VulkanSceneGpu *vk = dynamic_cast<VulkanSceneGpu *>(&sceneGpu);
    gpu::VulkanVDPRenderer *vulkan = vk != nullptr ? &VulkanSceneGpu::Renderer(*renderer) : nullptr;
#endif
    // VDP1 upscaling: the N x reference follows what the GPU replays
    // (shared with the observer: the renderer reports the surface's end when it is destroyed, after this scope's model)
    std::shared_ptr<NxModel> nxModel;
    {
        // BRIMIR_VDP1_UPSCALING=1 runs every scene with VDP1 upscaling (with BRIMIR_VDP1_MODE=gpu and
        // BRIMIR_VDP2_SCALE)
        const char *upscalingEnv = std::getenv("BRIMIR_VDP1_UPSCALING");
        const bool vdp1Upscaling =
            options.vdp1Upscaling || (upscalingEnv != nullptr && std::string(upscalingEnv) == "1");
        renderer->SetVdp2NxSpritesForTest(!options.nativeSpriteLayers);
        nxSpriteLayersShown = vdp1Upscaling && gpuVdp1 && !options.nativeSpriteLayers;
        if (vdp1Upscaling) {
            renderer->SetVdp1Upscaling(true);
            const char *crackFillEnv = std::getenv("BRIMIR_VDP1_CRACK_FILL");
            renderer->SetVdp1CrackFill(options.vdp1CrackFill ||
                                       (crackFillEnv != nullptr && std::string(crackFillEnv) == "1"));
            if (options.fbram != nullptr) {
                nxModel = std::make_shared<NxModel>();
                renderer->SetVdp1WorkObserverForTest(
                    [nxModel](const gpu::GpuVdpRendererCore::Vdp1WorkEvent &e) { nxModel->OnEvent(e); });
            }
        }
    }
    if (!sceneGpu.Attach(*renderer, options, result.error)) {
        return result;
    }
    // The run ends (Detach) on every return below, before the renderer is destroyed.
    struct DetachAtExit {
        SceneGpu &sceneGpu;
        gpu::GpuVdpRendererCore &renderer;
        ~DetachAtExit() {
            sceneGpu.Detach(renderer, SceneDetach::EndOfRun);
        }
    } detachAtExit{sceneGpu, *renderer};
    if (gpuVdp1 && !renderer->GpuVdp1()) {
        result.error = "VDP1 on the GPU unavailable";
        return result;
    }
    if (!renderer->SetInternalScale(scale)) {
        result.error = "SetInternalScale(" + std::to_string(scale) + ") failed";
        return result;
    }
    renderer->EnableThreadedVDP1(options.threadedVDP1);

    Vdp2SceneWriter writer{scene.enhancements};
    writer.Attach(*swState, *software);
    writer.Attach(*gpuState, *renderer);
    if (options.vdp1ExactCorners) {
        tracker = ymir::sh2::VertexTracker::Create();
        renderer->SetVertexTracker(tracker.get());
        writer.commandObserver = [&tracker](uint32_t address, const VDPState &state) {
            for (uint32_t i = 0; i < 8; ++i) {
                const uint32_t word = address + 0x0C + i * 2;
                const uint16 value = state.mem1.ReadVRAM<uint16>(word);
                tracker->SetFractionForTesting(word / 2, value, MadeUpFraction(value, (i & 1) != 0));
            }
        };
    }
    // The excluded sample-point lattice of the composite rows, from the lines that last wrote them.
    std::vector<SampleLatticeRow> lattice;
    writer.lineObserver = [&](const Vdp2SceneWriter &w, const VDPState &state, uint32_t y) {
        if (lattice.size() != w.VRes()) {
            lattice.assign(w.VRes(), SampleLatticeRow{});
        }
        LatticeForLine(
            w, state, y, scene.enhancements.deinterlace,
            [&](uint32_t row, SampleLatticeRow flags) {
                if (row < lattice.size()) {
                    lattice[row] = flags;
                }
            },
            nxSpriteLayersShown);
    };
    uint32_t currentFrame = 0;
    bool frameRecordedByCheckpoint = false;
    const auto frameContext = [&] {
        return options.contextForFrame ? options.contextForFrame(currentFrame)
                                       : currentFrame % std::max(options.frameContexts, 1u);
    };
    // FBRAM checkpoints (RenderBothFBRAM): the pending VDP1 ops submitted (SceneGpu::RecordAndSubmit), then the GPU
    // FBRAM read back (SceneGpu::ReadFbram) and compared with software's; with VDP1 upscaling the N x surface too
    // (SceneGpu::ReadNxSurface).
    FbramResult *fbram = options.fbram;
    bool fbramFailed = false;
    uint32_t opsOnlySubmits = 0; // rotateCheckpointContexts
    constexpr uint32_t kSlice = kVDP1FBRAMSize;
    uint32_t nxCheckpoint = 0;
    const auto compareFbram = [&](const std::string &label) {
        if (fbram == nullptr || fbramFailed) {
            return;
        }
        // VDP1 upscaling: the N x surface too (every nxCompareEvery-th checkpoint and at each frame's end)
        const uint32_t nxScale = nxModel ? renderer->Vdp1UpscaleScale() : 0;
        const bool frameEnd = label.rfind("frame ", 0) == 0;
        const bool nxDue = nxScale > 1 && (frameEnd || nxCheckpoint++ % std::max(options.nxCompareEvery, 1u) == 0);
        const size_t nxBytes = nxDue ? gpu::vdp1::Vdp1NxFbramBufferSize(nxScale) : 0;
        // The pending VDP1 ops (an ops-only submit's work), then the readback. In blanking (after VDP2EndFrame, the
        // frame not recorded yet) the ops after the frame's end can only follow the frame: the frame is recorded here
        // then, as a sync submit in blanking records it (FramePolicy::Sync), and the frame loop compares it.
        const bool pending = renderer->HasPendingVdp1Work();
        const bool withFrame = pending && renderer->HasPendingFrame();
        if (pending) {
            std::string submitError;
            const uint32_t opsContext =
                options.rotateCheckpointContexts ? opsOnlySubmits++ % std::max(options.frameContexts, 1u) : 0;
            if (!sceneGpu.RecordAndSubmit(*renderer, currentFrame, withFrame ? frameContext() : opsContext,
                                          submitError)) {
                fbram->error = label + ": the ops-only submit failed (" + submitError + ")";
                fbramFailed = true;
                return;
            }
            frameRecordedByCheckpoint |= withFrame;
        }
        if (options.fbramAtEndOnly && (currentFrame + 1 != scene.frames || label.rfind("frame ", 0) != 0)) {
            return; // only the last frame's end is read back
        }
        const std::vector<uint8_t> gpuFbram = sceneGpu.ReadFbram(*renderer);
        if (gpuFbram.size() != size_t{8} * kSlice) {
            fbram->error = label + ": FBRAM readback failed";
            fbramFailed = true;
            return;
        }
        std::vector<uint8_t> gpuNx;
        if (nxDue) {
            gpuNx = sceneGpu.ReadNxSurface(*renderer, nxScale);
            if (gpuNx.size() != nxBytes) {
                fbram->error = label + ": N x surface readback failed";
                fbramFailed = true;
                return;
            }
        }
        const uint8_t *gpuBytes = gpuFbram.data();
        const std::array<const SpriteFB *, 8> sw{&swState->mem1.FBRAM[0],         &swState->mem1.FBRAM[1],
                                                 &software->GetAltFBRAM(0),        &software->GetAltFBRAM(1),
                                                 &software->GetMeshFBRAM(false, 0), &software->GetMeshFBRAM(false, 1),
                                                 &software->GetMeshFBRAM(true, 0),  &software->GetMeshFBRAM(true, 1)};
        const uint32_t sizeH = swState->regs1.tvmr.fbSizeH;
        const uint32_t rowBytes = swState->regs1.tvmr.pixel8Bits ? sizeH : sizeH * 2;
        uint64_t nonZero = 0;
        for (uint32_t slice = 0; slice < 8; ++slice) {
            const uint8_t *g = gpuBytes + size_t{slice} * kSlice;
            const SpriteFB &s = *sw[slice];
            // Non-zero bytes, eight at a time (bit 7 of each byte of t is set when that byte is non-zero)
            for (uint32_t i = 0; i < kSlice; i += 8) {
                uint64_t v;
                std::memcpy(&v, s.data() + i, 8);
                const uint64_t t = (((v & 0x7F7F7F7F7F7F7F7Full) + 0x7F7F7F7F7F7F7F7Full) | v) & 0x8080808080808080ull;
                nonZero += static_cast<uint64_t>(std::popcount(t));
            }
            if (std::memcmp(s.data(), g, kSlice) == 0) {
                continue;
            }
            for (uint32_t i = 0; i < kSlice; ++i) {
                if (s[i] != g[i] && fbram->count++ == 0) {
                    fbram->where = label;
                    fbram->slice = slice;
                    fbram->address = i;
                    fbram->y = rowBytes != 0 ? i / rowBytes : 0;
                    fbram->x = rowBytes != 0 ? (i % rowBytes) / (swState->regs1.tvmr.pixel8Bits ? 1 : 2) : 0;
                    fbram->software = s[i];
                    fbram->gpu = g[i];
                }
            }
        }
        ++fbram->checkpoints;
        fbram->maxNonZero = std::max(fbram->maxNonZero, nonZero);
        if (!nxDue) {
            return;
        }
        // The N x surface against the reference (which has seen every submitted op list and upload), and the
        // reference's native FBRAM against the GPU's
        ++fbram->nxCompares;
        fbram->nxScales |= 1u << nxScale;
        if (nxModel->Scale() != nxScale) {
            fbram->error = label + ": the N x reference is at " + std::to_string(nxModel->Scale()) + "x, the renderer at " +
                           std::to_string(nxScale) + "x";
            fbramFailed = true;
            return;
        }
        for (uint32_t slice = 0; slice < 8; ++slice) {
            if (std::memcmp(nxModel->Slice(slice).data(), gpuBytes + size_t{slice} * kSlice, kSlice) != 0) {
                if (fbram->nxNativeCount++ == 0) {
                    fbram->nxNativeWhere = label + ", slice " + std::to_string(slice);
                }
                break;
            }
        }
        const uint8_t *nxBytesGpu = gpuNx.data();
        const vdp1nx::NxFbram &want = nxModel->Surface();
        const uint32_t sub = nxScale * nxScale;
        uint64_t detail = 0;
        for (uint32_t slice = 0; slice < 8; ++slice) {
            const std::vector<uint16> &words = want.slices[slice];
            const uint8_t *g = nxBytesGpu + gpu::vdp1::Vdp1NxFbramByteAddress(slice, 0, nxScale);
            for (size_t k = 0; k < words.size(); k += 4) {
                // Four words at a time (the GPU's big-endian halves swapped), word by word only where they differ
                uint64_t g4 = 0, w4 = 0;
                std::memcpy(&g4, g + 2 * k, 8);
                std::memcpy(&w4, words.data() + k, 8);
                if (((g4 & 0x00FF00FF00FF00FFull) << 8 | ((g4 >> 8) & 0x00FF00FF00FF00FFull)) == w4) {
                    continue;
                }
                for (size_t j = k; j < k + 4; ++j) {
                    const uint16 got = static_cast<uint16>((g[2 * j] << 8) | g[2 * j + 1]);
                    if (got != words[j] && fbram->nxCount++ == 0) {
                        const uint32_t w = static_cast<uint32_t>(j / sub);
                        std::ostringstream s;
                        s << label << ", slice " << slice << " native word 0x" << std::hex << w << std::dec << " (x "
                          << w % 512 << ", y " << w / 512 << " at 512) sub " << j % sub << ": GPU 0x" << std::hex
                          << got << ", reference 0x" << words[j];
                        fbram->nxWhere = s.str();
                    }
                }
            }
            if (!frameEnd || slice >= 2) {
                continue; // detail (non-vacuity): main slices at frame ends
            }
            for (size_t b = 0; b < words.size(); b += sub) {
                for (uint32_t i = 1; i < sub; ++i) {
                    if (words[b + i] != words[b]) {
                        ++detail;
                        break;
                    }
                }
            }
        }
        if ((nxModel->Cover() != nullptr) != renderer->Vdp1CrackFillActive()) {
            fbram->error = label + ": the reference and the renderer disagree on the crack fill";
            fbramFailed = true;
            return;
        }
        for (uint32_t fb = 0; nxModel->Cover() != nullptr && fb < 2; ++fb) {
            const std::vector<uint8_t> bytes = sceneGpu.ReadNxCover(*renderer, nxScale, fb);
            std::vector<uint32> cover(bytes.size() / sizeof(uint32));
            std::memcpy(cover.data(), bytes.data(), bytes.size());
            uint64 filled = 0;
            const std::string diff = vdp1nx::CompareCoverOrder(nxModel->Cover()->fb[fb], cover, &filled);
            ++fbram->coverCompares;
            fbram->coverFilled = std::max(fbram->coverFilled, filled);
            if (!diff.empty() && fbram->coverWhere.empty()) {
                fbram->coverWhere = label + ", framebuffer " + std::to_string(fb) + ", " + diff;
            }
        }
        fbram->nxDetailBlocks = std::max(fbram->nxDetailBlocks, detail);
        fbram->exactCommands = nxModel->ExactCommands();
        if (options.nxInspect) {
            options.nxInspect(label, nxScale, std::span<const uint8_t>(nxBytesGpu, nxBytes),
                              std::span<const uint8_t>(gpuBytes, size_t{8} * kSlice));
        }
    };
    uint32_t checkpointIndex = 0;
    writer.checkpoint = [&](Vdp2SceneWriter &) { compareFbram("checkpoint " + std::to_string(checkpointIndex++)); };

    if (scene.setup) {
        scene.setup(writer);
    }
    for (uint32_t frame = 0; frame < scene.frames; ++frame) {
        currentFrame = frame;
        frameRecordedByCheckpoint = false;
        if (frame == options.coverIdFrame && nxModel) {
            nxModel->SetCoverId(options.coverId);
            sceneGpu.SetCoverId(*renderer, options.coverId);
        }
#if BRIMIR_VULKAN
        if (options.beforeFrame) {
            options.beforeFrame(frame, *vulkan, vk->Device());
        }
#endif
        if (options.beforeFrameCore) {
            options.beforeFrameCore(frame, *renderer);
        }
        // Optionally a save and load of the GPU renderer between two lines: the VDP state and the renderer section are
        // saved, a blank renderer section is loaded (the fetcher state is lost), then the saved state is loaded.
        const auto onLine = [&](Vdp2SceneWriter &w, uint32_t y) {
            if (scene.onLine) {
                scene.onLine(w, y);
            }
            if (frame == options.reloadFrame && y == options.reloadLine) {
                auto saved = std::make_unique<ymir::savestate::VDPSaveState>();
                gpuState->SaveState(*saved);
                renderer->PreSaveStateSync();
                renderer->SaveState(saved->renderer);
                auto blank = std::make_unique<ymir::savestate::VDPSaveState::VDPRendererSaveState>();
                renderer->LoadState(*blank);
                gpuState->LoadState(*saved);
                renderer->LoadState(saved->renderer);
                renderer->PostLoadStateSync();
            }
        };
        writer.RunFrame(onLine, 0, UINT32_MAX, scene.blanking);
        // A VDP1 sync submit in blanking (a CPU read or a save after VDP2EndFrame) may have recorded the frame.
        const bool recordedBySync = renderer->TakeFrameRecordedBySync() || frameRecordedByCheckpoint;
        if (frame + 1 == scene.frames && !renderer->HasPendingFrame() && !recordedBySync) {
            result.error = "the last frame has no recorded GPU frame";
            return result;
        }
        if (fbramFailed) {
            result.error = "FBRAM: " + fbram->error;
            return result;
        }
        if (renderer->HasPendingFrame() || renderer->HasPendingVdp1Work()) {
            const uint32_t context = frameContext();
#if BRIMIR_VULKAN
            if (frame == options.dropFrame) {
                if (!vk->RecordAndDrop(*renderer, frame, context, result.error)) {
                    return result;
                }
                continue;
            }
#endif
            if (!sceneGpu.RecordAndSubmit(*renderer, frame, context, result.error)) {
                return result;
            }
#if BRIMIR_VULKAN
            if (options.afterFrame) {
                options.afterFrame(frame, *vulkan, vk->Device());
            }
#endif
            if (options.afterFrameCore) {
                options.afterFrameCore(frame, *renderer);
            }
        }
        compareFbram("frame " + std::to_string(frame));
        if (fbramFailed) {
            result.error = "FBRAM: " + fbram->error;
            return result;
        }
        if (options.compareFrame && options.compareFrame(frame)) {
            if (!CompareFrame(sceneGpu, *renderer, capture.pixels, capture.width, capture.height, gpuWidth, gpuHeight,
                              frame, options.scaleCompare, lattice, result)) {
                return result;
            }
            ++result.comparedFrames;
            if (!result.identical) {
                return result; // the first differing frame
            }
        }
    }

    if (!options.compareFrame) {
        CompareFrame(sceneGpu, *renderer, capture.pixels, capture.width, capture.height, gpuWidth, gpuHeight,
                     scene.frames - 1, options.scaleCompare, lattice, result);
        result.comparedFrames = 1;
    }
    return result;
}

uint32_t EnvScale() {
    const char *value = std::getenv("BRIMIR_VDP2_SCALE");
    if (value == nullptr) {
        return 1;
    }
    const int n = std::atoi(value);
    return n >= 1 && n <= 4 ? static_cast<uint32_t>(n) : 1;
}

namespace {

SceneResult CompareScaled(const Vdp2Scene &scene, SceneGpu &sceneGpu, uint32_t n, RenderBothOptions options,
                          ScaleCompare compare) {
    options.scale = n;
    options.scaleCompare = compare;
    SceneResult result = RenderBoth(scene, sceneGpu, options);
    if (!result.error.empty()) {
        result.identical = false;
        return result;
    }
    // Not vacuous: a non-trivial software frame, compared at n.
    if (result.distinctColors < 2) {
        result.error = "the software frame has " + std::to_string(result.distinctColors) + " colour(s)";
    } else if (result.scale != n) {
        result.error = "compared at " + std::to_string(result.scale) + "x, not " + std::to_string(n) + "x";
    }
    if (!result.error.empty()) {
        result.identical = false;
    }
    return result;
}

} // namespace

SceneResult CompareNearest(const Vdp2Scene &scene, SceneGpu &sceneGpu, uint32_t n, RenderBothOptions options) {
    return CompareScaled(scene, sceneGpu, n, std::move(options), ScaleCompare::Nearest);
}

SceneResult CompareSamplePoints(const Vdp2Scene &scene, SceneGpu &sceneGpu, uint32_t n, RenderBothOptions options) {
    return CompareScaled(scene, sceneGpu, n, std::move(options), ScaleCompare::SamplePoints);
}

FbramResult RenderBothFBRAM(const Vdp2Scene &scene, SceneGpu &sceneGpu, RenderBothOptions options) {
    FbramResult result;
    options.fbram = &result;
    options.vdp1 = Vdp1Path::Gpu;
    result.frame = RenderBoth(scene, sceneGpu, options);
    if (result.error.empty() && result.checkpoints == 0) {
        result.error = "no FBRAM checkpoint";
    }
    result.identical = result.error.empty() && result.frame.error.empty() && result.count == 0 &&
                       result.nxCount == 0 && result.nxNativeCount == 0 && result.coverWhere.empty();
    return result;
}

std::string FbramResult::Describe() const {
    static constexpr const char *kSlices[8] = {"main fb0",    "main fb1",    "alt fb0",     "alt fb1",
                                               "mesh[0] fb0", "mesh[0] fb1", "mesh[1] fb0", "mesh[1] fb1"};
    std::ostringstream out;
    out << "frame: " << frame.Describe() << "; FBRAM: ";
    if (!error.empty()) {
        out << "harness error: " << error;
        return out.str();
    }
    out << checkpoints << " checkpoints, up to " << maxNonZero << " non-zero software bytes, ";
    if (count == 0) {
        out << "identical";
    } else {
        out << count << " bytes differ; first at " << where << ", " << kSlices[slice & 7] << " byte 0x" << std::hex
            << address << std::dec << " (x " << x << ", y " << y << "): software 0x" << std::hex
            << static_cast<uint32_t>(software) << ", gpu 0x" << static_cast<uint32_t>(gpu) << std::dec;
    }
    if (nxCompares > 0) {
        out << "; N x surface: " << nxCompares << " compares (scales mask 0x" << std::hex << nxScales << std::dec
            << "), up to " << nxDetailBlocks << " blocks with detail, ";
        if (nxCount == 0 && nxNativeCount == 0) {
            out << "identical to the reference";
        } else {
            if (nxCount != 0) {
                out << nxCount << " words differ from the reference; first at " << nxWhere;
            }
            if (nxNativeCount != 0) {
                out << (nxCount != 0 ? "; " : "") << "the reference's native FBRAM differs from the GPU's at "
                    << nxNativeCount << " compares, first at " << nxNativeWhere;
            }
        }
        if (coverCompares > 0) {
            out << "; cover maps: " << coverCompares << " compares, up to " << coverFilled << " filled, "
                << (coverWhere.empty() ? "identical" : coverWhere);
        }
    }
    return out.str();
}

#if BRIMIR_VULKAN

SceneResult RenderBoth(const Vdp2Scene &scene, gpu::VulkanDevice &device, const RenderBothOptions &options) {
    VulkanSceneGpu sceneGpu{device};
    return RenderBoth(scene, sceneGpu, options);
}

FbramResult RenderBothFBRAM(const Vdp2Scene &scene, gpu::VulkanDevice &device, RenderBothOptions options) {
    VulkanSceneGpu sceneGpu{device};
    return RenderBothFBRAM(scene, sceneGpu, std::move(options));
}

SceneResult CompareNearest(const Vdp2Scene &scene, gpu::VulkanDevice &device, uint32_t n, RenderBothOptions options) {
    VulkanSceneGpu sceneGpu{device};
    return CompareScaled(scene, sceneGpu, n, std::move(options), ScaleCompare::Nearest);
}

SceneResult CompareSamplePoints(const Vdp2Scene &scene, gpu::VulkanDevice &device, uint32_t n,
                                RenderBothOptions options) {
    VulkanSceneGpu sceneGpu{device};
    return CompareScaled(scene, sceneGpu, n, std::move(options), ScaleCompare::SamplePoints);
}

#endif // BRIMIR_VULKAN

} // namespace brimir::test
