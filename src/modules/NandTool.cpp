#include "modules/NandTool.h"

#include "core/Bytes.h"

#include <array>
#include <iostream>
#include <string>

namespace x360::modules {

namespace {

using bytes::Buffer;

uint32_t crc32(const uint8_t* data, size_t len) {
    static std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
    }
    return crc ^ 0xffffffffu;
}

std::string sizeLabel(size_t n) {
    if (n == 16u * 1024u * 1024u) return "16 MiB (standard retail NAND)";
    if (n == 512u * 1024u * 1024u) return "512 MiB (large NAND)";
    if (n == 4u * 1024u * 1024u) return "4 MiB";
    return "unusual size";
}

// Every Xbox 360 bootloader (CB/CD/CE/CF/CG and devkit SB/SC/SD/SE) begins with
// a 0x20-byte header: 2-char name, build/version words, entry point at +0x08,
// length at +0x0C and a 16-byte salt/key at +0x10. A bare 2-byte "CB" match is
// meaningless, so only accept it when the whole header is coherent.
struct BootHeader {
    char name[3] = {0, 0, 0};
    uint16_t build = 0;
    uint16_t version = 0;
    uint16_t flags = 0;
    uint32_t entry = 0;
    uint32_t length = 0;
};

bool validBootHeader(const Buffer& d, size_t o, BootHeader& h) {
    if (o + 0x20 > d.size()) return false;
    const uint8_t c0 = d[o];
    const uint8_t c1 = d[o + 1];
    if (c0 < 'A' || c0 > 'Z' || c1 < 'A' || c1 > 'Z') return false;
    const uint32_t length = bytes::u32be(d, o + 0x0c);
    if (length < 0x40 || length > 0x01000000u) return false;
    if ((length & 0xfu) != 0) return false;  // bootloaders are 0x10-aligned
    if (bytes::u32be(d, o + 0x08) == 0xffffffffu) return false;
    bool allFF = true, all00 = true;
    for (size_t i = 0x10; i < 0x20; ++i) {
        if (d[o + i] != 0xff) allFF = false;
        if (d[o + i] != 0x00) all00 = false;
    }
    if (allFF || all00) return false;
    h.name[0] = static_cast<char>(c0);
    h.name[1] = static_cast<char>(c1);
    h.build = bytes::u16be(d, o + 0x02);
    h.version = bytes::u16be(d, o + 0x04);
    h.flags = bytes::u16be(d, o + 0x06);
    h.entry = bytes::u32be(d, o + 0x08);
    h.length = length;
    return true;
}

int cmdInfo(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cerr << "usage: x360tool nand info <dump.bin>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    std::cout << "File            " << a[1] << '\n';
    std::cout << "Size            " << d.size() << " bytes  (" << sizeLabel(d.size()) << ")\n";
    std::cout << "CRC32           0x" << std::hex << crc32(d.data(), d.size()) << std::dec << '\n';

    const size_t block = 0x20000; // 128 KiB NAND block
    if (d.size() >= block) {
        size_t erased = 0;
        for (size_t off = 0; off + block <= d.size(); off += block) {
            bool allFF = true;
            for (size_t i = 0; i < block; i += 256) {
                if (d[off + i] != 0xff) { allFF = false; break; }
            }
            if (allFF) ++erased;
        }
        std::cout << "Blocks          " << (d.size() / block) << " x 128 KiB, ~" << erased << " look erased\n";
    }

    const std::string needles[] = {"XELL", "xell", "dashlaunch", "Aurora", "FSD", "XBOX"};
    std::cout << "\nMARKERS\n";
    for (const auto& needle : needles) {
        size_t count = 0;
        size_t first = std::string::npos;
        for (size_t i = 0; i + needle.size() <= d.size(); ++i) {
            bool hit = true;
            for (size_t j = 0; j < needle.size(); ++j) {
                if (d[i + j] != static_cast<uint8_t>(needle[j])) { hit = false; break; }
            }
            if (hit) {
                if (first == std::string::npos) first = i;
                ++count;
                if (count > 1000) break;
            }
        }
        if (count) {
            std::cout << "  " << needle << "  x" << count;
            if (first != std::string::npos) {
                std::cout << "  first @ 0x" << std::hex << first << std::dec;
            }
            std::cout << '\n';
        }
    }

    // CB/CD/CE/... are 2-char names; only treat a match as a bootloader when it
    // is the start of a coherent 0x20-byte bootloader header (entry, length, salt).
    std::cout << "\nBOOTLOADERS (validated headers)\n";
    static const char* bnames[] = {"CB", "CD", "CE", "CF", "CG", "SB", "SC", "SD", "SE"};
    bool anyBoot = false;
    for (const char* nm : bnames) {
        const uint8_t b0 = static_cast<uint8_t>(nm[0]);
        const uint8_t b1 = static_cast<uint8_t>(nm[1]);
        size_t hits = 0;
        for (size_t i = 0; i + 0x20 <= d.size(); ++i) {
            if (d[i] != b0 || d[i + 1] != b1) continue;
            BootHeader h;
            if (!validBootHeader(d, i, h)) continue;
            std::cout << "  " << h.name << " @ 0x" << std::hex << i << std::dec
                      << "  build " << h.build << "  ver " << h.version
                      << "  entry 0x" << std::hex << h.entry << std::dec
                      << "  len 0x" << std::hex << h.length << std::dec << '\n';
            anyBoot = true;
            if (++hits >= 8) break;
        }
    }
    if (!anyBoot) std::cout << "  (none found)\n";
    return 0;
}

int cmdCompare(const std::vector<std::string>& a) {
    if (a.size() < 3) {
        std::cerr << "usage: x360tool nand compare <flashdmp.bin> <updflash.bin>\n";
        return 1;
    }
    const Buffer x = bytes::readFile(a[1]);
    const Buffer y = bytes::readFile(a[2]);
    std::cout << "sizes: " << x.size() << " vs " << y.size() << '\n';
    const size_t n = std::min(x.size(), y.size());
    size_t diffs = 0;
    size_t first = std::string::npos;
    size_t last = 0;
    for (size_t i = 0; i < n; ++i) {
        if (x[i] != y[i]) {
            ++diffs;
            if (first == std::string::npos) first = i;
            last = i;
        }
    }
    std::cout << "differing bytes: " << diffs << " of " << n << '\n';
    if (first != std::string::npos) {
        std::cout << "first diff: 0x" << std::hex << first << "  last: 0x" << last << std::dec << '\n';
    }
    return 0;
}

int cmdStrings(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cerr << "usage: x360tool nand strings <dump.bin> [count]\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    const size_t max = a.size() > 2 ? std::stoul(a[2]) : 60;
    size_t shown = 0;
    std::string run;
    for (size_t i = 0; i < d.size() && shown < max; ++i) {
        const uint8_t c = d[i];
        if (c >= 0x20 && c <= 0x7e) {
            run.push_back(static_cast<char>(c));
        } else {
            if (run.size() >= 6) {
                std::cout << "0x" << std::hex << (i - run.size()) << std::dec << "  " << run << '\n';
                ++shown;
            }
            run.clear();
        }
    }
    return 0;
}

int cmdDump(const std::vector<std::string>& a) {
    if (a.size() < 4) {
        std::cerr << "usage: x360tool nand dump <dump.bin> <offset> <length>\n";
        return 1;
    }
    const Buffer d = bytes::readFile(a[1]);
    std::cout << bytes::hexDump(d, std::stoul(a[2], nullptr, 0), std::stoul(a[3], nullptr, 0));
    return 0;
}

} // namespace

void NandTool::printHelp() const {
    std::cout << "  nand info    <dump.bin>                     size, CRC32, block map, markers\n"
                 "  nand compare <flashdmp.bin> <updflash.bin>  byte-level diff\n"
                 "  nand strings <dump.bin> [count]             printable strings\n"
                 "  nand dump    <dump.bin> <offset> <length>   hex dump\n";
}

int NandTool::run(const CommandContext& ctx) {
    if (ctx.args.empty()) {
        printHelp();
        return 0;
    }
    const std::string& cmd = ctx.args[0];
    try {
        if (cmd == "info") return cmdInfo(ctx.args);
        if (cmd == "compare") return cmdCompare(ctx.args);
        if (cmd == "strings") return cmdStrings(ctx.args);
        if (cmd == "dump") return cmdDump(ctx.args);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
    std::cerr << "unknown nand command: " << cmd << '\n';
    printHelp();
    return 1;
}

} // namespace x360::modules
