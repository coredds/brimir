// Brimir - stv_db_gen: the hand table and the mapping of MAME's stv.cpp to Brimir's ST-V game table
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_db_table.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <utility>

namespace brimir::stvgen {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The hand table: every game-specific decision of the generated table. A name the driver uses and these rows do not
// list is a SourceError. Notices are the "<hardware>" of "Needs <hardware>, which Brimir does not emulate."; several on
// one game are combined in the order class, machine, input, identical texts once.

struct MachineRow {
    std::string_view machine;
    std::string_view chip;   // Chip enumerator
    bool takesKey;           // the chip's key is the set's ROM_PARAMETER( ":315_5881:key", ... ) (required)
    std::string_view notice; // empty: none
    bool exceptionOnly;      // the set must be on the exceptions list
};

constexpr MachineRow kMachines[] = {
    // The ST-V board without protection; shienryu adds only its vertical layout, stv_slot is the BIOS root's
    {"stv", "None", false, {}, false},
    {"shienryu", "None", false, {}, false},
    {"stv_slot", "None", false, {}, false},
    // install_common_protection: the 315-5881 decrypts the cartridge with the set's key
    {"stv_5881", "Crypt315_5881", true, {}, false},
    // The 315-5838 decompresses graphics from the cartridge (Decathlete)
    {"stv_5838", "Comp315_5838", false, {}, false},
    // The 317-0229/0230/0231 are 315-5838 variants: STV3155838::Decipher (stv_315_5838.hpp:69-70) is Decathlete's
    // cipher only, while MAME at the pin selects a per-variant cipher (CIPHERS[variant])
    {"stv_0229", "None", false, "the 317-0229 protection chip", false},
    {"stv_0230", "None", false, "the 317-0230 protection chip", false},
    {"stv_0231", "None", false, "the 317-0231 protection chip", false},
    // The mahjong panel's key matrix
    {"stvmp", "None", false, "a mahjong control panel", false},
    // The medal games' hopper and their own controls
    {"hopper", "None", false, "a medal hopper and its controls", false},
    // Batman Forever's RAX sound board plays its music and effects
    {"batmanfr", "None", false, "Batman Forever's extra sound board (no music or effects)", false},
    // Magical Zunou Power's microphone
    {"magzun", "None", false, "a microphone", false},
    // Critter Crusher's hammer (a light gun in MAME)
    {"critcrsh", "None", false, "its special controls", false},
    // The ST-V CD drive (Sport Fishing 2): never loaded
    {"stvcd", "None", false, {}, true},
};

struct StateClassRow {
    std::string_view stateClass;
    std::string_view notice;
};

constexpr StateClassRow kStateClasses[] = {
    // The ST-V driver state
    {"stv_state", {}},
    // Print Club and Name Club: the camera and the sticker printer
    {"stvpc_state", "the Print Club camera and printer"},
};

struct InputRow {
    std::string_view input;
    std::string_view controls; // Controls enumerator
    std::string_view notice;
};

constexpr InputRow kInputs[] = {
    // The ST-V's three buttons and start per player
    {"stv", "ThreeButtons", {}},
    // Six buttons per player
    {"stv6b", "SixButtons", {}},
    // Batman Forever: Jump/Punch/Kick are the stv ports' bits 1-3 plus BUTTON4, as Radiant Silvergun's (RetroPad A,
    // Y, X)
    {"batmanfr", "RadiantSilvergun", {}},
    // Critter Crusher's hammer (a light gun in MAME)
    {"critcrsh", "ThreeButtons", "its special controls"},
    // Mahjong panels
    {"stvmp", "ThreeButtons", "a mahjong control panel"},
    {"vmahjong", "ThreeButtons", "a mahjong control panel"},
    {"myfairld", "ThreeButtons", "a mahjong control panel"},
    // Medal games
    {"patocar", "ThreeButtons", "a medal hopper and its controls"},
    {"micrombc", "ThreeButtons", "a medal hopper and its controls"},
    // Their own cabinet controls (Aroma Club, Fantasy Zone medal game, Wanpaku Safari, Waku Waku Shinkansen)
    {"aclub", "ThreeButtons", "its special controls"},
    {"fanzonem", "ThreeButtons", "its special controls"},
    {"wasafari", "ThreeButtons", "its special controls"},
    {"wwshin", "ThreeButtons", "its special controls"},
};

struct SetControlsRow {
    std::string_view set;
    std::string_view controls;
};

constexpr SetControlsRow kSetControls[] = {
    // Radiant Silvergun: input stv plus the 4th button (Brimir's RadiantSilvergun layout)
    {"rsgun", "RadiantSilvergun"},
};

struct InitRow {
    std::string_view init;
    std::string_view scramble; // Scramble enumerator
};

constexpr InitRow kInits[] = {
    // San Jeon: every cartridge byte XOR 0xFF, then bit swaps
    {"init_sanjeon", "SanJeon"},
    // Ignored:
    {"init_stv", "None"},      // speed-ups, DRC options
    {"init_astrass", "None"},  // install_common_protection: the chip follows the machine type
    {"init_elandore", "None"}, // install_common_protection: the chip follows the machine type
    {"init_ffreveng", "None"}, // install_common_protection: the chip follows the machine type
    {"init_rsgun", "None"},    // install_common_protection: the chip follows the machine type
    {"init_sss", "None"},      // install_common_protection: the chip follows the machine type
    {"init_twcup98", "None"},  // install_common_protection: the chip follows the machine type
    {"init_5838", "None"},     // the 315-5838 handlers: the chip follows the machine type
    {"init_batmanfr", "None"}, // RAX sound comms: covered by the machine's notice
    {"init_magzun", "None"},   // pc flushes; patches disabled
    {"init_stv_us", "None"},   // SMPC region 4; only sfish2, refused
    {"init_colmns97", "None"}, // DRC pc flushes / speed-ups
    {"init_cotton2", "None"},  // DRC pc flushes / speed-ups
    {"init_cottonbm", "None"}, // DRC pc flushes / speed-ups
    {"init_danchih", "None"},  // DRC pc flushes / speed-ups
    {"init_danchiq", "None"},  // DRC pc flushes / speed-ups
    {"init_diehard", "None"},  // DRC pc flushes / speed-ups
    {"init_dnmtdeka", "None"}, // DRC pc flushes / speed-ups
    {"init_fhboxers", "None"}, // DRC pc flushes / speed-ups
    {"init_finlarch", "None"}, // DRC pc flushes / speed-ups
    {"init_gaxeduel", "None"}, // DRC pc flushes / speed-ups
    {"init_grdforce", "None"}, // DRC pc flushes / speed-ups
    {"init_groovef", "None"},  // DRC pc flushes / speed-ups
    {"init_hanagumi", "None"}, // DRC pc flushes / speed-ups
    {"init_maruchan", "None"}, // DRC pc flushes / speed-ups
    {"init_mausuke", "None"},  // DRC pc flushes / speed-ups
    {"init_nameclv3", "None"}, // DRC pc flushes / speed-ups
    {"init_othellos", "None"}, // DRC pc flushes / speed-ups
    {"init_pblbeach", "None"}, // DRC pc flushes / speed-ups
    {"init_prikura", "None"},  // DRC pc flushes / speed-ups
    {"init_puyosun", "None"},  // DRC pc flushes / speed-ups
    {"init_sandr", "None"},    // DRC pc flushes / speed-ups
    {"init_sasissu", "None"},  // DRC pc flushes / speed-ups
    {"init_seabass", "None"},  // DRC pc flushes / speed-ups
    {"init_shanhigw", "None"}, // DRC pc flushes / speed-ups
    {"init_shienryu", "None"}, // DRC pc flushes / speed-ups
    {"init_smleague", "None"}, // DRC pc flushes / speed-ups
    {"init_sokyugrt", "None"}, // DRC pc flushes / speed-ups
    {"init_suikoenb", "None"}, // DRC pc flushes / speed-ups
    {"init_thunt", "None"},    // DRC pc flushes / speed-ups
    {"init_vfremix", "None"},  // DRC pc flushes / speed-ups
    {"init_winterht", "None"}, // DRC pc flushes / speed-ups
    {"init_znpwfv", "None"},   // DRC pc flushes / speed-ups
};

struct RotationRow {
    std::string_view rotation;
    uint16_t degrees;
};

// MAME's ROTn: GameInfo::rotation in degrees (shienryu's ROT270 is its hand-written 270)
constexpr RotationRow kRotations[] = {
    {"ROT0", 0},
    {"ROT90", 90},
    {"ROT180", 180},
    {"ROT270", 270},
};

struct ExceptionRow {
    std::string_view set;
    std::string_view reason; // "ST-V set <set> (<title>) cannot be loaded: it <reason>"
};

constexpr ExceptionRow kExceptions[] = {
    // Sport Fishing 2: the ST-V CD drive and its own BIOS (sfish2 is its own BIOS root in MAME)
    {"sfish2", "needs the ST-V CD drive and its own BIOS, which Brimir does not emulate"},
    {"sfish2j", "needs the ST-V CD drive and its own BIOS, which Brimir does not emulate"},
};

// Generated sets tested on Brimir: no untested notice. (The thirteen hand-written games in src/bridge/stv/
// stv_game_db.cpp are tested too and are not listed here.) groovef, sokyugrt and suikoenb start with two credits at
// boot, a known difference from MAME (none): Brimir's shorter boot (the CD block stays mapped) hands over to the game at
// another point of the frame, and the BIOS's VBlank coin poll reads the sound RAM byte the game has just cleared.
constexpr std::string_view kTestedSets[] = {
    "dnmtdeka",  // Dynamite Deka: 2026-12-12, 9000-frame pre-check, played in RetroArch
    "ffrevng10", // Final Fight Revenge (990714 V1.000): 2026-12-12, 9000-frame pre-check, played in RetroArch
    "cottonbm",  // Cotton Boomerang: 2026-12-12, 9000-frame pre-check, played in RetroArch
    "groovef",   // Groove on Fight: 2026-12-12, 9000-frame pre-check, played in RetroArch (two credits at boot)
    "sokyugrt",  // Soukyugurentai / Terra Diver: 2026-12-12, 9000-frame pre-check, played in RetroArch (two credits at boot)
    "winterht",  // Winter Heat: 2026-12-12, 9000-frame pre-check, played in RetroArch
    "vfkids",    // Virtua Fighter Kids: 2026-12-12, 9000-frame pre-check, played in RetroArch
    "suikoenb",  // Suiko Enbu: 2026-12-12, 9000-frame pre-check, played in RetroArch (two credits at boot)
    "elandore",  // Elan Doree: 2026-12-12, 9000-frame pre-check, played in RetroArch
    "znpwfv",    // Zen Nippon Pro-Wres Featuring Virtua: 2026-12-12, 9000-frame pre-check, played in RetroArch
};

struct RegionLetterRow {
    char letter;
    std::string_view region; // Region enumerator
};

// The country letters of MAME's ST-V titles, e.g. "(JUETL 950117 V1.000)"
constexpr RegionLetterRow kRegionLetters[] = {
    {'J', "Japan"}, {'U', "USA"},   {'E', "Europe"}, {'T', "Taiwan"},
    {'A', "Asia"},  {'K', "Korea"}, {'B', "Brazil"}, {'L', "LatinAmerica"},
};

// The parents that are no parent in Brimir's table (the BIOS root); MAME's "0" is none too.
constexpr std::string_view kBiosParent = "stvbios";

// ---------------------------------------------------------------------------------------------------------------------

template <typename Row, size_t N, typename Key>
const Row *Find(const Row (&rows)[N], Key key, std::string_view Row::*field) {
    for (const Row &row : rows) {
        if (row.*field == key) return &row;
    }
    return nullptr;
}

std::string_view RegionOf(char letter) {
    for (const RegionLetterRow &row : kRegionLetters) {
        if (row.letter == letter) return row.region;
    }
    return {};
}

// "A", "A and B", "A, B and C"
std::string JoinNotices(const std::vector<std::string_view> &items) {
    std::string text;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) text += i + 1 == items.size() ? " and " : ", ";
        text += items[i];
    }
    return text;
}

std::string LoadOf(RomMacro macro) {
    switch (macro) {
    case RomMacro::Load16WordSwap: return "WordSwap";
    case RomMacro::Load16Byte: return "Byte16";
    case RomMacro::Load:
    case RomMacro::ReloadPlain: return "Plain";
    case RomMacro::Reload: return "Reload";
    }
    return {};
}

bool HasFlag(const GameLine &game, std::string_view flag) {
    return std::find(game.flags.begin(), game.flags.end(), flag) != game.flags.end();
}

struct Mapped {
    GenGame game;
    const GameLine *line = nullptr;
};

GenGame MapGame(const GameLine &line, const RomSet &set) {
    GenGame game;
    game.shortName = line.name;
    game.title = line.description;

    const StateClassRow *stateClass =
        Find(kStateClasses, std::string_view(line.stateClass), &StateClassRow::stateClass);
    if (stateClass == nullptr) {
        throw SourceError(line.name, line.line, "state class " + line.stateClass + " is not in the hand table");
    }
    const MachineRow *machine = Find(kMachines, std::string_view(line.machine), &MachineRow::machine);
    if (machine == nullptr) {
        throw SourceError(line.name, line.line, "machine " + line.machine + " is not in the hand table");
    }
    const InputRow *input = Find(kInputs, std::string_view(line.input), &InputRow::input);
    if (input == nullptr) {
        throw SourceError(line.name, line.line, "input set " + line.input + " is not in the hand table");
    }
    const InitRow *init = Find(kInits, std::string_view(line.init), &InitRow::init);
    if (init == nullptr) {
        throw SourceError(line.name, line.line, "init " + line.init + " is not in the hand table");
    }
    const RotationRow *rotation = Find(kRotations, std::string_view(line.rotation), &RotationRow::rotation);
    if (rotation == nullptr) {
        throw SourceError(line.name, line.line, "rotation " + line.rotation + " is not in the hand table");
    }

    if (machine->takesKey && !set.key5881) {
        throw SourceError(line.name, set.line,
                          "machine " + line.machine + " needs the set's ROM_PARAMETER( \":315_5881:key\", ... ) key");
    }
    if (!machine->takesKey && set.key5881) {
        throw SourceError(line.name, set.line,
                          "a ROM_PARAMETER( \":315_5881:key\", ... ) key on machine " + line.machine +
                              ", which has no 315-5881");
    }
    const ExceptionRow *exception = Find(kExceptions, std::string_view(line.name), &ExceptionRow::set);
    if (machine->exceptionOnly && exception == nullptr) {
        throw SourceError(line.name, line.line,
                          "machine " + line.machine + " needs the set on the hand table's exceptions list");
    }

    game.chip = machine->chip;
    game.cryptKey = machine->takesKey ? *set.key5881 : 0;
    game.controls = input->controls;
    if (const SetControlsRow *row = Find(kSetControls, std::string_view(line.name), &SetControlsRow::set)) {
        game.controls = row->controls;
    }
    game.scramble = init->scramble;
    game.rotation = rotation->degrees;
    if (exception != nullptr) game.refusal = exception->reason;

    std::vector<std::string_view> notices;
    for (const std::string_view notice : {stateClass->notice, machine->notice, input->notice}) {
        if (!notice.empty() && std::find(notices.begin(), notices.end(), notice) == notices.end()) {
            notices.push_back(notice);
        }
    }
    game.missingHardware = JoinNotices(notices);
    game.mameNotWorking = HasFlag(line, "MACHINE_NOT_WORKING");

    if (!set.hasCart) throw SourceError(line.name, set.line, "ROM_START block without a cart region");
    if (set.cart.empty()) throw SourceError(line.name, set.line, "the cart region has no ROM file");
    for (const RomLine &rom : set.cart) {
        game.roms.push_back(GenRom{rom.file, rom.offset, rom.size, rom.crc32, LoadOf(rom.macro)});
    }
    game.gapFill = set.cartFill;
    if (set.eeprom) {
        game.eepromFile = set.eeprom->file;
        game.eepromCrc = set.eeprom->crc32;
        switch (set.eeprom->macro) {
        case RomMacro::Load: game.eepromLoad = "Plain"; break;
        case RomMacro::Load16WordSwap: game.eepromLoad = "WordSwap"; break;
        default:
            throw SourceError(line.name, set.eeprom->line,
                              "the eeprom region's load macro is not ROM_LOAD or ROM_LOAD16_WORD_SWAP");
        }
    }

    game.regions = RegionsFromDescription(line.description);
    return game;
}

} // namespace

std::vector<std::string> RegionsFromDescription(std::string_view description) {
    std::string_view codes;
    for (size_t open = description.find('('); open != std::string_view::npos; open = description.find('(', open + 1)) {
        const size_t close = description.find(')', open);
        if (close == std::string_view::npos) break;
        const std::string_view group = description.substr(open + 1, close - open - 1);
        const std::string_view word = group.substr(0, group.find_first_of(" ,"));
        if (!word.empty() && word.find_first_not_of("JUETAKBL") == std::string_view::npos) codes = word;
    }
    std::vector<std::string> regions;
    for (const char letter : codes) {
        std::string region(RegionOf(letter));
        if (std::find(regions.begin(), regions.end(), region) == regions.end()) regions.push_back(std::move(region));
    }
    return regions;
}

std::vector<GenGame> MapDriver(const Driver &driver) {
    return MapDriver(driver, kTestedSets);
}

std::vector<GenGame> MapDriver(const Driver &driver, std::span<const std::string_view> tested) {
    std::map<std::string, const RomSet *, std::less<>> sets;
    for (const RomSet &set : driver.romSets) sets.emplace(set.name, &set);

    std::set<std::string, std::less<>> biosRoots;
    std::set<std::string, std::less<>> gameNames;
    for (const GameLine &line : driver.games) {
        gameNames.insert(line.name);
        if (HasFlag(line, "MACHINE_IS_BIOS_ROOT")) biosRoots.insert(line.name);
    }
    for (const RomSet &set : driver.romSets) {
        if (!gameNames.contains(set.name)) {
            throw SourceError(set.name, set.line, "ROM_START( " + set.name + " ) without a GAME line");
        }
    }

    std::vector<Mapped> mapped;
    for (const GameLine &line : driver.games) {
        if (biosRoots.contains(line.name)) continue;
        const auto set = sets.find(line.name);
        if (set == sets.end()) {
            throw SourceError(line.name, line.line, "GAME line without a ROM_START( " + line.name + " ) block");
        }
        Mapped entry{MapGame(line, *set->second), &line};
        if (line.parent != "0" && line.parent != kBiosParent && !biosRoots.contains(line.parent)) {
            entry.game.parent = line.parent;
        }
        mapped.push_back(std::move(entry));
    }

    std::map<std::string, size_t, std::less<>> index;
    for (size_t i = 0; i < mapped.size(); ++i) index.emplace(mapped[i].game.shortName, i);
    for (const Mapped &entry : mapped) {
        if (!entry.game.parent.empty() && !index.contains(entry.game.parent)) {
            throw SourceError(entry.game.shortName, entry.line->line,
                              "parent " + entry.game.parent + " is not a game of the driver");
        }
    }

    for (const std::string_view name : tested) {
        const auto it = index.find(name);
        if (it == index.end()) {
            throw SourceError(name, 0, "the tested set " + std::string(name) + " is not a game of the driver");
        }
        Mapped &entry = mapped[it->second];
        if (!entry.game.refusal.empty()) {
            throw SourceError(name, entry.line->line, "a refused set cannot be on the tested list");
        }
        entry.game.tested = true;
    }

    // A set without region codes takes its parent's (up the parent chain); a root without any gets Japan, a guess.
    std::vector<GenGame> games;
    for (const Mapped &entry : mapped) {
        GenGame game = entry.game;
        const GenGame *from = &game;
        for (size_t depth = 0; from->regions.empty() && !from->parent.empty() && depth < mapped.size(); ++depth) {
            from = &mapped[index.find(from->parent)->second].game;
        }
        if (from->regions.empty()) {
            game.regions = {"Japan"};
            game.regionsGuessed = true;
        } else {
            game.regions = from->regions;
        }
        games.push_back(std::move(game));
    }
    return games;
}

} // namespace brimir::stvgen
