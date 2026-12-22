// ============================================================================
//  JasonPark Bridge - PeUtil.h
//  Portable PE header / export table parser used to pre-filter .dll files.
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace jpb {

enum class PeArch : uint8_t {
    Unknown = 0,
    X86 = 1,   // IMAGE_FILE_MACHINE_I386 (0x014c)
    X64 = 2    // IMAGE_FILE_MACHINE_AMD64 (0x8664)
};

struct PeInfo {
    bool valid = false;
    PeArch arch = PeArch::Unknown;
    uint16_t machine = 0;
    uint16_t optionalMagic = 0;
    bool isDll = false;
    bool hasExportDirectory = false;
    std::vector<std::string> exports;
    bool hasVst2Entry = false;   // exports "VSTPluginMain" or "main"
    std::string error;
};

inline constexpr uint16_t kMachineI386  = 0x014C;
inline constexpr uint16_t kMachineAmd64 = 0x8664;
inline constexpr uint16_t kOptionalPe32  = 0x010B;
inline constexpr uint16_t kOptionalPe32Plus = 0x020B;

// Parses a PE image from memory. Never reads out of bounds.
bool parsePe(const uint8_t* data, std::size_t size, PeInfo& out);

const char* peArchName(PeArch arch);

}  // namespace jpb
