// ============================================================================
//  JasonPark Bridge - PeUtil.cpp
// ============================================================================
#include "PeUtil.h"

#include <algorithm>

namespace jpb {
namespace {

inline uint16_t rd16(const uint8_t* p, std::size_t off) {
    return static_cast<uint16_t>(p[off] | (static_cast<uint16_t>(p[off + 1]) << 8));
}
inline uint32_t rd32(const uint8_t* p, std::size_t off) {
    return static_cast<uint32_t>(p[off]) | (static_cast<uint32_t>(p[off + 1]) << 8) |
           (static_cast<uint32_t>(p[off + 2]) << 16) | (static_cast<uint32_t>(p[off + 3]) << 24);
}

struct Section {
    uint32_t virtualAddress;
    uint32_t virtualSize;
    uint32_t rawSize;
    uint32_t rawPointer;
};

}  // namespace

bool parsePe(const uint8_t* data, std::size_t size, PeInfo& out) {
    out = PeInfo{};
    if (!data || size < 64) {
        out.error = "file too small for DOS header";
        return false;
    }
    if (data[0] != 'M' || data[1] != 'Z') {
        out.error = "missing MZ signature";
        return false;
    }
    const uint32_t peOff = rd32(data, 0x3C);
    if (peOff < 64 || static_cast<std::size_t>(peOff) + 24 > size) {
        out.error = "e_lfanew out of range";
        return false;
    }
    if (data[peOff] != 'P' || data[peOff + 1] != 'E' || data[peOff + 2] != 0 ||
        data[peOff + 3] != 0) {
        out.error = "missing PE signature";
        return false;
    }

    out.machine = rd16(data, peOff + 4);
    const uint16_t numberOfSections = rd16(data, peOff + 6);
    const uint16_t sizeOfOptionalHeader = rd16(data, peOff + 20);
    const uint16_t characteristics = rd16(data, peOff + 22);
    out.isDll = (characteristics & 0x2000) != 0;

    if (out.machine == kMachineI386) out.arch = PeArch::X86;
    else if (out.machine == kMachineAmd64) out.arch = PeArch::X64;

    const std::size_t optOff = static_cast<std::size_t>(peOff) + 24;
    if (sizeOfOptionalHeader < 96 || optOff + sizeOfOptionalHeader > size) {
        out.error = "optional header out of range";
        return false;
    }
    out.optionalMagic = rd16(data, optOff);
    if (out.optionalMagic == kOptionalPe32Plus) {
        if (out.arch == PeArch::Unknown) out.arch = PeArch::X64;
    } else if (out.optionalMagic == kOptionalPe32) {
        if (out.arch == PeArch::Unknown) out.arch = PeArch::X86;
    } else {
        out.error = "unknown optional header magic";
        return false;
    }
    // machine and optional-header flavour must agree
    if ((out.arch == PeArch::X86 && out.optionalMagic != kOptionalPe32) ||
        (out.arch == PeArch::X64 && out.optionalMagic != kOptionalPe32Plus)) {
        out.error = "machine / optional header mismatch";
        return false;
    }

    const std::size_t secTableOff = optOff + sizeOfOptionalHeader;
    if (static_cast<std::size_t>(numberOfSections) > 256 ||
        secTableOff + static_cast<std::size_t>(numberOfSections) * 40 > size) {
        out.error = "section table out of range";
        return false;
    }
    std::vector<Section> sections;
    sections.reserve(numberOfSections);
    for (uint16_t i = 0; i < numberOfSections; ++i) {
        const std::size_t so = secTableOff + static_cast<std::size_t>(i) * 40;
        Section s{};
        s.virtualSize = rd32(data, so + 8);
        s.virtualAddress = rd32(data, so + 12);
        s.rawSize = rd32(data, so + 16);
        s.rawPointer = rd32(data, so + 20);
        sections.push_back(s);
    }

    auto rvaToOffset = [&](uint32_t rva, std::size_t& outOff) -> bool {
        for (const Section& s : sections) {
            const uint32_t span = std::max(s.virtualSize, s.rawSize);
            if (rva >= s.virtualAddress && rva < s.virtualAddress + span) {
                const std::size_t off = static_cast<std::size_t>(s.rawPointer) + (rva - s.virtualAddress);
                if (off >= size) return false;
                outOff = off;
                return true;
            }
        }
        return false;
    };

    const bool pe32Plus = (out.optionalMagic == kOptionalPe32Plus);
    const std::size_t numDirsOff = optOff + (pe32Plus ? 108 : 92);
    const std::size_t dirOff = optOff + (pe32Plus ? 112 : 96);
    uint32_t exportRva = 0;
    if (numDirsOff + 4 <= optOff + sizeOfOptionalHeader && rd32(data, numDirsOff) > 0 &&
        dirOff + 8 <= optOff + sizeOfOptionalHeader) {
        exportRva = rd32(data, dirOff);
    }

    out.valid = (out.arch != PeArch::Unknown);
    if (!out.valid) {
        out.error = "unsupported machine";
        return false;
    }

    if (exportRva != 0) {
        std::size_t expOff = 0;
        if (rvaToOffset(exportRva, expOff) && expOff + 40 <= size) {
            const uint32_t numberOfNames = rd32(data, expOff + 24);
            const uint32_t addressOfNames = rd32(data, expOff + 32);
            std::size_t namesOff = 0;
            if (numberOfNames > 0 && rvaToOffset(addressOfNames, namesOff)) {
                out.hasExportDirectory = true;
                const uint32_t maxNames = std::min<uint32_t>(numberOfNames, 512);
                for (uint32_t i = 0; i < maxNames; ++i) {
                    const std::size_t entOff = namesOff + static_cast<std::size_t>(i) * 4;
                    if (entOff + 4 > size) break;
                    const uint32_t nameRva = rd32(data, entOff);
                    std::size_t nameOff = 0;
                    if (!rvaToOffset(nameRva, nameOff)) continue;
                    std::string name;
                    for (std::size_t k = nameOff; k < size && name.size() < 128; ++k) {
                        if (data[k] == 0) break;
                        name.push_back(static_cast<char>(data[k]));
                    }
                    if (name.empty()) continue;
                    if (name == "VSTPluginMain" || name == "main") out.hasVst2Entry = true;
                    out.exports.push_back(std::move(name));
                }
            }
        }
    }
    return true;
}

const char* peArchName(PeArch arch) {
    switch (arch) {
        case PeArch::X86: return "x86";
        case PeArch::X64: return "x64";
        default: return "unknown";
    }
}

}  // namespace jpb
