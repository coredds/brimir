// Brimir - VDP1 exact corners: the fractions the vertex tracker knows, from the commands to the N x corners
// Licensed under GPL-3.0

#include "catch_amalgamated.hpp"
#include "vdp1_nx_reference.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/vdp1/vdp1_op_dump.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>

using namespace brimir::test::vdp1scene;

namespace nx = brimir::test::vdp1nx;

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

// ---------------------------------------------------------------------------------------------------------------------
// The CPU reference's rule (vdp1_nx_reference.hpp, "Exact corners")

namespace {

// The N x spans of the scenario's draws
std::vector<nx::NxSpan> Spans(const Scenario &s, uint32 n, nx::CommandCounts *counts = nullptr) {
    std::vector<nx::NxSpan> out;
    for (const gpu::Vdp1OpList &ops : {LastOps(s)}) {
        nx::Options o;
        o.scale = n;
        nx::NxFbram surface(n);
        const auto native = std::make_unique<ref::Fbram>();
        nx::ReferenceNx r{*native, surface, o};
        r.SetBatchObserver([&](const nx::BatchObservation &b) {
            out.insert(out.end(), b.nxSpans.begin(), b.nxSpans.end());
        });
        r.Replay(ops);
        if (counts != nullptr) {
            *counts = r.GetStats().commands;
        }
    }
    return out;
}

using Pair = std::array<sint32, 2>;
Pair Xy(CoordS32 c) {
    return {c.x(), c.y()};
}

bool SameSpans(const std::vector<nx::NxSpan> &a, const std::vector<nx::NxSpan> &b) {
    if (a.size() != b.size()) {
        return false;
    }
    return std::equal(a.begin(), a.end(), b.begin(), [](const nx::NxSpan &x, const nx::NxSpan &y) {
        return x.kind == y.kind && x.antiAlias == y.antiAlias && x.cmdIndex == y.cmdIndex && Xy(x.a) == Xy(y.a) &&
               Xy(x.b) == Xy(y.b) && x.subRow == y.subRow && x.texV == y.texV && x.gouraudL.u16 == y.gouraudL.u16 &&
               x.gouraudR.u16 == y.gouraudR.u16 && x.slots == y.slots;
    });
}

// floor(n * f / 4096), by counting
sint32 Part(uint32 n, sint32 f) {
    sint32 k = -64;
    while ((k + 1) * 4096 <= static_cast<sint32>(n) * f) {
        ++k;
    }
    return k;
}

Scenario OnePolygon(std::array<CoordS32, 4> v, const Fractions &f, uint16 tvmr = 0, uint16 fbcr = 0) {
    Scenario s;
    s.tvmr = tvmr;
    s.fbcr = fbcr;
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, v[0], v[1], v[2], v[3]);
    s.Fractions(f);
    s.Op0(Op::Kind::EndFrame);
    return s;
}

} // namespace

TEST_CASE("VDP1 exact corners: where the reference puts them", "[vdp1][nx][exactcorners]") {
    for (const uint32 n : {2u, 3u, 4u}) {
        CAPTURE(n);
        const sint32 sn = static_cast<sint32>(n), c = (sn - 1) / 2;
        // 0.25, 0.5, 0.75, -0.25, one that isn't known, 1.5 and two whole ones
        const Scenario s = OnePolygon({{{10, 20}, {60, 24}, {64, 50}, {8, 48}}},
                                      {1024, 2048, 3072, -1024, kUnknown, 6144, 0, 0});
        nx::CommandCounts counts;
        const auto spans = Spans(s, n, &counts);
        CHECK(counts.counts[nx::CommandCounts::ExactQuad] == 1);
        REQUIRE(!spans.empty());
        CHECK(Xy(spans.front().a) == Pair{sn * 10 + Part(n, 1024) + c, sn * 20 + Part(n, 2048) + c});
        CHECK(Xy(spans.front().b) == Pair{sn * 60 + Part(n, 3072) + c, sn * 24 + Part(n, -1024) + c});
        CHECK(Xy(spans.back().a) == Pair{sn * 8 + c, sn * 48 + c});
        CHECK(Xy(spans.back().b) == Pair{sn * 64 + c, sn * 50 + Part(n, 6144) + c});
    }
    // Lines drawn twice as high (double interlace, both fields): Y fractions count twice
    Scenario s = OnePolygon({{{10, 20}, {60, 24}, {64, 50}, {8, 48}}}, {1024, 1024, 0, 0, 0, 0, 0, 0});
    s.tvmd = 0x80C0;
    s.deinterlace = true;
    const gpu::Vdp1OpList ops = LastOps(s);
    REQUIRE(ops.commands.size() == 1);
    REQUIRE(gpu::Vdp1RasDoubleV(ops.commands[0].rasterFlags) == 1);
    const auto spans = Spans(s, 4);
    REQUIRE(!spans.empty());
    CHECK(Xy(spans.front().a) == Pair{4 * 10 + 1 + 1, 4 * static_cast<sint32>(ops.commands[0].vertex[1]) + 2 + 1});
}

TEST_CASE("VDP1 exact corners: commands that stay as they are", "[vdp1][nx][exactcorners]") {
    for (const uint32 n : {2u, 3u, 4u}) {
        CAPTURE(n);
        // Without a fraction that is known and not 0: a quad, a rectangle, a thin shape, a row of 1:1 distorted sprites
        Scenario s;
        const uint16 tex = s.AddTexture(RGBTexture(8, 8, 3));
        s.Op0(Op::Kind::BeginFrame);
        s.Polygon(0x00C0, 0x801F, {10, 20}, {60, 24}, {64, 50}, {8, 48});
        s.Polygon(0x00C0, 0x801F, {100, 20}, {120, 20}, {120, 50}, {100, 50});
        s.Polygon(0x00C0, 0x801F, {130, 20}, {130, 60}, {130, 60}, {130, 20});
        for (sint32 k = 0; k < 6; ++k) {
            s.Distorted(0, 0x00E8, 0, tex, 0x0108, {20 + 8 * k, 80}, {27 + 8 * k, 80}, {27 + 8 * k, 87},
                        {20 + 8 * k, 87});
        }
        s.Op0(Op::Kind::EndFrame);
        const auto plain = Spans(s, n);
        for (const Fractions &f : {Fractions{}, Fractions{0, kUnknown, 0, 0, kUnknown, 0, 0, 0}}) {
            Scenario known = s;
            for (uint32 k = 0; k < 9; ++k) {
                known.fractions[k * 0x20] = f;
            }
            CHECK(LastOps(known).fractions.size() == 9);
            CHECK(SameSpans(Spans(known, n), plain));
        }
        // Commands other than distorted sprites and polygons have none; a command that wraps stays replicated
        Scenario wrap = OnePolygon({{{-1000, 20}, {1000, 24}, {1000, 50}, {-1000, 48}}},
                                   {1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024});
        nx::CommandCounts counts;
        const auto spans = Spans(wrap, n, &counts);
        CHECK(counts.counts[nx::CommandCounts::ReplicateWrap] == 1);
        wrap.fractions.clear();
        CHECK(SameSpans(spans, Spans(wrap, n)));
    }
}

TEST_CASE("VDP1 exact corners: rectangles and thin shapes", "[vdp1][nx][exactcorners]") {
    for (const uint32 n : {2u, 3u, 4u}) {
        CAPTURE(n);
        const sint32 sn = static_cast<sint32>(n);
        nx::CommandCounts counts;
        // A rectangle's corners may leave it
        const auto rect = Spans(OnePolygon({{{100, 20}, {120, 20}, {120, 50}, {100, 50}}}, {0, 0, 0, 2048, 0, 0, 0, 0}),
                                n, &counts);
        CHECK(counts.counts[nx::CommandCounts::ExactQuad] == 1);
        REQUIRE(!rect.empty());
        CHECK(Xy(rect.front().b) == Pair{sn * 120 + (sn - 1) / 2, sn * 20 + sn / 2 + (sn - 1) / 2});

        // One that is still a rectangle covers its last row and column whole, so that strips one after the other, as 2D
        // games draw them, have no gap between them; in all four orders of corners
        for (const bool right : {false, true}) {
            for (const bool down : {false, true}) {
                CAPTURE(right, down);
                const sint32 l = right ? 100 : 107, r = right ? 107 : 100;
                sint32 next = 0;
                for (const sint32 top : {20, 28}) {
                    const sint32 a = down ? top : top + 7, d = down ? top + 7 : top;
                    const auto strip = Spans(OnePolygon({{{l, a}, {r, a}, {r, d}, {l, d}}},
                                                        {2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048}),
                                             n, &counts);
                    CHECK(counts.counts[nx::CommandCounts::ExactQuad] == 1);
                    REQUIRE(strip.size() == 8 * n);
                    const sint32 first = sn * top + sn / 2;
                    CHECK((top == 20 || first == next));
                    for (sint32 k = 0; k < 8 * sn; ++k) {
                        const nx::NxSpan &span = strip[static_cast<size_t>(down ? k : 8 * sn - 1 - k)];
                        const sint32 x = sn * 100 + sn / 2, end = x + 8 * sn - 1;
                        CHECK(Xy(span.a) == Pair{right ? x : end, first + k});
                        CHECK(Xy(span.b) == Pair{right ? end : x, first + k});
                    }
                    next = first + 8 * sn;
                }
            }
        }

        // A post or bar that moved by a fraction is N sub-pixels wide, as one that didn't, in either order of corners
        // (the second is a rectangle too)
        const auto covered = [&](const std::vector<nx::NxSpan> &spans, bool post) {
            std::vector<sint32> out;
            for (const nx::NxSpan &span : spans) {
                const auto [from, to] = post ? std::minmax({span.a.x(), span.b.x()})
                                             : std::minmax({span.a.y(), span.b.y()});
                for (sint32 k = from; k <= to; ++k) {
                    out.push_back(k);
                }
            }
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return out;
        };
        for (const bool rectangle : {false, true}) {
            CAPTURE(rectangle);
            std::vector<sint32> columns, rows;
            for (sint32 i = 0; i < sn; ++i) {
                columns.push_back(sn * 130 + sn / 2 + i);
                rows.push_back(sn * 20 + sn / 2 + i);
            }
            const std::array<CoordS32, 4> post =
                rectangle ? std::array<CoordS32, 4>{{{130, 20}, {130, 20}, {130, 60}, {130, 60}}}
                          : std::array<CoordS32, 4>{{{130, 20}, {130, 60}, {130, 60}, {130, 20}}};
            CHECK(covered(Spans(OnePolygon(post, {2048, 0, 2048, 0, 2048, 0, 2048, 0}), n, &counts), true) == columns);
            CHECK(counts.counts[rectangle ? nx::CommandCounts::ExactQuad : nx::CommandCounts::ExactThin] == 1);
            const std::array<CoordS32, 4> bar =
                rectangle ? std::array<CoordS32, 4>{{{100, 20}, {140, 20}, {140, 20}, {100, 20}}}
                          : std::array<CoordS32, 4>{{{100, 20}, {100, 20}, {140, 20}, {140, 20}}};
            CHECK(covered(Spans(OnePolygon(bar, {0, 2048, 0, 2048, 0, 2048, 0, 2048}), n, &counts), false) == rows);
            CHECK(counts.counts[rectangle ? nx::CommandCounts::ExactQuad : nx::CommandCounts::ExactThin] == 1);
        }

        // A single pixel moves as a whole, and stays where it is when its corners went different ways
        const auto dot = Spans(OnePolygon({{{130, 20}, {130, 20}, {130, 20}, {130, 20}}},
                                          {2048, 0, 2048, 0, 2048, 0, 2048, 0}),
                               n, &counts);
        REQUIRE(dot.size() == n);
        CHECK(Xy(dot.front().a) == Pair{sn * 130 + sn / 2, sn * 20});
        CHECK(Xy(dot.back().b) == Pair{sn * 131 + sn / 2 - 1, sn * 21 - 1});
        const Fractions some{0, 0, 2048, 0, 2048, 2048, 2048, 0};
        CHECK(SameSpans(Spans(OnePolygon({{{130, 20}, {130, 20}, {130, 20}, {130, 20}}}, some), n, &counts),
                        Spans(OnePolygon({{{130, 20}, {130, 20}, {130, 20}, {130, 20}}}, {}), n)));
        CHECK(counts.counts[nx::CommandCounts::Rect] == 1);

        // One whose sides are apart is a quad
        (void)Spans(OnePolygon({{{130, 20}, {130, 20}, {130, 60}, {130, 60}}}, {0, 0, 4000, 0, 4000, 0, 0, 0}), n,
                    &counts);
        CHECK(counts.counts[nx::CommandCounts::ExactQuad] == 1);
    }
}

TEST_CASE("VDP1 exact corners: rectangles in two fields", "[vdp1][nx][exactcorners]") {
    // Each VDP1 line is two lines of the surface, both of which a rectangle covers
    const auto scene = [](std::array<CoordS32, 4> v, const Fractions &f) {
        Scenario s = OnePolygon(v, f);
        s.tvmd = 0x80C0;
        s.deinterlace = true;
        REQUIRE(gpu::Vdp1RasDoubleV(LastOps(s).commands.at(0).rasterFlags) == 1);
        return s;
    };
    for (const uint32 n : {2u, 3u, 4u}) {
        CAPTURE(n);
        const sint32 sn = static_cast<sint32>(n);
        for (const sint32 height : {1, 8}) {
            for (const bool down : {false, true}) {
                CAPTURE(height, down);
                // 0.4 lines higher at the top, 0.4 lower at the bottom
                const sint32 top = 20, bottom = 20 + height - 1;
                const sint32 a = down ? top : bottom, d = down ? bottom : top;
                const sint16 fa = down ? -1638 : 1638, fd = down ? 1638 : -1638;
                const auto spans =
                    Spans(scene({{{100, a}, {140, a}, {140, d}, {100, d}}}, {0, fa, 0, fa, 0, fd, 0, fd}), n);
                REQUIRE(!spans.empty());
                const sint32 first = sn * 2 * top + Part(n, 2 * -1638);
                const sint32 last = sn * 2 * bottom + Part(n, 2 * 1638) + 2 * sn - 1;
                CHECK(spans.size() == static_cast<size_t>(last - first + 1));
                CHECK(Xy(spans.front().a) == Pair{sn * 100, down ? first : last});
                CHECK(Xy(spans.back().b) == Pair{sn * 141 - 1, down ? last : first});
            }
        }
        const std::array<CoordS32, 4> pixel{{{130, 20}, {130, 20}, {130, 20}, {130, 20}}};
        CHECK(SameSpans(Spans(scene(pixel, {0, 0, 2048, 0, 2048, 2048, 2048, 0}), n), Spans(scene(pixel, {}), n)));

        // A rectangle that isn't one any more is as high as any other quad
        const auto quad = Spans(scene({{{100, 20}, {140, 20}, {140, 50}, {100, 50}}}, {0, 0, 0, 2048, 0, 0, 0, 0}), n);
        REQUIRE(!quad.empty());
        CHECK(Xy(quad.back().a) == Pair{sn * 100 + (sn - 1) / 2, sn * 100 + (sn - 1) / 2});
    }
}

TEST_CASE("VDP1 exact corners: the size limits, and a command split over batches", "[vdp1][nx][exactcorners]") {
    constexpr sint16 kMax = 28671; // just under 7 pixels
    for (const uint32 n : {2u, 3u, 4u}) {
        CAPTURE(n);
        const sint32 sn = static_cast<sint32>(n);
        nx::CommandCounts counts;
        // The longest native line that isn't replicated, 1364 pixels, made longer at both ends
        const auto spans = Spans(OnePolygon({{{-682, 20}, {682, 22}, {682, 50}, {-682, 48}}},
                                            {static_cast<sint16>(-kMax), 0, kMax, 0, kMax, kMax, 0, 0}),
                                 n, &counts);
        CHECK(counts.counts[nx::CommandCounts::ExactQuad] == 1);
        REQUIRE(!spans.empty());
        for (const nx::NxSpan &span : spans) {
            CHECK(span.a.x() >= sn * -690);
            CHECK(span.b.x() <= sn * 690 + sn);
            CHECK(span.a.y() >= sn * 19);
            CHECK(span.b.y() <= sn * 58);
            CHECK(span.slots <= 2 * sn * (320 + 8)); // clipped to the screen
        }

        Scenario s = OnePolygon({{{10, 20}, {60, 24}, {64, 50}, {8, 48}}}, {1024, 2048, 3072, -1024, 0, 0, 0, 0});
        const auto whole = Spans(s, n);
        s.limits.spans = 4;
        REQUIRE(LastOps(s).batches.size() > 4);
        CHECK(SameSpans(Spans(s, n, &counts), whole));
        CHECK(counts.counts[nx::CommandCounts::ExactQuad] == 1);
        CHECK(counts.counts[nx::CommandCounts::Continuation] > 3);
    }
}
