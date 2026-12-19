#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rlrsfx {

struct IpkEntry {
    uint64_t offset{};
    uint32_t size{};
};

using IpkIndex = std::unordered_map<std::string, IpkEntry>;

inline uint32_t ReadIpkU32(const uint8_t* bytes) {
    return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) |
           (uint32_t(bytes[2]) << 8) | uint32_t(bytes[3]);
}

inline bool ReadIpkIndex(FILE* archive, IpkIndex& index) {
    constexpr uint32_t headerSize = 48;
    constexpr uint32_t maxDirectorySize = 64 * 1024 * 1024;
    constexpr uint32_t ipkMagic = 0x50EC12BAu;
    constexpr uint32_t legendsIpkVersion = 5;
    if (_fseeki64(archive, 0, SEEK_END) != 0) return false;
    const auto fileSize = _ftelli64(archive);
    if (fileSize < headerSize || _fseeki64(archive, 0, SEEK_SET) != 0) return false;

    uint8_t header[headerSize];
    if (fread(header, 1, sizeof(header), archive) != sizeof(header) ||
        ReadIpkU32(header) != ipkMagic || ReadIpkU32(header + 4) != legendsIpkVersion) {
        return false;
    }
    const uint32_t dataStart = ReadIpkU32(header + 12);
    const uint32_t count = ReadIpkU32(header + 16);
    if (dataStart < headerSize || dataStart > fileSize || dataStart > maxDirectorySize ||
        count > (dataStart - headerSize) / 44) {
        return false;
    }

    std::vector<uint8_t> table(dataStart - headerSize);
    if (fread(table.data(), 1, table.size(), archive) != table.size()) return false;
    size_t cursor = 0;
    const auto readString = [&](std::string_view& text) {
        if (table.size() - cursor < 4) return false;
        const uint32_t length = ReadIpkU32(table.data() + cursor);
        cursor += 4;
        if (length > table.size() - cursor) return false;
        text = std::string_view(reinterpret_cast<const char*>(table.data() + cursor), length);
        cursor += length;
        return true;
    };

    constexpr std::string_view suffix = ".wav.ckd";
    for (uint32_t i = 0; i < count; ++i) {
        if (table.size() - cursor < 28) return false;
        const auto* entry = table.data() + cursor;
        const uint32_t size = ReadIpkU32(entry + 4);
        const uint32_t packedSize = ReadIpkU32(entry + 8);
        const uint64_t offset = (uint64_t(ReadIpkU32(entry + 20)) << 32) | ReadIpkU32(entry + 24);
        cursor += 28;

        std::string_view dir, name;
        if (!readString(dir) || !readString(name) || table.size() - cursor < 8) return false;
        cursor += 8;
        if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') std::swap(dir, name);
        if (name.size() <= suffix.size() || packedSize != 0 || size == 0) continue;
        const uint64_t dataSize = uint64_t(fileSize) - dataStart;
        if (offset > dataSize || size > dataSize - offset) continue;

        std::string path(dir);
        path.append(name);
        for (char& ch : path) {
            if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
            if (ch == '\\') ch = '/';
        }
        const size_t sound = path.find("/sound/");
        if (sound == std::string::npos ||
            path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0) {
            continue;
        }
        const size_t start = sound + sizeof("/sound/") - 1;
        if (start + suffix.size() >= path.size()) continue;
        index.emplace(path.substr(start, path.size() - start - suffix.size()),
                      IpkEntry{dataStart + offset, size});
    }
    return true;
}

}  // namespace rlrsfx

