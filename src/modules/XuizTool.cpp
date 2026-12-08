#include "modules/XuizTool.h"

#include "core/Bytes.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <vector>

namespace x360::modules {

namespace {

using bytes::Buffer;

// XUIZ / XZP container (Xbox 360 dashboard skin, Aurora / Freestyle Dash).
//
//   0x00  "XUIZ"
//   0x04  flags/version   (u32 BE, 1 on every observed file)
//   0x08  total size      (u32 BE, equals the file size)
//   0x0C  unknown         (u32 BE, 0)
//   0x10  table size      (u32 BE, byte length of the directory table)
//   0x14  entry count     (u16 BE)
//   0x16  directory table (entry count records)
//   0x16 + table size     file data, addressed by each entry's offset
//
// Each record: length (u32 BE), offset (u32 BE, relative to the data base),
// name length in characters (u8), then the name as UTF-16 big-endian.
// File data begins at 0x16 + table size; offsets are cumulative and unpadded.
constexpr size_t kHeaderSize = 0x16;

struct Header {
    uint32_t flags = 0;
    uint32_t declaredSize = 0;
    uint32_t unknown = 0;
    uint32_t tableSize = 0;
    uint16_t entryCount = 0;
};

struct Entry {
    uint32_t length = 0;
    uint32_t offset = 0;
    std::string name;
};

Header parseHeader(const Buffer& d) {
    if (d.size() < kHeaderSize || bytes::ascii(d, 0, 4) != "XUIZ") {
        throw std::runtime_error("not an XUIZ/XZP file (bad magic)");
    }
    Header h;
    h.flags = bytes::u32be(d, 4);
    h.declaredSize = bytes::u32be(d, 8);
    h.unknown = bytes::u32be(d, 12);
    h.tableSize = bytes::u32be(d, 16);
    h.entryCount = bytes::u16be(d, 20);
    return h;
}

size_t dataBase(const Header& h) {
    return kHeaderSize + static_cast<size_t>(h.tableSize);
}

std::vector<Entry> parseEntries(const Buffer& d, const Header& h) {
    std::vector<Entry> out;
    const size_t tableStart = kHeaderSize;
    const size_t tableEnd = std::min<size_t>(tableStart + static_cast<size_t>(h.tableSize), d.size());
    size_t p = tableStart;
    out.reserve(h.entryCount);
    for (uint16_t i = 0; i < h.entryCount; ++i) {
        if (p + 9 > tableEnd) break;
        Entry e;
        e.length = bytes::u32be(d, p);
        e.offset = bytes::u32be(d, p + 4);
        const size_t nameChars = d[p + 8];
        p += 9;
        if (nameChars == 0 || p + nameChars * 2 > tableEnd) break;
        e.name = bytes::utf16be(d, p, nameChars);
        p += nameChars * 2;
        out.push_back(std::move(e));
    }
    return out;
}

bool inBounds(const Buffer& d, const Header& h, const Entry& e) {
    const size_t base = dataBase(h);
    const size_t abs = base + static_cast<size_t>(e.offset);
    return abs <= d.size() && static_cast<size_t>(e.length) <= d.size() - abs;
}

// Turn a container name into a safe path under outDir. Directory separators are
// normalized and ".." components are dropped so an archive cannot escape outDir.
std::filesystem::path entryPath(const std::filesystem::path& outDir, const std::string& name) {
    std::string norm = name;
    for (char& c : norm) {
        if (c == '\\') c = '/';
    }
    std::filesystem::path rel;
    for (const auto& part : std::filesystem::path(norm)) {
        if (part == ".." || part == "/" || part.empty()) continue;
        rel /= part;
    }
    return outDir / rel;
}

void printHeader(const Header& h, const Buffer& d) {
    std::cout << "Magic          XUIZ\n";
    std::cout << "Flags/version  " << h.flags << '\n';
    std::cout << "Declared size  " << h.declaredSize << " (file is " << d.size() << ")"
              << (h.declaredSize == d.size() ? "" : "  [MISMATCH]") << '\n';
    std::cout << "Field 0x0C     " << h.unknown << '\n';
    std::cout << "Table size     " << h.tableSize << " bytes (from 0x16 to 0x" << std::hex
              << (kHeaderSize + static_cast<size_t>(h.tableSize)) << std::dec << ")\n";
    std::cout << "Entries        " << h.entryCount << '\n';
    std::cout << "Data base      0x" << std::hex << dataBase(h) << std::dec << '\n';
}

int cmdInfo(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cerr << "usage: x360tool xuiz info <file.xzp>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const Header h = parseHeader(d);
    printHeader(h, d);

    const auto entries = parseEntries(d, h);
    uint64_t total = 0;
    size_t bad = 0;
    for (const auto& e : entries) {
        total += e.length;
        if (!inBounds(d, h, e)) ++bad;
    }
    std::cout << "Parsed entries " << entries.size() << " of " << h.entryCount
              << (entries.size() == h.entryCount ? "" : "  [TRUNCATED]") << '\n';
    std::cout << "Total payload  " << total << " bytes across " << entries.size() << " files\n";
    if (bad) std::cout << "Out of bounds  " << bad << " entries\n";
    return 0;
}

int cmdList(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cerr << "usage: x360tool xuiz list <file.xzp> [name-filter]\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const Header h = parseHeader(d);
    const auto entries = parseEntries(d, h);
    const std::string filter = a.size() > 2 ? a[2] : std::string{};

    size_t shown = 0;
    uint64_t total = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (!filter.empty() && e.name.find(filter) == std::string::npos) continue;
        std::cout << i << '\t' << e.length << "\t0x" << std::hex << e.offset << std::dec
                  << '\t' << e.name << '\n';
        total += e.length;
        ++shown;
    }
    std::cerr << shown << " of " << entries.size() << " entries, " << total << " bytes\n";
    return 0;
}

int cmdExtract(const std::vector<std::string>& a) {
    if (a.size() < 3) {
        std::cerr << "usage: x360tool xuiz extract <file.xzp> <outdir>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const Header h = parseHeader(d);
    const auto entries = parseEntries(d, h);
    const std::filesystem::path outDir(a[2]);
    const size_t base = dataBase(h);

    std::filesystem::create_directories(outDir);
    size_t files = 0, skipped = 0;
    uint64_t bytes = 0;
    for (const auto& e : entries) {
        if (e.name.empty()) continue;
        const bool isDir = e.name.back() == '\\' || e.name.back() == '/';
        const auto path = entryPath(outDir, e.name);
        if (isDir) {
            std::filesystem::create_directories(path);
            continue;
        }
        if (!inBounds(d, h, e)) {
            ++skipped;
            std::cerr << "skip (out of bounds): " << e.name << '\n';
            continue;
        }
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
        bytes::writeFile(path.string(), d.data() + base + e.offset, e.length);
        ++files;
        bytes += e.length;
    }
    std::cout << "extracted " << files << " files (" << bytes << " bytes) into " << a[2] << '\n';
    if (skipped) std::cout << "skipped " << skipped << " out-of-bounds entries\n";
    return 0;
}

void appendUtf16be(std::vector<uint8_t>& out, const std::string& s) {
    for (unsigned char c : s) {
        out.push_back(0);
        out.push_back(c);
    }
}

int cmdPack(const std::vector<std::string>& a) {
    if (a.size() < 3) {
        std::cerr << "usage: x360tool xuiz pack <indir> <out.xzp>\n";
        return 1;
    }
    const std::filesystem::path inDir(a[1]);
    if (!std::filesystem::is_directory(inDir)) {
        std::cerr << "not a directory: " << a[1] << '\n';
        return 1;
    }

    struct Item {
        std::string name;
        Buffer data;
    };
    std::vector<Item> items;
    uint64_t totalData = 0;
    for (const auto& de : std::filesystem::recursive_directory_iterator(inDir)) {
        if (!de.is_regular_file()) continue;
        std::string name = std::filesystem::relative(de.path(), inDir).generic_string();
        std::replace(name.begin(), name.end(), '/', '\\');
        if (name.size() > 255) {
            std::cerr << "skip (name too long): " << name << '\n';
            continue;
        }
        Item it;
        it.data = bytes::readFile(de.path().string());
        it.name = std::move(name);
        totalData += it.data.size();
        items.push_back(std::move(it));
    }
    std::sort(items.begin(), items.end(), [](const Item& x, const Item& y) { return x.name < y.name; });

    if (items.size() > 0xffff) {
        std::cerr << "too many files (max 65535)\n";
        return 1;
    }

    // Build the directory table, then append the data.
    std::vector<uint8_t> table;
    uint32_t cursor = 0;
    for (const auto& it : items) {
        const uint32_t len = static_cast<uint32_t>(it.data.size());
        const uint32_t off = cursor;
        const uint8_t nameChars = static_cast<uint8_t>(it.name.size());
        const uint8_t rec[9] = {
            static_cast<uint8_t>(len >> 24), static_cast<uint8_t>(len >> 16),
            static_cast<uint8_t>(len >> 8), static_cast<uint8_t>(len),
            static_cast<uint8_t>(off >> 24), static_cast<uint8_t>(off >> 16),
            static_cast<uint8_t>(off >> 8), static_cast<uint8_t>(off),
            nameChars};
        table.insert(table.end(), rec, rec + 9);
        appendUtf16be(table, it.name);
        cursor += len;
    }

    Buffer out;
    out.reserve(kHeaderSize + table.size() + static_cast<size_t>(totalData));
    const uint32_t outSize = static_cast<uint32_t>(kHeaderSize + table.size() + totalData);
    auto push32 = [&out](uint32_t v) {
        out.push_back(static_cast<uint8_t>(v >> 24));
        out.push_back(static_cast<uint8_t>(v >> 16));
        out.push_back(static_cast<uint8_t>(v >> 8));
        out.push_back(static_cast<uint8_t>(v));
    };
    out.push_back('X'); out.push_back('U'); out.push_back('I'); out.push_back('Z');
    push32(1);                                  // flags/version
    push32(outSize);                            // total size
    push32(0);                                  // unknown
    push32(static_cast<uint32_t>(table.size()));// table size
    out.push_back(static_cast<uint8_t>(items.size() >> 8));
    out.push_back(static_cast<uint8_t>(items.size()));
    out.insert(out.end(), table.begin(), table.end());
    for (const auto& it : items) out.insert(out.end(), it.data.begin(), it.data.end());

    bytes::writeFile(a[2], out.data(), out.size());
    std::cout << "packed " << items.size() << " files (" << totalData << " bytes) into " << a[2]
              << " (" << out.size() << " bytes)\n";
    return 0;
}

int cmdDump(const std::vector<std::string>& a) {
    if (a.size() < 4) {
        std::cerr << "usage: x360tool xuiz dump <file.xzp> <offset> <length>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const size_t off = std::stoul(a[2], nullptr, 0);
    const size_t len = std::stoul(a[3], nullptr, 0);
    std::cout << bytes::hexDump(d, off, len);
    return 0;
}

} // namespace

void XuizTool::printHelp() const {
    std::cout << "  xuiz info    <file.xzp>                header + entry table summary\n"
                 "  xuiz list    <file.xzp> [filter]       list entries (index, size, offset, name)\n"
                 "  xuiz extract <file.xzp> <outdir>       extract every entry to its real name\n"
                 "  xuiz pack    <indir> <out.xzp>         build an .xzp from a folder\n"
                 "  xuiz dump    <file.xzp> <off> <len>    hex dump\n";
}

int XuizTool::run(const CommandContext& ctx) {
    if (ctx.args.empty()) {
        printHelp();
        return 0;
    }
    const std::string& cmd = ctx.args[0];
    try {
        if (cmd == "info") return cmdInfo(ctx.args);
        if (cmd == "list") return cmdList(ctx.args);
        if (cmd == "extract") return cmdExtract(ctx.args);
        if (cmd == "pack") return cmdPack(ctx.args);
        if (cmd == "dump") return cmdDump(ctx.args);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
    std::cerr << "unknown xuiz command: " << cmd << '\n';
    printHelp();
    return 1;
}

} // namespace x360::modules
