// Brimir - stv_db_gen: parser of MAME's stv.cpp
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_db_parse.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <set>
#include <utility>

namespace brimir::stvgen {

namespace {

std::string ErrorText(std::string_view set, int line, std::string_view what) {
    std::string text = "stv.cpp:" + std::to_string(line) + ": ";
    if (!set.empty()) {
        text.append(set).append(": ");
    }
    text.append(what);
    return text;
}

bool IsIdentStart(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool IsIdentChar(char c) {
    return IsIdentStart(c) || (c >= '0' && c <= '9');
}

bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool IsIdentifier(std::string_view text) {
    return !text.empty() && IsIdentStart(text[0]) && std::all_of(text.begin(), text.end(), IsIdentChar);
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && IsSpace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

// A quote at pos opens a character literal unless it is a digit separator (1'000).
bool OpensCharLiteral(std::string_view text, size_t pos) {
    return pos == 0 || !IsIdentChar(text[pos - 1]);
}

// The source with comments and preprocessor lines (with their continuations) blanked to spaces outside string and
// character literals; newlines are kept, so offsets and lines are those of the source. Also records the lines inside
// #if/#ifdef/#ifndef ... #endif, where a ROM_START or GAME line would depend on a condition the parser does not evaluate.
struct CleanSource {
    std::string text;
    std::vector<std::pair<int, int>> conditionals; // [#if line, #endif line]
};

CleanSource Clean(std::string_view source) {
    CleanSource clean{std::string(source), {}};
    std::string &out = clean.text;
    std::vector<int> openConditionals;
    const size_t n = source.size();
    size_t i = 0;
    int line = 1;
    bool atLineStart = true;

    auto blank = [&](size_t pos) {
        if (out[pos] != '\n') {
            out[pos] = ' ';
        }
    };
    // A backslash-newline (or backslash-CR-LF) at pos: its length, else 0.
    auto splice = [&](size_t pos) -> size_t {
        if (source[pos] != '\\') {
            return 0;
        }
        if (pos + 1 < n && source[pos + 1] == '\n') {
            return 2;
        }
        if (pos + 2 < n && source[pos + 1] == '\r' && source[pos + 2] == '\n') {
            return 3;
        }
        return 0;
    };

    while (i < n) {
        const char c = source[i];
        if (c == '\n') {
            ++line;
            atLineStart = true;
            ++i;
            continue;
        }
        if (atLineStart && IsSpace(c)) {
            ++i;
            continue;
        }
        if (atLineStart && c == '#') {
            const int directiveLine = line;
            size_t name = i + 1;
            while (name < n && (source[name] == ' ' || source[name] == '\t')) {
                ++name;
            }
            size_t nameEnd = name;
            while (nameEnd < n && IsIdentChar(source[nameEnd])) {
                ++nameEnd;
            }
            const std::string_view directive = source.substr(name, nameEnd - name);
            if (directive == "if" || directive == "ifdef" || directive == "ifndef") {
                openConditionals.push_back(directiveLine);
            } else if (directive == "endif") {
                if (openConditionals.empty()) {
                    throw SourceError("", directiveLine, "#endif without #if");
                }
                clean.conditionals.emplace_back(openConditionals.back(), directiveLine);
                openConditionals.pop_back();
            }
            while (i < n && source[i] != '\n') {
                if (const size_t len = splice(i)) {
                    for (size_t k = 0; k < len; ++k) {
                        blank(i + k);
                    }
                    i += len;
                    ++line;
                    continue;
                }
                blank(i);
                ++i;
            }
            continue;
        }
        atLineStart = false;
        if (c == '/' && i + 1 < n && source[i + 1] == '/') {
            while (i < n && source[i] != '\n') {
                if (const size_t len = splice(i)) {
                    for (size_t k = 0; k < len; ++k) {
                        blank(i + k);
                    }
                    i += len;
                    ++line;
                    continue;
                }
                blank(i);
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < n && source[i + 1] == '*') {
            const int startLine = line;
            blank(i);
            blank(i + 1);
            i += 2;
            while (true) {
                if (i >= n) {
                    throw SourceError("", startLine, "unterminated /* comment");
                }
                if (source[i] == '*' && i + 1 < n && source[i + 1] == '/') {
                    blank(i);
                    blank(i + 1);
                    i += 2;
                    break;
                }
                if (source[i] == '\n') {
                    ++line;
                }
                blank(i);
                ++i;
            }
            continue;
        }
        if (c == '"' || (c == '\'' && OpensCharLiteral(source, i))) {
            ++i;
            while (true) {
                if (i >= n || source[i] == '\n') {
                    throw SourceError("", line, c == '"' ? "unterminated string literal" : "unterminated character literal");
                }
                if (source[i] == '\\' && i + 1 < n && source[i + 1] != '\n') {
                    i += 2;
                    continue;
                }
                if (source[i] == c) {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        ++i;
    }
    if (!openConditionals.empty()) {
        throw SourceError("", openConditionals.back(), "#if without #endif");
    }
    return clean;
}

class Parser {
public:
    explicit Parser(std::string_view source) : m_clean(Clean(source)), m_text(m_clean.text) {
        m_lineStarts.push_back(0);
        for (size_t i = 0; i < m_text.size(); ++i) {
            if (m_text[i] == '\n') {
                m_lineStarts.push_back(i + 1);
            }
        }
    }

    Driver Parse() {
        std::set<std::string, std::less<>> setNames;
        std::set<std::string, std::less<>> gameNames;
        while (m_pos < m_text.size()) {
            const char c = m_text[m_pos];
            if (c == '"' || (c == '\'' && OpensCharLiteral(m_text, m_pos))) {
                SkipLiteral();
                continue;
            }
            if (!IsIdentStart(c)) {
                ++m_pos;
                continue;
            }
            const size_t start = m_pos;
            const std::string_view ident = ReadIdent();
            const int line = LineOf(start);
            if (ident == "ROM_START") {
                CheckUnconditional("", line, ident);
                RomSet set = ParseRomSet(line);
                if (!setNames.insert(set.name).second) {
                    throw SourceError(set.name, line, "a second ROM_START of this set");
                }
                m_driver.romSets.push_back(std::move(set));
            } else if (ident == "ROM_END") {
                throw SourceError("", line, "ROM_END without ROM_START");
            } else if ((ident == "GAME" || ident == "GAMEL") && AtLineStart(start)) {
                CheckUnconditional("", line, ident);
                GameLine game = ParseGame(ident == "GAMEL", line);
                if (!gameNames.insert(game.name).second) {
                    throw SourceError(game.name, line, "a second GAME line of this set");
                }
                m_driver.games.push_back(std::move(game));
            }
        }
        return std::move(m_driver);
    }

private:
    enum class Region { None, Cart, Eeprom, Skipped };

    CleanSource m_clean;
    std::string_view m_text;
    std::vector<size_t> m_lineStarts;
    size_t m_pos = 0;
    Driver m_driver;

    int LineOf(size_t pos) const {
        const auto it = std::upper_bound(m_lineStarts.begin(), m_lineStarts.end(), pos);
        return static_cast<int>(it - m_lineStarts.begin());
    }

    bool AtLineStart(size_t pos) const {
        while (pos > 0 && m_text[pos - 1] != '\n') {
            if (!IsSpace(m_text[pos - 1])) {
                return false;
            }
            --pos;
        }
        return true;
    }

    void CheckUnconditional(std::string_view set, int line, std::string_view what) const {
        for (const auto &[first, last] : m_clean.conditionals) {
            if (line > first && line < last) {
                throw SourceError(set, line,
                                  std::string(what) + " inside the preprocessor conditional of line " +
                                      std::to_string(first));
            }
        }
    }

    // A conditional reaching into a ROM_START block's lines first..last would have both its branches read.
    void CheckNoConditionalIn(std::string_view set, int first, int last) const {
        for (const auto &[ifLine, endifLine] : m_clean.conditionals) {
            if (ifLine <= last && endifLine >= first) {
                throw SourceError(set, ifLine,
                                  "preprocessor conditional (#if ... #endif at line " + std::to_string(endifLine) +
                                      ") in the ROM_START block of line " + std::to_string(first));
            }
        }
    }

    void SkipLiteral() {
        const char quote = m_text[m_pos++];
        while (m_pos < m_text.size() && m_text[m_pos] != quote) {
            m_pos += m_text[m_pos] == '\\' ? 2 : 1;
        }
        ++m_pos;
    }

    std::string_view ReadIdent() {
        const size_t start = m_pos;
        while (m_pos < m_text.size() && IsIdentChar(m_text[m_pos])) {
            ++m_pos;
        }
        return m_text.substr(start, m_pos - start);
    }

    void SkipSpace() {
        while (m_pos < m_text.size() && IsSpace(m_text[m_pos])) {
            ++m_pos;
        }
    }

    bool AtOpenParen() {
        SkipSpace();
        return m_pos < m_text.size() && m_text[m_pos] == '(';
    }

    // The trimmed top-level comma-separated arguments of the parenthesised list at m_pos (none for "()").
    std::vector<std::string_view> ReadArgs(std::string_view set, std::string_view macro, int line) {
        if (!AtOpenParen()) {
            throw SourceError(set, line, std::string(macro) + " without an argument list");
        }
        std::vector<std::string_view> args;
        ++m_pos;
        size_t argStart = m_pos;
        int depth = 1;
        while (true) {
            if (m_pos >= m_text.size()) {
                throw SourceError(set, line, "unterminated argument list of " + std::string(macro));
            }
            const char c = m_text[m_pos];
            if (c == '"' || (c == '\'' && OpensCharLiteral(m_text, m_pos))) {
                SkipLiteral();
                continue;
            }
            if (c == '(') {
                ++depth;
            } else if (c == ')' && --depth == 0) {
                const std::string_view last = Trim(m_text.substr(argStart, m_pos - argStart));
                if (!args.empty() || !last.empty()) {
                    args.push_back(last);
                }
                ++m_pos;
                return args;
            } else if (c == ',' && depth == 1) {
                args.push_back(Trim(m_text.substr(argStart, m_pos - argStart)));
                argStart = m_pos + 1;
            }
            ++m_pos;
        }
    }

    static void ExpectArgs(const std::vector<std::string_view> &args, size_t count, std::string_view set,
                           std::string_view macro, int line) {
        if (args.size() != count) {
            throw SourceError(set, line,
                              std::string(macro) + " has " + std::to_string(args.size()) + " arguments, expected " +
                                  std::to_string(count));
        }
    }

    static std::string Unquote(std::string_view arg, std::string_view set, int line, std::string_view what) {
        if (arg.size() < 2 || arg.front() != '"' || arg.back() != '"') {
            throw SourceError(set, line, std::string(what) + " is not a string literal: " + std::string(arg));
        }
        std::string value;
        for (size_t i = 1; i + 1 < arg.size(); ++i) {
            char c = arg[i];
            if (c == '"') {
                throw SourceError(set, line, std::string(what) + " is not a single string literal: " + std::string(arg));
            }
            if (c == '\\') {
                c = arg[++i];
                if ((c != '\\' && c != '"') || i + 1 >= arg.size()) {
                    throw SourceError(set, line, std::string(what) + " has an unsupported escape: " + std::string(arg));
                }
            }
            value.push_back(c);
        }
        return value;
    }

    static uint32_t Number(std::string_view arg, std::string_view set, int line, std::string_view what) {
        int base = 10;
        std::string_view digits = arg;
        if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
            base = 16;
            digits.remove_prefix(2);
        } else if (digits.size() > 1 && digits[0] == '0') {
            throw SourceError(set, line, std::string(what) + " has a leading zero (octal in C): " + std::string(arg));
        }
        uint32_t value = 0;
        const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
        if (digits.empty() || ec != std::errc() || end != digits.data() + digits.size()) {
            throw SourceError(set, line, std::string(what) + " is not a number: " + std::string(arg));
        }
        return value;
    }

    static uint32_t Hex(std::string_view digits, size_t count, std::string_view set, int line, std::string_view what) {
        uint32_t value = 0;
        const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value, 16);
        if (digits.size() != count || ec != std::errc() || end != digits.data() + digits.size()) {
            throw SourceError(set, line, std::string(what) + " is not " + std::to_string(count) + " hex digits: " +
                                             std::string(digits));
        }
        return value;
    }

    // The CRC-32 of a ROM_LOAD hash argument: "[BAD_DUMP] CRC(x) SHA1(y)" (BAD_DUMP keeps x); nullopt for NO_DUMP.
    static std::optional<uint32_t> HashCrc(std::string_view hash, std::string_view set, int line) {
        const std::string bad = "unsupported ROM hash: " + std::string(hash);
        std::optional<uint32_t> crc;
        bool sha1 = false, badDump = false, noDump = false;
        size_t i = 0;
        while (true) {
            while (i < hash.size() && IsSpace(hash[i])) {
                ++i;
            }
            if (i == hash.size()) {
                break;
            }
            const size_t start = i;
            while (i < hash.size() && IsIdentChar(hash[i])) {
                ++i;
            }
            const std::string_view word = hash.substr(start, i - start);
            if (word == "NO_DUMP" && !noDump) {
                noDump = true;
            } else if (word == "BAD_DUMP" && !badDump) {
                badDump = true;
            } else if ((word == "CRC" && !crc) || (word == "SHA1" && !sha1)) {
                if (i >= hash.size() || hash[i] != '(') {
                    throw SourceError(set, line, bad);
                }
                const size_t close = hash.find(')', i);
                if (close == std::string_view::npos) {
                    throw SourceError(set, line, bad);
                }
                const std::string_view digits = Trim(hash.substr(i + 1, close - i - 1));
                if (word == "CRC") {
                    crc = Hex(digits, 8, set, line, "CRC");
                } else {
                    for (const char d : digits) {
                        if (!((d >= '0' && d <= '9') || (d >= 'a' && d <= 'f') || (d >= 'A' && d <= 'F'))) {
                            throw SourceError(set, line, bad);
                        }
                    }
                    if (digits.size() != 40) {
                        throw SourceError(set, line, bad);
                    }
                    sha1 = true;
                }
                i = close + 1;
            } else {
                throw SourceError(set, line, bad);
            }
        }
        if (noDump && !crc && !sha1 && !badDump) {
            return std::nullopt;
        }
        if (noDump || !crc || !sha1) {
            throw SourceError(set, line, bad);
        }
        return crc;
    }

    static bool IsLoad(std::string_view macro) {
        return macro == "ROM_LOAD" || macro == "ROM_LOAD16_BYTE" || macro == "ROM_LOAD16_WORD_SWAP";
    }

    static RomMacro LoadMacro(std::string_view macro) {
        if (macro == "ROM_LOAD16_BYTE") {
            return RomMacro::Load16Byte;
        }
        if (macro == "ROM_LOAD16_WORD_SWAP") {
            return RomMacro::Load16WordSwap;
        }
        return RomMacro::Load;
    }

    // A ROM_LOAD*( "file", offset, size, hash ); nullopt for NO_DUMP.
    static std::optional<RomLine> ParseLoad(std::string_view macro, const std::vector<std::string_view> &args,
                                            std::string_view set, int line) {
        ExpectArgs(args, 4, set, macro, line);
        RomLine rom;
        rom.file = Unquote(args[0], set, line, "the file name");
        rom.offset = Number(args[1], set, line, "the offset");
        rom.size = Number(args[2], set, line, "the size");
        rom.macro = LoadMacro(macro);
        rom.line = line;
        const std::optional<uint32_t> crc = HashCrc(args[3], set, line);
        if (!crc) {
            return std::nullopt;
        }
        rom.crc32 = *crc;
        return rom;
    }

    RomSet ParseRomSet(int startLine) {
        const std::vector<std::string_view> nameArgs = ReadArgs("", "ROM_START", startLine);
        ExpectArgs(nameArgs, 1, "", "ROM_START", startLine);
        if (!IsIdentifier(nameArgs[0])) {
            throw SourceError("", startLine, "ROM_START name is not an identifier: " + std::string(nameArgs[0]));
        }
        RomSet set;
        set.name = std::string(nameArgs[0]);
        set.line = startLine;
        const std::string_view name = set.name;

        Region region = Region::None;
        int eepromLine = 0;
        bool haveEepromRegion = false;
        bool reloadable = false; // the last cart line is a dumped file a ROM_RELOAD can repeat

        auto closeRegion = [&] {
            if (region == Region::Eeprom && !set.eeprom) {
                throw SourceError(name, eepromLine, "the eeprom region has no ROM_LOAD");
            }
            region = Region::None;
        };

        while (true) {
            SkipSpace();
            if (m_pos >= m_text.size()) {
                CheckNoConditionalIn(name, startLine, LineOf(m_text.size()));
                throw SourceError(name, startLine, "ROM_START without ROM_END");
            }
            const size_t start = m_pos;
            const int line = LineOf(start);
            CheckNoConditionalIn(name, startLine, line);
            if (!IsIdentStart(m_text[m_pos])) {
                throw SourceError(name, line, "unexpected '" + std::string(1, m_text[m_pos]) + "' in a ROM_START block");
            }
            const std::string_view macro = ReadIdent();
            if (macro == "ROM_END") {
                closeRegion();
                return set;
            }
            if (macro == "ROM_START" || macro == "GAME" || macro == "GAMEL") {
                throw SourceError(name, line, "ROM_END missing before " + std::string(macro));
            }
            std::vector<std::string_view> args;
            const bool hasArgs = AtOpenParen();
            if (hasArgs) {
                args = ReadArgs(name, macro, line);
            }

            if (macro.starts_with("ROM_REGION")) {
                closeRegion();
                ExpectArgs(args, 3, name, macro, line);
                const std::string tag = Unquote(args[1], name, line, "the region name");
                if (tag == "cart") {
                    if (set.hasCart) {
                        throw SourceError(name, line, "a second cart region");
                    }
                    if (macro != "ROM_REGION32_BE" || Number(args[0], name, line, "the region size") != 0x3000000) {
                        throw SourceError(name, line, "the cart region must be ROM_REGION32_BE( 0x3000000, \"cart\", ... )");
                    }
                    if (args[2] == "ROMREGION_ERASEFF") {
                        set.cartFill = 0xFF;
                    } else if (args[2] == "ROMREGION_ERASE00" || args[2] == "0") {
                        set.cartFill = 0x00;
                    } else {
                        throw SourceError(name, line, "unsupported cart region flags: " + std::string(args[2]));
                    }
                    set.hasCart = true;
                    region = Region::Cart;
                } else if (tag == "eeprom") {
                    if (haveEepromRegion) {
                        throw SourceError(name, line, "a second eeprom region");
                    }
                    if (macro != "ROM_REGION16_BE" || Number(args[0], name, line, "the region size") != 0x80) {
                        throw SourceError(name, line, "the eeprom region must be ROM_REGION16_BE( 0x80, \"eeprom\", ... )");
                    }
                    haveEepromRegion = true;
                    eepromLine = line;
                    region = Region::Eeprom;
                } else {
                    region = Region::Skipped;
                }
                continue;
            }
            if (macro == "DISK_REGION") {
                closeRegion();
                region = Region::Skipped;
                continue;
            }
            if (macro == "ROM_PARAMETER") {
                closeRegion();
                ExpectArgs(args, 2, name, macro, line);
                const std::string tag = Unquote(args[0], name, line, "the parameter name");
                if (tag != ":315_5881:key") {
                    throw SourceError(name, line, "unsupported ROM_PARAMETER " + tag);
                }
                if (set.key5881) {
                    throw SourceError(name, line, "a second 315-5881 key");
                }
                const std::string value = Unquote(args[1], name, line, "the 315-5881 key");
                set.key5881 = Hex(value, 8, name, line, "the 315-5881 key");
                continue;
            }

            switch (region) {
            case Region::Skipped: break;
            case Region::None:
                if (macro == "STV_BIOS" && !hasArgs) {
                    break;
                }
                if (macro == "ROM_DEFAULT_BIOS") {
                    ExpectArgs(args, 1, name, macro, line);
                    Unquote(args[0], name, line, "the default BIOS");
                    break;
                }
                throw SourceError(name, line, "unknown macro " + std::string(macro) + " in a ROM_START block");
            case Region::Cart:
                if (IsLoad(macro)) {
                    std::optional<RomLine> rom = ParseLoad(macro, args, name, line);
                    reloadable = rom.has_value();
                    if (rom) {
                        set.cart.push_back(std::move(*rom));
                    }
                    break;
                }
                if (macro == "ROM_RELOAD" || macro == "ROM_RELOAD_PLAIN") {
                    if (!reloadable) {
                        throw SourceError(name, line,
                                          std::string(macro) + " does not follow a dumped ROM_LOAD in the cart region");
                    }
                    ExpectArgs(args, 2, name, macro, line);
                    RomLine rom = set.cart.back();
                    rom.offset = Number(args[0], name, line, "the offset");
                    rom.size = Number(args[1], name, line, "the size");
                    rom.macro = macro == "ROM_RELOAD" ? RomMacro::Reload : RomMacro::ReloadPlain;
                    rom.line = line;
                    set.cart.push_back(std::move(rom));
                    break;
                }
                throw SourceError(name, line, std::string(macro) + " is not supported in the cart region");
            case Region::Eeprom:
                if (macro != "ROM_LOAD" && macro != "ROM_LOAD16_WORD_SWAP") {
                    throw SourceError(name, line, std::string(macro) + " is not supported in the eeprom region");
                }
                if (set.eeprom) {
                    throw SourceError(name, line, "a second " + std::string(macro) + " in the eeprom region");
                }
                {
                    std::optional<RomLine> rom = ParseLoad(macro, args, name, line);
                    if (!rom) {
                        throw SourceError(name, line, "the eeprom file is NO_DUMP");
                    }
                    if (rom->offset != 0 || rom->size != 0x80) {
                        throw SourceError(name, line, "the eeprom ROM_LOAD must load 0x80 bytes at 0");
                    }
                    set.eeprom = std::move(*rom);
                }
                break;
            }
        }
    }

    GameLine ParseGame(bool gamel, int line) {
        const std::string_view macro = gamel ? "GAMEL" : "GAME";
        const std::vector<std::string_view> args = ReadArgs("", macro, line);
        const std::string_view name = args.size() > 1 ? args[1] : std::string_view();
        ExpectArgs(args, gamel ? 12 : 11, name, macro, line);

        auto identifier = [&](std::string_view arg, std::string_view what) {
            if (!IsIdentifier(arg)) {
                throw SourceError(name, line, std::string(what) + " is not an identifier: " + std::string(arg));
            }
            return std::string(arg);
        };

        GameLine game;
        game.gamel = gamel;
        game.line = line;
        const uint32_t year = Number(args[0], name, line, "the year");
        if (args[0].starts_with("0x") || year < 1000 || year > 9999) {
            throw SourceError(name, line, "the year is not a year: " + std::string(args[0]));
        }
        game.year = static_cast<int>(year);
        game.name = identifier(args[1], "the set name");
        game.parent = args[2] == "0" ? std::string("0") : identifier(args[2], "the parent");
        game.machine = identifier(args[3], "the machine");
        game.input = identifier(args[4], "the input ports");
        game.stateClass = identifier(args[5], "the state class");
        game.init = identifier(args[6], "the init");
        game.rotation = identifier(args[7], "the rotation");
        game.company = Unquote(args[8], name, line, "the company");
        game.description = Unquote(args[9], name, line, "the description");
        if (args[10] != "0") {
            std::string_view flags = args[10];
            while (true) {
                const size_t bar = flags.find('|');
                const std::string_view flag = Trim(flags.substr(0, bar));
                if (!IsIdentifier(flag) || !flag.starts_with("MACHINE_")) {
                    throw SourceError(name, line, "unsupported machine flags: " + std::string(args[10]));
                }
                game.flags.emplace_back(flag);
                if (bar == std::string_view::npos) {
                    break;
                }
                flags.remove_prefix(bar + 1);
            }
        }
        return game;
    }
};

} // namespace

SourceError::SourceError(std::string_view set, int line, std::string_view what)
    : std::runtime_error(ErrorText(set, line, what)) {}

Driver ParseDriver(std::string_view source) {
    return Parser(source).Parse();
}

} // namespace brimir::stvgen
