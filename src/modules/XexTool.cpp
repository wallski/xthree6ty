#include "modules/XexTool.h"

#include "core/Bytes.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>

namespace x360::modules {

namespace {

using bytes::Buffer;

struct XexHeader {
    uint32_t moduleFlags = 0;
    uint32_t peDataOffset = 0;
    uint32_t securityOffset = 0;
    uint32_t optionalCount = 0;
};

XexHeader parseHeader(const Buffer& d) {
    if (d.size() < 24 || bytes::ascii(d, 0, 4) != "XEX2") {
        throw std::runtime_error("not an XEX2 file (bad magic)");
    }
    XexHeader h;
    h.moduleFlags = bytes::u32be(d, 4);
    h.peDataOffset = bytes::u32be(d, 8);
    h.securityOffset = bytes::u32be(d, 16);
    h.optionalCount = bytes::u32be(d, 20);
    return h;
}

// Optional header key -> friendly name. The key is the full 32-bit id (e.g.
// 0x00040006); its low byte additionally encodes the size class.
const char* optName(uint32_t key) {
    switch (key) {
        case 0x000002FF: return "ResourceInfo";
        case 0x000003FF: return "FileFormatInfo";
        case 0x00000405: return "BaseReference";
        case 0x000005FF: return "DeltaPatchDescriptor";
        case 0x000080FF: return "BoundingPath";
        case 0x00008105: return "DeviceID";
        case 0x00010001: return "OriginalBaseAddress";
        case 0x00010100: return "EntryPoint";
        case 0x00010201: return "ImageBaseAddress";
        case 0x000103FF: return "ImportLibraries";
        case 0x00018002: return "ChecksumTimestamp";
        case 0x00018102: return "EnabledForCallcap";
        case 0x00018200: return "EnabledForFastcap";
        case 0x000183FF: return "OriginalPEName";
        case 0x000200FF: return "StaticLibraries";
        case 0x00020104: return "TLSInfo";
        case 0x00020200: return "DefaultStackSize";
        case 0x00020301: return "DefaultFilesystemCacheSize";
        case 0x00020401: return "DefaultHeapSize";
        case 0x00028002: return "PageHeapSizeAndFlags";
        case 0x00030000: return "SystemFlags";
        case 0x00040006: return "ExecutionInfo";
        case 0x000401FF: return "ServiceIDList";
        case 0x00040201: return "TitleWorkspaceSize";
        case 0x00040310: return "GameRatings";
        case 0x00040404: return "LANKey";
        case 0x000405FF: return "Xbox360Logo";
        case 0x000406FF: return "MultidiscMediaIDs";
        case 0x000407FF: return "AlternateTitleIDs";
        case 0x00040801: return "AdditionalTitleMemory";
        case 0x00E10402: return "ExportsByName";
        default: return nullptr;
    }
}

// XEX version word: major:4 | minor:4 | build:16 | qfe:8.
std::string versionStr(uint32_t v) {
    return std::to_string(v & 0xf) + "." + std::to_string((v >> 4) & 0xf) + "." +
           std::to_string((v >> 8) & 0xffff) + "." + std::to_string((v >> 24) & 0xff);
}

void printExecutionInfo(const Buffer& d, size_t off) {
    if (off + 0x18 > d.size()) {
        std::cout << "    (execution info out of range)\n";
        return;
    }
    std::cout << "    Title ID      " << bytes::hex(bytes::u32be(d, off + 0x0c)) << '\n'
              << "    Media ID      " << bytes::hex(bytes::u32be(d, off)) << '\n'
              << "    Version       " << versionStr(bytes::u32be(d, off + 4))
              << " (base " << versionStr(bytes::u32be(d, off + 8)) << ")\n"
              << "    Platform      " << static_cast<unsigned>(d[off + 0x10])
              << "  exec " << static_cast<unsigned>(d[off + 0x11]) << '\n'
              << "    Disc          " << static_cast<unsigned>(d[off + 0x12])
              << " of " << static_cast<unsigned>(d[off + 0x13]) << '\n'
              << "    Savegame ID   " << bytes::hex(bytes::u32be(d, off + 0x14)) << '\n';
}

void printImportLibraries(const Buffer& d, size_t off) {
    if (off + 12 > d.size()) {
        std::cout << "    (import libraries out of range)\n";
        return;
    }
    const uint32_t total = bytes::u32be(d, off);
    const uint32_t count = bytes::u32be(d, off + 8);
    const size_t end = std::min<size_t>(off + (total ? total : 0x400), d.size());
    std::cout << "    " << count << " import libraries:\n";
    size_t p = off + 12;
    for (uint32_t i = 0; i < count && p < end; ++i) {
        size_t q = p;
        while (q < end && d[q] != 0) ++q;
        if (q == p) break;
        std::cout << "      " << std::string(reinterpret_cast<const char*>(d.data() + p), q - p) << '\n';
        p = q + 1;
    }
}

void printPeName(const Buffer& d, size_t off) {
    if (off + 4 > d.size()) return;
    size_t p = off + 4;
    size_t q = p;
    while (q < d.size() && d[q] != 0 && q - p < 260) ++q;
    if (q > p) {
        std::cout << "    PE name       "
                  << std::string(reinterpret_cast<const char*>(d.data() + p), q - p) << '\n';
    }
}

void printFileFormat(const Buffer& d, size_t off) {
    if (off + 8 > d.size()) return;
    static const char* enc[] = {"none", "encrypted"};
    static const char* comp[] = {"none", "basic(raw blocks)", "LZX", "delta"};
    const uint16_t e = bytes::u16be(d, off + 4);
    const uint16_t c = bytes::u16be(d, off + 6);
    std::cout << "    Encryption    " << (e < 2 ? enc[e] : "?") << '\n'
              << "    Compression   " << (c < 4 ? comp[c] : "?") << '\n';
}

void printStrings(const Buffer& d, size_t maxStrings) {
    size_t shown = 0;
    std::string run;
    for (size_t i = 0; i < d.size() && shown < maxStrings; ++i) {
        const uint8_t c = d[i];
        if (c >= 0x20 && c <= 0x7e) {
            run.push_back(static_cast<char>(c));
        } else {
            if (run.size() >= 5) {
                std::cout << "  0x" << std::hex << (i - run.size()) << std::dec << "  " << run << '\n';
                ++shown;
            }
            run.clear();
        }
    }
}

int cmdInfo(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cerr << "usage: x360tool xex info <file.xex>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const XexHeader h = parseHeader(d);

    std::cout << "Magic            XEX2\n";
    std::cout << "Module flags     " << h.moduleFlags << " (0x" << std::hex << h.moduleFlags << std::dec << ")\n";
    std::cout << "PE data offset   0x" << std::hex << h.peDataOffset << std::dec << '\n';
    std::cout << "Security offset  0x" << std::hex << h.securityOffset << std::dec << '\n';
    std::cout << "Optional headers " << h.optionalCount << '\n';
    std::cout << "File size        " << d.size() << '\n';

    const uint64_t optBytes = static_cast<uint64_t>(h.optionalCount) * 8;
    if (24 + optBytes <= d.size()) {
        std::cout << "\nOPTIONAL HEADERS\n";
        for (uint32_t i = 0; i < h.optionalCount; ++i) {
            const size_t off = 24 + static_cast<size_t>(i) * 8;
            const uint32_t key = bytes::u32be(d, off);
            const uint32_t value = bytes::u32be(d, off + 4);
            const uint8_t cls = static_cast<uint8_t>(key & 0xff);
            const char* name = optName(key);
            std::cout << "  [" << i << "] " << (name ? name : "unknown")
                      << " (id " << bytes::hex(key, 6) << ") ";
            if (cls == 0x00 || cls == 0x01) {
                std::cout << "value " << bytes::hex(value) << '\n';
            } else {
                std::cout << "offset " << bytes::hex(value);
                if (cls != 0xff) std::cout << " size " << static_cast<unsigned>(cls) * 4;
                std::cout << '\n';
                if (value < d.size()) {
                    if (key == 0x00040006) printExecutionInfo(d, value);
                    else if (key == 0x000103FF) printImportLibraries(d, value);
                    else if (key == 0x000183FF) printPeName(d, value);
                    else if (key == 0x000003FF) printFileFormat(d, value);
                }
            }
        }
    }

    const size_t sec = std::min<size_t>(h.securityOffset, d.size());
    if (sec + 64 <= d.size()) {
        std::cout << "\nSECURITY INFO AREA (first 64 bytes)\n";
        std::cout << bytes::hexDump(d, sec, 64);
    }
    return 0;
}

int cmdStrings(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cerr << "usage: x360tool xex strings <file.xex> [count]\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const size_t max = a.size() > 2 ? std::stoul(a[2]) : 60;
    printStrings(d, max);
    return 0;
}

int cmdDump(const std::vector<std::string>& a) {
    if (a.size() < 4) {
        std::cerr << "usage: x360tool xex dump <file.xex> <offset> <length>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const size_t off = std::stoul(a[2], nullptr, 0);
    const size_t len = std::stoul(a[3], nullptr, 0);
    std::cout << bytes::hexDump(d, off, len);
    return 0;
}

} // namespace

void XexTool::printHelp() const {
    std::cout << "  xex info    <file.xex>            header + optional headers + security area\n"
                 "  xex strings <file.xex> [count]    printable strings (PE name, imports, ...)\n"
                 "  xex dump    <file.xex> <off> <len> hex dump\n";
}

int XexTool::run(const CommandContext& ctx) {
    if (ctx.args.empty()) {
        printHelp();
        return 0;
    }
    const std::string& cmd = ctx.args[0];
    try {
        if (cmd == "info") return cmdInfo(ctx.args);
        if (cmd == "strings") return cmdStrings(ctx.args);
        if (cmd == "dump") return cmdDump(ctx.args);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
    std::cerr << "unknown xex command: " << cmd << '\n';
    printHelp();
    return 1;
}

} // namespace x360::modules
