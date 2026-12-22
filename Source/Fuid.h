// ============================================================================
//  JasonPark Bridge - Fuid.h
//  Deterministic 128-bit VST3 class IDs (FUID) derived from plug-in identity.
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace jpb {

struct Fuid16 {
    uint8_t b[16]{};

    bool operator==(const Fuid16& o) const {
        for (int i = 0; i < 16; ++i)
            if (b[i] != o.b[i]) return false;
        return true;
    }
    bool operator!=(const Fuid16& o) const { return !(*this == o); }
    bool isZero() const {
        for (uint8_t x : b)
            if (x != 0) return false;
        return true;
    }
};

// 128-bit deterministic hash: two independent 64-bit FNV-1a lanes with
// splitmix64 finalisation, written big-endian into the FUID bytes.
Fuid16 hashFuid128(std::string_view text);

// Stable FUID for a bridged plug-in. Depends on the plug-in's name, vendor,
// VST2 uniqueID (and the file stem only when no uniqueID exists). The DLL
// folder is deliberately excluded so moving the plug-in keeps the same ID.
Fuid16 makePluginFuid(std::string_view name, std::string_view vendor, int32_t vst2UniqueId,
                      std::string_view dllPath);

// Derives the companion (controller / auxiliary) FUID from a plug-in FUID.
Fuid16 makeDerivedFuid(const Fuid16& base, std::string_view purpose);

std::string fuidToHex(const Fuid16& id);                      // 32 uppercase hex chars
bool fuidFromHex(std::string_view hex, Fuid16& out);          // accepts lower/upper case

}  // namespace jpb
