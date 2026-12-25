// VDP1 crack fill: the rule (vdp1_nx_reference.hpp, NxCover and CrackFill, the specification both GPU back halves are
// checked against) on hand-made pictures and scenarios, and the front half's CrackFill ops.
#include "catch_amalgamated.hpp"

#include "vdp1_nx_reference.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/vdp1/vdp1_op_dump.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace brimir::test::vdp1scene;
namespace nx = brimir::test::vdp1nx;

// A picture given as rows of sub-pixels: '.' uncovered, a letter the command that covers it ('a' is id 2) in its own
// colour. Drawn at `line`, `x` (game pixels) of framebuffer 0.
struct Picture {
    uint32 n;
    bool pixel8;
    bool fields; // deinterlaced double density: odd lines in the alternate field
    uint32 fbSizeH = 512;
    std::unique_ptr<nx::NxFbram> surface;
    nx::NxCover cover;

    Picture(uint32 scale, bool p8 = false, bool f = false)
        : n(scale)
        , pixel8(p8)
        , fields(f)
        , surface(std::make_unique<nx::NxFbram>(scale))
        , cover(scale) {
        cover.fb[0].assign(cover.fb[0].size(), 0);
    }

    static uint16 Colour(char c, bool p8) {
        return p8 ? static_cast<uint16>(c) : static_cast<uint16>(0x8000 | (c * 37));
    }
    struct At {
        uint32 slice, word, byte, sub;
        size_t entry;
    };
    At Of(uint32 X, uint32 Y) const {
        uint32 y = Y / n;
        const bool alt = fields && (y & 1) != 0;
        y = fields ? y >> 1 : y;
        const uint32 byte = pixel8 ? y * fbSizeH + X / n : (y * fbSizeH + X / n) * 2;
        const uint32 sub = (Y % n) * n + X % n;
        return {alt ? gpu::Vdp1AltSlice(0) : gpu::Vdp1MainSlice(0), byte >> 1, byte & 1, sub,
                gpu::Vdp1NxCoverIndex(alt, byte, sub, n)};
    }
    void Set(uint32 X, uint32 Y, char c) {
        const At a = Of(X, Y);
        uint16 &w = surface->slices[a.slice][size_t{a.word} * n * n + a.sub];
        const uint16 v = c == '.' ? 0 : Colour(c, pixel8);
        w = !pixel8 ? v : a.byte ? static_cast<uint16>((w & 0xFF00) | v) : static_cast<uint16>((w & 0xFF) | (v << 8));
        cover.fb[0][a.entry] = c == '.' ? 0 : static_cast<uint32>(c - 'a' + 2) << 2;
    }
    char Get(uint32 X, uint32 Y) const {
        const At a = Of(X, Y);
        const uint16 w = surface->slices[a.slice][size_t{a.word} * n * n + a.sub];
        const uint16 v = !pixel8 ? w : a.byte ? w & 0xFF : w >> 8;
        for (char c = 'a'; c <= 'z'; ++c) {
            if (v == Colour(c, pixel8)) {
                return c;
            }
        }
        return v == 0 ? '.' : '?';
    }
    void Draw(uint32 X, uint32 Y, const std::vector<std::string> &rows) {
        for (uint32 r = 0; r < rows.size(); ++r) {
            for (uint32 c = 0; c < rows[r].size(); ++c) {
                Set(X + c, Y + r, rows[r][c]);
            }
        }
    }
    std::vector<std::string> Read(uint32 X, uint32 Y, uint32 w, uint32 h) const {
        std::vector<std::string> rows(h, std::string(w, ' '));
        for (uint32 r = 0; r < h; ++r) {
            for (uint32 c = 0; c < w; ++c) {
                rows[r][c] = Get(X + c, Y + r);
            }
        }
        return rows;
    }
    void Fill(uint32 width = 0, uint32 lines = 0) { // 0: all of the framebuffer
        const uint32 flags =
            gpu::Vdp1MakeRasterFlags(pixel8, fbSizeH, false, false, false, fields, fields, false, 0);
        nx::CrackFill({0, flags, width != 0 ? width : fbSizeH, lines != 0 ? lines : gpu::Vdp1CrackFillLines(flags)},
                      *surface, cover);
    }
    // `rows` drawn, filled and read back; as columns with `down`
    std::vector<std::string> Filled(std::vector<std::string> rows, bool down = false, uint32 X = 40, uint32 Y = 24) {
        if (down) {
            rows = Turned(rows);
        }
        Draw(X, Y, rows);
        Fill();
        auto got = Read(X, Y, static_cast<uint32>(rows[0].size()), static_cast<uint32>(rows.size()));
        return down ? Turned(got) : got;
    }
    static std::vector<std::string> Turned(const std::vector<std::string> &rows) {
        std::vector<std::string> out(rows[0].size(), std::string(rows.size(), ' '));
        for (size_t r = 0; r < rows.size(); ++r) {
            for (size_t c = 0; c < rows[r].size(); ++c) {
                out[c][r] = rows[r][c];
            }
        }
        return out;
    }
};

using Rows = std::vector<std::string>;

// A scenario's op lists with the front half's crack fill on, through ReferenceNx with a cover map
struct CoverRun {
    std::unique_ptr<ref::Fbram> native = std::make_unique<ref::Fbram>();
    std::unique_ptr<nx::NxFbram> surface;
    std::unique_ptr<nx::NxCover> cover;
    std::vector<gpu::Vdp1OpList> lists;
};
CoverRun RunCover(const Scenario &s, uint32 n, bool clearFirst = true) {
    CoverRun run;
    RunReference(s, {}, 0, [&](const gpu::Vdp1OpList &ops) { run.lists.push_back(ops); });
    FillMain(s, run.native->main);
    run.surface = std::make_unique<nx::NxFbram>(n);
    run.surface->ReplicateFrom(*run.native);
    run.cover = std::make_unique<nx::NxCover>(n);
    if (clearFirst) {
        for (auto &fb : run.cover->fb) {
            fb.assign(fb.size(), 0);
        }
    }
    nx::Options o;
    o.scale = n;
    nx::ReferenceNx r{*run.native, *run.surface, o};
    r.SetCover(run.cover.get());
    for (const auto &l : run.lists) {
        r.Replay(l);
    }
    return run;
}
// The entry of sub-pixel (X, Y) of framebuffer fb, 16 bpp, 512 wide
uint32 Entry(const CoverRun &r, uint32 fb, uint32 X, uint32 Y) {
    const uint32 n = r.cover->scale;
    return r.cover->fb[fb][gpu::Vdp1NxCoverIndex(false, (Y / n * 512 + X / n) * 2, (Y % n) * n + X % n, n)];
}

} // namespace

TEST_CASE("VDP1 crack fill: an uncovered run under one game pixel between two commands takes the nearer end's colour",
          "[vdp1][nx][crackfill]") {
    const bool pixel8 = GENERATE(false, true);
    const bool down = GENERATE(false, true);
    const bool fields = GENERATE(false, true);
    CAPTURE(pixel8, down, fields);
    CHECK(Picture(2, pixel8, fields).Filled({"aa.bb"}, down) == Rows{"aaabb"}); // a tie goes to the end before
    CHECK(Picture(3, pixel8, fields).Filled({"aa.bb"}, down) == Rows{"aaabb"});
    CHECK(Picture(3, pixel8, fields).Filled({"aa..bb"}, down) == Rows{"aaabbb"});
    CHECK(Picture(4, pixel8, fields).Filled({"aa...bb"}, down) == Rows{"aaaabbb"});
    CHECK(Picture(4, pixel8, fields).Filled({"b..a"}, down) == Rows{"bbaa"}); // the order drawn does not matter
}

TEST_CASE("VDP1 crack fill: a gap of a game pixel, or inside one command, stays open", "[vdp1][nx][crackfill]") {
    const bool down = GENERATE(false, true);
    for (uint32 n = 2; n <= 4; ++n) {
        CAPTURE(n, down);
        const std::string gap(n, '.');
        CHECK(Picture(n).Filled({"aa" + gap + "bb"}, down) == Rows{"aa" + gap + "bb"});
        CHECK(Picture(n).Filled({"aa.aa"}, down) == Rows{"aa.aa"});
        CHECK(Picture(n).Filled({"aa" + gap}, down) == Rows{"aa" + gap}); // nothing on the other side
    }
    // At the picture's edges there is no other side
    Picture edge(4);
    CHECK(edge.Filled({"..bb"}, false, 0, 0) == Rows{"..bb"});
    CHECK(edge.Filled({"aa.."}, false, 512 * 4 - 4, 8) == Rows{"aa.."});
    CHECK(Picture(4).Filled({"aa.."}, true, 8, 256 * 4 - 4) == Rows{"aa.."});
    CHECK(Picture(4, false, true).Filled({"aa.."}, true, 8, 512 * 4 - 4) == Rows{"aa.."});
}

TEST_CASE("VDP1 crack fill: across first, then down over what across filled", "[vdp1][nx][crackfill]") {
    // The first row is filled across (a's side); the row below it, open across, then lies between that and c
    CHECK(Picture(4).Filled({"a.b", "a..", "ccc"}) == Rows{"aab", "aab", "ccc"});
}

TEST_CASE("VDP1 crack fill: without an erase the next fill judges filled pixels again", "[vdp1][nx][crackfill]") {
    Picture p(4);
    CHECK(p.Filled({"aa..bb"}) == Rows{"aaabbb"});
    p.Fill();
    CHECK(p.Read(40, 24, 6, 1) == Rows{"aaabbb"});
    // A new shape next to a filled pixel: the run is the two pixels it was, not one
    p.Set(44, 24, 'c');
    p.Set(45, 24, 'c');
    p.Fill();
    CHECK(p.Read(40, 24, 6, 1) == Rows{"aaaccc"});
    // The same command on both sides now: no longer a crack, and no longer covered
    p.Set(40, 24, 'c');
    p.Set(41, 24, 'c');
    p.Fill();
    CHECK(p.cover.fb[0][p.Of(42, 24).entry] == 0);
    CHECK(p.cover.fb[0][p.Of(43, 24).entry] == 0);
}

TEST_CASE("VDP1 crack fill: an entry of a 16 bpp pixel's odd byte counts as covered", "[vdp1][nx][crackfill]") {
    Picture p(4);
    p.Draw(40, 24, {"aa.bb"});
    p.cover.fb[0][p.Of(42, 24).entry + 16] = gpu::kCoverReservedId << 2; // the odd byte's entry, 4 * 4 further
    p.Fill();
    CHECK(p.Read(40, 24, 5, 1) == Rows{"aa.bb"});
    // ... also where the fill had coloured the pixel before the CPU wrote its odd byte
    p.cover.fb[0][p.Of(42, 24).entry] = (2u << 2) | gpu::kCoverAcross;
    p.Fill();
    CHECK(p.Read(40, 24, 5, 1) == Rows{"aa.bb"});
}

TEST_CASE("VDP1 crack fill: what a command covers", "[vdp1][nx][crackfill]") {
    const uint32 n = GENERATE(2u, 3u, 4u);
    CAPTURE(n);
    Scenario s;
    std::vector<uint8> texels(8 * 2 * 8, 0x80); // 8 x 8, colour mode 5, opaque
    for (uint32 y = 0; y < 8; ++y) {
        texels[(y * 8 + 3) * 2] = 0; // column 3 transparent
        texels[(y * 8 + 3) * 2 + 1] = 0;
    }
    const uint16 tex = s.AddTexture(texels);
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, {10, 10}, {19, 10}, {19, 19}, {10, 19}); // id 2
    s.AddCommand({0, 0, 0x00A8, 0, tex, 0x0108, U(30), U(10), 0, 0, 0, 0, 0, 0, 0, 0}); // id 3: normal sprite
    s.Distorted(0, 0x00A8, 0, tex, 0x0108, {50, 10}, {57, 11}, {57, 18}, {50, 17});     // id 4
    s.Polygon(0x01C0, 0x83E0, {70, 10}, {79, 10}, {79, 19}, {70, 19}); // id 5: mesh
    s.Polygon(0x80C0, 0x83E0, {90, 10}, {99, 10}, {99, 19}, {90, 19}); // id 6: MSB on
    s.Op0(Op::Kind::EndFrame);
    const CoverRun r = RunCover(s, n);
    const auto all = [&](uint32 x, uint32 y, uint32 id) {
        for (uint32 j = 0; j < n; ++j) {
            for (uint32 i = 0; i < n; ++i) {
                if (Entry(r, 0, x * n + i, y * n + j) != id << 2) {
                    return false;
                }
            }
        }
        return true;
    };
    CHECK(all(12, 12, 2));
    CHECK(all(32, 12, 3));
    CHECK(all(33, 12, 3)); // the transparent column is covered
    CHECK(all(54, 14, 4));
    CHECK(all(53, 14, 4)); // ... a distorted sprite's too
    CHECK(all(73, 12, 5));
    CHECK(all(74, 12, 5)); // both squares of the mesh
    CHECK(all(93, 12, 6));
    CHECK(all(25, 12, 0));
    // Outside the system clip nothing is covered
    Scenario clipped = s;
    clipped.clip.sysClipH = 15;
    CHECK(Entry(RunCover(clipped, n), 0, 16 * n, 12 * n) == 0);
}

TEST_CASE("VDP1 crack fill: a shape too large for the N x paths covers its holes too", "[vdp1][nx][crackfill]") {
    const uint32 n = GENERATE(2u, 3u, 4u);
    CAPTURE(n);
    Scenario s;
    std::vector<uint8> texels(8 * 2 * 8, 0x80);
    for (uint32 y = 0; y < 8; ++y) {
        texels[(y * 8 + 3) * 2] = 0; // column 3 transparent: x -175 to 100 below
        texels[(y * 8 + 3) * 2 + 1] = 0;
    }
    const uint16 tex = s.AddTexture(texels);
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x01C0, 0x83E0, {-1000, 20}, {1200, 22}, {1200, 60}, {-1000, 58});                // id 2: mesh
    s.Distorted(0, 0x00A8, 0, tex, 0x0108, {-1000, 100}, {1200, 102}, {1200, 140}, {-1000, 138}); // id 3
    s.Op0(Op::Kind::EndFrame);
    const CoverRun r = RunCover(s, n);
    for (const auto &[x, y, id] : {std::array<uint32, 3>{100, 40, 2}, {101, 40, 2}, {50, 120, 3}, {150, 120, 3}}) {
        CAPTURE(x, y);
        for (uint32 sub = 0; sub < n * n; ++sub) {
            CHECK(Entry(r, 0, x * n + sub % n, y * n + sub / n) == id << 2);
        }
    }
}

TEST_CASE("VDP1 crack fill: transparent meshes neither cover nor fill", "[vdp1][nx][crackfill]") {
    Scenario s;
    s.transparentMeshes = true;
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x01C0, 0x83E0, {70, 10}, {79, 10}, {79, 19}, {70, 19});
    s.Op0(Op::Kind::EndFrame);
    CHECK(Entry(RunCover(s, 2), 0, 73 * 2, 12 * 2) == 0);
}

TEST_CASE("VDP1 crack fill: erases uncover, CPU writes and new maps are covered by nobody's shape",
          "[vdp1][nx][crackfill]") {
    const uint32 n = 2, sub = n * n;
    nx::NxCover cover(n);
    REQUIRE(cover.fb[0].size() == size_t{2} * 0x40000 * sub);
    CHECK(cover.fb[1].back() == gpu::kCoverReservedId << 2);
    const auto at = [&](uint32 fb, bool alt, uint32 word, uint32 odd) {
        return cover.fb[fb][gpu::Vdp1NxCoverIndex(alt, word * 2 + odd, sub - 1, n)];
    };
    gpu::Vdp1ErasePushConstants e{4, 8, 1, 2, 0x1234, 9, 6, gpu::Vdp1MakeEraseFlags(1, true, false)};
    nx::Erase(e, cover);
    for (const uint32 word : {512u + 4, 512u + 7, 1024u + 5}) {
        CHECK(at(1, false, word, 0) == 0);
        CHECK(at(1, false, word, 1) == 0);
        CHECK(at(1, true, word, 0) == 0);
    }
    CHECK(at(1, false, 512 + 3, 1) != 0);
    CHECK(at(1, false, 512 + 8, 0) != 0);
    CHECK(at(1, false, 1024 + 6, 0) != 0); // past the write limit
    CHECK(at(0, false, 512 + 4, 0) != 0);  // the other framebuffer

    for (auto &fb : cover.fb) {
        fb.assign(fb.size(), 0);
    }
    cover.fb[0][gpu::Vdp1NxCoverIndex(false, 200, 0, n)] = (9u << 2) | gpu::kCoverAcross; // filled before
    const std::vector<gpu::Vdp1FbWrite> writes{{gpu::Vdp1MakeFbWriteAddress(100, 0, false), 0x1200, 0xFF00, 0},
                                               {gpu::Vdp1MakeFbWriteAddress(101, 0, true), 0x0034, 0x00FF, 0},
                                               {gpu::Vdp1MakeFbWriteAddress(102, 1, false), 0x5678, 0xFFFF, 0}};
    nx::ApplyFbWrites(writes, cover);
    const uint32 reserved = gpu::kCoverReservedId << 2;
    CHECK(cover.fb[0][gpu::Vdp1NxCoverIndex(false, 200, 0, n)] == reserved);
    CHECK(at(0, false, 100, 0) == reserved);
    CHECK(at(0, false, 100, 1) == 0);
    CHECK(at(0, false, 101, 0) == 0);
    CHECK(at(0, false, 101, 1) == reserved);
    CHECK(at(0, true, 101, 1) == reserved);
    CHECK(at(1, false, 102, 0) == reserved);
    CHECK(at(1, false, 102, 1) == reserved);
    CHECK(at(1, true, 102, 0) == 0);
}

TEST_CASE("VDP1 crack fill: 1:1 sprites a game pixel apart keep their space; a map switched on midway fills nothing",
          "[vdp1][nx][crackfill]") {
    for (const uint32 n : {2u, 3u, 4u}) {
        CAPTURE(n);
        Scenario s;
        const uint16 tex = s.AddTexture(RGBTexture(8, 8, 3));
        s.Op0(Op::Kind::BeginFrame);
        for (sint32 k = 0; k < 4; ++k) {
            s.AddCommand({0, 0, 0x00E8, 0, tex, 0x0108, U(20 + 9 * k), U(10), 0, 0, 0, 0, 0, 0, 0, 0});
            s.AddCommand({0, 0, 0x00E8, 0, tex, 0x0108, U(20 + 9 * k), U(19), 0, 0, 0, 0, 0, 0, 0, 0});
        }
        s.Op0(Op::Kind::EndFrame);
        Scenario swapped = s;
        swapped.crackFill = true;
        swapped.Op0(Op::Kind::Swap);
        const CoverRun plain = RunCover(s, n), filled = RunCover(swapped, n);
        REQUIRE(filled.lists.back().crackFills.size() == 1);
        CHECK(nx::CompareNx(*plain.surface, *filled.surface) == "");
    }
    // Two polygons with a crack (4x: the edge between them slopes), on an erased map and on a new one
    Scenario s;
    s.crackFill = true;
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, {10, 10}, {200, 10}, {200, 40}, {10, 21});
    s.Polygon(0x00C0, 0x83E0, {10, 22}, {200, 41}, {200, 80}, {10, 80});
    s.Op0(Op::Kind::EndFrame);
    Scenario open = s;
    open.crackFill = false;
    s.Op0(Op::Kind::Swap);
    const CoverRun drawn = RunCover(open, 4), filled = RunCover(s, 4), fresh = RunCover(s, 4, false);
    CHECK(nx::CompareNx(*drawn.surface, *filled.surface) != "");
    CHECK(nx::CompareNx(*drawn.surface, *fresh.surface) == "");
    CHECK(CompareFbram(*drawn.native, *filled.native).empty()); // the native framebuffer never changes
}

TEST_CASE("VDP1 crack fill: command numbers go up, one per command, and start again before they run out",
          "[vdp1][nx][crackfill]") {
    Scenario s;
    s.limits.spans = 8; // the polygons are split over several batches
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, {10, 10}, {40, 13}, {40, 40}, {10, 37});
    s.Polygon(0x00C0, 0x801F, {60, 10}, {90, 13}, {90, 40}, {60, 37});
    s.Op0(Op::Kind::EndFrame);
    const CoverRun r = RunCover(s, 2);
    REQUIRE(r.lists.back().batches.size() > 4);
    CHECK(Entry(r, 0, 20 * 2, 15 * 2) == 2u << 2);
    CHECK(Entry(r, 0, 20 * 2, 35 * 2) == 2u << 2); // the same command in a later batch
    CHECK(Entry(r, 0, 70 * 2, 35 * 2) == 3u << 2);

    gpu::Vdp1CoverIds ids;
    CHECK(ids.Next(10, false).base == 2);
    CHECK(ids.Next(5, true).base == 11); // continues: its first command is the last one's
    CHECK(ids.Next(1, false).base == 16);
    ids.SetForTesting(gpu::kCoverMaxId - 3);
    const auto last = ids.Next(4, false);
    CHECK(last.base == gpu::kCoverMaxId - 3);
    CHECK_FALSE(last.restart);
    const auto first = ids.Next(1, false);
    CHECK(first.restart);
    CHECK(first.base == gpu::kCoverFirstId);
}

TEST_CASE("VDP1 crack fill: only the part the commands could draw to is looked at", "[vdp1][nx][crackfill]") {
    Picture p(2);
    p.Draw(40, 24, {"a.b"}); // game pixels 20 and 21 of line 12
    p.Fill(20, 200);
    CHECK(p.Read(40, 24, 3, 1) == Rows{"a.b"});
    p.Fill(200, 12);
    CHECK(p.Read(40, 24, 3, 1) == Rows{"a.b"});
    p.Fill(22, 13);
    CHECK(p.Read(40, 24, 3, 1) == Rows{"aab"});
}

TEST_CASE("VDP1 crack fill: the part filled holds everything the commands covered", "[vdp1][nx][crackfill]") {
    uint32 fills = 0, smaller = 0, outside = 0;
    for (uint64 seed = 1; seed <= 200; ++seed) {
        CAPTURE(seed);
        Coverage cov;
        Scenario s = RandomScenario(seed, cov);
        s.crackFill = true;
        std::vector<gpu::Vdp1OpList> lists;
        RunReference(s, {}, 0, [&](const gpu::Vdp1OpList &ops) { lists.push_back(ops); });
        auto native = std::make_unique<ref::Fbram>();
        FillMain(s, native->main);
        nx::NxFbram surface(2);
        surface.ReplicateFrom(*native);
        nx::NxCover cover(2);
        nx::Options o;
        o.scale = 2;
        nx::ReferenceNx r{*native, surface, o};
        r.SetCover(&cover);
        for (const gpu::Vdp1OpList &l : lists) {
            gpu::Vdp1OpList part = l;
            part.ops.clear();
            for (const gpu::Vdp1Op &op : l.ops) {
                if (op.kind != gpu::Vdp1OpKind::CrackFill) {
                    part.ops.push_back(op);
                    continue;
                }
                r.Replay(part);
                part.ops.clear();
                const gpu::Vdp1CrackFill &fill = l.crackFills.at(op.index);
                const uint32 pitch = gpu::Vdp1RasFbSizeH(fill.rasterFlags);
                const uint32 lines = gpu::Vdp1CrackFillLines(fill.rasterFlags);
                REQUIRE(fill.width <= pitch);
                REQUIRE(fill.lines <= lines);
                const bool pixel8 = gpu::Vdp1RasPixel8(fill.rasterFlags);
                const bool fields = gpu::Vdp1CrackFillFields(fill.rasterFlags);
                ++fills;
                smaller += fill.width < pitch || fill.lines < lines;
                auto &map = cover.fb[fill.fb];
                for (size_t k = 0; k < map.size(); ++k) {
                    if (map[k] >> 2 >= gpu::kCoverFirstId) {
                        const uint32 byte = static_cast<uint32>(k / 4) & (gpu::kFbramSliceSize - 1);
                        const uint32 pixel = pixel8 ? byte : byte / 2;
                        const uint32 alt = k / 4 >= gpu::kFbramSliceSize ? 1 : 0;
                        const uint32 y = fields ? pixel / pitch * 2 + alt : pixel / pitch;
                        outside += pixel % pitch >= fill.width || y >= fill.lines;
                    }
                    map[k] = 0; // the next picture's marks only
                }
            }
            r.Replay(part);
        }
        CHECK(outside == 0);
    }
    CHECK(fills > 50);
    CHECK(smaller > 30);
}

TEST_CASE("VDP1 front half: crack fill ops at the swap", "[vdp1][front][crackfill]") {
    Scenario s;
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, {10, 10}, {40, 13}, {40, 40}, {10, 37});
    s.Op0(Op::Kind::EndFrame);
    s.Op0(Op::Kind::Swap);
    s.Op0(Op::Kind::Swap); // to an undrawn framebuffer
    s.Op0(Op::Kind::Swap); // nothing drawn since the last fill
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x00C0, 0x801F, {10, 10}, {40, 13}, {40, 40}, {10, 37});
    s.Op0(Op::Kind::EndFrame);
    s.Op0(Op::Kind::Swap);
    const auto lists = [](const Scenario &scenario) {
        std::vector<gpu::Vdp1OpList> out;
        RunReference(scenario, {}, 0, [&](const gpu::Vdp1OpList &ops) { out.push_back(ops); });
        return out;
    };
    const gpu::Vdp1OpList off = lists(s).back();
    CHECK(off.crackFills.empty());
    for (const gpu::Vdp1Op &op : off.ops) {
        CHECK(op.kind == gpu::Vdp1OpKind::Draw);
    }
    s.crackFill = true;
    const gpu::Vdp1OpList on = lists(s).back();
    REQUIRE(on.ops.size() == 4);
    CHECK(on.ops[0].kind == gpu::Vdp1OpKind::Draw);
    CHECK(on.ops[1].kind == gpu::Vdp1OpKind::CrackFill);
    CHECK(on.ops[2].kind == gpu::Vdp1OpKind::Draw);
    CHECK(on.ops[3].kind == gpu::Vdp1OpKind::CrackFill);
    REQUIRE(on.crackFills.size() == 2);
    CHECK(on.crackFills[0].fb == on.batches[0].drawFB);
    CHECK(on.crackFills[1].fb == on.batches[1].drawFB);
    CHECK(on.crackFills[0].fb != on.crackFills[1].fb);
    CHECK(on.crackFills[0].rasterFlags == on.commands[0].rasterFlags);
    CHECK(on.crackFills[0].width == gpu::Vdp1Lo16(on.commands[0].sysClip) + 1);
    CHECK(on.crackFills[0].lines == gpu::Vdp1Hi16(on.commands[0].sysClip) + 1);

    // ... and in an op dump
    gpu::Vdp1OpDump d;
    d.lists.push_back(on);
    d.fbramStart.assign(gpu::kFbramBufferSize, 0);
    d.fbramEnd.assign(gpu::kFbramBufferSize, 0);
    const std::string path = (std::filesystem::temp_directory_path() / "brimir_crackfill_dump.bin").string();
    std::string error;
    REQUIRE(gpu::WriteVdp1OpDump(path, d, &error));
    gpu::Vdp1OpDump back;
    REQUIRE(gpu::ReadVdp1OpDump(path, back, &error));
    std::filesystem::remove(path);
    REQUIRE(back.lists.size() == 1);
    REQUIRE(back.lists[0].crackFills.size() == 2);
    CHECK(back.lists[0].crackFills[1].rasterFlags == on.crackFills[1].rasterFlags);
    CHECK(back.lists[0].crackFills[1].width == on.crackFills[1].width);
}

TEST_CASE("VDP1 op dump: without crack fills the file keeps the format from before them", "[vdp1][crackfill]") {
    gpu::Vdp1OpDump d;
    d.fbramStart.assign(gpu::kFbramBufferSize, 1);
    d.fbramEnd.assign(gpu::kFbramBufferSize, 2);
    d.lists.resize(2);
    const std::string path = (std::filesystem::temp_directory_path() / "brimir_crackfill_dump_off.bin").string();
    const auto write = [&] {
        REQUIRE(gpu::WriteVdp1OpDump(path, d, nullptr));
        std::ifstream in(path, std::ios::binary);
        std::string magic(8, '\0');
        in.read(magic.data(), 8);
        return std::pair{magic, std::filesystem::file_size(path)};
    };
    const auto [offMagic, offSize] = write();
    CHECK(offMagic == "BRV1OPS1");
    gpu::Vdp1OpDump back;
    REQUIRE(gpu::ReadVdp1OpDump(path, back, nullptr));
    CHECK(back.lists.size() == 2);
    CHECK(back.fbramEnd == d.fbramEnd);

    d.lists[1].crackFills.push_back({1, 0, 320, 224});
    const auto [onMagic, onSize] = write();
    CHECK(onMagic == "BRV1OPS3");
    CHECK(onSize == offSize + 2 * sizeof(uint32) + sizeof(gpu::Vdp1CrackFill));
    std::filesystem::remove(path);
}
