// ============================================================================
//  JasonPark Bridge - ModuleInfo.h
//  VST 3.8.0 moduleinfo.json generator (single-component wrapper bundle).
// ============================================================================
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace jpb {

struct ModuleInfoData {
    std::string name;             // plug-in display name
    std::string version = "1.0.0";
    std::string vendor;
    std::string url = "https://github.com/realjasonpark-star";
    std::string email;
    std::string componentCid;     // 32 hex chars (FUID), uppercase
    std::string subCategories = "Fx";  // pipe separated: "Fx" / "Instrument|Synth"
    std::string sdkVersion = "VST 3.8.0";
    int32_t cardinality = 0x7FFFFFFF;
    uint32_t classFlags = 0;
};

// Splits "Instrument|Synth" into {"Instrument", "Synth"}; trims blanks.
std::vector<std::string> splitSubCategories(std::string_view pipeSeparated);

// Builds a VST 3.8.0 moduleinfo.json document (JSON with UTF-8 names).
std::string buildModuleInfoJson(const ModuleInfoData& data);

// Maps a VST2 plug-in category / synth flag to VST3 sub-categories.
std::string vst3CategoriesFromVst2(int plugCategory, bool isSynth);

}  // namespace jpb
