// ============================================================================
//  JasonPark Bridge - Fuid.cpp
// ============================================================================
#include "Fuid.h"

#include <cstdio>

namespace jpb {
namespace {

inline uint64_t fnv1a64(std::string_view s, uint64_t seed) {
    uint64_t h = seed;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 0x100000001b3ULL;
    }
    return h;
}

inline uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

std::string hex32(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%08X", v);
    return std::string(buf);
}

std::string fileStem(const std::string& path) {
    std::size_t slash = path.find_last_of("\\/");
    std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
    std::size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) name.erase(dot);
    return name;
}

}  // namespace

Fuid16 hashFuid128(std::string_view text) {
    std::string lane1(text);
    std::string lane2(text);
    lane1 += "\x1F" "JPB-FUID-v2/lane-A";
    lane2 += "\x1F" "JPB-FUID-v2/lane-B";

    uint64_t h1 = splitmix64(fnv1a64(lane1, 0xCBF29CE484222325ULL));
    uint64_t h2 = splitmix64(fnv1a64(lane2, 0x84222325CBF29CE4ULL) ^ 0xA5A5A5A55A5A5A5AULL);
    Fuid16 out;
    for (int i = 0; i < 8; ++i) {
        out.b[i] = static_cast<uint8_t>((h1 >> (56 - i * 8)) & 0xFFu);
        out.b[8 + i] = static_cast<uint8_t>((h2 >> (56 - i * 8)) & 0xFFu);
    }
    if (out.isZero()) out.b[0] = 0x4A;  // never emit the reserved all-zero UID
    return out;
}

Fuid16 makePluginFuid(std::string_view name, std::string_view vendor, int32_t vst2UniqueId,
                      std::string_view dllPath, std::string_view arch) {
    std::string key = "JPB|plugin|v2|";
    key += name;
    key += "|";
    key += vendor;
    key += "|";
    key += hex32(static_cast<uint32_t>(vst2UniqueId));
    key += "|";
    key += arch;
    if (vst2UniqueId == 0) {
        key += "|";
        key += fileStem(std::string(dllPath));
    }
    return hashFuid128(key);
}

Fuid16 makeFallbackFuid(std::string_view moduleFilePathUtf8) {
    std::string key = "JPB|fallback|v2|";
    key.append(moduleFilePathUtf8.data(), moduleFilePathUtf8.size());
    return hashFuid128(key);
}

Fuid16 makeDerivedFuid(const Fuid16& base, std::string_view purpose) {
    std::string key = "JPB|derived|v1|";
    key += fuidToHex(base);
    key += "|";
    key.append(purpose.data(), purpose.size());
    return hashFuid128(key);
}

std::string fuidToHex(const Fuid16& id) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.resize(32);
    for (int i = 0; i < 16; ++i) {
        out[static_cast<std::size_t>(i * 2)] = kHex[id.b[i] >> 4];
        out[static_cast<std::size_t>(i * 2 + 1)] = kHex[id.b[i] & 0x0F];
    }
    return out;
}

bool fuidFromHex(std::string_view hex, Fuid16& out) {
    if (hex.size() != 32) return false;
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    Fuid16 tmp;
    for (int i = 0; i < 16; ++i) {
        int hi = val(hex[static_cast<std::size_t>(i * 2)]);
        int lo = val(hex[static_cast<std::size_t>(i * 2 + 1)]);
        if (hi < 0 || lo < 0) return false;
        tmp.b[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    out = tmp;
    return true;
}

}  // namespace jpb
