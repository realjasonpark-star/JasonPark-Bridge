// ============================================================================
//  JasonPark Bridge - bridge_test.cpp
//  Pure C++20 unit tests (no OS headers) for the bridge's shared components.
//
//  Build & run (Zig Clang 22, warnings as errors):
//    zig c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -I Source \
//        tests/bridge_test.cpp Source/BridgeConfig.cpp Source/Fuid.cpp \
//        Source/ModuleInfo.cpp Source/PeUtil.cpp Source/JsonUtil.cpp -o bridge_test
//    ./bridge_test
//
//  Cross-architecture ABI verification:
//    zig c++ -target x86-windows-gnu  -std=c++20 -c -I Source tests/bridge_test.cpp -o /dev/null
//    zig c++ -target x86_64-windows-gnu -std=c++20 -c -I Source tests/bridge_test.cpp -o /dev/null
//  (all layout static_asserts must hold on both targets)
// ============================================================================
#include "BridgeConfig.h"
#include "BridgeProtocol.h"
#include "Fuid.h"
#include "JsonUtil.h"
#include "ModuleInfo.h"
#include "PeUtil.h"
#include "Vst2Abi.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace jpb;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) {                                                              \
            ++g_pass;                                                            \
        } else {                                                                 \
            ++g_fail;                                                            \
            std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        auto _va = (a);                                                          \
        auto _vb = (b);                                                          \
        if (_va == _vb) {                                                        \
            ++g_pass;                                                            \
        } else {                                                                 \
            ++g_fail;                                                            \
            std::printf("  [FAIL] %s:%d  %s != %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

static void section(const char* name) { std::printf("\n== %s ==\n", name); }

// ---------------------------------------------------------------------------
//  1. BridgeProtocol ABI (compile-time asserts live in the header)
// ---------------------------------------------------------------------------
static void testProtocolAbi() {
    section("BridgeProtocol ABI x86/x64 layout");
    CHECK_EQ(sizeof(SharedState), std::size_t{877824});
    CHECK_EQ(offsetof(SharedState, header), std::size_t{0});
    CHECK_EQ(offsetof(SharedState, call), std::size_t{128});
    CHECK_EQ(offsetof(SharedState, gui), std::size_t{512});
    CHECK_EQ(offsetof(SharedState, audio), std::size_t{576});
    CHECK_EQ(offsetof(SharedState, time), std::size_t{640});
    CHECK_EQ(offsetof(SharedState, chunk), std::size_t{768});
    CHECK_EQ(offsetof(SharedState, params), std::size_t{832});
    CHECK_EQ(offsetof(SharedState, paramIn), std::size_t{9088});
    CHECK_EQ(offsetof(SharedState, paramOut), std::size_t{17344});
    CHECK_EQ(offsetof(SharedState, midiIn), std::size_t{25600});
    CHECK_EQ(offsetof(SharedState, midiOut), std::size_t{58432});
    CHECK_EQ(offsetof(SharedState, audioBufs), std::size_t{91264});
    CHECK_EQ(offsetof(SharedState, spin), std::size_t{877696});
    CHECK_EQ(offsetof(Header, seq), std::size_t{40});
    CHECK_EQ(offsetof(Header, parentPid), std::size_t{32});
    CHECK_EQ(offsetof(Header, pluginCrashed), std::size_t{20});
    CHECK_EQ(offsetof(Header, timeoutCount), std::size_t{24});
    CHECK_EQ(offsetof(Header, sampleRate), std::size_t{48});
    CHECK_EQ(offsetof(Header, maxBlockSize), std::size_t{52});
    CHECK_EQ(offsetof(Header, numInputs), std::size_t{56});
    CHECK_EQ(offsetof(Header, numOutputs), std::size_t{60});
    CHECK_EQ(offsetof(Header, useDouble), std::size_t{64});
    CHECK_EQ(sizeof(Header), std::size_t{128});
    CHECK_EQ(sizeof(CallChannel), std::size_t{384});
    CHECK_EQ(sizeof(GuiChannel), std::size_t{64});
    CHECK_EQ(sizeof(AudioChannel), std::size_t{64});
    CHECK_EQ(sizeof(TimeInfoSnapshot), std::size_t{128});
    CHECK_EQ(sizeof(ChunkChannel), std::size_t{64});
    CHECK_EQ(sizeof(ParamState), std::size_t{8256});
    CHECK_EQ(sizeof(ParamQueue), std::size_t{8256});
    CHECK_EQ(sizeof(MidiQueue), std::size_t{32832});
    CHECK_EQ(sizeof(AudioBuffers), std::size_t{786432});
    CHECK_EQ(sizeof(AudioSpinChannel), std::size_t{128});
    CHECK_EQ(sizeof(MidiEventSlot), std::size_t{32});
    CHECK_EQ(sizeof(ParamChangeSlot), std::size_t{16});
    CHECK_EQ(kProtocolMagic, 0x4A504231u);
    CHECK_EQ(kProtocolVersion, 0x00010001u);
    // v1.2.2: editor resize RPC is appended to CallKind (no layout change)
    CHECK_EQ(static_cast<uint32_t>(CallKind::kEditOpen), std::uint32_t{31});
    CHECK_EQ(static_cast<uint32_t>(CallKind::kEditKeyUp), std::uint32_t{41});
    CHECK_EQ(static_cast<uint32_t>(CallKind::kEditResize), std::uint32_t{42});
    CHECK_EQ(static_cast<uint32_t>(CallKind::kEditResize) ==
                 static_cast<uint32_t>(CallKind::kEditIdle),
             false);
    // v1.3: stable-mode detached editor RPCs (appended to CallKind, layout unchanged)
    CHECK_EQ(static_cast<uint32_t>(CallKind::kEditShow), std::uint32_t{43});
    CHECK_EQ(static_cast<uint32_t>(CallKind::kEditHide), std::uint32_t{44});
    CHECK_EQ(kGuiDetached, std::uint32_t{1u << 3});
    CHECK_EQ(kGuiWindowVisible, std::uint32_t{1u << 4});
    CHECK_EQ(kResumeTimeoutMs, std::uint32_t{20000});
    CHECK_EQ(kCtrlDrainTimeoutMs, std::uint32_t{25000});
    CHECK(kResumeTimeoutMs > kDefaultCtrlTimeoutMs);
    // sanity: these are the same values the x86/x64 static_asserts demand
    static_assert(sizeof(SharedState) == 877824, "SharedState size");
    static_assert(offsetof(SharedState, audioBufs) == 91264, "audioBufs offset");
    static_assert(offsetof(SharedState, spin) == 877696, "spin offset");
    static_assert(offsetof(Header, useDouble) == 64, "useDouble offset");
    static_assert(sizeof(TimeInfoSnapshot) == 128, "TimeInfoSnapshot size");
    std::printf("  sizeof(SharedState) = %zu, audioBufs @ %zu, spin @ %zu\n", sizeof(SharedState),
                offsetof(SharedState, audioBufs), offsetof(SharedState, spin));
}

// ---------------------------------------------------------------------------
//  2. Vst2Abi layout
// ---------------------------------------------------------------------------
static void testVst2Abi() {
    section("Vst2Abi sizes / offsets");
    using namespace jpb::vst2;
    CHECK_EQ(sizeof(VstInt32), std::size_t{4});
    CHECK_EQ(sizeof(VstInt64), std::size_t{8});
    CHECK_EQ(sizeof(VstIntPtr), sizeof(void*));
    CHECK_EQ(sizeof(ERect), std::size_t{8});
    CHECK_EQ(sizeof(VstEvent), std::size_t{16});
    CHECK_EQ(sizeof(VstMidiEvent), std::size_t{32});
    CHECK_EQ(sizeof(VstTimeInfo), std::size_t{88});
    CHECK_EQ(sizeof(VstParameterProperties), std::size_t{152});
    CHECK_EQ(sizeof(VstPinProperties), std::size_t{104});
    const std::size_t expectedAEffect = (sizeof(void*) == 8) ? 192u : 144u;
    CHECK_EQ(sizeof(AEffect), expectedAEffect);
    CHECK_EQ(sizeof(VstEvents), (sizeof(void*) == 8) ? std::size_t{32} : std::size_t{16});
    CHECK_EQ(offsetof(VstTimeInfo, timeSigNumerator), std::size_t{64});
    CHECK_EQ(offsetof(VstTimeInfo, flags), std::size_t{84});
    CHECK_EQ(offsetof(VstMidiEvent, midiData), std::size_t{24});
    CHECK_EQ(effOpen, 0);
    CHECK_EQ(effClose, 1);
    CHECK_EQ(effSetSampleRate, 10);
    CHECK_EQ(effSetBlockSize, 11);
    CHECK_EQ(effMainsChanged, 12);
    CHECK_EQ(effEditGetRect, 13);
    CHECK_EQ(effEditOpen, 14);
    CHECK_EQ(effEditClose, 15);
    CHECK_EQ(effEditIdle, 19);
    CHECK_EQ(effEditTop, 20);
    CHECK_EQ(effGetChunk, 23);
    CHECK_EQ(effSetChunk, 24);
    CHECK_EQ(effProcessEvents, 25);
    CHECK_EQ(effCanBeAutomated, 26);
    CHECK_EQ(effGetProgramNameIndexed, 29);
    CHECK_EQ(effGetPlugCategory, 35);
    CHECK_EQ(effGetEffectName, 45);
    CHECK_EQ(effGetVendorString, 47);
    CHECK_EQ(effGetProductString, 48);
    CHECK_EQ(effGetVendorVersion, 49);
    CHECK_EQ(effCanDo, 51);
    CHECK_EQ(effGetTailSize, 52);
    CHECK_EQ(effGetParameterProperties, 56);
    CHECK_EQ(effGetVstVersion, 58);
    CHECK_EQ(effSetProcessPrecision, 77);
    CHECK_EQ(audioMasterAutomate, 0);
    CHECK_EQ(audioMasterVersion, 1);
    CHECK_EQ(audioMasterGetTime, 7);
    CHECK_EQ(audioMasterProcessEvents, 8);
    CHECK_EQ(audioMasterIOChanged, 13);
    CHECK_EQ(audioMasterSizeWindow, 15);
    CHECK_EQ(audioMasterGetSampleRate, 16);
    CHECK_EQ(audioMasterGetBlockSize, 17);
    CHECK_EQ(audioMasterGetCurrentProcessLevel, 23);
    CHECK_EQ(audioMasterGetDirectory, 41);
    CHECK_EQ(audioMasterUpdateDisplay, 42);
    CHECK_EQ(audioMasterBeginEdit, 43);
    CHECK_EQ(audioMasterEndEdit, 44);

    AEffect e{};
    e.magic = kEffectMagic;
    CHECK_EQ(kEffectMagic, 0x56737450);
    CHECK_EQ(e.magic, kEffectMagic);
    std::printf("  sizeof(AEffect) = %zu\n", sizeof(AEffect));
}

// ---------------------------------------------------------------------------
//  3. bridge.ini parser / serializer
// ---------------------------------------------------------------------------
static bool configsEqual(const BridgeConfig& a, const BridgeConfig& b) {
    return a.dllPath == b.dllPath && a.arch == b.arch && a.name == b.name &&
           a.vendor == b.vendor && a.uid == b.uid && a.category == b.category &&
           a.inputs == b.inputs && a.outputs == b.outputs &&
           a.doublePrecision == b.doublePrecision && a.sandboxX64 == b.sandboxX64 &&
           a.editorMode == b.editorMode &&
           a.version == b.version && a.product == b.product &&
           a.vst2UniqueId == b.vst2UniqueId && a.numParams == b.numParams &&
           a.numPrograms == b.numPrograms && a.vst2Flags == b.vst2Flags &&
           a.vendorVersion == b.vendorVersion && a.plugCategory == b.plugCategory &&
           a.isSynth == b.isSynth && a.hasEditor == b.hasEditor &&
           a.initialDelay == b.initialDelay && a.tailSize == b.tailSize &&
           a.editorWidth == b.editorWidth && a.editorHeight == b.editorHeight &&
           a.rtTimeoutMs == b.rtTimeoutMs && a.ctrlTimeoutMs == b.ctrlTimeoutMs &&
           a.helperDir == b.helperDir;
}

static void testBridgeIni() {
    section("bridge.ini parser / serializer");
    BridgeConfig cfg;
    cfg.dllPath = "C:\\Users\\박재선\\Music\\VST Plugins (x86)\\빈티지 EQ \"클래식\" #1; v2\\테스트 = 플러그인.dll";
    cfg.arch = "x86";
    cfg.name = "빈티지 EQ — 클래식 #1";
    cfg.vendor = "제이슨파크 오디오";
    cfg.uid = "0123456789ABCDEF0123456789ABCDEF";
    cfg.category = "Fx";
    cfg.inputs = 2;
    cfg.outputs = 2;
    cfg.doublePrecision = true;
    cfg.sandboxX64 = false;
    cfg.editorMode = "embedded";
    cfg.version = "1.2.3";
    cfg.product = "Vintage EQ Product";
    cfg.vst2UniqueId = 0x45675551;
    cfg.numParams = 42;
    cfg.numPrograms = 8;
    cfg.vst2Flags = 0x1041u;
    cfg.vendorVersion = 1203;
    cfg.plugCategory = 1;
    cfg.isSynth = false;
    cfg.hasEditor = true;
    cfg.initialDelay = 16;
    cfg.tailSize = 2048;
    cfg.editorWidth = 640;
    cfg.editorHeight = 480;
    cfg.rtTimeoutMs = 300;
    cfg.ctrlTimeoutMs = 7000;
    cfg.helperDir = "C:\\Users\\박재선\\Downloads\\JasonPark_Bridge_Windows_x64";

    const std::string ini = serializeBridgeIni(cfg);
    CHECK(ini.find("dll_path = \"") != std::string::npos);
    CHECK(ini.find("[plugin]") != std::string::npos);
    CHECK(ini.find("[metadata]") != std::string::npos);
    CHECK(ini.find("editor_mode = \"embedded\"") != std::string::npos);

    BridgeConfig back;
    std::string err;
    CHECK(parseBridgeIni(ini, back, &err));
    if (!configsEqual(cfg, back)) std::printf("  parse error: %s\n", err.c_str());
    CHECK(configsEqual(cfg, back));
    CHECK_EQ(back.name, cfg.name);
    CHECK_EQ(back.dllPath, cfg.dllPath);
    CHECK_EQ(back.uid, std::string("0123456789ABCDEF0123456789ABCDEF"));
    CHECK_EQ(back.helperDir, cfg.helperDir);

    // UTF-8 BOM + CRLF + comments + unquoted path with spaces
    const std::string bomIni =
        "\xEF\xBB\xBF# comment\r\n"
        ";\r\n"
        "[plugin]\r\n"
        "dll_path = C:\\Program Files\\VstPlugins\\My Plug.dll\r\n"
        "arch = X64\r\n"
        "name = My Plug\r\n"
        "vendor = Acme Audio\r\n"
        "uid = abcdef0123456789abcdef0123456789\r\n"
        "category = Instrument|Synth\r\n"
        "inputs = 0\r\n"
        "outputs = 2\r\n"
        "double_precision = true\r\n"
        "sandbox_x64 = yes\r\n"
        "unknown_future_key = ignored\r\n";
    BridgeConfig bomCfg;
    CHECK(parseBridgeIni(bomIni, bomCfg, &err));
    CHECK_EQ(bomCfg.dllPath, std::string("C:\\Program Files\\VstPlugins\\My Plug.dll"));
    CHECK_EQ(bomCfg.arch, std::string("x64"));
    CHECK_EQ(bomCfg.name, std::string("My Plug"));
    CHECK_EQ(bomCfg.uid, std::string("ABCDEF0123456789ABCDEF0123456789"));
    CHECK_EQ(bomCfg.category, std::string("Instrument|Synth"));
    CHECK_EQ(bomCfg.inputs, 0);
    CHECK_EQ(bomCfg.outputs, 2);
    CHECK(bomCfg.doublePrecision);
    CHECK(bomCfg.sandboxX64);

    // Quotes, escapes and Unicode escape
    const std::string escIni =
        "dll_path = \"C:\\\\Plugins\\\\a \\\"quoted\\\" \\uD55C\\uAE00.dll\"\n"
        "arch = x86\n"
        "name = \"Line1\\nLine2\\tTab\"\n";
    BridgeConfig escCfg;
    CHECK(parseBridgeIni(escIni, escCfg, &err));
    CHECK_EQ(escCfg.dllPath, std::string("C:\\Plugins\\a \"quoted\" 한글.dll"));
    CHECK_EQ(escCfg.name, std::string("Line1\nLine2\tTab"));

    // Malformed inputs
    BridgeConfig bad;
    CHECK(!parseBridgeIni("arch = sparc\n", bad, &err));
    CHECK(!parseBridgeIni("inputs = abc\n", bad, &err));
    CHECK(!parseBridgeIni("double_precision = maybe\n", bad, &err));
    CHECK(!parseBridgeIni("no_equals_sign\n", bad, &err));
    CHECK(!parseBridgeIni("name = \"unterminated\n", bad, &err));
    CHECK(!parseBridgeIni("[unterminated\n", bad, &err));
    CHECK(!parseBridgeIni("inputs = 99\n", bad, &err));

    bool b = true;
    CHECK(parseBoolValue("OFF", b) && !b);
    CHECK(parseBoolValue("on", b) && b);
    CHECK(!parseBoolValue("2", b));
    CHECK(isValidArch("X86"));
    CHECK(!isValidArch("arm64"));
    CHECK(isValidUidHex("0123456789abcdef0123456789ABCDEF"));
    CHECK(!isValidUidHex("0123"));
    CHECK_EQ(normalizeArch("Win64"), std::string("x64"));
    CHECK_EQ(normalizeArch("i386"), std::string("x86"));

    // v1.3: editor_mode (default = detached stable mode)
    BridgeConfig defCfg;
    CHECK_EQ(defCfg.editorMode, std::string("detached"));
    CHECK(isDetachedEditorMode(defCfg));
    BridgeConfig legacy;
    CHECK(parseBridgeIni("[plugin]\nname = \"Old\"\narch = x86\n", legacy, &err));
    CHECK_EQ(legacy.editorMode, std::string("detached"));  // missing key -> stable default
    CHECK(isDetachedEditorMode(legacy));
    CHECK_EQ(normalizeEditorMode("embedded"), std::string("embedded"));
    CHECK_EQ(normalizeEditorMode("EMBED"), std::string("embedded"));
    CHECK_EQ(normalizeEditorMode("attached"), std::string("embedded"));
    CHECK_EQ(normalizeEditorMode("detached"), std::string("detached"));
    CHECK_EQ(normalizeEditorMode("floating"), std::string("detached"));
    CHECK_EQ(normalizeEditorMode(""), std::string("detached"));
    BridgeConfig emb;
    CHECK(parseBridgeIni("editor_mode = embedded\n", emb, &err));
    CHECK_EQ(emb.editorMode, std::string("embedded"));
    CHECK(!isDetachedEditorMode(emb));
    CHECK(parseBridgeIni("editor_mode = \"Embedded\"\n", emb, &err));
    CHECK_EQ(emb.editorMode, std::string("embedded"));
    BridgeConfig junk;
    CHECK(parseBridgeIni("editor_mode = sideways\n", junk, &err));
    CHECK_EQ(junk.editorMode, std::string("detached"));
}

// ---------------------------------------------------------------------------
//  4. FUID + moduleinfo.json
// ---------------------------------------------------------------------------
static void testFuidAndModuleInfo() {
    section("Deterministic FUID + moduleinfo.json");
    Fuid16 a = makePluginFuid("Vintage EQ", "JasonPark Audio", 0x12345678, "C:\\a\\eq.dll");
    Fuid16 b = makePluginFuid("Vintage EQ", "JasonPark Audio", 0x12345678, "D:\\moved\\eq.dll");
    CHECK(a == b);  // moving the DLL must not change the ID
    Fuid16 c = makePluginFuid("Vintage EQ", "JasonPark Audio", 0x12345679, "C:\\a\\eq.dll");
    CHECK(a != c);
    Fuid16 d = makePluginFuid("Vintage EQ 2", "JasonPark Audio", 0x12345678, "C:\\a\\eq.dll");
    CHECK(a != d);
    Fuid16 e = makePluginFuid("Vintage EQ", "JasonPark Audio", 0, "C:\\a\\zero_id.dll");
    Fuid16 f = makePluginFuid("Vintage EQ", "JasonPark Audio", 0, "C:\\b\\zero_id.dll");
    CHECK(e == f);
    Fuid16 g = makePluginFuid("Vintage EQ", "JasonPark Audio", 0, "C:\\b\\other_file.dll");
    CHECK(e != g);
    CHECK(!a.isZero());

    // 32-bit and 64-bit builds of the same DLL must not collide (Cubase hides
    // duplicate class IDs).
    Fuid16 a32 = makePluginFuid("Vintage EQ", "JasonPark Audio", 0x12345678, "C:\\a\\eq.dll", "x86");
    Fuid16 a64 = makePluginFuid("Vintage EQ", "JasonPark Audio", 0x12345678, "C:\\a\\eq.dll", "x64");
    CHECK(a32 != a64);
    CHECK(a32 == makePluginFuid("Vintage EQ", "JasonPark Audio", 0x12345678, "D:\\moved\\eq.dll", "x86"));
    CHECK(a32 != a);

    // Flat-layout fallback IDs: same folder, different module file -> distinct.
    Fuid16 fb1 = makeFallbackFuid("C:\\Out\\A.vst3");
    Fuid16 fb2 = makeFallbackFuid("C:\\Out\\B.vst3");
    CHECK(fb1 != fb2);
    CHECK(fb1 == makeFallbackFuid("C:\\Out\\A.vst3"));
    CHECK(!fb1.isZero());

    Fuid16 ctrl = makeDerivedFuid(a, "controller");
    CHECK(ctrl != a);
    CHECK(ctrl == makeDerivedFuid(a, "controller"));
    CHECK(ctrl != makeDerivedFuid(a, "other"));

    const std::string hex = fuidToHex(a);
    CHECK_EQ(hex.size(), std::size_t{32});
    Fuid16 round;
    CHECK(fuidFromHex(hex, round) && round == a);
    std::string lower = hex;
    for (char& ch : lower)
        if (ch >= 'A' && ch <= 'F') ch = static_cast<char>(ch - 'A' + 'a');
    CHECK(fuidFromHex(lower, round) && round == a);
    CHECK(!fuidFromHex("xyz", round));
    CHECK(!fuidFromHex("0123456789ABCDEF0123456789ABCDEG", round));

    // Collision stress: 20,000 distinct identities
    std::vector<Fuid16> ids;
    ids.reserve(20000);
    bool unique = true;
    for (int i = 0; i < 20000; ++i) {
        Fuid16 id = makePluginFuid("Plug" + std::to_string(i), "Vendor" + std::to_string(i % 17),
                                   static_cast<int32_t>(i * 2654435761u), "x.dll",
                                   (i & 1) ? "x64" : "x86");
        for (const Fuid16& prev : ids) {
            if (prev == id) { unique = false; break; }
        }
        ids.push_back(id);
        if (!unique) break;
    }
    CHECK(unique);

    ModuleInfoData mi;
    mi.name = "빈티지 \"EQ\" #1";
    mi.version = "1.2.3";
    mi.vendor = "제이슨파크 오디오";
    mi.componentCid = hex;
    mi.subCategories = "Fx|Mastering";
    const std::string json = buildModuleInfoJson(mi);
    CHECK(json.find("\"Name\": \"빈티지 \\\"EQ\\\" #1\"") != std::string::npos);
    CHECK(json.find("\"CID\": \"" + hex + "\"") != std::string::npos);
    CHECK(json.find("\"SDKVersion\": \"VST 3.8.0\"") != std::string::npos);
    CHECK(json.find("\"Category\": \"Audio Module Class\"") != std::string::npos);
    CHECK(json.find("\"Cardinality\": 2147483647") != std::string::npos);
    std::string parsedName;
    CHECK(jsonGetString(json, "Name", parsedName));
    CHECK_EQ(parsedName, mi.name);
    CHECK(json.find("\"Sub Categories\": [ \"Fx\", \"Mastering\" ]") != std::string::npos);
    // flat-array JSON path
    std::vector<std::string> flatCats;
    CHECK(jsonGetStringArray("{\"Sub Categories\": [\"Fx\", \"Mastering\"]}", "Sub Categories", flatCats));
    CHECK_EQ(flatCats.size(), std::size_t{2});
    if (flatCats.size() == 2) {
        CHECK_EQ(flatCats[0], std::string("Fx"));
        CHECK_EQ(flatCats[1], std::string("Mastering"));
    }

    auto split = splitSubCategories(" Instrument | Synth || Fx ");
    CHECK_EQ(split.size(), std::size_t{3});
    if (split.size() == 3) {
        CHECK_EQ(split[0], std::string("Instrument"));
        CHECK_EQ(split[1], std::string("Synth"));
        CHECK_EQ(split[2], std::string("Fx"));
    }
    CHECK_EQ(vst3CategoriesFromVst2(2, true), std::string("Instrument|Synth"));
    CHECK_EQ(vst3CategoriesFromVst2(1, false), std::string("Fx"));
    CHECK_EQ(vst3CategoriesFromVst2(6, false), std::string("Fx|Reverb"));
}

// ---------------------------------------------------------------------------
//  5. PE32 / PE32+ header parser (synthetic minimal PE images)
// ---------------------------------------------------------------------------
static void put16(std::vector<uint8_t>& v, std::size_t off, uint16_t x) {
    v[off] = static_cast<uint8_t>(x & 0xFF);
    v[off + 1] = static_cast<uint8_t>(x >> 8);
}
static void put32(std::vector<uint8_t>& v, std::size_t off, uint32_t x) {
    v[off] = static_cast<uint8_t>(x & 0xFF);
    v[off + 1] = static_cast<uint8_t>((x >> 8) & 0xFF);
    v[off + 2] = static_cast<uint8_t>((x >> 16) & 0xFF);
    v[off + 3] = static_cast<uint8_t>((x >> 24) & 0xFF);
}

static std::vector<uint8_t> makeFakePe(bool pe32Plus, bool withExports,
                                       const std::vector<std::string>& names,
                                       uint16_t characteristics = 0x2022) {
    std::vector<uint8_t> img(0x800, 0);
    img[0] = 'M';
    img[1] = 'Z';
    const uint32_t peOff = 0x80;
    put32(img, 0x3C, peOff);
    img[peOff] = 'P';
    img[peOff + 1] = 'E';
    put16(img, peOff + 4, pe32Plus ? 0x8664 : 0x014C);
    put16(img, peOff + 6, 1);              // one section
    put16(img, peOff + 20, 224);           // SizeOfOptionalHeader
    put16(img, peOff + 22, characteristics);
    const std::size_t opt = peOff + 24;
    put16(img, opt, pe32Plus ? 0x020B : 0x010B);
    put32(img, opt + (pe32Plus ? 108 : 92), 16);      // NumberOfRvaAndSizes
    put32(img, opt + (pe32Plus ? 112 : 96), withExports ? 0x1000u : 0u);  // export RVA
    put32(img, opt + (pe32Plus ? 116 : 100), withExports ? 0x80u : 0u);   // export size
    const std::size_t sec = opt + 224;
    std::memcpy(&img[sec], ".rdata", 6);
    put32(img, sec + 8, 0x400);    // VirtualSize
    put32(img, sec + 12, 0x1000);  // VirtualAddress
    put32(img, sec + 16, 0x400);   // SizeOfRawData
    put32(img, sec + 20, 0x400);   // PointerToRawData
    if (withExports && !names.empty()) {
        const std::size_t expOff = 0x400;           // RVA 0x1000
        put32(img, expOff + 24, static_cast<uint32_t>(names.size()));  // NumberOfNames
        put32(img, expOff + 32, 0x1100);            // AddressOfNames
        for (std::size_t i = 0; i < names.size(); ++i) {
            const uint16_t strRva = static_cast<uint16_t>(0x1200 + i * 0x20);
            put32(img, 0x500 + i * 4, strRva);
            std::memcpy(&img[0x600 + i * 0x20], names[i].c_str(), names[i].size());
        }
    }
    return img;
}

static void testPeParser() {
    section("PE32 / PE32+ header parser");
    PeInfo info;
    {
        auto pe32 = makeFakePe(false, true, {"VSTPluginMain", "main"});
        CHECK(parsePe(pe32.data(), pe32.size(), info));
        CHECK(info.valid);
        CHECK(info.arch == PeArch::X86);
        CHECK_EQ(info.machine, kMachineI386);
        CHECK_EQ(info.optionalMagic, kOptionalPe32);
        CHECK(info.isDll);
        CHECK(info.hasExportDirectory);
        CHECK(info.hasVst2Entry);
        CHECK_EQ(info.exports.size(), std::size_t{2});
        CHECK_EQ(std::string(peArchName(info.arch)), std::string("x86"));
    }
    {
        auto pe64 = makeFakePe(true, true, {"VSTPluginMain"});
        CHECK(parsePe(pe64.data(), pe64.size(), info));
        CHECK(info.valid);
        CHECK(info.arch == PeArch::X64);
        CHECK_EQ(info.machine, kMachineAmd64);
        CHECK_EQ(info.optionalMagic, kOptionalPe32Plus);
        CHECK(info.isDll);
        CHECK(info.hasVst2Entry);
    }
    {
        auto noVst = makeFakePe(true, true, {"SomeOtherExport"});
        CHECK(parsePe(noVst.data(), noVst.size(), info));
        CHECK(info.valid && info.arch == PeArch::X64);
        CHECK(!info.hasVst2Entry);
    }
    {
        auto noExports = makeFakePe(false, false, {});
        CHECK(parsePe(noExports.data(), noExports.size(), info));
        CHECK(info.valid && info.arch == PeArch::X86);
        CHECK(!info.hasVst2Entry);
        CHECK(!info.hasExportDirectory);
    }
    {
        auto notDll = makeFakePe(true, true, {"main"}, 0x0022);
        CHECK(parsePe(notDll.data(), notDll.size(), info));
        CHECK(!info.isDll);
    }
    {
        std::vector<uint8_t> garbage(500, 0xAB);
        CHECK(!parsePe(garbage.data(), garbage.size(), info));
        CHECK(!info.valid);
        std::vector<uint8_t> tiny = {'M', 'Z'};
        CHECK(!parsePe(tiny.data(), tiny.size(), info));
        auto truncated = makeFakePe(true, true, {"main"});
        truncated.resize(0x100);
        CHECK(!parsePe(truncated.data(), truncated.size(), info));
        auto badSig = makeFakePe(false, false, {});
        badSig[0x80] = 'X';
        CHECK(!parsePe(badSig.data(), badSig.size(), info));
        auto mismatch = makeFakePe(false, false, {});
        put16(mismatch, 0x80 + 4, kMachineAmd64);  // machine x64, optional PE32
        CHECK(!parsePe(mismatch.data(), mismatch.size(), info));
    }
}

// ---------------------------------------------------------------------------
//  6. Shared-memory ring buffers / audio state machine mock
// ---------------------------------------------------------------------------
static void testSharedMemoryStateMachine() {
    section("Shared-memory IPC state machine (mock)");
    static SharedState s;  // large, keep off the stack
    initSharedState(s, 4242, 48000, 512, 2, 2);
    CHECK(validateSharedState(s));
    CHECK_EQ(s.header.parentPid, 4242u);
    CHECK_EQ(s.header.sampleRate, 48000u);
    CHECK_EQ(s.header.maxBlockSize, 512u);
    CHECK_EQ(s.header.useDouble, 0u);
    CHECK_EQ(s.header.timeoutCount, 0u);
    CHECK_EQ(s.header.pluginCrashed, 0u);
    CHECK_EQ(s.paramIn.capacity, kParamQueueCapacity);
    CHECK_EQ(s.midiIn.capacity, kMidiQueueCapacity);
    CHECK_EQ(s.chunk.capacity, kChunkCapacity);
    CHECK_EQ(s.header.state, kStateBooting);
    CHECK(classifyHealth(s, true, true, false, false) == BridgeHealth::kNotReady);

    // --- MIDI ring FIFO + wrap-around + overflow --------------------------
    MidiQueue& mq = s.midiIn;
    for (uint32_t i = 0; i < kMidiQueueCapacity; ++i) {
        MidiEventSlot ev{};
        ev.deltaFrames = static_cast<int32_t>(i);
        ev.type = 1;
        ev.data = 0x007F3C90u + i;
        CHECK(midiRingPush(mq, ev));
    }
    MidiEventSlot extra{};
    extra.deltaFrames = -1;
    CHECK(!midiRingPush(mq, extra));           // full
    CHECK_EQ(mq.dropped, 1u);
    CHECK_EQ(midiRingCount(mq), kMidiQueueCapacity);
    MidiEventSlot out{};
    for (uint32_t i = 0; i < 100; ++i) CHECK(midiRingPop(mq, out) && out.deltaFrames == static_cast<int32_t>(i));
    // refill 100 more -> wraps indices
    for (uint32_t i = 0; i < 100; ++i) {
        MidiEventSlot ev{};
        ev.deltaFrames = static_cast<int32_t>(1000 + i);
        CHECK(midiRingPush(mq, ev));
    }
    uint32_t popped = 0;
    while (midiRingPop(mq, out)) {
        ++popped;
        if (popped <= kMidiQueueCapacity - 100) CHECK_EQ(out.deltaFrames, static_cast<int32_t>(99 + popped));
        else CHECK_EQ(out.deltaFrames, static_cast<int32_t>(1000 + (popped - (kMidiQueueCapacity - 100)) - 1));
    }
    CHECK_EQ(popped, kMidiQueueCapacity);
    CHECK_EQ(midiRingCount(mq), 0u);
    midiRingClear(mq);

    // --- Param change ring -------------------------------------------------
    ParamQueue& pq = s.paramIn;
    for (uint32_t i = 0; i < kParamQueueCapacity + 8; ++i) {
        ParamChangeSlot p{};
        p.index = static_cast<int32_t>(i % 77);
        p.value = static_cast<float>(i) / 1000.0f;
        if (i < kParamQueueCapacity) CHECK(paramRingPush(pq, p));
        else CHECK(!paramRingPush(pq, p));
    }
    CHECK_EQ(pq.dropped, 8u);
    CHECK_EQ(paramRingCount(pq), kParamQueueCapacity);
    uint32_t pc = 0;
    ParamChangeSlot pOut{};
    while (paramRingPop(pq, pOut)) {
        CHECK_EQ(pOut.index, static_cast<int32_t>(pc % 77));
        ++pc;
    }
    CHECK_EQ(pc, kParamQueueCapacity);

    // --- Audio handshake: normal block -------------------------------------
    SharedState& st = s;
    for (uint32_t ch = 0; ch < 2; ++ch)
        for (uint32_t i = 0; i < 8; ++i) st.audioBufs.inF[ch][i] = 0.25f * static_cast<float>(ch + 1);
    uint64_t seq = beginAudioBlock(st, 8, 0);
    CHECK_EQ(seq, 1u);
    CHECK(!isAudioBlockDone(st, seq));
    // helper side: copy in->out, finish
    for (uint32_t ch = 0; ch < 2; ++ch)
        for (uint32_t i = 0; i < 8; ++i) st.audioBufs.outF[ch][i] = st.audioBufs.inF[ch][i] * 2.0f;
    helperFinishAudioBlock(st, seq, kAudioOk, 500);
    CHECK(isAudioBlockDone(st, seq));
    CHECK_EQ(completeAudioBlock(st, seq), kAudioOk);
    CHECK_EQ(st.audioBufs.outF[0][3], 0.5f);
    CHECK_EQ(st.audioBufs.outF[1][7], 1.0f);
    CHECK_EQ(st.spin.audioSeq, seq);
    CHECK_EQ(st.spin.audioDoneSeq, seq);
    CHECK_EQ(st.spin.audioProcessTimeNs, 500u);
    CHECK_EQ(st.audio.requestSeq, seq);  // legacy mirror still updated
    CHECK(classifyHealth(st, true, true, false, false) == BridgeHealth::kNotReady);

    // helper marks ready
    st.header.state = kStateReady;
    store64(st.header.heartbeat, 1234, std::memory_order_relaxed);
    CHECK(classifyHealth(st, true, true, false, false) == BridgeHealth::kOk);

    // double precision planar buffers
    st.audioBufs.inD[0][5] = 0.125;
    st.audioBufs.inD[1][5] = -0.5;
    CHECK_EQ(st.audioBufs.inD[0][5], 0.125);
    CHECK_EQ(st.audioBufs.inD[1][5], -0.5);

    // --- Audio timeout -----------------------------------------------------
    uint64_t seq2 = beginAudioBlock(st, 8, 0);
    CHECK_EQ(seq2, 2u);
    CHECK(!isAudioBlockDone(st, seq2));
    recordAudioTimeout(st);
    CHECK_EQ(st.header.timeoutCount, 1u);
    CHECK((st.header.status & kStTimeout) != 0);
    CHECK(classifyHealth(st, true, true, true, false) == BridgeHealth::kAudioTimeout);
    CHECK(classifyHealth(st, true, true, false, true) == BridgeHealth::kControlTimeout);
    recordControlTimeout(st);
    CHECK_EQ(st.header.ctrlTimeoutCount, 1u);

    // late reply still completes safely
    helperFinishAudioBlock(st, seq2, kAudioOk, 0);
    CHECK_EQ(completeAudioBlock(st, seq2), kAudioOk);
    CHECK(classifyHealth(st, true, true, false, false) == BridgeHealth::kOk);

    // --- Plugin crash flag -------------------------------------------------
    uint64_t seq3 = beginAudioBlock(st, 8, 0);
    markPluginCrashed(st, seq3, 0xC0000005u);
    CHECK_EQ(st.header.pluginCrashed, 1u);
    CHECK(isAudioBlockDone(st, seq3));
    CHECK_EQ(completeAudioBlock(st, seq3), kAudioCrashed);
    CHECK_EQ(st.audio.reserved, 0xC0000005u);
    CHECK_EQ(st.spin.audioStatus, kAudioCrashed);
    CHECK_EQ(st.spin.audioDoneSeq, seq3);
    CHECK(classifyHealth(st, true, true, false, false) == BridgeHealth::kPluginCrashed);
    CHECK(classifyHealth(st, false, true, false, false) == BridgeHealth::kPluginCrashed);

    // --- Helper exited / orphan detection ----------------------------------
    SharedState fresh;
    initSharedState(fresh, 99);
    fresh.header.state = kStateReady;
    CHECK(classifyHealth(fresh, false, true, false, false) == BridgeHealth::kHelperExited);
    CHECK(classifyHealth(fresh, true, false, false, false) == BridgeHealth::kOrphanDetected);
    CHECK(classifyHealth(fresh, false, false, false, false) == BridgeHealth::kOrphanDetected);
    CHECK(!shouldHelperExit(false, false));
    CHECK(shouldHelperExit(true, false));     // parent process handle signaled
    CHECK(shouldHelperExit(false, true));     // explicit shutdown
    fresh.header.magic = 0xDEADBEEF;
    CHECK(classifyHealth(fresh, true, true, false, false) == BridgeHealth::kProtocolMismatch);
    CHECK(!validateSharedState(fresh));

    // --- Chunk channel -----------------------------------------------------
    CHECK_EQ(offsetof(ChunkChannel, bytes), std::size_t{24});
    CHECK_EQ(st.chunk.capacity, kChunkCapacity);
    st.chunk.index = 1;
    st.chunk.direction = kChunkHelperToHost;
    st.chunk.bytes = 1234;
    st.chunk.reqSeq = 5;
    st.chunk.doneSeq = 5;
    CHECK_EQ(st.chunk.bytes, 1234u);
}

// ---------------------------------------------------------------------------
//  6b. v1.2 low-latency hybrid spin-wait handshake (state machine + races)
// ---------------------------------------------------------------------------
static void testLowLatencySpinWait() {
    section("v1.2 hybrid spin-wait handshake / sequence sync");

    // --- cache-line isolation + layout -------------------------------------
    CHECK_EQ(sizeof(AudioSpinChannel), std::size_t{128});
    CHECK_EQ(alignof(AudioSpinChannel), std::size_t{64});
    CHECK_EQ(offsetof(SharedState, spin), std::size_t{877696});
    CHECK_EQ(sizeof(SharedState), std::size_t{877824});
    CHECK_EQ(offsetof(AudioSpinChannel, audioSeq), std::size_t{0});
    CHECK_EQ(offsetof(AudioSpinChannel, audioNumSamples), std::size_t{8});
    CHECK_EQ(offsetof(AudioSpinChannel, audioFlags), std::size_t{12});
    CHECK_EQ(offsetof(AudioSpinChannel, audioDoneSeq), std::size_t{64});
    CHECK_EQ(offsetof(AudioSpinChannel, audioStatus), std::size_t{72});
    CHECK_EQ(offsetof(AudioSpinChannel, audioWaiterSleeping), std::size_t{76});
    CHECK_EQ(offsetof(AudioSpinChannel, audioProcessTimeNs), std::size_t{80});
    CHECK_EQ(offsetof(AudioSpinChannel, audioHelperActive), std::size_t{88});
    CHECK_EQ(offsetof(AudioSpinChannel, audioSpinBlocks), std::size_t{96});
    // host-written request flag and helper-written completion flag must not
    // share a cache line (no false sharing between the two pollers)
    CHECK((offsetof(AudioSpinChannel, audioSeq) / 64) !=
          (offsetof(AudioSpinChannel, audioDoneSeq) / 64));
    CHECK((offsetof(AudioSpinChannel, audioDoneSeq) / 64) ==
          (offsetof(AudioSpinChannel, audioWaiterSleeping) / 64));
    CHECK((offsetof(SharedState, spin) % 64) == 0);
    // spin budgets: host 80~150 us window, helper 150 us (active only)
    CHECK(kAudioHostSpinMaxUs >= 80u && kAudioHostSpinMaxUs <= 150u);
    CHECK_EQ(kAudioHostSpinMaxUs, 120u);
    CHECK_EQ(kAudioHelperSpinMaxUs, 150u);
    CHECK_EQ(kAudioHelperWaitMs, 10u);

    static SharedState s;
    initSharedState(s, 4242, 48000, 512, 2, 2);
    // fresh state: no request, no completion, helper not sleeping yet
    CHECK_EQ(s.spin.audioSeq, 0u);
    CHECK_EQ(s.spin.audioDoneSeq, 0u);
    CHECK_EQ(s.spin.audioWaiterSleeping, 0u);
    CHECK_EQ(s.spin.audioHelperActive, 0u);

    // --- fast path: helper is spinning (waiterSleeping == 0) ---------------
    // host publishes -> must NOT need SetEvent(audioReq)
    const uint64_t seq1 = beginAudioBlock(s, 64, kAudioDouble);
    CHECK_EQ(seq1, 1u);
    CHECK(!hostMustSignalAudioReq(s));
    // legacy AudioChannel mirror is kept in sync
    CHECK_EQ(s.audio.requestSeq, 1u);
    CHECK_EQ(s.audio.numSamples, 64u);
    CHECK_EQ(s.audio.flags, static_cast<uint32_t>(kAudioDouble));
    // helper polls with acquire and reads the published fields
    CHECK_EQ(helperPeekAudioSeq(s), 1u);
    CHECK_EQ(s.spin.audioNumSamples, 64u);
    CHECK_EQ(s.spin.audioFlags, static_cast<uint32_t>(kAudioDouble));
    CHECK(!isAudioBlockDone(s, seq1));
    // helper finishes; host observes doneSeq without any kernel event
    helperFinishAudioBlock(s, seq1, kAudioOk, 12345);
    CHECK(isAudioBlockDone(s, seq1));
    CHECK_EQ(completeAudioBlock(s, seq1), kAudioOk);
    CHECK_EQ(s.spin.audioProcessTimeNs, 12345u);
    CHECK_EQ(s.spin.audioDoneSeq, 1u);

    // --- sleeping path: helper announced it is blocked ---------------------
    helperSetAudioWaiterSleeping(s);
    CHECK_EQ(s.spin.audioWaiterSleeping, 1u);
    CHECK(hostMustSignalAudioReq(s));  // host must SetEvent(audioReq)
    const uint64_t seq2 = beginAudioBlock(s, 32, 0);
    CHECK_EQ(seq2, 2u);
    CHECK(hostMustSignalAudioReq(s));
    CHECK(!isAudioBlockDone(s, seq2));
    // helper wakes on the event, polls, clears the sleeping flag
    CHECK_EQ(helperPeekAudioSeq(s), 2u);
    helperClearAudioWaiterSleeping(s);
    CHECK(!hostMustSignalAudioReq(s));
    helperFinishAudioBlock(s, seq2, kAudioOk, 700);
    CHECK_EQ(completeAudioBlock(s, seq2), kAudioOk);

    // --- race invariant A: no request between flag store and re-check ------
    helperSetAudioWaiterSleeping(s);
    CHECK_EQ(helperRecheckAudioSeq(s, 2), 0u);  // safe to block
    helperClearAudioWaiterSleeping(s);

    // --- race invariant B: host publishes between the helper's flag store
    //     and its re-check -> helper sees it and never blocks (no lost wakeup)
    helperSetAudioWaiterSleeping(s);
    const uint64_t seq3 = beginAudioBlock(s, 16, 0);
    CHECK_EQ(seq3, 3u);
    CHECK_EQ(helperRecheckAudioSeq(s, 2), 3u);
    helperClearAudioWaiterSleeping(s);
    helperFinishAudioBlock(s, seq3, kAudioOk, 10);
    CHECK_EQ(completeAudioBlock(s, seq3), kAudioOk);

    // --- race invariant C: host checks the sleep flag (sees 0, skips
    //     SetEvent) BEFORE the helper sets it; the helper's re-check must
    //     still observe the request or the wakeup would be lost ------------
    const uint64_t seq4 = beginAudioBlock(s, 8, 0);
    CHECK(!hostMustSignalAudioReq(s));  // host skips SetEvent(audioReq)
    helperSetAudioWaiterSleeping(s);
    CHECK_EQ(helperRecheckAudioSeq(s, 3), seq4);  // helper sees it, stays awake
    helperClearAudioWaiterSleeping(s);
    helperFinishAudioBlock(s, seq4, kAudioOk, 5);
    CHECK_EQ(completeAudioBlock(s, seq4), kAudioOk);

    // --- crash path publishes through the spin channel too -----------------
    const uint64_t seq5 = beginAudioBlock(s, 8, 0);
    markPluginCrashed(s, seq5, 0xC0000005u);
    CHECK(isAudioBlockDone(s, seq5));
    CHECK_EQ(completeAudioBlock(s, seq5), kAudioCrashed);
    CHECK_EQ(s.spin.audioStatus, kAudioCrashed);
    CHECK_EQ(s.spin.audioDoneSeq, seq5);
    // a stale doneSeq never completes a newer request
    const uint64_t seq6 = beginAudioBlock(s, 8, 0);
    CHECK(!isAudioBlockDone(s, seq6));
    CHECK_EQ(completeAudioBlock(s, seq6), kAudioBadRequest);
}

// ---------------------------------------------------------------------------
//  6c. v1.2 handshake across two threads (host thread <-> helper thread)
// ---------------------------------------------------------------------------
static void testSpinWaitTwoThreads() {
    section("v1.2 spin-wait handshake (host/helper threads, 2000 blocks)");
    static SharedState s;
    initSharedState(s, 77, 48000, 512, 2, 2);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> processed{0};
    std::atomic<uint64_t> spinHits{0};
    std::atomic<uint64_t> sleepHits{0};

    std::thread helper([&] {
        uint64_t last = 0;
        while (!stop.load(std::memory_order_acquire)) {
            uint64_t seq = helperPeekAudioSeq(s);
            bool fromSpin = true;
            if (seq == 0 || seq == last) {
                fromSpin = false;
                helperSetAudioWaiterSleeping(s);
                seq = helperRecheckAudioSeq(s, last);
                helperClearAudioWaiterSleeping(s);
                if (seq == 0) {
                    // emulate the kernel sleep; the real helper waits on the
                    // auto-reset event here
                    std::this_thread::yield();
                    seq = helperPeekAudioSeq(s);
                }
                if (seq == 0 || seq == last) continue;
            }
            last = seq;
            if (fromSpin) spinHits.fetch_add(1, std::memory_order_relaxed);
            else sleepHits.fetch_add(1, std::memory_order_relaxed);
            helperFinishAudioBlock(s, seq, kAudioOk, 42);
            processed.fetch_add(1, std::memory_order_release);
        }
    });

    bool ok = true;
    const uint32_t kBlocks = 2000;
    uint64_t direct = 0, signaled = 0;
    for (uint32_t i = 0; i < kBlocks && ok; ++i) {
        const uint64_t seq = beginAudioBlock(s, 64, 0);
        if (hostMustSignalAudioReq(s)) ++signaled;
        else ++direct;
        const auto start = std::chrono::steady_clock::now();
        while (!isAudioBlockDone(s, seq)) {
            if (std::chrono::steady_clock::now() - start > std::chrono::seconds(3)) {
                ok = false;
                break;
            }
            std::this_thread::yield();
        }
        if (ok && completeAudioBlock(s, seq) != kAudioOk) ok = false;
    }
    stop.store(true, std::memory_order_release);
    helper.join();
    CHECK(ok);
    CHECK_EQ(processed.load(std::memory_order_acquire), static_cast<uint64_t>(kBlocks));
    CHECK_EQ(static_cast<uint64_t>(direct + signaled), static_cast<uint64_t>(kBlocks));
    CHECK_EQ(spinHits.load() + sleepHits.load(), static_cast<uint64_t>(kBlocks));
    std::printf("  blocks=%u direct=%llu signaled=%llu spinHits=%llu sleepHits=%llu\n", kBlocks,
                static_cast<unsigned long long>(direct), static_cast<unsigned long long>(signaled),
                static_cast<unsigned long long>(spinHits.load()),
                static_cast<unsigned long long>(sleepHits.load()));
}

// ---------------------------------------------------------------------------
//  7. JsonUtil
// ---------------------------------------------------------------------------
static void testJsonUtil() {
    section("JsonUtil escape / parse");
    CHECK_EQ(jsonEscape("a\"b\\c\n\t"), std::string("a\\\"b\\\\c\\n\\t"));
    CHECK_EQ(jsonEscape("한글"), std::string("한글"));

    const std::string json =
        "{\"ok\":true,\"n\":-42,\"s\":\"A\\\"B\\\\C\",\"sub\":[\"Fx\",\"Reverb\"],"
        "\"nested\":{\"x\":1},\"sib\":\"\\uD55C\\uAE00\"}";
    bool b = false;
    int64_t n = 0;
    std::string s;
    std::vector<std::string> arr;
    CHECK(jsonGetBool(json, "ok", b) && b);
    CHECK(jsonGetInt(json, "n", n) && n == -42);
    CHECK(jsonGetString(json, "s", s) && s == "A\"B\\C");
    CHECK(jsonGetStringArray(json, "sub", arr) && arr.size() == 2 && arr[0] == "Fx" && arr[1] == "Reverb");
    CHECK(jsonGetString(json, "sib", s) && s == "한글");
    CHECK(!jsonGetString(json, "missing", s));
    std::string_view rawDummy;
    CHECK(jsonGetRaw(json, "sub", rawDummy));
    CHECK_EQ(rawDummy, std::string_view("[\"Fx\",\"Reverb\"]"));
    CHECK(!jsonGetRaw(json, "absent", rawDummy));
}

int main() {
    std::printf("JasonPark Bridge - unit tests (%zu-bit pointers)\n", sizeof(void*) * 8);
    testProtocolAbi();
    testVst2Abi();
    testBridgeIni();
    testFuidAndModuleInfo();
    testPeParser();
    testSharedMemoryStateMachine();
    testLowLatencySpinWait();
    testSpinWaitTwoThreads();
    testJsonUtil();
    std::printf("\n----------------------------------------\n");
    std::printf("PASS %d   FAIL %d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
