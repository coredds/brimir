// Brimir - VDP1 exact corners: the fractions the vertex tracker knows, from the commands to the N x corners
// Licensed under GPL-3.0

#include "catch_amalgamated.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/vdp1/vdp1_op_dump.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>

using namespace brimir::test::vdp1scene;

namespace {

constexpr sint16 kUnknown = ymir::sh2::VertexTracker::kFractionUnknown;
using Fractions = std::array<sint16, 8>;
constexpr Fractions kNone{kUnknown, kUnknown, kUnknown, kUnknown, kUnknown, kUnknown, kUnknown, kUnknown};

gpu::Vdp1OpList LastOps(const Scenario &s) {
    gpu::Vdp1OpList last;
    RunReference(s, {}, 0, [&](const gpu::Vdp1OpList &ops) { last = ops; });
    return last;
}

// The fractions of a command, by index into the op list
Fractions Of(const gpu::Vdp1OpList &ops, size_t command) {
    return command < ops.fractions.size() ? ops.fractions[command] : kNone;
}

template <class T>
bool SameBytes(const std::vector<T> &a, const std::vector<T> &b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

bool SameOps(const gpu::Vdp1OpList &a, const gpu::Vdp1OpList &b) {
    return SameBytes(a.batches, b.batches) && SameBytes(a.commands, b.commands) && SameBytes(a.spans, b.spans) &&
           SameBytes(a.vramCopies, b.vramCopies) && SameBytes(a.arena, b.arena) && a.ops.size() == b.ops.size();
}

} // namespace

TEST_CASE("VDP1 exact corners: which commands get fractions", "[vdp1][front][exactcorners]") {
    const Fractions known{100, -200, 300, kUnknown, 0, 4095, -4096, 28671};
    Scenario s;
    const uint16 tex = s.AddTexture(RGBTexture(8, 8, 3));
    s.Op0(Op::Kind::BeginFrame);
    for (uint16 type = 0; type <= 7; ++type) {
        const sint32 x = 20 + 30 * type;
        s.AddCommand({type, 0, 0x00E8, 0x801F, tex, 0x0108, U(x), U(10), U(x + 20), U(12), U(x + 21), U(30), U(x + 1),
                      U(28), 0, 0});
    }
    s.Op0(Op::Kind::EndFrame);
    const gpu::Vdp1OpList off = LastOps(s);
    REQUIRE(off.commands.size() == 8);
    CHECK(off.fractions.empty());

    for (uint32 k = 0; k < 8; ++k) {
        s.fractions[Scenario::kCommandBase + k * 0x20] = known;
    }
    const gpu::Vdp1OpList on = LastOps(s);
    CHECK(SameOps(off, on));
    CHECK(on.fractions.size() == 5); // none after the last polygon
    for (uint32 k = 0; k < 8; ++k) {
        CAPTURE(k);
        CHECK(Of(on, k) == (k >= 2 && k <= 4 ? known : kNone));
    }

    // A tracker that knows nothing about them
    for (auto &[address, fractions] : s.fractions) {
        fractions = kNone;
    }
    CHECK(LastOps(s).fractions.empty());

    // A coordinate that was changed since
    s.fractions[Scenario::kCommandBase + 4 * 0x20] = known;
    s.ops.insert(s.ops.begin() + 1, {.kind = Op::Kind::WriteVRAM, .address = 4 * 0x20 + 0x0C, .value = U(141)});
    Fractions changed = known;
    changed[0] = kUnknown;
    CHECK(Of(LastOps(s), 4) == changed);
}

TEST_CASE("VDP1 exact corners: a tracker that comes and goes within an op list", "[vdp1][front][exactcorners]") {
    Scenario s;
    for (sint32 k = 0; k < 6; ++k) {
        s.Polygon(0x00C0, 0x801F, {20 + 30 * k, 10}, {40 + 30 * k, 13}, {40 + 30 * k, 40}, {20 + 30 * k, 37});
        s.Fractions({static_cast<sint16>(k + 1), 0, 0, 0, 0, 0, 0, 0});
    }
    auto state = std::make_unique<vdp::VDPState>();
    SetupState(s, *state);
    const auto tracker = MakeTracker(s);
    gpu::Vdp1FrontEnd front{*state};
    front.BeginFrame();
    for (uint32 k = 0; k < 6; ++k) {
        front.SetVertexTracker(k == 2 || k == 4 ? tracker.get() : nullptr);
        front.ExecuteCommand(s.ops[k].address, {.u16 = 0x0004});
    }
    gpu::Vdp1OpList ops = front.TakeOps();
    REQUIRE(ops.commands.size() == 6);
    CHECK(ops.fractions.size() == 5);
    for (uint32 k = 0; k < 6; ++k) {
        CAPTURE(k);
        CHECK(Of(ops, k)[0] == (k == 2 || k == 4 ? static_cast<sint16>(k + 1) : kUnknown));
        CHECK(Of(ops, k)[1] == (k == 2 || k == 4 ? 0 : kUnknown));
    }
    ops.Clear();
    CHECK(ops.fractions.empty());
    front.ExecuteCommand(s.ops[0].address, {.u16 = 0x0004});
    CHECK(front.TakeOps().fractions.empty());
}

TEST_CASE("VDP1 exact corners: a command split over batches has its fractions in each", "[vdp1][front][exactcorners]") {
    Scenario s;
    s.limits.spans = 8;
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, {10, 10}, {40, 13}, {40, 40}, {10, 37});
    s.Polygon(0x00C0, 0x83E0, {60, 10}, {90, 13}, {90, 40}, {60, 37});
    s.Fractions({1, 2, 3, 4, 5, 6, 7, 8});
    s.Op0(Op::Kind::EndFrame);
    const gpu::Vdp1OpList ops = LastOps(s);
    REQUIRE(ops.batches.size() > 4);
    uint32 second = 0;
    for (size_t k = 0; k < ops.commands.size(); ++k) {
        const bool isSecond = ops.commands[k].cmdAddress == 0x20;
        second += isSecond;
        CHECK(Of(ops, k) == (isSecond ? Fractions{1, 2, 3, 4, 5, 6, 7, 8} : kNone));
    }
    CHECK(second > 2);
}

TEST_CASE("VDP1 op dump: fractions have a format of their own", "[vdp1][exactcorners]") {
    gpu::Vdp1OpDump d;
    d.fbramStart.assign(gpu::kFbramBufferSize, 1);
    d.fbramEnd.assign(gpu::kFbramBufferSize, 2);
    d.lists.resize(2);
    const std::string path = (std::filesystem::temp_directory_path() / "brimir_exact_dump.bin").string();
    const auto write = [&] {
        REQUIRE(gpu::WriteVdp1OpDump(path, d, nullptr));
        std::ifstream in(path, std::ios::binary);
        std::string magic(8, '\0');
        in.read(magic.data(), 8);
        return magic;
    };
    CHECK(write() == "BRV1OPS1");
    d.lists[1].fractions = {kNone, {1, -2, 3, -4, 5, -6, 7, -8}};
    gpu::Vdp1OpDump back;
    for (const bool crackFill : {false, true}) {
        if (crackFill) {
            d.lists[0].crackFills.push_back({1, 0, 320, 224});
        }
        CHECK(write() == "BRV1OPS4");
        REQUIRE(gpu::ReadVdp1OpDump(path, back, nullptr));
        REQUIRE(back.lists.size() == 2);
        CHECK(back.lists[0].fractions.empty());
        CHECK(back.lists[0].crackFills.size() == (crackFill ? 1 : 0));
        CHECK(back.lists[1].fractions == d.lists[1].fractions);
        CHECK(back.fbramEnd == d.fbramEnd);
    }
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(7);
        file.put('2');
    }
    CHECK_FALSE(gpu::ReadVdp1OpDump(path, back, nullptr));
    std::filesystem::remove(path);
}
