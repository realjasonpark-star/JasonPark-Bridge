// ============================================================================
//  JasonPark Bridge - ModuleInfo.cpp
// ============================================================================
#include "ModuleInfo.h"

#include "JsonUtil.h"

namespace jpb {

std::vector<std::string> splitSubCategories(std::string_view pipeSeparated) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= pipeSeparated.size()) {
        std::size_t bar = pipeSeparated.find('|', pos);
        std::string_view part = (bar == std::string_view::npos)
                                    ? pipeSeparated.substr(pos)
                                    : pipeSeparated.substr(pos, bar - pos);
        std::size_t b = 0, e = part.size();
        while (b < e && (part[b] == ' ' || part[b] == '\t')) ++b;
        while (e > b && (part[e - 1] == ' ' || part[e - 1] == '\t')) --e;
        if (e > b) out.emplace_back(part.substr(b, e - b));
        if (bar == std::string_view::npos) break;
        pos = bar + 1;
    }
    return out;
}

std::string buildModuleInfoJson(const ModuleInfoData& data) {
    const std::vector<std::string> cats = splitSubCategories(data.subCategories);
    std::string j;
    j.reserve(1024);
    j += "{\n";
    j += "  \"Name\": \"" + jsonEscape(data.name) + "\",\n";
    j += "  \"Version\": \"" + jsonEscape(data.version) + "\",\n";
    j += "  \"Factory Info\": {\n";
    j += "    \"Vendor\": \"" + jsonEscape(data.vendor) + "\",\n";
    j += "    \"URL\": \"" + jsonEscape(data.url) + "\",\n";
    j += "    \"E-Mail\": \"" + jsonEscape(data.email) + "\",\n";
    j += "    \"Flags\": {\n";
    j += "      \"Unicode\": true,\n";
    j += "      \"Classes Discardable\": false,\n";
    j += "      \"Component Non Discardable\": false\n";
    j += "    }\n";
    j += "  },\n";
    j += "  \"Classes\": [\n";
    j += "    {\n";
    j += "      \"CID\": \"" + jsonEscape(data.componentCid) + "\",\n";
    j += "      \"Category\": \"Audio Module Class\",\n";
    j += "      \"Name\": \"" + jsonEscape(data.name) + "\",\n";
    j += "      \"Vendor\": \"" + jsonEscape(data.vendor) + "\",\n";
    j += "      \"Version\": \"" + jsonEscape(data.version) + "\",\n";
    j += "      \"SDKVersion\": \"" + jsonEscape(data.sdkVersion) + "\",\n";
    if (!cats.empty()) {
        j += "      \"Sub Categories\": [ ";
        for (std::size_t i = 0; i < cats.size(); ++i) {
            if (i) j += ", ";
            j += "\"" + jsonEscape(cats[i]) + "\"";
        }
        j += " ],\n";
    }
    j += "      \"Class Flags\": " + std::to_string(data.classFlags) + ",\n";
    j += "      \"Cardinality\": " + std::to_string(data.cardinality) + ",\n";
    j += "      \"Snapshots\": []\n";
    j += "    }\n";
    j += "  ]\n";
    j += "}\n";
    return j;
}

std::string vst3CategoriesFromVst2(int plugCategory, bool isSynth) {
    // VST2 category enum values (vst2::VstPlugCategory)
    switch (plugCategory) {
        case 2:  // kPlugCategSynth
            return "Instrument|Synth";
        case 3:  // kPlugCategAnalysis
            return "Analyzer";
        case 4:  // kPlugCategMastering
            return "Fx|Mastering";
        case 5:  // kPlugCategSpacializer
            return "Fx|Spatial";
        case 6:  // kPlugCategRoomFx
            return "Fx|Reverb";
        case 7:  // kPlugSurroundFx
            return "Fx|Surround";
        case 8:  // kPlugCategRestoration
            return "Fx|Restoration";
        case 11: // kPlugCategGenerator
            return "Instrument|Generator";
        default:
            break;
    }
    return isSynth ? "Instrument|Synth" : "Fx";
}

}  // namespace jpb
