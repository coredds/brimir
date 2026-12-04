#include "brimir/widescreen.hpp"

#include <array>
#include <cctype>

namespace brimir {

namespace {

using W = WidescreenWrite;
using C = WidescreenCondition;
constexpr std::nullopt_t kNone = std::nullopt;

// The codes of "Saturn Widescreen Codes & Patches" (SegaXtreme, by Esppiral, paul_met and privateye; table of 3 January
// 2026), one array per game and region, in the thread's order. Type 1 codes are 16-bit writes, type 3 8-bit writes,
// type 0 (Elan Doree) 16-bit writes, type D the condition; the master codes (F.../B...) are the cartridge's hook and
// have nothing to do here. Product numbers come from the redump list; for Sega's own US releases from the header
// ("MK-81207"), which the redump list does not always give. Not included: Die Hard Trilogy, whose codes are for two
// of the three games on the disc and would write into whichever is running.

// Cyber Troopers Virtual-On
constexpr std::array kVirtualOnJ{W{0x06018630, 2, 0x0147, kNone}, W{0x060D58E0, 2, 0x0147, kNone},
                                 W{0x060D5B08, 2, 0x0147, kNone}};
constexpr std::array kVirtualOnU{W{0x0601863C, 2, 0x0147, kNone}, W{0x060D58E0, 2, 0x0147, kNone},
                                 W{0x060D5B08, 2, 0x0147, kNone}};
constexpr std::array kVirtualOnE{W{0x0601868C, 2, 0x0147, kNone}, W{0x060D58E0, 2, 0x0147, kNone},
                                 W{0x060D5B08, 2, 0x0147, kNone}};
// D-Xhird
constexpr std::array kDXhirdJ{W{0x06028A2D, 1, 0x01, kNone}, W{0x06028A2E, 1, 0x32, kNone},
                              W{0x060FFC81, 1, 0x08, kNone}};
// Duke Nukem 3D
constexpr std::array kDukeE{W{0x0600A041, 1, 0x00, kNone}, W{0x0600A042, 1, 0xC0, kNone},
                            W{0x06072B79, 1, 0x00, kNone}, W{0x06072B7A, 1, 0xC0, kNone},
                            W{0x060BA852, 1, 0x56, kNone}};
// Dungeon Master Nexus
constexpr std::array kDungeonMasterJ{W{0x060970EE, 2, 0x00C0, kNone}};
// Elan Doree: Legend of Dragoon
constexpr std::array kElanDoreeJ{W{0x06004F84, 2, 0x2762, kNone}, W{0x06004F86, 2, 0xD57B, kNone},
                                 W{0x06004F8C, 2, 0x1458, kNone}, W{0x06005176, 2, 0xC000, kNone}};
// Exhumed (Europe) / Powerslave (USA) / Seireki 1999 (Japan)
constexpr std::array kExhumedJ{W{0x06086909, 1, 0x00, kNone}, W{0x0608690A, 1, 0xC0, kNone}};
constexpr std::array kExhumedU{W{0x06085E41, 1, 0x00, kNone}, W{0x06085E42, 1, 0xC0, kNone}};
constexpr std::array kExhumedE{W{0x0608503D, 1, 0x00, kNone}, W{0x0608503E, 1, 0xC0, kNone}};
// Formula Karts: Special Edition
constexpr std::array kFormulaKartsE{W{0x060206C6, 2, 0x01AA, kNone}};
// Jung Rhythm
constexpr std::array kJungRhythmJ{W{0x06013E78, 2, 0x0000, kNone}, W{0x06013E7A, 2, 0xBF00, kNone}};
// Last Bronx (Japan: the arcade disc)
constexpr std::array kLastBronxJ{W{0x060155C2, 1, 0x7A, kNone}, W{0x0601B925, 1, 0x00, kNone},
                                 W{0x0601B926, 1, 0x02, kNone}};
constexpr std::array kLastBronxU{W{0x060158EE, 1, 0x7A, 0xA3}, W{0x0601C511, 1, 0x00, 0x48},
                                 W{0x0601C512, 1, 0x02, 0x00}};
constexpr std::array kLastBronxE{W{0x06015902, 1, 0x7A, kNone}, W{0x0601C58D, 1, 0x00, kNone},
                                 W{0x0601C58E, 1, 0x02, kNone}};
// Pandemonium! (USA, Europe) / Magical Hoppers (Japan)
constexpr std::array kPandemoniumJ{W{0x0604B2AC, 2, 0x0C00, kNone}};
constexpr std::array kPandemoniumU{W{0x0604B0BC, 2, 0x0C00, kNone}};
constexpr std::array kPandemoniumE{W{0x0604B28C, 2, 0x0C00, kNone}};
// Panzer Dragoon
constexpr std::array kPanzerDragoonJ{W{0x060266B4, 2, 0x0083, kNone}};
constexpr std::array kPanzerDragoonU{W{0x06026974, 2, 0x0083, 0x00AF}};
constexpr std::array kPanzerDragoonE{W{0x06004E62, 2, 0x76DE, kNone}, W{0x06004ED4, 2, 0x006E, kNone},
                                     W{0x060267C6, 2, 0x0083, kNone}};
// Quake
constexpr std::array kQuakeU{W{0x06006D65, 1, 0x00, kNone}, W{0x06006D66, 1, 0xC0, kNone}};
constexpr std::array kQuakeE{W{0x06006D5D, 1, 0x00, kNone}, W{0x06006D5E, 1, 0xC0, kNone}};
// Sega Rally Championship
constexpr std::array kSegaRallyJ{W{0x060102C9, 1, 0x00, kNone}, W{0x060102CA, 1, 0xCC, kNone}};
constexpr std::array kSegaRallyU{W{0x0601013D, 1, 0x00, 0x01}, W{0x0601013E, 1, 0xCC, 0x10}};
constexpr std::array kSegaRallyE{W{0x06010359, 1, 0x00, kNone}, W{0x0601035A, 1, 0xCC, kNone}};
// Sega Touring Car Championship
constexpr std::array kTouringCarJU{W{0x06026720, 2, 0x006C, kNone}};
constexpr std::array kTouringCarE{W{0x06026420, 2, 0x006C, kNone}};
// Virtua Fighter 2
constexpr std::array kVirtuaFighter2U{W{0x060288E2, 2, 0x2CA0, kNone}};
// Virtua Fighter Kids (Japan: the Java Tea Original release)
constexpr std::array kVFKidsJ{W{0x0600F1FE, 1, 0xE0, kNone}, W{0x0600F24D, 1, 0x02, kNone},
                              W{0x0600F24E, 1, 0x00, kNone}, W{0x0600F256, 1, 0x82, kNone},
                              W{0x0600F26D, 1, 0x78, kNone}};
constexpr std::array kVFKidsU{W{0x06074366, 1, 0xE0, kNone}, W{0x060743B5, 1, 0x02, kNone},
                              W{0x060743B6, 1, 0x00, kNone}, W{0x060743BE, 1, 0x82, kNone},
                              W{0x060743D5, 1, 0x78, kNone}};
constexpr std::array kVFKidsE{W{0x06074626, 1, 0xE0, kNone}, W{0x06074675, 1, 0x02, kNone},
                              W{0x06074676, 1, 0x00, kNone}, W{0x0607467E, 1, 0x82, kNone},
                              W{0x06074695, 1, 0x78, kNone}};
// Wipeout XL (Japan) / Wipeout 2097 (Europe)
constexpr std::array kWipeoutJ{W{0x0607B59D, 1, 0x00, kNone}, W{0x0607B59E, 1, 0xC0, kNone}};
constexpr std::array kWipeoutE{W{0x0607B7A5, 1, 0x00, kNone}, W{0x0607B7A6, 1, 0xC0, kNone}};
// Zero Divide: The Final Conflict
constexpr std::array kZeroDivideJ{W{0x0602E17E, 1, 0x21, kNone}, W{0x060381BE, 1, 0x21, kNone}};

const std::array kHacks{
    WidescreenHack{"GS-9099", "", "Cyber Troopers Virtual-On", "Japan", false, kNone, kVirtualOnJ},
    WidescreenHack{"MK-81042", "", "Cyber Troopers Virtual-On", "USA", false, kNone, kVirtualOnU},
    WidescreenHack{"MK-81042-50", "", "Cyber Troopers Virtual-On", "Europe", false, kNone, kVirtualOnE},
    // The redump list gives the same disc image under both serials
    WidescreenHack{"610-6605", "", "D-Xhird", "Japan", false, C{0x060FFD00, 0x1B1A}, kDXhirdJ},
    WidescreenHack{"T-10307G", "", "D-Xhird", "Japan", false, C{0x060FFD00, 0x1B1A}, kDXhirdJ},
    WidescreenHack{"MK-81071-50", "", "Duke Nukem 3D", "Europe", false, C{0x06009C38, 0xFFFF}, kDukeE},
    WidescreenHack{"T-9111G", "", "Dungeon Master Nexus", "Japan", false, kNone, kDungeonMasterJ},
    WidescreenHack{"T-38202G", "", "Elan Doree: Legend of Dragoon", "Japan", false, kNone, kElanDoreeJ},
    WidescreenHack{"T-18001G", "", "Seireki 1999: Pharaoh no Fukkatsu", "Japan", false, C{0x06086908, 0x0001},
                   kExhumedJ},
    WidescreenHack{"T-13205H", "", "Powerslave", "USA", false, C{0x06085E40, 0x0001}, kExhumedU},
    WidescreenHack{"MK-81084-50", "", "Exhumed", "Europe", false, C{0x0608503C, 0x0001}, kExhumedE},
    WidescreenHack{"MK-81282-50", "", "Formula Karts: Special Edition", "Europe", false, kNone, kFormulaKartsE},
    WidescreenHack{"T-16607G", "", "Jung Rhythm", "Japan", false, kNone, kJungRhythmJ},
    WidescreenHack{"GS-9152", "CD-1/2", "Last Bronx", "Japan", false, kNone, kLastBronxJ},
    WidescreenHack{"MK-81078", "", "Last Bronx", "USA", true, kNone, kLastBronxU},
    WidescreenHack{"MK-81078-50", "", "Last Bronx", "Europe", false, kNone, kLastBronxE},
    WidescreenHack{"T-13316G", "", "Magical Hoppers", "Japan", false, kNone, kPandemoniumJ},
    WidescreenHack{"T-15914H", "", "Pandemonium!", "USA", false, kNone, kPandemoniumU},
    WidescreenHack{"MK-81090-50", "", "Pandemonium!", "Europe", false, kNone, kPandemoniumE},
    WidescreenHack{"GS-9015", "", "Panzer Dragoon", "Japan", false, kNone, kPanzerDragoonJ},
    WidescreenHack{"MK-81009", "", "Panzer Dragoon", "USA", true, kNone, kPanzerDragoonU},
    WidescreenHack{"MK-81009-50", "", "Panzer Dragoon", "Europe", false, kNone, kPanzerDragoonE},
    WidescreenHack{"MK-81066", "", "Quake", "USA", false, kNone, kQuakeU},
    WidescreenHack{"MK-81066-50", "", "Quake", "Europe", false, C{0x06006D5C, 0x0001}, kQuakeE},
    WidescreenHack{"GS-9047", "", "Sega Rally Championship", "Japan", false, kNone, kSegaRallyJ},
    WidescreenHack{"MK-81207", "", "Sega Rally Championship", "USA", true, kNone, kSegaRallyU},
    WidescreenHack{"MK-81207-50", "", "Sega Rally Championship", "Europe", false, kNone, kSegaRallyE},
    WidescreenHack{"GS-9164", "", "Sega Touring Car Championship", "Japan", false, kNone, kTouringCarJU},
    WidescreenHack{"MK-81216", "", "Sega Touring Car Championship", "USA", false, kNone, kTouringCarJU},
    WidescreenHack{"MK-81216-50", "", "Sega Touring Car Championship", "Europe", false, kNone, kTouringCarE},
    WidescreenHack{"MK-81014", "", "Virtua Fighter 2", "USA", false, kNone, kVirtuaFighter2U},
    WidescreenHack{"GS-9113", "", "Virtua Fighter Kids (Java Tea Original)", "Japan", false, kNone, kVFKidsJ},
    WidescreenHack{"MK-81049", "", "Virtua Fighter Kids", "USA", false, kNone, kVFKidsU},
    WidescreenHack{"MK-81049-50", "", "Virtua Fighter Kids", "Europe", false, kNone, kVFKidsE},
    WidescreenHack{"T-18619G", "", "Wipeout XL", "Japan", false, kNone, kWipeoutJ},
    WidescreenHack{"T-11308H-50", "", "Wipeout 2097", "Europe", false, kNone, kWipeoutE},
    WidescreenHack{"T-31601G", "", "Zero Divide: The Final Conflict", "Japan", false, kNone, kZeroDivideJ},
};

// Work RAM byte for a Saturn address: Low 0x00200000-0x002FFFFF, High 0x06000000-0x07FFFFFF (1 MiB mirrored).
template <typename Byte>
Byte *Locate(uint32_t address, std::span<Byte, 0x100000> low, std::span<Byte, 0x100000> high) {
    address &= 0x07FF'FFFF;
    if (address >= 0x0020'0000 && address < 0x0030'0000) {
        return &low[address - 0x0020'0000];
    }
    if (address >= 0x0600'0000) {
        return &high[address & 0x000F'FFFF];
    }
    return nullptr;
}

uint16_t Read(const uint8_t *p, uint8_t size) {
    return size == 2 ? static_cast<uint16_t>((p[0] << 8) | p[1]) : p[0];
}

void Write(uint8_t *p, uint8_t size, uint16_t value) {
    if (size == 2) {
        p[0] = static_cast<uint8_t>(value >> 8);
        p[1] = static_cast<uint8_t>(value);
    } else {
        p[0] = static_cast<uint8_t>(value);
    }
}

} // namespace

std::string NormalizeProductNumber(std::string_view productNumber) {
    std::string out;
    for (const char c : productNumber) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
    }
    if (out.starts_with("MK")) {
        out.erase(0, 2);
    }
    return out;
}

const WidescreenHack *FindWidescreenHack(std::string_view productNumber, std::string_view deviceInfo) {
    const std::string product = NormalizeProductNumber(productNumber);
    if (product.empty()) {
        return nullptr;
    }
    for (const auto &hack : kHacks) {
        if (NormalizeProductNumber(hack.product) != product) {
            continue;
        }
        if (!hack.disc.empty() && NormalizeProductNumber(hack.disc) != NormalizeProductNumber(deviceInfo)) {
            continue;
        }
        return &hack;
    }
    return nullptr;
}

std::span<const WidescreenHack> AllWidescreenHacks() {
    return kHacks;
}

// Whether every guarded write reads its original or its value (`patchedOnly`: its value). A single byte is a weak
// guard (0x00 is everywhere), so a verified hack's writes are checked together.
static bool GuardsHold(const WidescreenHack &hack, std::span<const uint8_t, 0x100000> low,
                       std::span<const uint8_t, 0x100000> high, bool patchedOnly) {
    for (const auto &write : hack.writes) {
        if (!write.original) {
            continue;
        }
        const uint8_t *p = Locate(write.address, low, high);
        if (p == nullptr) {
            return false;
        }
        const uint16_t current = Read(p, write.size);
        if (current != write.value && (patchedOnly || current != *write.original)) {
            return false;
        }
    }
    return true;
}

bool WidescreenHackMatches(const WidescreenHack &hack, std::span<const uint8_t, 0x100000> low,
                           std::span<const uint8_t, 0x100000> high) {
    return GuardsHold(hack, low, high, false);
}

void ApplyWidescreenHack(const WidescreenHack &hack, std::span<uint8_t, 0x100000> low,
                         std::span<uint8_t, 0x100000> high) {
    if (hack.condition) {
        const uint8_t *p = Locate(hack.condition->address, low, high);
        if (p == nullptr || Read(p, 2) != hack.condition->value) {
            return;
        }
    }
    if (!GuardsHold(hack, low, high, false)) {
        return; // not the game's code (another revision, another program there)
    }
    for (const auto &write : hack.writes) {
        if (uint8_t *p = Locate(write.address, low, high)) {
            Write(p, write.size, write.value);
        }
    }
}

void RevertWidescreenHack(const WidescreenHack &hack, std::span<uint8_t, 0x100000> low,
                          std::span<uint8_t, 0x100000> high) {
    if (!GuardsHold(hack, low, high, true)) {
        return; // the hack is not in place
    }
    for (const auto &write : hack.writes) {
        uint8_t *p = Locate(write.address, low, high);
        if (p != nullptr && write.original) {
            Write(p, write.size, *write.original);
        }
    }
}

} // namespace brimir
