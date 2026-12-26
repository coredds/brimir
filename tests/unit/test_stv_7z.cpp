// ST-V 7z reader: archives made by 7-Zip, damaged and unsupported archives, and which reader a file name gets.

#include "catch_amalgamated.hpp"

#include "stv_test_7z.hpp"
#include "stv_test_zip.hpp"

#include <stv/stv_7z.hpp>
#include <stv/stv_archive.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace brimir;

namespace {

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char *name) : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

using Bytes = std::vector<uint8_t>;

Bytes Pattern(size_t size, unsigned seed) {
    Bytes bytes(size);
    for (size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
    }
    return bytes;
}

const Bytes kA = Pattern(100, 1);
const Bytes kB = Pattern(300, 90);

test::TestZipEntry Entry(std::string name, Bytes data) {
    test::TestZipEntry entry;
    entry.name = std::move(name);
    entry.data = std::move(data);
    return entry;
}

} // namespace

TEST_CASE("ST-V 7z: archives made by 7-Zip read back exactly", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_read");
    const std::pair<const char *, const Bytes *> archives[] = {
        {"solid", &test::sevenzip::kSolid},
        {"one block per file", &test::sevenzip::kPerFile},
        {"stored", &test::sevenzip::kStored},
        {"BCJ2", &test::sevenzip::kBcj2},
    };
    for (const auto &[what, bytes] : archives) {
        INFO(what);
        const auto path = dir.path / "a.7z";
        test::WriteTestBytes(path, *bytes);
        stv::SevenZipReader archive(path);
        REQUIRE(archive.IsOpen());

        // By base name in any case, whatever the folder; the folder itself is no entry
        std::vector<std::string> names = archive.EntryNames();
        std::sort(names.begin(), names.end());
        CHECK(names == std::vector<std::string>{"A.BIN", "b.bin", "empty.bin"});
        CHECK(archive.HasEntry("a.bin"));
        CHECK(archive.HasEntry("B.BIN"));
        CHECK_FALSE(archive.HasEntry("Sub"));
        CHECK_FALSE(archive.HasEntry("c.bin"));
        CHECK(archive.EntryCRC("a.bin") == test::detail::Crc(kA));
        CHECK(archive.EntryCRC("b.bin") == test::detail::Crc(kB));
        CHECK(archive.EntryCRC("empty.bin") == 0u);
        CHECK_FALSE(archive.EntryCRC("c.bin").has_value());

        // In any order, more than once
        Bytes data;
        std::string error;
        for (const char *name : {"b.bin", "a.bin", "empty.bin", "a.bin", "b.bin"}) {
            INFO(name);
            REQUIRE(archive.ReadEntry(name, data, error));
            CHECK(error.empty());
            const std::string text = name;
            CHECK(data == (text == "a.bin" ? kA : text == "b.bin" ? kB : Bytes{}));
        }
        CHECK_FALSE(archive.ReadEntry("c.bin", data, error));
        CHECK(error == "not in the archive");
        CHECK(data.empty());
    }
}

TEST_CASE("ST-V 7z: encrypted and unsupported archives are refused", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_unsupported");
    const auto path = dir.path / "a.7z";
    Bytes data;
    std::string error;

    SECTION("encrypted data: the names are readable, the files are not") {
        test::WriteTestBytes(path, test::sevenzip::kEncryptedData);
        stv::SevenZipReader archive(path);
        REQUIRE(archive.IsOpen());
        CHECK(archive.HasEntry("a.bin"));
        CHECK_FALSE(archive.ReadEntry("a.bin", data, error));
        CHECK(error == "encrypted, or compressed with a method other than LZMA, LZMA2 or store");
        CHECK(data.empty());
        CHECK_FALSE(archive.ReadEntry("a.bin", data, error));
        CHECK(data.empty());
    }
    SECTION("PPMd") {
        test::WriteTestBytes(path, test::sevenzip::kPpmd);
        stv::SevenZipReader archive(path);
        REQUIRE(archive.IsOpen());
        CHECK_FALSE(archive.ReadEntry("b.bin", data, error));
        CHECK(error == "encrypted, or compressed with a method other than LZMA, LZMA2 or store");
    }
    SECTION("encrypted names") {
        test::WriteTestBytes(path, test::sevenzip::kEncryptedNames);
        stv::SevenZipReader archive(path);
        CHECK_FALSE(archive.IsOpen());
        CHECK(archive.EntryNames().empty());
        CHECK_FALSE(archive.ReadEntry("a.bin", data, error));
    }
}

TEST_CASE("ST-V 7z: a cut-off archive never opens", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_cut");
    const auto path = dir.path / "a.7z";
    for (const Bytes *whole : {&test::sevenzip::kSolid, &test::sevenzip::kPerFile}) {
        for (size_t size = 0; size < whole->size(); ++size) {
            INFO(size << " of " << whole->size());
            test::WriteTestBytes(path, Bytes(whole->begin(), whole->begin() + static_cast<std::ptrdiff_t>(size)));
            stv::SevenZipReader archive(path);
            CHECK_FALSE(archive.IsOpen());
            CHECK(archive.EntryNames().empty());
        }
    }
}

TEST_CASE("ST-V 7z: a damaged byte never gives wrong data", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_damaged");
    const auto path = dir.path / "a.7z";
    size_t refused = 0;
    for (const Bytes *whole : {&test::sevenzip::kSolid, &test::sevenzip::kPerFile, &test::sevenzip::kBcj2}) {
        for (size_t at = 0; at < whole->size(); ++at) {
            Bytes bytes = *whole;
            bytes[at] ^= 0x41;
            test::WriteTestBytes(path, bytes);
            stv::SevenZipReader archive(path);
            Bytes data;
            std::string error;
            // Both files, the second from the same block as the damaged one before it
            for (const auto &[name, right] : {std::pair{"a.bin", &kA}, std::pair{"b.bin", &kB}}) {
                const bool read = archive.ReadEntry(name, data, error);
                if (read ? data != *right : !data.empty()) {
                    FAIL("byte " << at << ": wrong data for " << name);
                }
                refused += read ? 0 : 1;
            }
        }
    }
    CHECK(refused > 0);
}

TEST_CASE("ST-V 7z: a header with wrong values and a right checksum does no harm", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_header");
    const auto path = dir.path / "a.7z";
    const Bytes whole = test::BuildTest7z({Entry("a.bin", kA), Entry("b.bin", kB)});
    uint64_t packedSize = 0;
    for (int i = 0; i < 8; ++i) packedSize |= static_cast<uint64_t>(whole[12 + static_cast<size_t>(i)]) << (8 * i);
    const auto packedEnd = whole.begin() + 32 + static_cast<std::ptrdiff_t>(packedSize);
    const Bytes packed(whole.begin() + 32, packedEnd);
    const Bytes header(packedEnd, whole.end());
    REQUIRE(test::WrapTest7z(packed, header) == whole);

    for (size_t at = 0; at < header.size(); ++at) {
        for (const int value : {0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF}) {
            Bytes changed = header;
            changed[at] = static_cast<uint8_t>(value);
            test::WriteTestBytes(path, test::WrapTest7z(packed, changed));
            stv::SevenZipReader archive(path);
            Bytes data;
            std::string error;
            for (const std::string &name : archive.EntryNames()) {
                const bool read = archive.ReadEntry(name, data, error);
                if (read && archive.EntryCRC(name) != test::detail::Crc(data)) {
                    FAIL("byte " << at << " = " << value << ": wrong data for " << name);
                }
            }
        }
    }
    SUCCEED();
}

TEST_CASE("ST-V 7z: a block above 256 MiB is refused before it is unpacked", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_large");
    const auto path = dir.path / "a.7z";
    test::Test7zOptions options;
    options.claimedBlockSize = uint64_t{1} << 40;
    test::WriteTest7z(path, {Entry("a.bin", kA), Entry("b.bin", kB)}, options);
    stv::SevenZipReader archive(path);
    REQUIRE(archive.IsOpen());
    Bytes data;
    std::string error;
    CHECK_FALSE(archive.ReadEntry("a.bin", data, error));
    CHECK(error == "in a block larger than 256 MiB");
}

TEST_CASE("ST-V 7z: a crafted header cannot take memory without end or keep it", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_memory");
    const auto path = dir.path / "a.7z";
    const size_t before = stv::SevenZipReader::MemoryInUse();
    const auto header = [](uint32_t files) {
        Bytes h = {0x01, 0x05}; // header, files
        test::detail::PutNumber(h, files);
        return h;
    };

    SECTION("a property given again and again: the SDK forgets the copy before it") {
        Bytes h = header(1000);
        for (int i = 0; i < 40; ++i) {
            h.insert(h.end(), {0x14}); // the times
            test::detail::PutNumber(h, 2 + 8 * 1000);
            h.insert(h.end(), {0x01, 0x00});
            h.resize(h.size() + 8 * 1000);
        }
        h.insert(h.end(), {0x00, 0x00});
        test::WriteTestBytes(path, test::WrapTest7z({}, h));
        stv::SevenZipReader archive(path);
        CHECK_FALSE(archive.IsOpen());
    }
    SECTION("more files than a zip can hold") {
        for (const uint32_t files : {65535u, 65536u}) {
            Bytes h = header(files);
            h.push_back(0x0E); // no file has data
            test::detail::PutNumber(h, (files + 7) / 8);
            h.resize(h.size() + (files + 7) / 8, 0xFF);
            h.push_back(0x11); // the names
            test::detail::PutNumber(h, 1 + 4 * size_t{files});
            h.push_back(0x00);
            for (uint32_t i = 0; i < files; ++i) h.insert(h.end(), {'a', 0, 0, 0});
            h.insert(h.end(), {0x00, 0x00});
            test::WriteTestBytes(path, test::WrapTest7z({}, h));
            const stv::SevenZipReader archive(path);
            CHECK(archive.IsOpen() == (files == 65535));
        }
    }
    SECTION("an archive that is read") {
        test::WriteTestBytes(path, test::sevenzip::kSolid);
        stv::SevenZipReader archive(path);
        Bytes data;
        std::string error;
        REQUIRE(archive.ReadEntry("a.bin", data, error));
        CHECK(stv::SevenZipReader::MemoryInUse() > before);
    }
    CHECK(stv::SevenZipReader::MemoryInUse() == before);
}

TEST_CASE("ST-V 7z: names beyond ASCII, and a name given twice", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_names");
    const auto path = dir.path / "a.7z";
    // One empty file per name
    const auto write = [&](const std::vector<std::u16string> &names) {
        Bytes text = {0x00};
        for (const std::u16string &name : names) {
            for (const char16_t c : name) test::detail::PutU16(text, static_cast<uint16_t>(c));
            test::detail::PutU16(text, 0);
        }
        Bytes h = {0x01, 0x05, static_cast<uint8_t>(names.size()), 0x0E, 0x01, 0xFF, 0x0F, 0x01, 0xFF, 0x11};
        test::detail::PutNumber(h, text.size());
        h.insert(h.end(), text.begin(), text.end());
        h.insert(h.end(), {0x00, 0x00});
        test::WriteTestBytes(path, test::WrapTest7z({}, h));
    };
    write({u"caf\u00E9.bin", u"\u30B2\u30FC\u30E0/\u30B2.bin"});
    CHECK(stv::SevenZipReader(path).EntryNames() == std::vector<std::string>{"caf\xC3\xA9.bin", "\xE3\x82\xB2.bin"});

    // As in a zip: the last one counts
    const auto zip = dir.path / "a.zip";
    test::WriteTest7z(path, {Entry("x/a.bin", kA), Entry("y/A.BIN", kB)});
    test::WriteTestZip(zip, {Entry("x/a.bin", kA), Entry("y/A.BIN", kB)});
    for (const auto &file : {path, zip}) {
        const std::unique_ptr<stv::RomArchive> archive = stv::OpenRomArchive(file);
        REQUIRE(archive != nullptr);
        CHECK(archive->EntryNames() == std::vector<std::string>{"a.bin"});
        Bytes data;
        std::string error;
        REQUIRE(archive->ReadEntry("a.bin", data, error));
        CHECK(data == kB);
    }
}

TEST_CASE("ST-V 7z: files without a name or a CRC-32", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_without");
    const auto path = dir.path / "a.7z";
    Bytes data;
    std::string error;
    {
        test::Test7zOptions options;
        options.names = false;
        test::WriteTest7z(path, {Entry("a.bin", kA)}, options);
        const stv::SevenZipReader archive(path);
        CHECK(archive.EntryNames().empty());
    }
    test::Test7zOptions options;
    options.crcs = false;
    test::WriteTest7z(path, {Entry("a.bin", kA)}, options);
    stv::SevenZipReader archive(path);
    REQUIRE(archive.IsOpen());
    CHECK(archive.HasEntry("a.bin"));
    CHECK_FALSE(archive.EntryCRC("a.bin").has_value());
    CHECK_FALSE(archive.ReadEntry("a.bin", data, error));
    CHECK(error == "without a CRC-32 in the archive");
}

TEST_CASE("ST-V 7z: other files are not open", "[stv][7z]") {
    TempDir dir("brimir_stv_7z_other");
    test::WriteTestZip(dir.path / "zip.7z", {Entry("a.bin", kA)});
    CHECK_FALSE(stv::SevenZipReader(dir.path / "zip.7z").IsOpen());
    CHECK_FALSE(stv::SevenZipReader(dir.path / "absent.7z").IsOpen());
    CHECK_FALSE(stv::SevenZipReader(dir.path).IsOpen());
}

TEST_CASE("ST-V archive: the reader follows the extension", "[stv][7z]") {
    TempDir dir("brimir_stv_archive_open");
    test::WriteTestZip(dir.path / "a.ZIP", {Entry("a.bin", kA)});
    test::WriteTestBytes(dir.path / "a.7Z", test::sevenzip::kSolid);

    for (const char *name : {"a.ZIP", "a.7Z"}) {
        INFO(name);
        const std::unique_ptr<stv::RomArchive> archive = stv::OpenRomArchive(dir.path / name);
        REQUIRE(archive != nullptr);
        REQUIRE(archive->IsOpen());
        Bytes data;
        std::string error;
        REQUIRE(archive->ReadEntry("A.bin", data, error));
        CHECK(data == kA);
    }
    for (const char *name : {"a.cue", "7z", "a7z"}) CHECK(stv::OpenRomArchive(dir.path / name) == nullptr);
    CHECK(stv::OpenRomArchive({}) == nullptr);

    // Unreadable or absent: an archive that is not open
    const std::unique_ptr<stv::RomArchive> absent = stv::OpenRomArchive(dir.path / "absent.7z");
    REQUIRE(absent != nullptr);
    CHECK_FALSE(absent->IsOpen());
}
