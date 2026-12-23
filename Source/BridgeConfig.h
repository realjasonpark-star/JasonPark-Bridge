// ============================================================================
//  JasonPark Bridge - BridgeConfig.h
//  bridge.ini reader/writer (UTF-8). Pure C++, platform independent, testable.
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace jpb {

struct BridgeConfig {
    std::string dllPath;      // absolute path to the 32-bit or 64-bit VST2 .dll
    std::string arch;         // "x86" or "x64"
    std::string name;         // display name exposed to the VST3 host
    std::string vendor;       // vendor exposed to the VST3 host
    std::string uid;          // 32 hex characters (deterministic FUID)
    std::string category;     // VST3 sub-categories, pipe separated: "Fx", "Instrument|Synth"
    int inputs = 2;
    int outputs = 2;
    bool doublePrecision = false;
    bool sandboxX64 = false;
    // v1.3 editor window mode:
    //   "detached" (default, STABLE MODE): the 32-bit helper opens the plug-in
    //              editor in its own top-level floating window (jBridge style).
    //              The host slot only carries a small in-process control panel
    //              with an "Open / Show Plugin Editor" button. No cross-process
    //              SetParent, so no black frames / DPI fights / host crashes.
    //   "embedded" (v1.2.2 behaviour): the helper-owned container is attached
    //              into the host window with SetParent.
    std::string editorMode = "detached";

    // Optional metadata (written by the builder, used as fallback before the
    // helper reports live values and to build moduleinfo.json)
    std::string version = "1.0.0";
    std::string product;
    int32_t vst2UniqueId = 0;
    int numParams = 0;
    int numPrograms = 0;
    uint32_t vst2Flags = 0;
    int32_t vendorVersion = 0;
    int plugCategory = 0;
    bool isSynth = false;
    bool hasEditor = false;
    int initialDelay = 0;
    int tailSize = 0;
    int editorWidth = 0;
    int editorHeight = 0;
    int rtTimeoutMs = 250;
    int ctrlTimeoutMs = 5000;

    // Folder that contains JasonParkBridgeHelper32.exe / Helper64.exe (the
    // Builder's install directory). Used as a fallback when the helper is not
    // placed next to the bridged .vst3 file.
    std::string helperDir;
};

// Parses bridge.ini text. Accepts an optional UTF-8 BOM, LF or CRLF line ends,
// [sections] (ignored for key lookup), '#'/';' comments, quoted values with
// backslash escapes and unquoted Windows paths with spaces.
bool parseBridgeIni(std::string_view text, BridgeConfig& out, std::string* error = nullptr);

// Serialises a config. Every string value is double-quoted and escaped, so
// Korean text, spaces, '=' ';' '#' and backslashes round-trip losslessly.
std::string serializeBridgeIni(const BridgeConfig& cfg);

// Helpers shared by parser, builder and tests.
std::string iniEscape(std::string_view value);
bool parseBoolValue(std::string_view text, bool& out);
bool isValidArch(std::string_view arch);
bool isValidUidHex(std::string_view uid);
std::string normalizeArch(std::string_view arch);
// v1.3: canonicalises editor_mode strings ("detached" / "embedded").
std::string normalizeEditorMode(std::string_view mode);
bool isDetachedEditorMode(const BridgeConfig& cfg);

}  // namespace jpb
