// ============================================================================
//  JasonPark Bridge - Wrapper/BridgeWrapper.cpp
//  Windows x64 VST 3.8.0 wrapper (single-component Audio Module Class).
//
//    * x64 VST2 DLL : direct in-process LoadLibraryW (lowest latency), or
//                     x64 helper sandbox when bridge.ini sandbox_x64 = 1
//    * x86 VST2 DLL : JasonParkBridgeHelper32.exe + BridgeProtocol.h shared
//                     memory IPC (crash-isolated, watchdog, silent fallback)
//
//  Built against Steinberg VST 3 SDK v3.8.0 (MIT) via CMake FetchContent.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#  include <immintrin.h>
#  ifndef JPB_WRAPPER_X86_PAUSE
#    define JPB_WRAPPER_X86_PAUSE 1
#  endif
#endif

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/vst/vstbus.h"
#include "public.sdk/source/vst/vstparameters.h"

#include "BridgeConfig.h"
#include "BridgeLog.h"
#include "BridgeProtocol.h"
#include "Fuid.h"
#include "SehGuard.h"
#include "Vst2Abi.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define JPB_LOG(tag, ...) ::jpb::logbridge::write(tag, __VA_ARGS__)
#define JPB_LOGW(tag, ...) ::jpb::logbridge::writeW(tag, __VA_ARGS__)

namespace jpb::wrapper {

using namespace Steinberg;
using namespace Steinberg::Vst;
using jpb::vst2::AEffect;
using jpb::vst2::VstPluginMainProc;
using jpb::vst2::audioMasterCallback;
using jpb::vst2::VstTimeInfo;
using jpb::vst2::VstMidiEvent;
using jpb::vst2::VstEvents;
using jpb::vst2::VstEvent;
using jpb::vst2::VstInt32;
using jpb::vst2::VstIntPtr;
using jpb::vst2::ERect;

// ---------------------------------------------------------------------------
//  String helpers
// ---------------------------------------------------------------------------
static std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0,
                                nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

static std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        // fall back to ANSI code page
        n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// UTF-8 -> UTF-16 into a fixed char16 buffer (null terminated).
static void copyUtf8ToChar16(const std::string& utf8, char16* dst, int cap) {
    if (!dst || cap <= 0) return;
    dst[0] = 0;
    if (utf8.empty()) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                                        nullptr, 0);
    if (n <= 0) return;
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), w.data(), n) <= 0)
        MultiByteToWideChar(CP_ACP, 0, utf8.c_str(), static_cast<int>(utf8.size()), w.data(), n);
    const int c = std::min<int>(cap - 1, n);
    for (int i = 0; i < c; ++i) dst[i] = static_cast<char16>(w[static_cast<std::size_t>(i)]);
    dst[c] = 0;
}

// Raw ANSI (system code page, as returned by VST2 plug-ins) -> UTF-16.
static void copyAnsiToChar16(const std::string& ansi, char16* dst, int cap) {
    if (!dst || cap <= 0) return;
    dst[0] = 0;
    if (ansi.empty()) return;
    int n = MultiByteToWideChar(CP_ACP, 0, ansi.c_str(), static_cast<int>(ansi.size()), nullptr, 0);
    if (n <= 0) {
        copyUtf8ToChar16(ansi, dst, cap);
        return;
    }
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, ansi.c_str(), static_cast<int>(ansi.size()), w.data(), n);
    const int c = std::min<int>(cap - 1, n);
    for (int i = 0; i < c; ++i) dst[i] = static_cast<char16>(w[static_cast<std::size_t>(i)]);
    dst[c] = 0;
}

static std::wstring dirnameOf(const std::wstring& path) {
    std::size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring(L".") : path.substr(0, pos);
}

static std::wstring fileStemOf(const std::wstring& path) {
    std::size_t slash = path.find_last_of(L"\\/");
    std::wstring name = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    std::size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.erase(dot);
    return name;
}

static bool fileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool readFileBytes(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > (64LL << 20)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<std::size_t>(sz.QuadPart));
    DWORD read = 0;
    if (sz.QuadPart > 0 && !ReadFile(h, out.data(), static_cast<DWORD>(sz.QuadPart), &read, nullptr)) {
        CloseHandle(h);
        return false;
    }
    out.resize(read);
    CloseHandle(h);
    return true;
}

// ---------------------------------------------------------------------------
//  Module configuration
//
//  Flat layout (v2): <Output>\<PlugIn>.vst3 is a single PE file that carries
//  the config as an RCDATA resource named "JPB_CONFIG".
//  Fallbacks kept for compatibility:
//    <dir>\<stem>.bridge.ini          (sidecar written when resource embed failed)
//    <dir>\bridge.ini
//    <bundle>\Contents\Resources\bridge.ini   (legacy v1 bundle)
//    <bundle>\Resources\bridge.ini            (early v1 lookup path)
// ---------------------------------------------------------------------------
struct ModuleConfig {
    bool loaded = false;
    BridgeConfig cfg;
    std::wstring moduleFile;
    std::wstring moduleDir;
    std::wstring bundleRoot;
    std::wstring configPath;
    const char* configSource = "none";  // "resource" / "ini" / "none"
    Fuid16 uid;
};

static ModuleConfig g_module;
static std::once_flag g_moduleOnce;

static bool readSelfConfigResource(HMODULE self, const wchar_t* resName, const wchar_t* resType,
                                   std::string& out) {
    HRSRC res = FindResourceW(self, resName, resType);
    if (!res) return false;
    DWORD size = SizeofResource(self, res);
    if (size == 0 || size > (4u << 20)) return false;
    HGLOBAL h = LoadResource(self, res);
    if (!h) return false;
    const void* p = LockResource(h);
    if (!p) return false;
    out.assign(static_cast<const char*>(p), size);
    return true;
}

static void ensureModuleConfig() {
    std::call_once(g_moduleOnce, [] {
        ModuleConfig& m = g_module;
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ensureModuleConfig), &self);
        wchar_t buf[MAX_PATH * 4]{};
        DWORD n = self ? GetModuleFileNameW(self, buf, static_cast<DWORD>(std::size(buf))) : 0;
        m.moduleFile.assign(buf, n);
        m.moduleDir = dirnameOf(m.moduleFile);
        // <Name>.vst3/Contents/x86_64-win/Binary.vst3 -> bundle root is two levels up
        m.bundleRoot = dirnameOf(dirnameOf(m.moduleDir));

        std::string text;
        std::string err;
        bool found = false;

        // 1) Embedded RCDATA resource (flat single-file layout)
        if (self && readSelfConfigResource(self, L"JPB_CONFIG", RT_RCDATA, text)) {
            m.configSource = "resource";
            m.configPath = L"(embedded RCDATA JPB_CONFIG)";
            found = true;
        }

        // 2) Adjacent sidecar / legacy bundle ini
        if (!found) {
            const std::wstring stem = fileStemOf(m.moduleFile);
            const std::wstring candidates[] = {
                m.moduleDir + L"\\" + stem + L".bridge.ini",
                m.moduleDir + L"\\bridge.ini",
                m.bundleRoot + L"\\Contents\\Resources\\bridge.ini",  // correct VST3 bundle path
                m.bundleRoot + L"\\Resources\\bridge.ini",           // legacy wrapper lookup
                dirnameOf(m.bundleRoot) + L"\\bridge.ini",
            };
            for (const std::wstring& c : candidates) {
                if (readFileBytes(c, text)) {
                    m.configPath = c;
                    m.configSource = "ini";
                    found = true;
                    break;
                }
            }
        }

        if (found && parseBridgeIni(text, m.cfg, &err)) {
            m.loaded = true;
        } else {
            // Never leave the module without an identity: derive a stable name
            // and a per-file FUID so the host still lists it (and we can log
            // exactly why it is silent).
            const std::string stemUtf8 = wideToUtf8(fileStemOf(m.moduleFile));
            m.cfg = BridgeConfig{};
            m.cfg.arch = "x86";
            m.cfg.name = stemUtf8.empty() ? std::string("JasonPark Bridge") : stemUtf8;
            m.cfg.vendor = "Unknown";
            m.cfg.category = "Fx";
            m.cfg.uid = fuidToHex(makeFallbackFuid(wideToUtf8(m.moduleFile)));
            if (err.empty()) err = "config not found (no embedded RCDATA, no sidecar .bridge.ini)";
        }
        Fuid16 uid;
        if (fuidFromHex(m.cfg.uid, uid)) {
            m.uid = uid;
        } else {
            m.uid = makePluginFuid(m.cfg.name, m.cfg.vendor, m.cfg.vst2UniqueId, m.cfg.dllPath,
                                   m.cfg.arch);
            m.cfg.uid = fuidToHex(m.uid);
        }

        JPB_LOGW("wrapper", L"module=%ls", m.moduleFile.c_str());
        JPB_LOG("wrapper", "config source=%s loaded=%d name=\"%s\" vendor=\"%s\" arch=%s uid=%s ",
                m.configSource, m.loaded ? 1 : 0, m.cfg.name.c_str(), m.cfg.vendor.c_str(),
                m.cfg.arch.c_str(), m.cfg.uid.c_str());
        if (m.loaded) {
            JPB_LOGW("wrapper", L"config path=%ls", m.configPath.c_str());
            JPB_LOG("wrapper", "dll=%s inputs=%d outputs=%d params=%d programs=%d synth=%d editor=%d",
                    m.cfg.dllPath.c_str(), m.cfg.inputs, m.cfg.outputs, m.cfg.numParams,
                    m.cfg.numPrograms, m.cfg.isSynth ? 1 : 0, m.cfg.hasEditor ? 1 : 0);
        } else {
            JPB_LOG("wrapper", "CONFIG ERROR: %s -> fallback identity used (module will be silent)",
                    err.c_str());
        }
    });
}

// ---------------------------------------------------------------------------
//  v1.3 editor window mode helpers
//
//  "detached" (default, STABLE MODE)  : 32-bit plug-in editors open in a
//      helper-owned top-level floating window (jBridge style). The host slot
//      gets a tiny in-process control panel with a "show editor" button.
//  "embedded" (v1.2.2 behaviour)      : helper container is attached into the
//      host window with cross-process SetParent.
//  x64 in-process plug-ins are always shown directly in the host slot (they
//  live in the host process, so there is no cross-process issue to avoid).
// ---------------------------------------------------------------------------
static bool isHelperBackedConfig() {
    const BridgeConfig& cfg = g_module.cfg;
    return !(cfg.arch == "x64" && !cfg.sandboxX64);
}

static bool isStableDetachedUi() {
    return jpb::isDetachedEditorMode(g_module.cfg) && isHelperBackedConfig();
}

// ---------------------------------------------------------------------------
//  Parameter metadata
// ---------------------------------------------------------------------------
struct ParamMeta {
    std::string name;       // raw ANSI from VST2 plug-in
    std::string label;
    std::string display;
    std::string shortLabel;
    uint32_t flags = 0;
    int32_t stepCount = 0;
    int32_t minInteger = 0;
    int32_t maxInteger = 0;
    bool canAutomate = true;
    bool propsValid = false;
};

struct NotifyItem {
    int32_t index;
    float value;
    uint8_t kind;  // 0 performEdit, 1 beginEdit, 2 endEdit, 3 updateDisplay
};

static constexpr uint32_t kUiNotifyCapacity = 512;
static constexpr uint32_t kUiNotifyMask = kUiNotifyCapacity - 1;

static float clamp01f(float v) {
    if (std::isnan(v)) return 0.0f;
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static uint32_t countTrailingZeros(uint32_t bits) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long idx = 0;
    _BitScanForward(&idx, bits);
    return static_cast<uint32_t>(idx);
#else
    return static_cast<uint32_t>(__builtin_ctz(bits));
#endif
}

// ---------------------------------------------------------------------------
//  x86 PAUSE + QPC helpers for the v1.2 user-mode spin-wait
// ---------------------------------------------------------------------------
static inline void hostCpuPause() noexcept {
#if defined(JPB_WRAPPER_X86_PAUSE)
    _mm_pause();
#else
    YieldProcessor();
#endif
}

static uint64_t hostQpcFrequency() {
    static const uint64_t freq = []() -> uint64_t {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? static_cast<uint64_t>(f.QuadPart) : 10000000ULL;
    }();
    return freq;
}

static inline uint64_t hostQpcNow() {
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<uint64_t>(c.QuadPart);
}

static inline uint64_t hostQpcTicksForUs(uint32_t us) {
    return (hostQpcFrequency() * static_cast<uint64_t>(us)) / 1000000ULL;
}

// ---------------------------------------------------------------------------
//  Helper process client (x86 / x64 sandbox)
// ---------------------------------------------------------------------------
struct HelperClient {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE shmMapping = nullptr;
    HANDLE chunkMapping = nullptr;
    SharedState* shm = nullptr;
    uint8_t* chunk = nullptr;
    HANDLE ctrlReq = nullptr;
    HANDLE ctrlAck = nullptr;
    HANDLE audioReq = nullptr;
    HANDLE audioAck = nullptr;
    HANDLE guiReq = nullptr;
    std::wstring baseName;
    std::wstring reqName;
    std::wstring ackName;
    SRWLOCK callLock = SRWLOCK_INIT;
    uint64_t reqCounter = 0;
    uint64_t lastSentSeq = 0;   // v1.3: seq of the last request written to the call channel
    uint32_t rtTimeoutMs = kDefaultRtTimeoutMs;
    uint32_t ctrlTimeoutMs = kDefaultCtrlTimeoutMs;
    std::atomic<bool> faulted{false};
    std::atomic<bool> exited{false};
    std::atomic<bool> crashed{false};
    // v1.2 hybrid spin-wait diagnostics (host side)
    uint64_t audioBlocks = 0;
    uint64_t audioSpinHits = 0;     // completed inside the user-mode spin
    uint64_t audioWaitFallbacks = 0;  // needed the kernel event wait
    uint64_t audioReqEvents = 0;    // SetEvent(audioReq) because helper was asleep
    uint64_t audioReqDirect = 0;    // request handed over without a kernel event
    bool ready = false;
    std::string lastError;

    static std::wstring findExecutable(const std::wstring& moduleDir, const std::wstring& helperDir,
                                       bool x64Target) {
        std::vector<std::wstring> dirs;
        dirs.push_back(moduleDir);
        if (!helperDir.empty()) dirs.push_back(helperDir);
        std::wstring d = moduleDir;
        for (int i = 0; i < 4; ++i) {
            d += L"\\..";
            dirs.push_back(d);
        }
        std::vector<std::wstring> names;
        if (x64Target) {
            names = {L"JasonParkBridgeHelper64.exe", L"JasonParkBridgeProbe64.exe"};
        } else {
            names = {L"JasonParkBridgeHelper32.exe"};
        }
        for (const auto& dir : dirs) {
            for (const auto& n : names) {
                std::wstring p = dir + L"\\" + n;
                if (fileExists(p)) {
                    wchar_t full[MAX_PATH * 4]{};
                    if (GetFullPathNameW(p.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr))
                        return std::wstring(full);
                    return p;
                }
            }
        }
        return {};
    }

    bool start(const BridgeConfig& cfg, const std::wstring& moduleDir, bool x64Helper, std::string& err) {
        rtTimeoutMs = static_cast<uint32_t>(cfg.rtTimeoutMs > 0 ? cfg.rtTimeoutMs : kDefaultRtTimeoutMs);
        ctrlTimeoutMs =
            static_cast<uint32_t>(cfg.ctrlTimeoutMs > 0 ? cfg.ctrlTimeoutMs : kDefaultCtrlTimeoutMs);

        const std::wstring helperDir = utf8ToWide(cfg.helperDir);
        const std::wstring exe = findExecutable(moduleDir, helperDir, x64Helper);
        if (exe.empty()) {
            err = x64Helper ? "JasonParkBridgeProbe64.exe / Helper64.exe not found"
                            : "JasonParkBridgeHelper32.exe not found";
            JPB_LOGW("wrapper", L"helper not found (searched %ls, helper_dir=%ls)",
                     moduleDir.c_str(), helperDir.c_str());
            return false;
        }
        JPB_LOGW("wrapper", L"helper exe=%ls", exe.c_str());

        static std::atomic<uint32_t> s_counter{0};
        std::wstring base;
        for (int attempt = 0; attempt < 16; ++attempt) {
            const uint32_t n = s_counter.fetch_add(1);
            base = L"Local\\JPB_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                   std::to_wstring(GetTickCount64() & 0xFFFFFFULL) + L"_" + std::to_wstring(n);
            baseName = base;
            reqName = base + L"_creq";
            ackName = base + L"_cack";

            shmMapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                            static_cast<DWORD>(sizeof(SharedState)), base.c_str());
            if (shmMapping) {
                if (GetLastError() == ERROR_ALREADY_EXISTS) {
                    CloseHandle(shmMapping);
                    shmMapping = nullptr;
                    continue;
                }
                break;
            }
        }
        if (!shmMapping) {
            err = "CreateFileMapping failed";
            return false;
        }
        void* view = MapViewOfFile(shmMapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState));
        if (!view) {
            err = "MapViewOfFile(shm) failed";
            stop();
            return false;
        }
        shm = static_cast<SharedState*>(view);
        initSharedState(*shm, static_cast<uint32_t>(GetCurrentProcessId()), 48000, 1024,
                        static_cast<uint32_t>(std::max(0, cfg.inputs)),
                        static_cast<uint32_t>(std::max(0, cfg.outputs)));
        shm->header.useDouble = cfg.doublePrecision ? 1u : 0u;
        shm->header.protocolFlags = (x64Helper ? kPfHelper64 : 0u) | (cfg.sandboxX64 ? kPfSandboxX64 : 0u);
        shm->header.state = kStateLoading;

        std::wstring chunkName = base + L"_chunk";
        chunkMapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                          static_cast<DWORD>(kChunkCapacity), chunkName.c_str());
        if (chunkMapping) {
            chunk = static_cast<uint8_t*>(
                MapViewOfFile(chunkMapping, FILE_MAP_ALL_ACCESS, 0, 0, kChunkCapacity));
        }

        auto makeEvent = [](const std::wstring& name) {
            return CreateEventW(nullptr, FALSE, FALSE, name.c_str());
        };
        ctrlReq = makeEvent(reqName);
        ctrlAck = makeEvent(ackName);
        audioReq = makeEvent(base + L"_areq");
        audioAck = makeEvent(base + L"_aack");
        guiReq = makeEvent(base + L"_greq");
        if (!ctrlReq || !ctrlAck || !audioReq || !audioAck) {
            err = "CreateEvent failed";
            stop();
            return false;
        }

        const std::wstring dllW = utf8ToWide(cfg.dllPath);
        std::wstring cmd = L"\"" + exe + L"\" --shm \"" + base + L"\" --req \"" + reqName +
                           L"\" --ack \"" + ackName + L"\" --dll \"" + dllW + L"\" --parent-pid " +
                           std::to_wstring(GetCurrentProcessId());
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
        if (!CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, flags, nullptr,
                            nullptr, &si, &pi)) {
            const DWORD gle = GetLastError();
            err = "CreateProcess(helper) failed, error " + std::to_string(gle);
            JPB_LOG("wrapper", "CreateProcess(%s) failed err=%lu", wideToUtf8(exe).c_str(),
                    static_cast<unsigned long>(gle));
            stop();
            return false;
        }
        JPB_LOG("wrapper", "helper started pid=%lu dll=%s", static_cast<unsigned long>(pi.dwProcessId),
                cfg.dllPath.c_str());
        process = pi.hProcess;
        job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
            AssignProcessToJobObject(job, process);  // best effort (nested job restrictions)
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        // Wait for the helper to finish loading the plug-in
        const ULONGLONG deadline = GetTickCount64() + kInitTimeoutMs;
        for (;;) {
            const uint32_t st = load32(shm->header.state, std::memory_order_acquire);
            if (st == kStateReady) {
                ready = true;
                break;
            }
            if (st == kStateFailed) {
                lastError = shm->call.text;
                faulted.store(true);
                err = lastError.empty() ? "plug-in load failed" : lastError;
                JPB_LOG("wrapper", "helper reported load failure: %s", err.c_str());
                stop();
                return false;
            }
            if (WaitForSingleObject(ctrlAck, 25) == WAIT_OBJECT_0) continue;
            if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
                lastError = "helper process exited during initialisation";
                faulted.store(true);
                err = lastError;
                return false;
            }
            if (GetTickCount64() >= deadline) {
                lastError = "helper initialisation timed out";
                faulted.store(true);
                err = lastError;
                JPB_LOG("wrapper", "helper init timed out after %u ms", kInitTimeoutMs);
                stop();
                return false;
            }
        }
        if (shm->header.pluginCrashed) {
            lastError = "plug-in crashed during initialisation";
            faulted.store(true);
            crashed.store(true);
            err = lastError;
            stop();
            return false;
        }
        return true;
    }

    bool checkAlive() {
        if (exited.load(std::memory_order_acquire)) return false;
        if (process && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
            exited.store(true, std::memory_order_release);
            faulted.store(true, std::memory_order_release);
            if (lastError.empty()) lastError = "helper process exited unexpectedly";
            return false;
        }
        if (shm && shm->header.pluginCrashed) {
            faulted.store(true, std::memory_order_release);
            crashed.store(true, std::memory_order_release);
            if (lastError.empty()) lastError = "plug-in crashed inside helper";
            return false;
        }
        if (shm && load32(shm->header.state, std::memory_order_acquire) == kStateClosed) {
            faulted.store(true, std::memory_order_release);
            if (lastError.empty()) lastError = "helper closed";
            return false;
        }
        return true;
    }

    // v1.3: make sure the helper has finished a previously timed-out request
    // before the shared call channel is overwritten with a new one. Returns
    // false when the helper stays busy (channel unusable right now).
    bool waitChannelIdle(uint32_t timeoutMs) {
        if (!shm || lastSentSeq == 0) return true;
        if (load64(shm->call.ackSeq, std::memory_order_acquire) == lastSentSeq) return true;
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        for (;;) {
            if (load64(shm->call.ackSeq, std::memory_order_acquire) == lastSentSeq) return true;
            if (!checkAlive()) return false;
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            WaitForSingleObject(ctrlAck, static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 25)));
        }
    }

    // Synchronous control RPC. Returns true when a valid reply was received.
    bool call(CallKind kind, int32_t index, int64_t value, float opt, const void* inData,
              uint32_t inBytes, const char* inText, int64_t& result, int32_t& result32,
              std::string* reply, std::vector<uint8_t>* outData) {
        result = 0;
        result32 = 0;
        if (!shm || !ctrlReq || !ctrlAck) return false;
        if (faulted.load(std::memory_order_acquire) && kind != CallKind::kShutdown) return false;

        // v1.3: effMainsChanged(1)/effStartProcess (resume) may legitimately take
        // several seconds in some 32-bit plug-ins (SynthEdit based synths such
        // as Memorymoon block ~5 s inside resume). Give resume its own,
        // generous deadline instead of the generic 5 s control timeout.
        const uint32_t timeoutMs = (kind == CallKind::kMainsChanged)
                                       ? std::max(ctrlTimeoutMs, kResumeTimeoutMs)
                                       : ctrlTimeoutMs;

        AcquireSRWLockExclusive(&callLock);
        const ULONGLONG callStart = GetTickCount64();
        if (!waitChannelIdle(kind == CallKind::kMainsChanged ? kCtrlDrainTimeoutMs : timeoutMs)) {
            if (!checkAlive()) {
                faulted.store(true, std::memory_order_release);
                lastError = "helper exited / crashed";
            }
            JPB_LOG("wrapper",
                    "control call kind=%u index=%d: helper still busy with seq=%llu (drain timeout)",
                    static_cast<unsigned>(kind), static_cast<int>(index),
                    static_cast<unsigned long long>(lastSentSeq));
            ReleaseSRWLockExclusive(&callLock);
            return false;
        }
        CallChannel& c = shm->call;
        const uint64_t seq = ++reqCounter;
        lastSentSeq = seq;
        c.kind = static_cast<uint32_t>(kind);
        c.opcode = 0;
        c.index = index;
        c.value = value;
        c.opt = opt;
        c.dataBytes = inBytes;
        c.result = 0;
        c.result32 = 0;
        c.flags = 0;
        c.text[0] = 0;
        std::memset(c.inText, 0, sizeof(c.inText));
        if (inText) {
            for (std::size_t i = 0; i + 1 < sizeof(c.inText) && inText[i]; ++i) c.inText[i] = static_cast<uint8_t>(inText[i]);
        }
        if (inData && inBytes > 0 && chunk) {
            const uint32_t copyBytes = std::min<uint32_t>(inBytes, kChunkCapacity);
            std::memcpy(chunk, inData, copyBytes);
            c.dataBytes = copyBytes;
        }
        store32(c.state, kCallBusy, std::memory_order_relaxed);
        store64(c.reqSeq, seq, std::memory_order_release);
        SetEvent(ctrlReq);

        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        bool done = false;
        for (;;) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) break;
            const DWORD waitMs = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 50));
            WaitForSingleObject(ctrlAck, waitMs);
            if (load64(c.ackSeq, std::memory_order_acquire) == seq) {
                done = true;
                break;
            }
            if (!checkAlive()) break;
        }
        if (!done) {
            if (exited.load(std::memory_order_acquire) || crashed.load(std::memory_order_acquire)) {
                faulted.store(true, std::memory_order_release);
                lastError = "plug-in / helper crashed";
                JPB_LOG("wrapper", "control call failed: kind=%u index=%d (helper exited=%d crashed=%d)",
                        static_cast<unsigned>(kind), static_cast<int>(index),
                        exited.load() ? 1 : 0, crashed.load() ? 1 : 0);
            } else {
                // v1.3: a timeout is NOT a permanent fault anymore. The helper
                // keeps executing the request; its late reply is drained by
                // waitChannelIdle() before the next call reuses the channel.
                recordControlTimeout(*shm);
                lastError = "control call timed out";
                JPB_LOG("wrapper",
                        "control call TIMEOUT: kind=%u index=%d opt=%.3f after %u ms "
                        "(bridge stays alive; late reply drains before next call)",
                        static_cast<unsigned>(kind), static_cast<int>(index), static_cast<double>(opt),
                        timeoutMs);
            }
            ReleaseSRWLockExclusive(&callLock);
            return false;
        }

        const uint32_t state = load32(c.state, std::memory_order_relaxed);
        result = c.result;
        result32 = c.result32;
        const uint32_t outBytes = std::min<uint32_t>(c.dataBytes, kChunkCapacity);
        if (reply) {
            char tmp[sizeof(c.text) + 1];
            std::memcpy(tmp, c.text, sizeof(c.text));
            tmp[sizeof(c.text)] = 0;
            reply->assign(tmp);
        }
        if (outData) {
            outData->resize(outBytes);
            if (outBytes > 0 && chunk) std::memcpy(outData->data(), chunk, outBytes);
        }
        ReleaseSRWLockExclusive(&callLock);

        const ULONGLONG took = GetTickCount64() - callStart;
        if (took >= 250) {
            JPB_LOG("wrapper", "slow control call: kind=%u index=%d took %llu ms",
                    static_cast<unsigned>(kind), static_cast<int>(index),
                    static_cast<unsigned long long>(took));
        }
        if (state == kCallCrashed) {
            faulted.store(true, std::memory_order_release);
            crashed.store(true, std::memory_order_release);
            lastError = "plug-in crashed";
            JPB_LOG("wrapper", "control call kind=%u index=%d -> plug-in crashed in helper",
                    static_cast<unsigned>(kind), static_cast<int>(index));
            return false;
        }
        if (state == kCallTimeout) {
            faulted.store(true, std::memory_order_release);
            lastError = "plug-in timeout";
            JPB_LOG("wrapper", "control call kind=%u index=%d -> plug-in timeout in helper",
                    static_cast<unsigned>(kind), static_cast<int>(index));
            return false;
        }
        return true;
    }

    void stop() {
        if (shm && process && !exited.load()) {
            const uint32_t st = load32(shm->header.state, std::memory_order_acquire);
            if (st == kStateReady) {
                const uint64_t seq = ++reqCounter;
                shm->call.kind = static_cast<uint32_t>(CallKind::kShutdown);
                store32(shm->call.state, kCallBusy, std::memory_order_relaxed);
                store64(shm->call.reqSeq, seq, std::memory_order_release);
                if (ctrlReq) SetEvent(ctrlReq);
                const ULONGLONG deadline = GetTickCount64() + 600;
                while (GetTickCount64() < deadline) {
                    if (WaitForSingleObject(process, 20) == WAIT_OBJECT_0) break;
                    if (load64(shm->call.ackSeq, std::memory_order_acquire) == seq) {
                        WaitForSingleObject(process, 500);
                        break;
                    }
                }
            }
        }
        if (process) {
            if (WaitForSingleObject(process, 300) != WAIT_OBJECT_0) {
                TerminateProcess(process, 0);
                WaitForSingleObject(process, 500);
            }
            CloseHandle(process);
            process = nullptr;
        }
        if (job) {
            CloseHandle(job);  // KILL_ON_JOB_CLOSE cleans up a stuck helper
            job = nullptr;
        }
        if (chunk) UnmapViewOfFile(chunk);
        if (chunkMapping) CloseHandle(chunkMapping);
        if (shm) UnmapViewOfFile(shm);
        if (shmMapping) CloseHandle(shmMapping);
        if (ctrlReq) CloseHandle(ctrlReq);
        if (ctrlAck) CloseHandle(ctrlAck);
        if (audioReq) CloseHandle(audioReq);
        if (audioAck) CloseHandle(audioAck);
        if (guiReq) CloseHandle(guiReq);
        chunk = nullptr;
        chunkMapping = nullptr;
        shm = nullptr;
        shmMapping = nullptr;
        ctrlReq = ctrlAck = audioReq = audioAck = guiReq = nullptr;
        if (audioBlocks > 0) {
            JPB_LOG("wrapper",
                    "audio handshake: blocks=%llu spinHits=%llu waitFallbacks=%llu reqEvent=%llu "
                    "reqDirect=%llu",
                    static_cast<unsigned long long>(audioBlocks),
                    static_cast<unsigned long long>(audioSpinHits),
                    static_cast<unsigned long long>(audioWaitFallbacks),
                    static_cast<unsigned long long>(audioReqEvents),
                    static_cast<unsigned long long>(audioReqDirect));
        }
        audioBlocks = audioSpinHits = audioWaitFallbacks = audioReqEvents = audioReqDirect = 0;
        lastSentSeq = 0;
        ready = false;
    }
};

// ---------------------------------------------------------------------------
//  Forward declarations
// ---------------------------------------------------------------------------
class BridgeComponent;
class BridgePlugView;

static SRWLOCK g_effectMapLock = SRWLOCK_INIT;
static std::unordered_map<AEffect*, BridgeComponent*> g_effectMap;
static thread_local BridgeComponent* tlsSelf = nullptr;
static VstIntPtr JPB_VST_CALLBACK inProcessAudioMaster(AEffect* effect, VstInt32 opcode,
                                                        VstInt32 index, VstIntPtr value, void* ptr,
                                                        float opt);

static std::string sehHex(DWORD code) {
    char b[32];
    std::snprintf(b, sizeof(b), "0x%08lX", static_cast<unsigned long>(code));
    return std::string(b);
}

static BridgeComponent* lookupComponent(AEffect* effect) {
    AcquireSRWLockShared(&g_effectMapLock);
    auto it = g_effectMap.find(effect);
    BridgeComponent* c = (it == g_effectMap.end()) ? nullptr : it->second;
    ReleaseSRWLockShared(&g_effectMapLock);
    return c;
}

// ---------------------------------------------------------------------------
//  SEH-isolated in-process VST2 calls (MSVC x64 has real SEH; Clang fallback
//  compiles to plain calls). All functions below are POD-only so MSVC does
//  not emit C2712.
// ---------------------------------------------------------------------------
static VstIntPtr sehDispatch(AEffect* e, VstInt32 op, VstInt32 idx, VstIntPtr val, void* ptr,
                             float opt, DWORD& code) {
    code = 0;
    VstIntPtr r = 0;
    JPB_SEH_TRY {
        r = e->dispatcher(e, op, idx, val, ptr, opt);
    }
    JPB_SEH_EXCEPT(code) { r = 0; }
    return r;
}

static float sehGetParameter(AEffect* e, VstInt32 idx, DWORD& code) {
    code = 0;
    float v = 0.0f;
    JPB_SEH_TRY {
        v = e->getParameter(e, idx);
    }
    JPB_SEH_EXCEPT(code) { v = 0.0f; }
    return v;
}

static void sehSetParameter(AEffect* e, VstInt32 idx, float v, DWORD& code) {
    code = 0;
    JPB_SEH_TRY {
        e->setParameter(e, idx, v);
    }
    JPB_SEH_EXCEPT(code) { code = code ? code : 1; }
}

static bool sehLoadPluginDll(const wchar_t* path, HMODULE& out, DWORD& code) {
    code = 0;
    out = nullptr;
    JPB_SEH_TRY {
        out = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    JPB_SEH_EXCEPT(code) { out = nullptr; }
    return code == 0 && out != nullptr;
}

static AEffect* sehCallPluginEntry(VstPluginMainProc proc, audioMasterCallback cb, DWORD& code) {
    code = 0;
    AEffect* e = nullptr;
    JPB_SEH_TRY {
        e = proc(cb);
    }
    JPB_SEH_EXCEPT(code) { e = nullptr; }
    return e;
}

static void sehProcessF(AEffect* e, float** in, float** out, VstInt32 n, DWORD& code) {
    code = 0;
    JPB_SEH_TRY {
        e->processReplacing(e, in, out, n);
    }
    JPB_SEH_EXCEPT(code) { code = code ? code : 1; }
}

static void sehProcessD(AEffect* e, double** in, double** out, VstInt32 n, DWORD& code) {
    code = 0;
    JPB_SEH_TRY {
        e->processDoubleReplacing(e, in, out, n);
    }
    JPB_SEH_EXCEPT(code) { code = code ? code : 1; }
}

static void sehProcessLegacy(AEffect* e, float** in, float** out, VstInt32 n, DWORD& code) {
    code = 0;
    JPB_SEH_TRY {
        e->process(e, in, out, n);
    }
    JPB_SEH_EXCEPT(code) { code = code ? code : 1; }
}

static bool sehGetVstEntry(HMODULE mod, VstPluginMainProc& out, bool& usedLegacyMain) {
    out = nullptr;
    usedLegacyMain = false;
    FARPROC procRaw = GetProcAddress(mod, "VSTPluginMain");
    if (!procRaw) {
        procRaw = GetProcAddress(mod, "main");
        usedLegacyMain = procRaw != nullptr;
    }
    if (!procRaw) return false;
    std::memcpy(&out, &procRaw, sizeof(out));
    return out != nullptr;
}

// ---------------------------------------------------------------------------
//  BridgePlugView
// ---------------------------------------------------------------------------
class BridgePlugView final : public IPlugView {
public:
    explicit BridgePlugView(BridgeComponent* comp) : mComp(comp) {}

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override;
    uint32 PLUGIN_API addRef() override {
        return static_cast<uint32>(mRefCount.fetch_add(1, std::memory_order_acq_rel) + 1);
    }
    uint32 PLUGIN_API release() override {
        const uint32 r = static_cast<uint32>(mRefCount.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (r == 0) delete this;
        return r;
    }

    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override;
    tresult PLUGIN_API attached(void* parent, FIDString type) override;
    tresult PLUGIN_API removed() override;
    tresult PLUGIN_API onWheel(float) override { return kResultFalse; }
    tresult PLUGIN_API onKeyDown(char16 c, int16 keyCode, int16 modifiers) override;
    tresult PLUGIN_API onKeyUp(char16 c, int16 keyCode, int16 modifiers) override;
    tresult PLUGIN_API getSize(ViewRect* size) override;
    tresult PLUGIN_API onSize(ViewRect* newSize) override;
    tresult PLUGIN_API onFocus(TBool) override { return kResultFalse; }
    tresult PLUGIN_API setFrame(IPlugFrame* frame) override;
    tresult PLUGIN_API canResize() override;
    tresult PLUGIN_API checkSizeConstraint(ViewRect* rect) override;

    void updateSize(int w, int h) {
        mRect.left = 0;
        mRect.top = 0;
        mRect.right = w;
        mRect.bottom = h;
    }
    void requestHostResize(int w, int h) {
        updateSize(w, h);
        if (mFrame) {
            ViewRect r{0, 0, w, h};
            mFrame->resizeView(this, &r);
        }
    }
    IPlugFrame* frame() const { return mFrame; }
    bool isAttached() const { return mAttached; }

private:
    ~BridgePlugView() {
        if (mFrame) mFrame->release();
        mFrame = nullptr;
    }
    // A newly created VST3 object carries one reference for the caller (same
    // convention as Steinberg::FObject / CPluginView). Starting the count at 0
    // made the first addRef()+release() pair (e.g. a host smart-pointer or
    // queryInterface cycle) delete the view while the host still owned the
    // pointer returned by createView() -> dangling IPlugView* -> Cubase 13
    // crashed in its Plug-in Window UI (vtable call into freed memory).
    std::atomic<uint32> mRefCount{1};
    BridgeComponent* mComp = nullptr;
    IPlugFrame* mFrame = nullptr;
    ViewRect mRect{0, 0, 480, 320};
    bool mAttached = false;
};

// ---------------------------------------------------------------------------
//  BridgeComponent
// ---------------------------------------------------------------------------
class BridgeComponent : public SingleComponentEffect {
public:
    BridgeComponent();
    ~BridgeComponent() override;

    static FUnknown* createInstance(void*) {
        return static_cast<IAudioProcessor*>(new BridgeComponent());
    }

    // IPluginBase
    tresult PLUGIN_API initialize(FUnknown* context) override;
    tresult PLUGIN_API terminate() override;
    // IComponent
    tresult PLUGIN_API setActive(TBool state) override;
    tresult PLUGIN_API setState(IBStream* state) override;
    tresult PLUGIN_API getState(IBStream* state) override;
    // IEditController
    tresult PLUGIN_API setEditorState(IBStream*) override { return kResultOk; }
    tresult PLUGIN_API getEditorState(IBStream*) override { return kResultOk; }
    tresult PLUGIN_API setComponentState(IBStream*) override { return kResultOk; }
    ParamValue PLUGIN_API getParamNormalized(ParamID tag) override;
    tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) override;
    tresult PLUGIN_API getParamStringByValue(ParamID tag, ParamValue valueNormalized,
                                             String128 string) override;
    tresult PLUGIN_API getParamValueByString(ParamID tag, TChar* string,
                                             ParamValue& valueNormalized) override;
    IPlugView* PLUGIN_API createView(FIDString name) override;
    // IAudioProcessor
    tresult PLUGIN_API setupProcessing(ProcessSetup& newSetup) override;
    tresult PLUGIN_API canProcessSampleSize(int32 symbolicSampleSize) override;
    uint32 PLUGIN_API getLatencySamples() override { return mInitialDelay; }
    uint32 PLUGIN_API getTailSamples() override { return mTailSize > 0 ? mTailSize : kNoTail; }
    tresult PLUGIN_API setProcessing(TBool state) override { return state ? kResultOk : kResultOk; }
    tresult PLUGIN_API process(ProcessData& data) override;
    tresult processChunk(ProcessData& data);

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (obj) *obj = nullptr;  // SingleComponentEffect leaves *obj untouched for IConnectionPoint::iid
        return SingleComponentEffect::queryInterface(iid, obj);
    }
    REFCOUNT_METHODS(SingleComponentEffect)

    // ---- callbacks used by views / audioMaster ----
    AEffect* effect() const { return mEffect; }
    VstIntPtr handleAudioMaster(VstInt32 opcode, VstInt32 index, VstIntPtr value, void* ptr, float opt);
    bool viewAttached(BridgePlugView* view, void* hwnd);
    void viewRemoved(BridgePlugView* view);
    void viewResized(int w, int h);
    bool viewNeedsInitialRect(int& w, int& h);
    bool editKey(bool down, char16 c, int16 keyCode, int16 modifiers);
    // Called from host UI-thread entry points (createView / IPlugView methods).
    void onUiThreadCall();

    // ---- helper / IPC operations ----
    bool editOpen(void* parent);
    bool editOpenDetached();
    void editClose();
    bool editGetRect(int& w, int& h);

    // v1.3 stable mode: in-process control panel inside the host slot
    void showDetachedEditor();
    bool createPanel(HWND host);
    void destroyPanel();

private:
    enum class Mode { kNone, kInProcess, kHelper };
    Mode mMode = Mode::kNone;

    // Backend (VST2 DLL / Helper32) is loaded lazily on first real use
    // (setupProcessing / setActive(true) / createView / state), NOT during
    // initialize(): Cubase's vst3scanner instantiates and initializes every
    // module in a tight loop and must not spawn helper processes there.
    std::once_flag mBackendOnce;
    std::atomic<bool> mBackendTried{false};

    // common metadata
    uint32_t mNumParams = 0;
    uint32_t mNumInputs = 2;
    uint32_t mNumOutputs = 2;
    uint32_t mNumPrograms = 0;
    uint32_t mInitialDelay = 0;
    uint32_t mTailSize = 0;
    bool mCanDouble = false;
    bool mUseDouble = false;
    bool mHasEditor = false;
    bool mIsSynth = false;
    bool mProgramChunks = false;
    bool mReady = false;
    std::atomic<bool> mFaulted{false};
    bool mActive = false;
    std::string mLoadError;

    double mSampleRate = 48000.0;
    int32_t mMaxBlockSize = 1024;

    std::vector<ParamMeta> mMeta;
    std::atomic<float> mParamValues[kMaxParams];
    std::atomic<uint32_t> mDirty[(kMaxParams + 31) / 32];
    static constexpr uint32_t kDirtyWords = (kMaxParams + 31) / 32;

    // helper backend
    HelperClient mHelper;
    bool mUseHelper = false;
    uint64_t mLastEditSeq = 0;
    uint64_t mLastResizeSeq = 0;
    uint32_t mLastHelperTimeoutCount = 0;

    // in-process backend
    HMODULE mDll = nullptr;
    AEffect* mEffect = nullptr;
    VstPluginMainProc mEntry = nullptr;
    std::wstring mDllPathW;

    // in-process audioMaster support
    VstTimeInfo mTimeInfo{};
    std::vector<VstMidiEvent> mInMidi;  // reserved capacity, cleared each block
    std::vector<uint8_t> mInEventsBuf;
    std::string mDirectoryAnsi;         // audioMasterGetDirectory
    std::atomic<uint64_t> mUnsupportedLogged{0};
    std::vector<VstMidiEvent> mOutMidi;
    std::atomic<uint32_t> mOutMidiCount{0};
    std::atomic<uint64_t> mResizeSeq{0};
    std::atomic<int32_t> mResizeW{0};
    std::atomic<int32_t> mResizeH{0};
    std::atomic<bool> mIoChanged{false};

    // UI notifications (in-process plugin -> monitor thread -> host)
    NotifyItem mNotifyQueue[kUiNotifyCapacity]{};
    uint32_t mNotifyHead = 0;
    uint32_t mNotifyTail = 0;
    SRWLOCK mNotifyLock = SRWLOCK_INIT;

    // view + monitor
    std::atomic<BridgePlugView*> mActiveView{nullptr};
    SRWLOCK mViewLock = SRWLOCK_INIT;
    std::atomic<HWND> mPanelHwnd{nullptr};   // v1.3 stable-mode control panel
    HANDLE mMonitorThread = nullptr;
    HANDLE mMonitorStop = nullptr;
    std::atomic<bool> mTerminating{false};

    // UI-thread dispatcher (host callbacks must be delivered on the host UI
    // thread - Cubase 13's plug-in window / Quick Controls UI is not thread safe)
    std::atomic<HWND> mUiHwnd{nullptr};
    DWORD mUiThreadId = 0;
    std::atomic<bool> mUiPumpPosted{false};
    std::atomic<uint32_t> mPendingRestartFlags{0};
    std::atomic<int32_t> mPendingResizeW{0};
    std::atomic<int32_t> mPendingResizeH{0};
    std::atomic<bool> mPendingResize{false};

    // one-shot diagnostics
    std::atomic<bool> mLoggedFirstProcess{false};
    std::atomic<bool> mLoggedFirstMidi{false};
    std::atomic<bool> mLoggedFirstParamStr{false};

    // ---- helpers ----
    void markParamDirty(uint32_t tag) {
        if (tag < kMaxParams) {
            mDirty[tag >> 5].fetch_or(1u << (tag & 31), std::memory_order_release);
        }
    }
    void applyParamToBackend(int32_t index, float value);
    void drainDirtyParams();
    void collectInputParamChanges(IParameterChanges* changes);
    void pushInMidi(uint8_t status, uint8_t d1, uint8_t d2, int32 deltaFrames);
    void buildMidiFromEvents(IEventList* events);
    void fillTimeSnapshot(ProcessContext* pc);
    bool backendProcess(ProcessData& data, bool useDouble, int32 n);
    bool backendProcessHelper(ProcessData& data, bool useDouble, int32 n);
    bool backendProcessInProcess(ProcessData& data, bool useDouble, int32 n);
    void appendMidiOut(IEventList* out, const VstMidiEvent& me);
    void pushUiNotify(int32_t index, float value, uint8_t kind);
    void drainUiNotify();

    // backend ops (branch on mode)
    void backendSetSampleRate(double sr);
    void backendSetBlockSize(int32 bs);
    void backendSetMainsChanged(bool on);
    bool backendSetParam(int32_t index, float v);
    bool backendSetParamBulk(const std::vector<float>& vals);
    void backendRefreshParams(std::vector<float>& out);
    int32_t backendGetProgram();
    bool backendSetProgram(int32_t prog);
    std::string backendQueryString(CallKind kind, int32_t index = 0);
    int64_t backendQueryInt(CallKind kind, int32_t index = 0);
    bool backendCanDo(const std::string& what);
    bool backendString2Param(int32_t index, const std::string& text);
    bool backendGetChunk(int32_t index, std::vector<uint8_t>& out);
    bool backendSetChunk(int32_t index, const std::vector<uint8_t>& data);
    std::string backendGetParamDisplay(int32_t index);

    // in-process lifecycle
    bool loadInProcess(const BridgeConfig& cfg, std::string& err);
    void unloadInProcess();
    void loadHelperMetadata();
    void loadInProcessMetadata();
    void buildParametersFromMeta();
    void refreshParameterInfoFromMeta(bool countChanged);
    void ensureBackendLoaded();
    void loadBackendOnce();
    std::string metaDisplayFor(uint32_t tag) const;

    // monitor thread
    static DWORD WINAPI monitorThreadProc(LPVOID param);
    void monitorLoop();
    void notifyViewResize(int32_t w, int32_t h);
    void finishStateUpdate(const std::vector<float>& vals);

    // UI-thread dispatch helpers
    static LRESULT CALLBACK uiPumpWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void ensureUiPumpWindow();
    void destroyUiPumpWindow();
    void scheduleUiPump();
    void pumpUiWork();
    void flushPendingRestart();
    void applyPendingResize();
    void requestRestartComponent(uint32_t flags);
};

// ---------------------------------------------------------------------------
//  in-process audioMaster callback
// ---------------------------------------------------------------------------
static VstIntPtr JPB_VST_CALLBACK inProcessAudioMaster(AEffect* effect, VstInt32 opcode,
                                                        VstInt32 index, VstIntPtr value,
                                                        void* ptr, float opt) {
    BridgeComponent* self = tlsSelf;
    if (!self || (self->effect() != nullptr && self->effect() != effect))
        self = lookupComponent(effect);
    if (!self) return 0;
    return self->handleAudioMaster(opcode, index, value, ptr, opt);
}

// ---------------------------------------------------------------------------
//  Constructor / destructor
// ---------------------------------------------------------------------------
BridgeComponent::BridgeComponent() {
    for (uint32_t i = 0; i < kMaxParams; ++i) mParamValues[i].store(0.0f, std::memory_order_relaxed);
    for (uint32_t i = 0; i < kDirtyWords; ++i) mDirty[i].store(0u, std::memory_order_relaxed);
}

BridgeComponent::~BridgeComponent() {
    if (mDll || mHelper.shm) {
        // terminate() normally handles cleanup; guard against host leaks.
        if (mMonitorStop) SetEvent(mMonitorStop);
        if (mMonitorThread) {
            WaitForSingleObject(mMonitorThread, 1000);
            CloseHandle(mMonitorThread);
            mMonitorThread = nullptr;
        }
        if (mMode == Mode::kHelper) mHelper.stop();
        if (mMode == Mode::kInProcess) unloadInProcess();
    }
    destroyPanel();
    destroyUiPumpWindow();
}

// ---------------------------------------------------------------------------
//  Monitor thread
// ---------------------------------------------------------------------------
DWORD WINAPI BridgeComponent::monitorThreadProc(LPVOID param) {
    reinterpret_cast<BridgeComponent*>(param)->monitorLoop();
    return 0;
}

void BridgeComponent::pushUiNotify(int32_t index, float value, uint8_t kind) {
    AcquireSRWLockExclusive(&mNotifyLock);
    if (mNotifyHead - mNotifyTail < kUiNotifyCapacity) {
        NotifyItem& it = mNotifyQueue[mNotifyHead & kUiNotifyMask];
        it.index = index;
        it.value = value;
        it.kind = kind;
        ++mNotifyHead;
    }
    ReleaseSRWLockExclusive(&mNotifyLock);
}

void BridgeComponent::drainUiNotify() {
    NotifyItem items[32];
    int count = 0;
    AcquireSRWLockExclusive(&mNotifyLock);
    while (count < 32 && mNotifyTail != mNotifyHead) {
        items[count++] = mNotifyQueue[mNotifyTail & kUiNotifyMask];
        ++mNotifyTail;
    }
    ReleaseSRWLockExclusive(&mNotifyLock);
    for (int i = 0; i < count; ++i) {
        const NotifyItem& it = items[i];
        if (it.index < 0 || static_cast<uint32_t>(it.index) >= mNumParams) continue;
        if (it.kind == 1) {
            beginEdit(static_cast<ParamID>(it.index));
        } else if (it.kind == 2) {
            endEdit(static_cast<ParamID>(it.index));
        } else if (it.kind == 0) {
            const float v = clamp01f(it.value);
            const float prev = mParamValues[it.index].exchange(v, std::memory_order_acq_rel);
            if (Parameter* p = parameters.getParameter(static_cast<ParamID>(it.index)))
                p->setNormalized(v);
            if (std::fabs(prev - v) > 1e-6f) performEdit(static_cast<ParamID>(it.index), v);
        }
    }
}

// ---------------------------------------------------------------------------
//  UI-thread dispatcher
//
//  IComponentHandler::beginEdit / performEdit / endEdit / restartComponent and
//  IPlugFrame::resizeView must be called on the host's UI thread. The monitor
//  thread only queues work; delivery happens from a hidden message-only window
//  created on the host UI thread (first createView / IPlugView call), so the
//  host's own message loop runs our pump back on that same thread.
// ---------------------------------------------------------------------------
static constexpr UINT kUiPumpMsg = WM_APP + 0x4A50;
static constexpr UINT kUiDestroyMsg = WM_APP + 0x4A51;

// v1.3: the pump window's GWLP_USERDATA points at this small context instead
// of the BridgeComponent itself. The component clears ctx->comp (= nullptr) as
// soon as teardown starts, so a kUiPumpMsg still queued on the host UI thread
// can never call into a freed component (the v1.2.x "Cubase dies right after
// an instrument swap" use-after-free).
struct UiPumpState {
    std::atomic<BridgeComponent*> comp{nullptr};
};

LRESULT CALLBACK BridgeComponent::uiPumpWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<UiPumpState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case kUiPumpMsg: {
            if (st) {
                BridgeComponent* comp = st->comp.load(std::memory_order_acquire);
                if (comp) {
                    comp->mUiPumpPosted.store(false, std::memory_order_release);
                    comp->pumpUiWork();
                }
            }
            return 0;
        }
        case kUiDestroyMsg: {
            MSG m;
            while (PeekMessageW(&m, hwnd, kUiPumpMsg, kUiPumpMsg, PM_REMOVE)) {
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            DestroyWindow(hwnd);
            delete st;
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void BridgeComponent::ensureUiPumpWindow() {
    if (mUiHwnd.load(std::memory_order_acquire)) return;
    static std::once_flag classOnce;
    static HMODULE selfModule = nullptr;
    std::call_once(classOnce, [] {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&BridgeComponent::uiPumpWndProc), &self);
        selfModule = self;
        WNDCLASSW wc{};
        wc.lpfnWndProc = &BridgeComponent::uiPumpWndProc;
        wc.hInstance = self;
        wc.lpszClassName = L"JasonParkBridgeUiPump";
        RegisterClassW(&wc);  // ok if already registered by another instance
    });
    HWND h = CreateWindowExW(0, L"JasonParkBridgeUiPump", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                             selfModule, nullptr);
    if (h) {
        auto* st = new UiPumpState();
        st->comp.store(this, std::memory_order_release);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        mUiThreadId = GetCurrentThreadId();
        mUiHwnd.store(h, std::memory_order_release);
        JPB_LOG("wrapper", "ui pump window created (tid=%lu)",
                static_cast<unsigned long>(mUiThreadId));
    } else {
        JPB_LOG("wrapper", "ui pump window creation failed err=%lu",
                static_cast<unsigned long>(GetLastError()));
    }
}

void BridgeComponent::destroyUiPumpWindow() {
    HWND h = mUiHwnd.exchange(nullptr, std::memory_order_acq_rel);
    if (!h) return;
    const DWORD uiTid = mUiThreadId;
    mUiThreadId = 0;
    auto* st = reinterpret_cast<UiPumpState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    // Detach the component first: any pump message dispatched from now on is a no-op.
    if (st) st->comp.store(nullptr, std::memory_order_release);
    if (GetCurrentThreadId() == uiTid) {
        MSG m;
        while (PeekMessageW(&m, h, kUiPumpMsg, kUiPumpMsg, PM_REMOVE)) {
        }
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        DestroyWindow(h);
        delete st;
        return;
    }
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(h, kUiDestroyMsg, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 2000, &res) == 0) {
        // Host UI thread is busy: let it destroy the window later. The context
        // (GWLP_USERDATA) survives until kUiDestroyMsg is delivered, and comp
        // is already nullptr so nothing touches the component again.
        PostMessageW(h, kUiDestroyMsg, 0, 0);
    }
}

void BridgeComponent::scheduleUiPump() {
    HWND h = mUiHwnd.load(std::memory_order_acquire);
    if (!h) return;  // no UI entry yet: work stays queued until the host calls createView
    if (!mUiPumpPosted.exchange(true, std::memory_order_acq_rel))
        PostMessageW(h, kUiPumpMsg, 0, 0);
}

void BridgeComponent::flushPendingRestart() {
    const uint32_t flags = mPendingRestartFlags.exchange(0, std::memory_order_acq_rel);
    if (flags == 0) return;
    IComponentHandler* handler = getComponentHandler();
    if (!handler) {
        mPendingRestartFlags.fetch_or(flags, std::memory_order_acq_rel);
        return;
    }
    JPB_LOG("wrapper", "restartComponent(0x%X) -> host (ui thread)", flags);
    handler->restartComponent(static_cast<int32>(flags));
}

void BridgeComponent::applyPendingResize() {
    if (!mPendingResize.exchange(false, std::memory_order_acq_rel)) return;
    const int32_t w = mPendingResizeW.load(std::memory_order_acquire);
    const int32_t h = mPendingResizeH.load(std::memory_order_acquire);
    if (w <= 0 || h <= 0) return;
    // v1.3 stable mode: the floating editor resizes itself inside the helper
    // (gui.resizeSeq); the host slot shows the fixed-size control panel.
    if (isStableDetachedUi()) return;
    BridgePlugView* v = nullptr;
    AcquireSRWLockShared(&mViewLock);
    v = mActiveView.load(std::memory_order_acquire);
    if (v) v->addRef();
    ReleaseSRWLockShared(&mViewLock);
    if (v) {
        JPB_LOG("wrapper", "resizeView(%d x %d) -> host (ui thread)", static_cast<int>(w),
                static_cast<int>(h));
        v->requestHostResize(w, h);
        v->release();
    }
}

void BridgeComponent::pumpUiWork() {
    drainUiNotify();
    flushPendingRestart();
    applyPendingResize();
}

void BridgeComponent::onUiThreadCall() {
    if (mUiThreadId == 0) mUiThreadId = GetCurrentThreadId();
    ensureUiPumpWindow();
    scheduleUiPump();
}

void BridgeComponent::requestRestartComponent(uint32_t flags) {
    if (!getComponentHandler()) return;
    mPendingRestartFlags.fetch_or(flags, std::memory_order_acq_rel);
    JPB_LOG("wrapper", "restartComponent(0x%X) queued for ui thread", flags);
    scheduleUiPump();
}

void BridgeComponent::notifyViewResize(int32_t w, int32_t h) {
    if (w <= 0 || h <= 0) return;
    mPendingResizeW.store(w, std::memory_order_release);
    mPendingResizeH.store(h, std::memory_order_release);
    mPendingResize.store(true, std::memory_order_release);
    scheduleUiPump();
}

void BridgeComponent::monitorLoop() {
    while (!mTerminating.load(std::memory_order_acquire)) {
        if (WaitForSingleObject(mMonitorStop, 25) == WAIT_OBJECT_0) break;

        if (mMode == Mode::kHelper && mHelper.shm) {
            if (!mHelper.checkAlive()) {
                mFaulted = true;
            }
            SharedState& s = *mHelper.shm;
            ParamChangeSlot p{};
            while (paramRingPop(s.paramOut, p)) {
                pushUiNotify(p.index, p.value, 0);
            }
            const uint64_t es = load64(s.params.editSeq, std::memory_order_acquire);
            if (es != mLastEditSeq) {
                mLastEditSeq = es;
                const uint32_t st = s.params.editState;
                const int32_t idx = static_cast<int32_t>(s.params.editIndex);
                if (st == 1) pushUiNotify(idx, 0, 1);
                else if (st == 2) pushUiNotify(idx, 0, 2);
                else if (st == 3) {
                    // updateDisplay: refresh snapshot values
                    for (uint32_t i = 0; i < mNumParams && i < kMaxParams; ++i) {
                        const float v = s.params.values[i];
                        if (std::fabs(mParamValues[i].load() - v) > 1e-6f)
                            pushUiNotify(static_cast<int32_t>(i), v, 0);
                    }
                }
            }
            const uint64_t rs = load64(s.gui.resizeSeq, std::memory_order_acquire);
            if (rs != mLastResizeSeq && rs != 0) {
                mLastResizeSeq = rs;
                notifyViewResize(s.gui.width, s.gui.height);
            }
            // helper counted an RT timeout?
            const uint32_t tc = load32(s.header.timeoutCount, std::memory_order_acquire);
            if (tc != mLastHelperTimeoutCount) {
                mLastHelperTimeoutCount = tc;
                mFaulted = true;
            }
        } else if (mMode == Mode::kInProcess) {
            // VST2 editors rely on periodic effEditIdle to refresh their UI.
            // There is no host-side idle callback for in-process x64 DLLs, so
            // drive it from this monitor thread while a view is attached.
            if (mEffect && mHasEditor && !mFaulted &&
                mActiveView.load(std::memory_order_acquire) != nullptr) {
                DWORD code = 0;
                tlsSelf = this;
                sehDispatch(mEffect, vst2::effEditIdle, 0, 0, nullptr, 0.0f, code);
                tlsSelf = nullptr;
                if (code != 0) {
                    mFaulted = true;
                    JPB_LOG("wrapper", "effEditIdle crashed (SEH %s)", sehHex(code).c_str());
                }
            }
            const uint64_t rs = mResizeSeq.load(std::memory_order_acquire);
            if (rs != mLastResizeSeq && rs != 0) {
                mLastResizeSeq = rs;
                notifyViewResize(mResizeW.load(std::memory_order_acquire),
                                 mResizeH.load(std::memory_order_acquire));
            }
        }
        // Hand all queued host callbacks to the host UI thread (posted message).
        scheduleUiPump();
    }
}

// ---------------------------------------------------------------------------
//  in-process audioMaster handling
// ---------------------------------------------------------------------------
VstIntPtr BridgeComponent::handleAudioMaster(VstInt32 opcode, VstInt32 index, VstIntPtr value,
                                             void* ptr, float opt) {
    switch (opcode) {
        case vst2::audioMasterAutomate:
            if (index >= 0 && static_cast<uint32_t>(index) < kMaxParams) {
                const float v = clamp01f(opt);
                mParamValues[index].store(v, std::memory_order_release);
                pushUiNotify(index, v, 0);
            }
            return 0;
        case vst2::audioMasterVersion:
            return 2400;
        case vst2::audioMasterCurrentId:
            return mEffect ? static_cast<VstIntPtr>(mEffect->uniqueID) : 0;
        case vst2::audioMasterIdle:
            // Forward host idle to effEditIdle when an editor is open.
            if (mMode == Mode::kInProcess && mEffect && mHasEditor &&
                mActiveView.load(std::memory_order_acquire) && !mFaulted) {
                DWORD code = 0;
                (void)sehDispatch(mEffect, vst2::effEditIdle, 0, 0, nullptr, 0.0f, code);
            }
            return 0;
        case vst2::audioMasterWantMidi:
            return 1;
        case vst2::audioMasterGetNumAutomatableParameters:
            return static_cast<VstIntPtr>(mNumParams);
        case vst2::audioMasterGetParameterQuantization:
            return 1;
        case vst2::audioMasterWillReplaceOrAccumulate:
            return 1;  // wrapper zeroes outputs and VST2 processReplacing replaces
        case vst2::audioMasterGetTime: {
            // VST2: `value` is a bitmask of requested VstTimeInfo fields.
            // Return a filtered copy with invalid fields zeroed so plugins that
            // check flags (or blindly read) both behave correctly.
            thread_local VstTimeInfo filtered{};
            const VstInt32 mask = static_cast<VstInt32>(value);
            const VstTimeInfo& src = mTimeInfo;
            filtered = src;
            const VstInt32 valid = src.flags;
            if ((mask & vst2::kVstTempoValid) == 0 || (valid & vst2::kVstTempoValid) == 0)
                filtered.tempo = 0.0;
            if ((mask & vst2::kVstPpqPosValid) == 0 || (valid & vst2::kVstPpqPosValid) == 0)
                filtered.ppqPos = 0.0;
            if ((mask & vst2::kVstBarsValid) == 0 || (valid & vst2::kVstBarsValid) == 0)
                filtered.barStartPos = 0.0;
            if ((mask & vst2::kVstCyclePosValid) == 0 || (valid & vst2::kVstCyclePosValid) == 0) {
                filtered.cycleStartPos = 0.0;
                filtered.cycleEndPos = 0.0;
            }
            if ((mask & vst2::kVstTimeSigValid) == 0 || (valid & vst2::kVstTimeSigValid) == 0) {
                filtered.timeSigNumerator = 0;
                filtered.timeSigDenominator = 0;
            }
            if ((mask & vst2::kVstNanosValid) == 0 || (valid & vst2::kVstNanosValid) == 0)
                filtered.nanoSeconds = 0.0;
            if ((mask & vst2::kVstSmpteValid) == 0 || (valid & vst2::kVstSmpteValid) == 0) {
                filtered.smpteOffset = 0;
                filtered.smpteFrameRate = 0;
            }
            if ((mask & vst2::kVstClockValid) == 0 || (valid & vst2::kVstClockValid) == 0)
                filtered.samplesToNextClock = 0;
            filtered.flags = valid & (mask | vst2::kVstTransportChanged |
                                      vst2::kVstTransportPlaying |
                                      vst2::kVstTransportRecording);
            return reinterpret_cast<VstIntPtr>(&filtered);
        }
        case vst2::audioMasterGetInputSpeakerArrangement:
        case vst2::audioMasterGetOutputSpeakerArrangement: {
            // VstSpeakerArrangement { VstInt32 type; VstInt32 numChannels; VstSpeakerProperties speakers[8]; }
            if (!ptr) return 0;
            struct MinimalSpeakerArrangement {
                VstInt32 type;
                VstInt32 numChannels;
                uint8_t speakers[8 * 24];
            };
            MinimalSpeakerArrangement* arr = static_cast<MinimalSpeakerArrangement*>(ptr);
            const uint32_t ch = (opcode == vst2::audioMasterGetInputSpeakerArrangement) ? mNumInputs
                                                                                        : mNumOutputs;
            arr->type = ch == 1 ? 0 : (ch == 2 ? 0 : 0);
            arr->numChannels = static_cast<VstInt32>(std::min<uint32_t>(ch, 8));
            std::memset(arr->speakers, 0, sizeof(arr->speakers));
            return 1;
        }
        case vst2::audioMasterProcessEvents: {
            if (!ptr) return 0;
            VstEvents* events = reinterpret_cast<VstEvents*>(ptr);
            for (VstInt32 i = 0; i < events->numEvents; ++i) {
                VstEvent* ev = events->events[i];
                if (!ev || ev->type != vst2::kVstMidiType) continue;
                const uint32_t idx = mOutMidiCount.load(std::memory_order_relaxed);
                if (idx < mOutMidi.size()) {
                    mOutMidi[idx] = *reinterpret_cast<VstMidiEvent*>(ev);
                    mOutMidiCount.store(idx + 1, std::memory_order_relaxed);
                }
            }
            return 1;
        }
        case vst2::audioMasterIOChanged:
            if (mEffect) {
                mNumInputs = static_cast<uint32_t>(std::max(0, mEffect->numInputs));
                mNumOutputs = static_cast<uint32_t>(std::max(0, mEffect->numOutputs));
                mInitialDelay = static_cast<uint32_t>(std::max(0, mEffect->initialDelay));
            }
            mIoChanged.store(true, std::memory_order_release);
            return 1;
        case vst2::audioMasterSizeWindow: {
            const int32_t w = index > 0 ? index : 1;
            const int32_t h = static_cast<int32_t>(value) > 0 ? static_cast<int32_t>(value) : 1;
            mResizeW.store(w, std::memory_order_release);
            mResizeH.store(h, std::memory_order_release);
            mResizeSeq.fetch_add(1, std::memory_order_acq_rel);
            return 1;
        }
        case vst2::audioMasterGetSampleRate:
            return static_cast<VstIntPtr>(mSampleRate);
        case vst2::audioMasterGetBlockSize:
            return static_cast<VstIntPtr>(mMaxBlockSize);
        case vst2::audioMasterGetInputLatency:
        case vst2::audioMasterGetOutputLatency:
            return 0;
        case vst2::audioMasterGetCurrentProcessLevel:
            return vst2::kVstProcessLevelRealtime;
        case vst2::audioMasterGetAutomationState:
            return 1;
        case vst2::audioMasterGetVendorString:
            if (ptr) std::strncpy(static_cast<char*>(ptr), "JasonPark Bridge", 63);
            return 1;
        case vst2::audioMasterGetProductString:
            if (ptr) std::strncpy(static_cast<char*>(ptr), "JasonPark Bridge", 63);
            return 1;
        case vst2::audioMasterGetVendorVersion:
            return 1000;
        case vst2::audioMasterCanDo: {
            const char* what = static_cast<const char*>(ptr);
            if (!what) return 0;
            static const char* kYes[] = {"sendVstEvents", "sendVstMidiEvent", "sendVstTimeInfo",
                                         "receiveVstEvents", "receiveVstMidiEvent", "supplyIdle",
                                         "sizeWindow", "startStopProcess"};
            for (const char* s : kYes)
                if (std::strcmp(what, s) == 0) return 1;
            return 0;
        }
        case vst2::audioMasterGetLanguage:
            return vst2::kVstLangEnglish;
        case vst2::audioMasterGetDirectory: {
            // VST2 plugins expect an ANSI (system code page) directory string.
            if (mDirectoryAnsi.empty() && !mDllPathW.empty()) {
                const std::wstring dir = dirnameOf(mDllPathW);
                int need = WideCharToMultiByte(CP_ACP, 0, dir.c_str(), static_cast<int>(dir.size()),
                                               nullptr, 0, nullptr, nullptr);
                if (need > 0) {
                    mDirectoryAnsi.resize(static_cast<std::size_t>(need));
                    WideCharToMultiByte(CP_ACP, 0, dir.c_str(), static_cast<int>(dir.size()),
                                        mDirectoryAnsi.data(), need, nullptr, nullptr);
                }
            }
            return reinterpret_cast<VstIntPtr>(mDirectoryAnsi.c_str());
        }
        case vst2::audioMasterGetPreviousPlug:
        case vst2::audioMasterGetNextPlug:
            return 0;
        case vst2::audioMasterUpdateDisplay:
            pushUiNotify(0, 0, 3);
            return 0;
        case vst2::audioMasterBeginEdit:
            if (index >= 0) pushUiNotify(index, 0, 1);
            return 0;
        case vst2::audioMasterEndEdit:
            if (index >= 0) pushUiNotify(index, 0, 2);
            return 0;
        case vst2::audioMasterNeedIdle:
            return 1;
        case vst2::audioMasterSetTime:
        case vst2::audioMasterTempoAt:
        case vst2::audioMasterPinConnected:
        case vst2::audioMasterSetOutputSampleRate:
        case vst2::audioMasterVendorSpecific:
        case vst2::audioMasterSetIcon:
            return 0;
        default: {
            const uint64_t bit = (opcode >= 0 && opcode < 64) ? (1ULL << opcode) : 0ULL;
            if (bit == 0 || (mUnsupportedLogged.fetch_or(bit, std::memory_order_acq_rel) & bit) == 0) {
                JPB_LOG("wrapper", "unsupported audioMaster opcode=%d (name-like index=%d)",
                        static_cast<int>(opcode), static_cast<int>(index));
            }
            return 0;
        }
    }
}

// ---------------------------------------------------------------------------
//  In-process loading
// ---------------------------------------------------------------------------
bool BridgeComponent::loadInProcess(const BridgeConfig& cfg, std::string& err) {
    mDllPathW = utf8ToWide(cfg.dllPath);
    JPB_LOGW("wrapper", L"in-process LoadLibrary: %ls", mDllPathW.c_str());
    if (mDllPathW.empty()) {
        err = "dll_path is empty";
        return false;
    }
    if (!fileExists(mDllPathW)) {
        err = "VST2 DLL not found: " + cfg.dllPath;
        return false;
    }

    DWORD code = 0;
    HMODULE mod = nullptr;
    if (!sehLoadPluginDll(mDllPathW.c_str(), mod, code)) {
        if (code != 0) {
            err = "LoadLibrary crashed (SEH " + sehHex(code) + ")";
        } else {
            err = "LoadLibrary failed (error " + std::to_string(GetLastError()) + ")";
        }
        return false;
    }
    mDll = mod;

    bool usedLegacy = false;
    if (!sehGetVstEntry(mDll, mEntry, usedLegacy)) {
        err = "VSTPluginMain / main export not found";
        unloadInProcess();
        return false;
    }
    JPB_LOG("wrapper", "VST2 entry export=%s", usedLegacy ? "main" : "VSTPluginMain");

    tlsSelf = this;
    DWORD entryCode = 0;
    AEffect* eff = sehCallPluginEntry(mEntry, inProcessAudioMaster, entryCode);
    tlsSelf = nullptr;
    if (entryCode != 0) {
        err = "VSTPluginMain crashed (SEH " + sehHex(entryCode) + ")";
        unloadInProcess();
        return false;
    }
    if (!eff || eff->magic != vst2::kEffectMagic || !eff->dispatcher) {
        err = "VSTPluginMain returned an invalid AEffect";
        unloadInProcess();
        return false;
    }
    mEffect = eff;
    // register for callbacks not on the audio thread
    AcquireSRWLockExclusive(&g_effectMapLock);
    g_effectMap[mEffect] = this;
    ReleaseSRWLockExclusive(&g_effectMapLock);

    AEffect* e = mEffect;
    DWORD dcode = 0;
    tlsSelf = this;
    sehDispatch(e, vst2::effOpen, 0, 0, nullptr, 0.0f, dcode);
    tlsSelf = nullptr;
    if (dcode != 0) {
        err = "effOpen crashed (SEH " + sehHex(dcode) + ")";
        unloadInProcess();
        return false;
    }

    mNumParams =
        e->numParams > 0 ? std::min<uint32_t>(static_cast<uint32_t>(e->numParams), kMaxParams) : 0u;
    mNumPrograms = static_cast<uint32_t>(std::max(0, e->numPrograms));
    mNumInputs = static_cast<uint32_t>(std::max(0, e->numInputs));
    mNumOutputs = static_cast<uint32_t>(std::max(0, e->numOutputs));
    mInitialDelay = static_cast<uint32_t>(std::max(0, e->initialDelay));
    mCanDouble = (e->processDoubleReplacing != nullptr) &&
                 ((e->flags & vst2::effFlagsCanDoubleReplacing) != 0);
    mUseDouble = cfg.doublePrecision && mCanDouble;
    mHasEditor = (e->flags & vst2::effFlagsHasEditor) != 0;
    int64_t category = 0;
    tlsSelf = this;
    category = sehDispatch(e, vst2::effGetPlugCategory, 0, 0, nullptr, 0.0f, dcode);
    tlsSelf = nullptr;
    mIsSynth = (e->flags & vst2::effFlagsIsSynth) != 0 || category == vst2::kPlugCategSynth;
    mProgramChunks = (e->flags & vst2::effFlagsProgramChunks) != 0;
    tlsSelf = this;
    int64_t tail = sehDispatch(e, vst2::effGetTailSize, 0, 0, nullptr, 0.0f, dcode);
    tlsSelf = nullptr;
    mTailSize = tail > 0 ? static_cast<uint32_t>(tail) : 0u;

    mSampleRate = 48000.0;
    mMaxBlockSize = 1024;
    tlsSelf = this;
    sehDispatch(e, vst2::effSetSampleRate, 0, 0, nullptr, static_cast<float>(mSampleRate), dcode);
    sehDispatch(e, vst2::effSetBlockSize, 0, static_cast<VstIntPtr>(mMaxBlockSize), nullptr, 0.0f, dcode);
    if (mUseDouble) sehDispatch(e, vst2::effSetProcessPrecision, 0, 1, nullptr, 0.0f, dcode);
    sehDispatch(e, vst2::effMainsChanged, 0, 0, nullptr, 0.0f, dcode);
    tlsSelf = nullptr;
    if (dcode != 0) {
        err = "plugin init dispatcher crashed (SEH " + sehHex(dcode) + ")";
        unloadInProcess();
        return false;
    }

    // param metadata
    mMeta.resize(mNumParams);
    for (uint32_t i = 0; i < mNumParams; ++i) {
        ParamMeta& pm = mMeta[i];
        char buf[64]{};
        DWORD pcode = 0;
        tlsSelf = this;
        sehDispatch(e, vst2::effGetParamName, static_cast<VstInt32>(i), 0, buf, 0.0f, pcode);
        tlsSelf = nullptr;
        pm.name = buf;
        std::memset(buf, 0, sizeof(buf));
        tlsSelf = this;
        sehDispatch(e, vst2::effGetParamLabel, static_cast<VstInt32>(i), 0, buf, 0.0f, pcode);
        tlsSelf = nullptr;
        pm.label = buf;
        std::memset(buf, 0, sizeof(buf));
        tlsSelf = this;
        sehDispatch(e, vst2::effGetParamDisplay, static_cast<VstInt32>(i), 0, buf, 0.0f, pcode);
        tlsSelf = nullptr;
        pm.display = buf;
        vst2::VstParameterProperties props{};
        tlsSelf = this;
        int64_t hasProps =
            sehDispatch(e, vst2::effGetParameterProperties, static_cast<VstInt32>(i), 0, &props, 0.0f, pcode);
        tlsSelf = nullptr;
        if (hasProps > 0) {
            pm.propsValid = true;
            pm.flags = static_cast<uint32_t>(props.flags);
            pm.minInteger = props.minInteger;
            pm.maxInteger = props.maxInteger;
            pm.shortLabel =
                std::string(props.shortLabel, strnlen(props.shortLabel, sizeof(props.shortLabel)));
            if (props.flags & vst2::kVstParameterIsSwitch) pm.stepCount = 1;
            else if (props.flags & vst2::kVstParameterUsesIntegerMinMax)
                pm.stepCount = std::max(0, props.maxInteger - props.minInteger);
            else pm.stepCount = 0;
        }
        tlsSelf = this;
        int64_t canAuto =
            sehDispatch(e, vst2::effCanBeAutomated, static_cast<VstInt32>(i), 0, nullptr, 0.0f, pcode);
        tlsSelf = nullptr;
        pm.canAutomate = canAuto != 0;
        DWORD gcode = 0;
        tlsSelf = this;
        const float pv = sehGetParameter(e, static_cast<VstInt32>(i), gcode);
        tlsSelf = nullptr;
        mParamValues[i].store(clamp01f(pv), std::memory_order_relaxed);
        if (gcode != 0) {
            err = "getParameter crashed (SEH " + sehHex(gcode) + ")";
            unloadInProcess();
            return false;
        }
    }

    // NOTE: reserve (not resize) so push_back in pushInMidi actually appends
    // up to kMidiQueueCapacity events. (Previously resize() pre-filled the
    // vector to capacity, which made the size check drop every MIDI event.)
    mInMidi.clear();
    mInMidi.reserve(kMidiQueueCapacity);
    // VstEvents: header (numEvents + reserved) with pointer array aligned to
    // sizeof(void*), so use offsetof(VstEvents, events) for the allocation.
    mInEventsBuf.assign(offsetof(vst2::VstEvents, events) +
                            sizeof(VstEvent*) * kMidiQueueCapacity,
                        0);
    mOutMidi.assign(kMidiQueueCapacity, VstMidiEvent{});
    mOutMidiCount.store(0, std::memory_order_relaxed);

    JPB_LOG("wrapper",
            "in-process loaded: params=%u programs=%u in=%u out=%u flags=0x%08X category=%lld tail=%u",
            mNumParams, mNumPrograms, mNumInputs, mNumOutputs, static_cast<unsigned>(e->flags),
            static_cast<long long>(category), mTailSize);
    return true;
}

void BridgeComponent::unloadInProcess() {
    if (mEffect) {
        // Keep the effect->component mapping alive while effClose runs so any
        // audioMaster callbacks fired from effClose still reach us.
        DWORD c = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effClose, 0, 0, nullptr, 0.0f, c);
        tlsSelf = nullptr;
        AcquireSRWLockExclusive(&g_effectMapLock);
        g_effectMap.erase(mEffect);
        ReleaseSRWLockExclusive(&g_effectMapLock);
        mEffect = nullptr;
    }
    if (mDll) {
        FreeLibrary(mDll);
        mDll = nullptr;
    }
}

// ---------------------------------------------------------------------------
//  Helper metadata / in-process metadata
// ---------------------------------------------------------------------------
void BridgeComponent::loadHelperMetadata() {
    SharedState& s = *mHelper.shm;
    mNumParams = std::min<uint32_t>(s.header.numParams, kMaxParams);
    mNumPrograms = s.header.numPrograms;
    mNumInputs = s.header.numInputs;
    mNumOutputs = s.header.numOutputs;
    mInitialDelay = s.header.initialDelay;
    mTailSize = s.header.tailSize;
    mCanDouble = (s.header.status & kStCanDouble) != 0;
    mUseDouble = s.header.useDouble != 0;
    mHasEditor = (s.header.status & kStHasEditor) != 0;
    mIsSynth = (s.header.status & kStIsSynth) != 0;
    mProgramChunks = (s.header.status & kStProgramChunks) != 0;

    mMeta.resize(mNumParams);
    std::vector<uint8_t> bulk;
    int64_t res = 0;
    int32_t res32 = 0;
    if (mHelper.call(CallKind::kGetParamMetaAll, 0, 0, 0.0f, nullptr, 0, nullptr, res, res32,
                     nullptr, &bulk) &&
        bulk.size() >= static_cast<std::size_t>(mNumParams) * sizeof(ParamMetaRecord)) {
        const ParamMetaRecord* recs = reinterpret_cast<const ParamMetaRecord*>(bulk.data());
        for (uint32_t i = 0; i < mNumParams; ++i) {
            const ParamMetaRecord& r = recs[i];
            ParamMeta& pm = mMeta[i];
            pm.name.assign(r.name, strnlen(r.name, sizeof(r.name)));
            pm.label.assign(r.label, strnlen(r.label, sizeof(r.label)));
            pm.display.assign(r.display, strnlen(r.display, sizeof(r.display)));
            pm.shortLabel.assign(r.shortLabel, strnlen(r.shortLabel, sizeof(r.shortLabel)));
            pm.flags = r.flags;
            pm.minInteger = r.minInteger;
            pm.maxInteger = r.maxInteger;
            pm.stepCount = r.stepCount >= 0 ? r.stepCount : 0;
            pm.canAutomate = r.canAutomate != 0;
            pm.propsValid = r.propsValid != 0;
        }
    } else {
        for (uint32_t i = 0; i < mNumParams; ++i) {
            ParamMeta& pm = mMeta[i];
            pm.name = "Param " + std::to_string(i + 1);
            pm.canAutomate = true;
        }
    }
    for (uint32_t i = 0; i < mNumParams; ++i) {
        mParamValues[i].store(clamp01f(s.params.values[i]), std::memory_order_relaxed);
    }
}

void BridgeComponent::loadInProcessMetadata() {
    // metadata already collected in loadInProcess()
}

void BridgeComponent::buildParametersFromMeta() {
    for (uint32_t i = 0; i < mNumParams; ++i) {
        ParameterInfo pi{};
        pi.id = static_cast<ParamID>(i);
        const ParamMeta& pm = i < mMeta.size() ? mMeta[i] : ParamMeta{};
        std::string name = pm.name.empty() ? ("Param " + std::to_string(i + 1)) : pm.name;
        copyAnsiToChar16(name, pi.title, 128);
        copyAnsiToChar16(pm.label, pi.units, 128);
        std::string shortT = pm.shortLabel.empty() ? name.substr(0, 16) : pm.shortLabel;
        copyAnsiToChar16(shortT, pi.shortTitle, 128);
        pi.stepCount = pm.stepCount;
        pi.defaultNormalizedValue = clamp01f(mParamValues[i].load(std::memory_order_acquire));
        pi.unitId = kRootUnitId;
        pi.flags = pm.canAutomate ? ParameterInfo::kCanAutomate : ParameterInfo::kNoFlags;
        parameters.addParameter(pi);
    }
}

std::string BridgeComponent::metaDisplayFor(uint32_t tag) const {
    if (tag < mMeta.size()) return mMeta[tag].display;
    return {};
}

void BridgeComponent::refreshParameterInfoFromMeta(bool countChanged) {
    if (mMeta.size() < mNumParams) mMeta.resize(mNumParams);
    if (countChanged || parameters.getParameterCount() != static_cast<int32>(mNumParams)) {
        parameters.removeAll();
        buildParametersFromMeta();
        // Never call IComponentHandler::restartComponent directly here: this
        // runs inside loadBackendOnce() on whichever thread first touches the
        // plug-in (setupProcessing / setActive / getState), which is NOT the
        // host UI thread. Cubase 13 requires it on the UI thread; queue it and
        // deliver it from our message pump (or the next UI-thread view call).
        requestRestartComponent(kParamTitlesChanged | kParamValuesChanged |
                                kParamIDMappingChanged);
        return;
    }
    for (uint32_t i = 0; i < mNumParams; ++i) {
        Parameter* p = parameters.getParameter(static_cast<ParamID>(i));
        if (!p) continue;
        const ParamMeta& pm = mMeta[i];
        ParameterInfo& pi = p->getInfo();
        std::string name = pm.name.empty() ? ("Param " + std::to_string(i + 1)) : pm.name;
        copyAnsiToChar16(name, pi.title, 128);
        copyAnsiToChar16(pm.label, pi.units, 128);
        std::string shortT = pm.shortLabel.empty() ? name.substr(0, 16) : pm.shortLabel;
        copyAnsiToChar16(shortT, pi.shortTitle, 128);
        pi.stepCount = pm.stepCount;
        pi.flags = pm.canAutomate ? ParameterInfo::kCanAutomate : ParameterInfo::kNoFlags;
    }
    requestRestartComponent(kParamTitlesChanged | kParamValuesChanged);
}

// ---------------------------------------------------------------------------
//  initialize / terminate
// ---------------------------------------------------------------------------
//  Scanning safety: initialize() only reads the (embedded) config and builds
//  buses/parameters from it. The real VST2 backend (in-process LoadLibrary or
//  Helper32 process) is not touched until the host actually uses the plug-in
//  (setupProcessing / setActive(true) / state / editor). Cubase 13+'s
//  vst3scanner instantiates every module in a tight loop: spawning helper
//  processes or loading third-party DLLs there caused slow scans, timeouts
//  and blacklisting.
// ---------------------------------------------------------------------------
tresult PLUGIN_API BridgeComponent::initialize(FUnknown* context) {
    tresult res = SingleComponentEffect::initialize(context);
    if (res != kResultOk) return res;

    ensureModuleConfig();
    const BridgeConfig& cfg = g_module.cfg;

    mFaulted = false;
    mReady = false;
    mBackendTried.store(false, std::memory_order_release);
    mLoadError.clear();
    mMode = Mode::kNone;
    mActive = false;
    mUseHelper = false;
    mUseDouble = cfg.doublePrecision;
    mCanDouble = cfg.doublePrecision;

    // Metadata from the embedded config (written by the Builder probe).
    mNumParams = static_cast<uint32_t>(std::clamp(cfg.numParams, 0, static_cast<int>(kMaxParams)));
    mNumPrograms = static_cast<uint32_t>(std::max(0, cfg.numPrograms));
    mNumInputs = static_cast<uint32_t>(std::clamp(cfg.inputs, 0, 8));
    mNumOutputs = static_cast<uint32_t>(std::clamp(cfg.outputs, 0, 8));
    mInitialDelay = static_cast<uint32_t>(std::max(0, cfg.initialDelay));
    mTailSize = static_cast<uint32_t>(std::max(0, cfg.tailSize));
    mHasEditor = cfg.hasEditor;
    mIsSynth = cfg.isSynth || cfg.plugCategory == vst2::kPlugCategSynth;
    mProgramChunks = (cfg.vst2Flags & vst2::effFlagsProgramChunks) != 0;
    mSampleRate = 48000.0;
    mMaxBlockSize = 1024;
    mTimeInfo = VstTimeInfo{};
    mTimeInfo.sampleRate = mSampleRate;
    mTimeInfo.tempo = 120.0;
    mTimeInfo.flags = vst2::kVstTempoValid;

    mMeta.assign(mNumParams, ParamMeta{});
    for (uint32_t i = 0; i < mNumParams; ++i) {
        mMeta[i].name = "Param " + std::to_string(i + 1);
        mMeta[i].canAutomate = true;
        mParamValues[i].store(0.0f, std::memory_order_relaxed);
    }

    // Buses (must be stable right after initialize for the host/scanner).
    auto arrangementFor = [](uint32_t ch) -> SpeakerArrangement {
        switch (ch) {
            case 1: return SpeakerArr::kMono;
            case 2: return SpeakerArr::kStereo;
            case 3: return SpeakerArr::k30Cine;
            case 4: return SpeakerArr::k40Music;
            case 5: return SpeakerArr::k50;
            case 6: return SpeakerArr::k51;
            case 7: return SpeakerArr::k70Cine;
            case 8: return SpeakerArr::k71Music;
            default: {
                if (ch == 0) return 0;
                return SpeakerArr::kStereo;
            }
        }
    };
    if (mNumInputs > 0) {
        addAudioInput(u"Input", arrangementFor(mNumInputs), BusTypes::kMain, BusInfo::kDefaultActive);
    }
    if (mNumOutputs > 0) {
        addAudioOutput(u"Output", arrangementFor(mNumOutputs), BusTypes::kMain, BusInfo::kDefaultActive);
    }
    if (mIsSynth) {
        addEventInput(u"MIDI In", 16, BusTypes::kMain, BusInfo::kDefaultActive);
        addEventOutput(u"MIDI Out", 16, BusTypes::kMain, BusInfo::kDefaultActive);
    }

    buildParametersFromMeta();

    JPB_LOG("wrapper",
            "initialize: name=\"%s\" loaded=%d params=%u in=%u out=%u synth=%d editor=%d (backend deferred)",
            cfg.name.c_str(), g_module.loaded ? 1 : 0, mNumParams, mNumInputs, mNumOutputs,
            mIsSynth ? 1 : 0, mHasEditor ? 1 : 0);
    if (!g_module.loaded) {
        mLoadError = "bridge config missing";
        JPB_LOG("wrapper", "initialize: WARNING config missing -> plug-in will be silent (see log above)");
    }
    return kResultOk;
}

void BridgeComponent::ensureBackendLoaded() {
    std::call_once(mBackendOnce, [this] { loadBackendOnce(); });
}

void BridgeComponent::loadBackendOnce() {
    mBackendTried.store(true, std::memory_order_release);
    const BridgeConfig& cfg = g_module.cfg;
    mFaulted = false;
    mLoadError.clear();
    if (!g_module.loaded) {
        mFaulted = true;
        mLoadError = "bridge config missing";
        JPB_LOG("wrapper", "backend load skipped: config missing");
        return;
    }

    const bool wantX64Helper = (cfg.arch == "x64") && cfg.sandboxX64;
    const bool inProcess = (cfg.arch == "x64") && !cfg.sandboxX64;

    bool ok = false;
    std::string err;
    if (inProcess) {
        ok = loadInProcess(cfg, err);
        if (ok) {
            mMode = Mode::kInProcess;
            mUseHelper = false;
            loadInProcessMetadata();
        }
    } else {
        mHelper.rtTimeoutMs = static_cast<uint32_t>(cfg.rtTimeoutMs > 0 ? cfg.rtTimeoutMs : kDefaultRtTimeoutMs);
        mHelper.ctrlTimeoutMs =
            static_cast<uint32_t>(cfg.ctrlTimeoutMs > 0 ? cfg.ctrlTimeoutMs : kDefaultCtrlTimeoutMs);
        ok = mHelper.start(cfg, g_module.moduleDir, wantX64Helper, err);
        if (ok) {
            mMode = Mode::kHelper;
            mUseHelper = true;
            mLastEditSeq = 0;
            mLastResizeSeq = 0;
            mLastHelperTimeoutCount = 0;
            loadHelperMetadata();
        } else if (wantX64Helper) {
            JPB_LOG("wrapper", "x64 sandbox helper failed (%s); falling back to in-process", err.c_str());
            err.clear();
            ok = loadInProcess(cfg, err);
            if (ok) {
                mMode = Mode::kInProcess;
                mUseHelper = false;
                loadInProcessMetadata();
            }
        }
    }

    if (!ok) {
        mFaulted = true;
        mReady = false;
        mLoadError = err.empty() ? "bridge backend unavailable" : err;
        JPB_LOG("wrapper", "backend load FAILED: %s", mLoadError.c_str());
        return;
    }

    mReady = true;
    const bool countChanged =
        mNumParams != static_cast<uint32_t>(std::clamp(cfg.numParams, 0, static_cast<int>(kMaxParams)));
    refreshParameterInfoFromMeta(countChanged);
    for (uint32_t i = 0; i < mNumParams && i < kMaxParams; ++i) {
        if (Parameter* p = parameters.getParameter(static_cast<ParamID>(i)))
            p->setNormalized(mParamValues[i].load(std::memory_order_acquire));
    }

    mTerminating.store(false, std::memory_order_release);
    if (!mMonitorStop) mMonitorStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!mMonitorThread && mMonitorStop) {
        mMonitorThread = CreateThread(nullptr, 0, monitorThreadProc, this, 0, nullptr);
    }
    JPB_LOG("wrapper", "backend ready: mode=%s params=%u programs=%u in=%u out=%u",
            mMode == Mode::kHelper ? "helper" : "in-process", mNumParams, mNumPrograms, mNumInputs,
            mNumOutputs);
}

tresult PLUGIN_API BridgeComponent::terminate() {
    mTerminating.store(true, std::memory_order_release);
    if (mMonitorStop) SetEvent(mMonitorStop);
    if (mMonitorThread) {
        WaitForSingleObject(mMonitorThread, 2000);
        CloseHandle(mMonitorThread);
        mMonitorThread = nullptr;
    }
    if (mMonitorStop) {
        CloseHandle(mMonitorStop);
        mMonitorStop = nullptr;
    }
    destroyPanel();
    destroyUiPumpWindow();
    AcquireSRWLockExclusive(&mViewLock);
    mActiveView.store(nullptr, std::memory_order_release);
    ReleaseSRWLockExclusive(&mViewLock);
    if (mMode == Mode::kHelper) {
        mHelper.stop();
    } else if (mMode == Mode::kInProcess) {
        unloadInProcess();
    }
    mMode = Mode::kNone;
    mReady = false;
    mActive = false;
    JPB_LOG("wrapper", "terminate");
    return SingleComponentEffect::terminate();
}

// ---------------------------------------------------------------------------
//  Backend operations
// ---------------------------------------------------------------------------
void BridgeComponent::backendSetSampleRate(double sr) {
    mSampleRate = sr;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        mHelper.call(CallKind::kSetSampleRate, 0, 0, static_cast<float>(sr), nullptr, 0, nullptr, r, r32,
                     nullptr, nullptr);
    } else if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effSetSampleRate, 0, 0, nullptr, static_cast<float>(sr), code);
        tlsSelf = nullptr;
        if (code != 0) {
            mFaulted = true;
            JPB_LOG("wrapper", "effSetSampleRate crashed (SEH %s)", sehHex(code).c_str());
        }
    }
}

void BridgeComponent::backendSetBlockSize(int32 bs) {
    mMaxBlockSize = bs;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        mHelper.call(CallKind::kSetBlockSize, 0, bs, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr);
    } else if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effSetBlockSize, 0, static_cast<VstIntPtr>(bs), nullptr, 0.0f, code);
        tlsSelf = nullptr;
        if (code != 0) {
            mFaulted = true;
            JPB_LOG("wrapper", "effSetBlockSize crashed (SEH %s)", sehHex(code).c_str());
        }
    }
}

void BridgeComponent::backendSetMainsChanged(bool on) {
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        mHelper.call(CallKind::kMainsChanged, 0, on ? 1 : 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr,
                     nullptr);
    } else if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        if (on) {
            sehDispatch(mEffect, vst2::effMainsChanged, 0, 1, nullptr, 0.0f, code);
            if (code == 0) sehDispatch(mEffect, vst2::effStartProcess, 0, 0, nullptr, 0.0f, code);
        } else {
            sehDispatch(mEffect, vst2::effStopProcess, 0, 0, nullptr, 0.0f, code);
            if (code == 0) sehDispatch(mEffect, vst2::effMainsChanged, 0, 0, nullptr, 0.0f, code);
        }
        tlsSelf = nullptr;
        if (code != 0) {
            mFaulted = true;
            JPB_LOG("wrapper", "effMainsChanged/StartProcess crashed (SEH %s)", sehHex(code).c_str());
        }
    }
}

bool BridgeComponent::backendSetParam(int32_t index, float v) {
    if (index < 0 || static_cast<uint32_t>(index) >= mNumParams) return false;
    v = clamp01f(v);
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        return mHelper.call(CallKind::kSetParam, index, 0, v, nullptr, 0, nullptr, r, r32, nullptr, nullptr);
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        sehSetParameter(mEffect, index, v, code);
        tlsSelf = nullptr;
        return code == 0;
    }
    return false;
}

bool BridgeComponent::backendSetParamBulk(const std::vector<float>& vals) {
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        const uint32_t bytes = static_cast<uint32_t>(std::min<std::size_t>(vals.size(), kMaxParams) * sizeof(float));
        return mHelper.call(CallKind::kSetParamBulk, 0, 0, 0.0f, vals.data(), bytes, nullptr, r, r32,
                            nullptr, nullptr);
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        const uint32_t n = static_cast<uint32_t>(std::min<std::size_t>(vals.size(), mNumParams));
        for (uint32_t i = 0; i < n && code == 0; ++i)
            sehSetParameter(mEffect, static_cast<VstInt32>(i), clamp01f(vals[i]), code);
        tlsSelf = nullptr;
        return code == 0;
    }
    return false;
}

void BridgeComponent::backendRefreshParams(std::vector<float>& out) {
    out.assign(mNumParams, 0.0f);
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (mHelper.call(CallKind::kRefreshParams, 0, 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr)) {
            for (uint32_t i = 0; i < mNumParams; ++i)
                out[i] = clamp01f(mHelper.shm->params.values[i]);
        }
        return;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        tlsSelf = this;
        for (uint32_t i = 0; i < mNumParams; ++i) {
            DWORD code = 0;
            const float v = sehGetParameter(mEffect, static_cast<VstInt32>(i), code);
            out[i] = clamp01f(v);
            if (code != 0) {
                mFaulted = true;
                break;
            }
        }
        tlsSelf = nullptr;
    }
}

int32_t BridgeComponent::backendGetProgram() {
    if (!mReady) return 0;
    int64_t r = 0;
    int32_t r32 = 0;
    if (mMode == Mode::kHelper) {
        if (mHelper.call(CallKind::kGetProgram, 0, 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr))
            return static_cast<int32_t>(r);
        return 0;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, vst2::effGetProgram, 0, 0, nullptr, 0.0f, code);
        tlsSelf = nullptr;
        return static_cast<int32_t>(v);
    }
    return 0;
}

bool BridgeComponent::backendSetProgram(int32_t prog) {
    if (!mReady) return false;
    int64_t r = 0;
    int32_t r32 = 0;
    if (mMode == Mode::kHelper) {
        if (!mHelper.call(CallKind::kSetProgram, 0, prog, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr))
            return false;
    } else if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effSetProgram, 0, prog, nullptr, 0.0f, code);
        tlsSelf = nullptr;
    } else {
        return false;
    }
    // refresh local param cache
    std::vector<float> vals;
    backendRefreshParams(vals);
    finishStateUpdate(vals);
    return true;
}

std::string BridgeComponent::backendQueryString(CallKind kind, int32_t index) {
    if (!mReady) return {};
    std::string reply;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (mHelper.call(kind, index, 0, 0.0f, nullptr, 0, nullptr, r, r32, &reply, nullptr))
            return reply;
        return {};
    }
    if (mMode == Mode::kInProcess && mEffect) {
        vst2::VstInt32 op = vst2::effGetEffectName;
        switch (kind) {
            case CallKind::kGetVendorString: op = vst2::effGetVendorString; break;
            case CallKind::kGetProductString: op = vst2::effGetProductString; break;
            case CallKind::kGetProgramName: op = vst2::effGetProgramName; break;
            case CallKind::kGetProgramNameIndexed: op = vst2::effGetProgramNameIndexed; break;
            default: op = vst2::effGetEffectName; break;
        }
        char buf[128]{};
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, op, index, 0, buf, 0.0f, code);
        tlsSelf = nullptr;
        buf[sizeof(buf) - 1] = 0;
        return buf;
    }
    return {};
}

int64_t BridgeComponent::backendQueryInt(CallKind kind, int32_t index) {
    if (!mReady) return 0;
    int64_t r = 0;
    int32_t r32 = 0;
    if (mMode == Mode::kHelper) {
        if (mHelper.call(kind, index, 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr)) return r;
        return 0;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        vst2::VstInt32 op = vst2::effGetVendorVersion;
        switch (kind) {
            case CallKind::kGetVendorVersion: op = vst2::effGetVendorVersion; break;
            case CallKind::kGetTailSize: op = vst2::effGetTailSize; break;
            case CallKind::kGetVstVersion: op = vst2::effGetVstVersion; break;
            case CallKind::kGetPlugCategory: op = vst2::effGetPlugCategory; break;
            case CallKind::kCanBeAutomated: op = vst2::effCanBeAutomated; break;
            default: break;
        }
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, op, index, 0, nullptr, 0.0f, code);
        tlsSelf = nullptr;
        return v;
    }
    return 0;
}

bool BridgeComponent::backendCanDo(const std::string& what) {
    if (!mReady) return false;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (mHelper.call(CallKind::kCanDo, 0, 0, 0.0f, nullptr, 0, what.c_str(), r, r32, nullptr, nullptr))
            return r > 0;
        return false;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, vst2::effCanDo, 0, 0,
                                const_cast<char*>(what.c_str()), 0.0f, code);
        tlsSelf = nullptr;
        return v > 0;
    }
    return false;
}

bool BridgeComponent::backendString2Param(int32_t index, const std::string& text) {
    if (!mReady) return false;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (mHelper.call(CallKind::kString2Param, index, 0, 0.0f, nullptr, 0, text.c_str(), r, r32, nullptr,
                         nullptr))
            return r != 0;
        return false;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, vst2::effString2Parameter, index, 0,
                                const_cast<char*>(text.c_str()), 0.0f, code);
        tlsSelf = nullptr;
        return v != 0;
    }
    return false;
}

bool BridgeComponent::backendGetChunk(int32_t index, std::vector<uint8_t>& out) {
    out.clear();
    if (!mReady) return false;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (!mHelper.call(CallKind::kGetChunk, index, 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, &out))
            return false;
        return r > 0 && !out.empty();
    }
    if (mMode == Mode::kInProcess && mEffect) {
        void* ptr = nullptr;
        DWORD code = 0;
        tlsSelf = this;
        int64_t n = sehDispatch(mEffect, vst2::effGetChunk, index, 0, &ptr, 0.0f, code);
        tlsSelf = nullptr;
        if (code != 0 || n <= 0 || !ptr) return false;
        const uint32_t bytes = static_cast<uint32_t>(std::min<int64_t>(n, kChunkCapacity));
        out.resize(bytes);
        std::memcpy(out.data(), ptr, bytes);
        return true;
    }
    return false;
}

bool BridgeComponent::backendSetChunk(int32_t index, const std::vector<uint8_t>& data) {
    if (!mReady) return false;
    if (data.size() > kChunkCapacity) return false;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (!mHelper.call(CallKind::kSetChunk, index, 0, 0.0f, data.data(),
                          static_cast<uint32_t>(data.size()), nullptr, r, r32, nullptr, nullptr))
            return false;
        return true;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, vst2::effSetChunk, index,
                                static_cast<VstIntPtr>(data.size()),
                                const_cast<uint8_t*>(data.data()), 0.0f, code);
        tlsSelf = nullptr;
        return code == 0 && v != 0;
    }
    return false;
}

std::string BridgeComponent::backendGetParamDisplay(int32_t index) {
    if (!mReady) return {};
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        std::string reply;
        if (mHelper.call(CallKind::kGetParamDisplay, index, 0, 0.0f, nullptr, 0, nullptr, r, r32, &reply,
                         nullptr))
            return reply;
        return {};
    }
    if (mMode == Mode::kInProcess && mEffect) {
        char buf[64]{};
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effGetParamDisplay, index, 0, buf, 0.0f, code);
        tlsSelf = nullptr;
        buf[sizeof(buf) - 1] = 0;
        return buf;
    }
    return {};
}

// ---------------------------------------------------------------------------
//  Editor
// ---------------------------------------------------------------------------
bool BridgeComponent::editGetRect(int& w, int& h) {
    w = 0;
    h = 0;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (mHelper.call(CallKind::kEditGetRect, 0, 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr)) {
            w = r32;
            h = static_cast<int>(r);
        }
        if (w <= 0 || h <= 0) {
            w = mHelper.shm->gui.width;
            h = mHelper.shm->gui.height;
        }
    } else if (mMode == Mode::kInProcess && mEffect) {
        void* ptr = nullptr;
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effEditGetRect, 0, 0, &ptr, 0.0f, code);
        tlsSelf = nullptr;
        if (code == 0 && ptr) {
            const ERect* r = reinterpret_cast<const ERect*>(ptr);
            w = static_cast<int>(r->right) - static_cast<int>(r->left);
            h = static_cast<int>(r->bottom) - static_cast<int>(r->top);
        }
    }
    if (w <= 0 || h <= 0) {
        w = g_module.cfg.editorWidth > 0 ? g_module.cfg.editorWidth : 480;
        h = g_module.cfg.editorHeight > 0 ? g_module.cfg.editorHeight : 320;
    }
    return true;
}

bool BridgeComponent::editOpen(void* parent) {
    if (!mReady) return false;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        std::string reply;
        const bool called = mHelper.call(CallKind::kEditOpen, 0,
                                         static_cast<int64_t>(reinterpret_cast<intptr_t>(parent)),
                                         0.0f, nullptr, 0, nullptr, r, r32, &reply, nullptr);
        JPB_LOG("wrapper", "editOpen: parent=%p called=%d result=%lld reply=%s", parent,
                called ? 1 : 0, static_cast<long long>(r), reply.c_str());
        return called && r != 0;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, vst2::effEditOpen, 0, 0, parent, 0.0f, code);
        tlsSelf = nullptr;
        if (code != 0) {
            mFaulted = true;
            JPB_LOG("wrapper", "effEditOpen crashed (SEH %s)", sehHex(code).c_str());
            return false;
        }
        return v != 0;
    }
    return false;
}

// v1.3 stable mode: ask the helper to open the plug-in editor in its OWN
// top-level floating window (parent == nullptr). Nothing is embedded into the
// host window, so there is no cross-process SetParent at all.
bool BridgeComponent::editOpenDetached() {
    if (mMode != Mode::kHelper || !mHelper.shm) return false;
    int64_t r = 0;
    int32_t r32 = 0;
    std::string reply;
    const bool called = mHelper.call(CallKind::kEditOpen, 0, 0 /*parent=nullptr -> detached*/, 0.0f,
                                     nullptr, 0, nullptr, r, r32, &reply, nullptr);
    JPB_LOG("wrapper", "editOpen(detached): called=%d result=%lld reply=%s", called ? 1 : 0,
            static_cast<long long>(r), reply.c_str());
    return called && r != 0;
}

void BridgeComponent::editClose() {
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        mHelper.call(CallKind::kEditClose, 0, 0, 0.0f, nullptr, 0, nullptr, r, r32, nullptr, nullptr);
    } else if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        sehDispatch(mEffect, vst2::effEditClose, 0, 0, nullptr, 0.0f, code);
        tlsSelf = nullptr;
    }
}

bool BridgeComponent::editKey(bool down, char16 c, int16 keyCode, int16 modifiers) {
    if (!mReady || mFaulted) return false;
    const VstInt32 op = down ? vst2::effEditKeyDown : vst2::effEditKeyUp;
    if (mMode == Mode::kHelper) {
        int64_t r = 0;
        int32_t r32 = 0;
        if (!mHelper.call(down ? CallKind::kEditKeyDown : CallKind::kEditKeyUp, static_cast<int32_t>(c),
                          static_cast<int64_t>(keyCode), static_cast<float>(modifiers), nullptr, 0,
                          nullptr, r, r32, nullptr, nullptr))
            return false;
        return r != 0;
    }
    if (mMode == Mode::kInProcess && mEffect) {
        DWORD code = 0;
        tlsSelf = this;
        int64_t v = sehDispatch(mEffect, op, static_cast<VstInt32>(c), static_cast<VstIntPtr>(keyCode),
                                nullptr, static_cast<float>(modifiers), code);
        tlsSelf = nullptr;
        return code == 0 && v != 0;
    }
    return false;
}

bool BridgeComponent::viewNeedsInitialRect(int& w, int& h) { return editGetRect(w, h); }

// ---------------------------------------------------------------------------
//  Host window diagnostics / preparation (runs on the host UI thread)
// ---------------------------------------------------------------------------
static std::string hwndClassUtf8(HWND h) {
    wchar_t cls[128]{};
    if (h && GetClassNameW(h, cls, 127) > 0) return wideToUtf8(cls);
    return {};
}

static void logHostWindow(const char* tag, HWND h) {
    if (!h) {
        JPB_LOG("wrapper", "%s hwnd=(null)", tag);
        return;
    }
    const BOOL valid = IsWindow(h);
    RECT wr{}, cr{};
    if (valid) {
        GetWindowRect(h, &wr);
        GetClientRect(h, &cr);
    }
    const LONG_PTR st = valid ? GetWindowLongPtrW(h, GWL_STYLE) : 0;
    const LONG_PTR ex = valid ? GetWindowLongPtrW(h, GWL_EXSTYLE) : 0;
    DWORD pid = 0;
    const DWORD tid = valid ? GetWindowThreadProcessId(h, &pid) : 0;
    JPB_LOG("wrapper",
            "%s hwnd=%p valid=%d vis=%d class=\"%s\" pid=%lu tid=%lu parent=%p style=0x%llX "
            "exstyle=0x%llX wrect=(%ld,%ld,%ld,%ld) crect=%dx%d",
            tag, static_cast<void*>(h), valid ? 1 : 0, valid && IsWindowVisible(h) ? 1 : 0,
            hwndClassUtf8(h).c_str(), static_cast<unsigned long>(pid),
            static_cast<unsigned long>(tid), static_cast<void*>(valid ? GetParent(h) : nullptr),
            static_cast<unsigned long long>(static_cast<ULONG_PTR>(st)),
            static_cast<unsigned long long>(static_cast<ULONG_PTR>(ex)), wr.left, wr.top, wr.right,
            wr.bottom, static_cast<int>(cr.right - cr.left), static_cast<int>(cr.bottom - cr.top));
}

// Host slot windows must clip their child windows when the host repaints;
// otherwise the host's background erase paints over the embedded editor again.
static void ensureHostClipsChildren(HWND h) {
    if (!h || !IsWindow(h)) return;
    const LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE);
    if (st & WS_CLIPCHILDREN) return;
    const LONG_PTR newSt = st | static_cast<LONG_PTR>(WS_CLIPCHILDREN);
    SetWindowLongPtrW(h, GWL_STYLE, newSt);
    SetWindowPos(h, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    JPB_LOG("wrapper", "attached: host hwnd=%p added WS_CLIPCHILDREN (style 0x%llX -> 0x%llX)",
            static_cast<void*>(h), static_cast<unsigned long long>(static_cast<ULONG_PTR>(st)),
            static_cast<unsigned long long>(static_cast<ULONG_PTR>(newSt)));
}

// ---------------------------------------------------------------------------
//  v1.3 stable mode: in-process control panel shown in the host's plug-in slot
//
//  The 32-bit editor now floats in a helper-owned window (jBridge style). The
//  host slot gets this tiny panel, created in the host's own process/thread
//  (a same-process child window: no cross-process SetParent, no DPI mismatch,
//  no black frames). Its button asks the helper to show/foreground the
//  floating editor again (closing that window only hides it).
// ---------------------------------------------------------------------------
static constexpr int kDetachedPanelWidth = 440;
static constexpr int kDetachedPanelHeight = 124;
static constexpr UINT kPanelBtnId = 1;
static constexpr UINT kPanelShutdownMsg = WM_APP + 0x4A60;

struct PanelCtx {
    std::atomic<BridgeComponent*> comp{nullptr};
    HINSTANCE hinst = nullptr;
    std::wstring title;
    std::wstring subtitle;
    HFONT fontTitle = nullptr;
    HFONT fontBody = nullptr;
    HBRUSH bgBrush = nullptr;
    HWND button = nullptr;
};

static LRESULT CALLBACK panelWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<PanelCtx*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs ? cs->lpCreateParams : nullptr));
            return TRUE;
        }
        case WM_CREATE: {
            if (ctx) {
                HDC dc = GetDC(hwnd);
                const int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
                if (dc) ReleaseDC(hwnd, dc);
                ctx->fontTitle = CreateFontW(
                    -MulDiv(15, dpi, 96), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                    DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
                ctx->fontBody = CreateFontW(
                    -MulDiv(12, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                    DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
                ctx->bgBrush = CreateSolidBrush(RGB(22, 24, 29));
                ctx->button = CreateWindowExW(
                    0, L"BUTTON", L"\uC5D0\uB514\uD130 \uCC3D \uC5F4\uAE30 / \uD45C\uC2DC",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 200, 32, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kPanelBtnId)), ctx->hinst, nullptr);
                if (ctx->button && ctx->fontBody) {
                    SendMessageW(ctx->button, WM_SETFONT,
                                 reinterpret_cast<WPARAM>(ctx->fontBody), TRUE);
                }
            }
            return 0;
        }
        case WM_SIZE: {
            if (ctx && ctx->button) {
                const int cw = LOWORD(lp);
                const int ch = HIWORD(lp);
                const int bw = std::min(260, std::max(120, cw - 48));
                const int bh = 34;
                MoveWindow(ctx->button, (cw - bw) / 2, ch - bh - 14, bw, bh, TRUE);
            }
            return 0;
        }
        case WM_COMMAND: {
            if (LOWORD(wp) == kPanelBtnId && HIWORD(wp) == BN_CLICKED && ctx) {
                BridgeComponent* comp = ctx->comp.load(std::memory_order_acquire);
                if (comp) comp->showDetachedEditor();
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (ctx) {
                BridgeComponent* comp = ctx->comp.load(std::memory_order_acquire);
                if (comp) comp->showDetachedEditor();
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            if (dc && ctx) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(dc, &rc, ctx->bgBrush ? ctx->bgBrush
                                               : static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                SetBkMode(dc, TRANSPARENT);
                RECT tr = rc;
                tr.left += 20;
                tr.right -= 20;
                tr.top += 14;
                tr.bottom = tr.top + 26;
                if (ctx->fontTitle) {
                    HGDIOBJ old = SelectObject(dc, ctx->fontTitle);
                    SetTextColor(dc, RGB(247, 229, 184));
                    DrawTextW(dc, ctx->title.c_str(), -1, &tr,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                    SelectObject(dc, old);
                }
                RECT br = rc;
                br.left += 20;
                br.right -= 20;
                br.top += 42;
                br.bottom = br.top + 40;
                if (ctx->fontBody) {
                    HGDIOBJ old = SelectObject(dc, ctx->fontBody);
                    SetTextColor(dc, RGB(176, 190, 205));
                    DrawTextW(dc, ctx->subtitle.c_str(), -1, &br, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
                    SelectObject(dc, old);
                }
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case kPanelShutdownMsg: {
            if (ctx) ctx->comp.store(nullptr, std::memory_order_release);
            DestroyWindow(hwnd);  // WM_NCDESTROY frees the context
            return 0;
        }
        case WM_NCDESTROY: {
            if (ctx) {
                if (ctx->fontTitle) DeleteObject(ctx->fontTitle);
                if (ctx->fontBody) DeleteObject(ctx->fontBody);
                if (ctx->bgBrush) DeleteObject(ctx->bgBrush);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                delete ctx;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

bool BridgeComponent::createPanel(HWND host) {
    destroyPanel();
    static std::once_flag panelClassOnce;
    static HMODULE panelModule = nullptr;
    std::call_once(panelClassOnce, [] {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&panelWndProc), &self);
        panelModule = self;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &panelWndProc;
        wc.hInstance = self;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"JasonParkBridgePanel";
        RegisterClassExW(&wc);
    });
    if (!host || !IsWindow(host)) {
        JPB_LOG("wrapper", "panel: host window invalid (%p)", host);
        return false;
    }
    RECT cr{};
    GetClientRect(host, &cr);
    int w = static_cast<int>(cr.right - cr.left);
    int h = static_cast<int>(cr.bottom - cr.top);
    if (w <= 0 || h <= 0) {
        w = kDetachedPanelWidth;
        h = kDetachedPanelHeight;
    }
    auto* ctx = new PanelCtx();
    ctx->comp.store(this, std::memory_order_release);
    ctx->hinst = panelModule;
    const std::string name = g_module.cfg.name.empty() ? std::string("Plug-in") : g_module.cfg.name;
    ctx->title = utf8ToWide(name) + L"  \u00B7  JasonPark Bridge";
    ctx->subtitle =
        L"\uC548\uC815 \uBAA8\uB4DC (\uB3C5\uB9BD \uCC3D): \uC5D0\uB514\uD130\uB294 \uBCC4\uB3C4 \uCC3D\uC5D0\uC11C \uC5F4\uB9BD\uB2C8\uB2E4. "
        L"\uCC3D\uC744 \uB2EB\uC544\uB3C4 \uD50C\uB7EC\uADF8\uC778\uC740 \uACC4\uC18D \uB3D9\uC791\uD558\uBA70, "
        L"\uC544\uB798 \uBC84\uD2BC\uC73C\uB85C \uB2E4\uC2DC \uD45C\uC2DC\uD560 \uC218 \uC788\uC2B5\uB2C8\uB2E4.";
    HWND p = CreateWindowExW(0, L"JasonParkBridgePanel", L"",
                             WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, w, h,
                             host, nullptr, panelModule, ctx);
    if (!p) {
        JPB_LOG("wrapper", "panel: CreateWindowEx failed err=%lu",
                static_cast<unsigned long>(GetLastError()));
        delete ctx;
        return false;
    }
    mPanelHwnd.store(p, std::memory_order_release);
    JPB_LOG("wrapper", "panel: created hwnd=%p in host=%p size=%dx%d", p, host, w, h);
    return true;
}

void BridgeComponent::destroyPanel() {
    HWND p = mPanelHwnd.exchange(nullptr, std::memory_order_acq_rel);
    if (!p) return;
    if (!IsWindow(p)) return;  // host already destroyed it (WM_NCDESTROY freed the context)
    auto* ctx = reinterpret_cast<PanelCtx*>(GetWindowLongPtrW(p, GWLP_USERDATA));
    if (ctx) ctx->comp.store(nullptr, std::memory_order_release);
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(p, &pid);
    if (tid == GetCurrentThreadId()) {
        DestroyWindow(p);
        JPB_LOG("wrapper", "panel: destroyed hwnd=%p", p);
    } else if (!PostMessageW(p, kPanelShutdownMsg, 0, 0)) {
        JPB_LOG("wrapper", "panel: PostMessage(shutdown) failed err=%lu",
                static_cast<unsigned long>(GetLastError()));
    }
}

void BridgeComponent::showDetachedEditor() {
    if (!mReady || mFaulted || mMode != Mode::kHelper || !mHelper.shm) {
        JPB_LOG("wrapper", "panel: show editor requested but bridge not ready (mode=%s ready=%d faulted=%d)",
                mMode == Mode::kHelper ? "helper" : "other", mReady ? 1 : 0, mFaulted ? 1 : 0);
        return;
    }
    // We are on the host UI thread (button click): let the helper process take
    // the foreground so its SetForegroundWindow() actually raises the editor.
    const uint32_t helperPid = load32(mHelper.shm->header.helperPid, std::memory_order_acquire);
    if (helperPid != 0) AllowSetForegroundWindow(helperPid);
    int64_t r = 0;
    int32_t r32 = 0;
    std::string reply;
    const bool called = mHelper.call(CallKind::kEditShow, 0, 0, 0.0f, nullptr, 0, nullptr, r, r32,
                                     &reply, nullptr);
    JPB_LOG("wrapper", "panel: show editor -> helper called=%d result=%lld reply=%s", called ? 1 : 0,
            static_cast<long long>(r), reply.c_str());
}

void BridgeComponent::viewResized(int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (mMode != Mode::kHelper || !mHelper.shm) return;
    // v1.3 stable mode: the host slot shows the fixed-size control panel, the
    // editor window keeps its own size - never resize the plug-in editor to
    // the panel's size.
    if (isStableDetachedUi()) return;
    if ((load32(mHelper.shm->gui.flags, std::memory_order_acquire) & kGuiEditorOpen) == 0) return;
    int64_t r = 0;
    int32_t r32 = 0;
    std::string reply;
    const bool called = mHelper.call(CallKind::kEditResize, w, h, 0.0f, nullptr, 0, nullptr, r, r32,
                                     &reply, nullptr);
    JPB_LOG("wrapper", "onSize %dx%d -> helper container (called=%d ok=%lld reply=%s)", w, h,
            called ? 1 : 0, static_cast<long long>(r), reply.c_str());
}

bool BridgeComponent::viewAttached(BridgePlugView* view, void* hwnd) {
    if (!view) return false;
    onUiThreadCall();
    ensureBackendLoaded();
    if (!mHasEditor || !mReady || mFaulted) {
        JPB_LOG("wrapper", "attached: refused (hasEditor=%d ready=%d faulted=%d)", mHasEditor ? 1 : 0,
                mReady ? 1 : 0, mFaulted ? 1 : 0);
        return false;
    }
    HWND host = reinterpret_cast<HWND>(hwnd);

    // ---- v1.3 stable mode: detached floating editor + in-process panel -----
    if (isStableDetachedUi()) {
        logHostWindow("attached(detached): host", host);
        if (!editOpenDetached()) {
            JPB_LOG("wrapper", "attached(detached): editor open failed");
            return false;
        }
        view->updateSize(kDetachedPanelWidth, kDetachedPanelHeight);
        if (!createPanel(host)) {
            JPB_LOG("wrapper", "attached(detached): panel creation failed (editor window still open)");
        }
        AcquireSRWLockExclusive(&mViewLock);
        mActiveView.store(view, std::memory_order_release);
        ReleaseSRWLockExclusive(&mViewLock);
        if (view->frame()) {
            ViewRect r{0, 0, kDetachedPanelWidth, kDetachedPanelHeight};
            view->frame()->resizeView(view, &r);
        }
        if (host && IsWindow(host)) {
            RedrawWindow(host, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        }
        JPB_LOG("wrapper", "attached(detached): panel=%p %dx%d stable mode (no cross-process SetParent)",
                static_cast<void*>(mPanelHwnd.load(std::memory_order_acquire)), kDetachedPanelWidth,
                kDetachedPanelHeight);
        return true;
    }

    // ---- embedded mode (v1.2.2 behaviour) ----------------------------------
    int w = 0, h = 0;
    editGetRect(w, h);
    view->updateSize(w, h);
    if (mMode == Mode::kHelper) {
        logHostWindow("attached: host before", host);
        ensureHostClipsChildren(host);
    }
    const bool opened = editOpen(hwnd);
    JPB_LOG("wrapper", "attached: hwnd=%p rect=%dx%d editOpen=%d", hwnd, w, h, opened ? 1 : 0);
    if (!opened) return false;
    int w2 = 0, h2 = 0;
    editGetRect(w2, h2);
    if (w2 > 0 && h2 > 0) {
        w = w2;
        h = h2;
        view->updateSize(w, h);
    }
    AcquireSRWLockExclusive(&mViewLock);
    mActiveView.store(view, std::memory_order_release);
    ReleaseSRWLockExclusive(&mViewLock);
    if (view->frame()) {
        ViewRect r{0, 0, w, h};
        view->frame()->resizeView(view, &r);
    }
    if (mMode == Mode::kHelper) {
        logHostWindow("attached: host after", host);
        if (host && IsWindow(host)) {
            // Force a repaint of the host slot and its cross-process child
            // editor (same trick as OpenMPT's bridged VST editor).
            RedrawWindow(host, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        }
    }
    return true;
}

void BridgeComponent::viewRemoved(BridgePlugView* view) {
    BridgePlugView* prev = nullptr;
    AcquireSRWLockExclusive(&mViewLock);
    prev = mActiveView.load(std::memory_order_acquire);
    if (prev == view) mActiveView.store(nullptr, std::memory_order_release);
    ReleaseSRWLockExclusive(&mViewLock);
    JPB_LOG("wrapper", "removed: wasActive=%d", prev == view ? 1 : 0);
    if (isStableDetachedUi()) {
        // Stable mode: only the host-side panel goes away. The floating editor
        // window is independent of the host plug-in window (jBridge style).
        destroyPanel();
        JPB_LOG("wrapper", "removed(detached): panel destroyed, floating editor kept");
        return;
    }
    if (prev == view) editClose();
}

// BridgePlugView methods needing BridgeComponent
tresult PLUGIN_API BridgePlugView::queryInterface(const TUID iid, void** obj) {
    if (!obj) return kInvalidArgument;
    if (FUnknownPrivate::iidEqual(iid, FUnknown::iid) || FUnknownPrivate::iidEqual(iid, IPlugView::iid)) {
        addRef();
        *obj = static_cast<IPlugView*>(this);
        return kResultOk;
    }
    *obj = nullptr;
    JPB_LOG("wrapper", "IPlugView::queryInterface -> kNoInterface (non IPlugView/FUnknown iid)");
    return kNoInterface;
}

tresult PLUGIN_API BridgePlugView::isPlatformTypeSupported(FIDString type) {
    const tresult r =
        (type && std::strcmp(type, kPlatformTypeHWND) == 0) ? kResultTrue : kResultFalse;
    JPB_LOG("wrapper", "IPlugView::isPlatformTypeSupported(type=\"%s\") -> %s (0x%X)",
            type ? type : "(null)", r == kResultTrue ? "kResultTrue" : "kResultFalse",
            static_cast<unsigned>(r));
    return r;
}

tresult PLUGIN_API BridgePlugView::getSize(ViewRect* size) {
    if (!size) return kInvalidArgument;
    *size = mRect;
    JPB_LOG("wrapper", "IPlugView::getSize -> %dx%d", mRect.right - mRect.left,
            mRect.bottom - mRect.top);
    return kResultOk;
}

tresult PLUGIN_API BridgePlugView::setFrame(IPlugFrame* frame) {
    if (mFrame) mFrame->release();
    mFrame = frame;
    if (mFrame) mFrame->addRef();
    JPB_LOG("wrapper", "IPlugView::setFrame frame=%p", static_cast<void*>(frame));
    return kResultOk;
}

tresult PLUGIN_API BridgePlugView::canResize() {
    JPB_LOG("wrapper", "IPlugView::canResize -> kResultFalse (fixed-size view)");
    return kResultFalse;
}

tresult PLUGIN_API BridgePlugView::checkSizeConstraint(ViewRect* rect) {
    JPB_LOG("wrapper", "IPlugView::checkSizeConstraint rect=%p", static_cast<void*>(rect));
    return rect ? kResultOk : kInvalidArgument;
}

tresult PLUGIN_API BridgePlugView::attached(void* parent, FIDString type) {
    JPB_LOG("wrapper", "IPlugView::attached ENTER parent=%p type=\"%s\"", parent,
            type ? type : "(null)");
    if (!mComp) return kResultFalse;
    // NOTE: VST3 tresult semantics are inverted from C booleans:
    //   kResultTrue == kResultOk == 0, kResultFalse == 1.
    // `if (!isPlatformTypeSupported(type))` treated the SUPPORTED "HWND"
    // result (0) as failure and made attached() return kResultFalse for every
    // host call -> Cubase 13 never created the editor (black slot, no
    // attached: log in v1.2.x). Compare with kResultTrue explicitly.
    if (isPlatformTypeSupported(type) != kResultTrue) {
        JPB_LOG("wrapper", "IPlugView::attached: unsupported platform type -> kResultFalse");
        return kResultFalse;
    }
    mComp->onUiThreadCall();
    if (mAttached) {
        mComp->viewRemoved(this);
        mAttached = false;
    }
    if (!mComp->viewAttached(this, parent)) {
        JPB_LOG("wrapper", "IPlugView::attached: viewAttached failed -> kResultFalse");
        return kResultFalse;
    }
    mAttached = true;
    JPB_LOG("wrapper", "IPlugView::attached: OK (view attached)");
    return kResultOk;
}

tresult PLUGIN_API BridgePlugView::removed() {
    JPB_LOG("wrapper", "IPlugView::removed ENTER attached=%d", mAttached ? 1 : 0);
    if (mComp) {
        mComp->onUiThreadCall();
        if (mAttached) {
            mComp->viewRemoved(this);
            mAttached = false;
        }
    }
    return kResultOk;
}

tresult PLUGIN_API BridgePlugView::onKeyDown(char16 c, int16 keyCode, int16 modifiers) {
    if (!mComp) return kResultFalse;
    return mComp->editKey(true, c, keyCode, modifiers) ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API BridgePlugView::onSize(ViewRect* newSize) {
    if (!newSize) return kInvalidArgument;
    mRect = *newSize;
    const int w = static_cast<int>(newSize->right - newSize->left);
    const int h = static_cast<int>(newSize->bottom - newSize->top);
    JPB_LOG("wrapper", "IPlugView::onSize %dx%d", w, h);
    if (mComp && w > 0 && h > 0) mComp->viewResized(w, h);
    return kResultOk;
}

tresult PLUGIN_API BridgePlugView::onKeyUp(char16 c, int16 keyCode, int16 modifiers) {
    if (!mComp) return kResultFalse;
    return mComp->editKey(false, c, keyCode, modifiers) ? kResultTrue : kResultFalse;
}

// ---------------------------------------------------------------------------
//  setActive / setupProcessing / canProcessSampleSize
// ---------------------------------------------------------------------------
tresult PLUGIN_API BridgeComponent::setActive(TBool state) {
    if (state) ensureBackendLoaded();
    JPB_LOG("wrapper", "setActive(%d): ready=%d faulted=%d mode=%s", state ? 1 : 0, mReady ? 1 : 0,
            mFaulted ? 1 : 0, mMode == Mode::kHelper ? "helper" : (mMode == Mode::kInProcess ? "in-process" : "none"));
    if (!mReady || mFaulted) {
        mActive = state != 0;
        return kResultOk;
    }
    if (state) {
        // flush local parameter values before processing starts
        std::vector<float> vals(mNumParams);
        for (uint32_t i = 0; i < mNumParams; ++i) vals[i] = mParamValues[i].load(std::memory_order_acquire);
        backendSetParamBulk(vals);
        backendSetMainsChanged(true);
        mActive = true;
    } else {
        if (mActive) backendSetMainsChanged(false);
        mActive = false;
    }
    return kResultOk;
}

tresult PLUGIN_API BridgeComponent::setupProcessing(ProcessSetup& newSetup) {
    if (canProcessSampleSize(newSetup.symbolicSampleSize) != kResultTrue) {
        JPB_LOG("wrapper", "setupProcessing rejected: sampleSize=%d (useDouble=%d)",
                static_cast<int>(newSetup.symbolicSampleSize), mUseDouble ? 1 : 0);
        return kResultFalse;
    }
    processSetup = newSetup;
    // First real host use: load the VST2 backend now (not during scan).
    ensureBackendLoaded();
    JPB_LOG("wrapper", "setupProcessing: sr=%.0f maxBlock=%d sampleSize=%d ready=%d faulted=%d",
            newSetup.sampleRate, static_cast<int>(newSetup.maxSamplesPerBlock),
            static_cast<int>(newSetup.symbolicSampleSize), mReady ? 1 : 0, mFaulted ? 1 : 0);
    if (!mReady || mFaulted) return kResultOk;
    if (newSetup.maxSamplesPerBlock > 0) {
        const int32_t mb = std::min<int32_t>(newSetup.maxSamplesPerBlock, static_cast<int32_t>(kMaxBlockSize));
        backendSetBlockSize(mb);
    }
    if (newSetup.sampleRate > 0) backendSetSampleRate(newSetup.sampleRate);
    return kResultOk;
}

tresult PLUGIN_API BridgeComponent::canProcessSampleSize(int32 symbolicSampleSize) {
    if (symbolicSampleSize == kSample32) return kResultTrue;
    if (symbolicSampleSize == kSample64) return mUseDouble ? kResultTrue : kResultFalse;
    return kResultFalse;
}

// ---------------------------------------------------------------------------
//  Parameters (IEditController)
// ---------------------------------------------------------------------------
ParamValue PLUGIN_API BridgeComponent::getParamNormalized(ParamID tag) {
    if (tag >= mNumParams || tag >= kMaxParams) return 0.0;
    return static_cast<ParamValue>(mParamValues[tag].load(std::memory_order_acquire));
}

tresult PLUGIN_API BridgeComponent::setParamNormalized(ParamID tag, ParamValue value) {
    if (tag >= mNumParams || tag >= kMaxParams) return kInvalidArgument;
    const float v = clamp01f(static_cast<float>(value));
    mParamValues[tag].store(v, std::memory_order_release);
    if (Parameter* p = parameters.getParameter(tag)) p->setNormalized(v);
    markParamDirty(tag);
    return kResultOk;
}

tresult PLUGIN_API BridgeComponent::getParamStringByValue(ParamID tag, ParamValue valueNormalized,
                                                          String128 string) {
    if (tag >= mNumParams || !string) return kInvalidArgument;
    if (!mLoggedFirstParamStr.exchange(true, std::memory_order_acq_rel)) {
        JPB_LOG("wrapper", "getParamStringByValue: first call tag=%d value=%.4f", static_cast<int>(tag),
                valueNormalized);
    }
    const float cur = mParamValues[tag].load(std::memory_order_acquire);
    char buf[64]{};
    if (std::fabs(static_cast<float>(valueNormalized) - cur) <= 0.002f) {
        const std::string d = metaDisplayFor(tag);
        if (!d.empty()) {
            std::strncpy(buf, d.c_str(), sizeof(buf) - 1);
        }
    }
    if (buf[0] == 0) {
        if (Parameter* p = parameters.getParameter(tag)) {
            p->toString(valueNormalized, string);
            return kResultOk;
        }
        std::snprintf(buf, sizeof(buf), "%.3f", valueNormalized);
    }
    copyAnsiToChar16(buf, string, 128);
    return kResultOk;
}

tresult PLUGIN_API BridgeComponent::getParamValueByString(ParamID tag, TChar* string,
                                                          ParamValue& valueNormalized) {
    if (tag >= mNumParams || !string) return kInvalidArgument;
    char ascii[128]{};
    Steinberg::UString(reinterpret_cast<char16*>(string), 128).toAscii(ascii, sizeof(ascii));
    if (!backendString2Param(static_cast<int32_t>(tag), ascii)) return kResultFalse;
    valueNormalized = mParamValues[tag].load(std::memory_order_acquire);
    return kResultOk;
}

IPlugView* PLUGIN_API BridgeComponent::createView(FIDString name) {
    if (name && std::strcmp(name, ViewType::kEditor) != 0) return nullptr;
    onUiThreadCall();
    ensureBackendLoaded();
    if (!mHasEditor || !mReady || mFaulted) {
        JPB_LOG("wrapper", "createView refused: hasEditor=%d ready=%d faulted=%d", mHasEditor ? 1 : 0,
                mReady ? 1 : 0, mFaulted ? 1 : 0);
        return nullptr;
    }
    BridgePlugView* view = new BridgePlugView(this);
    if (isStableDetachedUi()) {
        // v1.3 stable mode: the host slot shows our small control panel; the
        // real editor opens in a helper-owned floating window on attached().
        view->updateSize(kDetachedPanelWidth, kDetachedPanelHeight);
        JPB_LOG("wrapper", "createView: stable-mode panel %dx%d view=%p (refcount=1)",
                kDetachedPanelWidth, kDetachedPanelHeight, static_cast<void*>(view));
        return view;
    }
    int w = 0, h = 0;
    if (editGetRect(w, h) && w > 0 && h > 0) view->updateSize(w, h);
    JPB_LOG("wrapper", "createView: editor %dx%d view=%p (refcount=1)", w, h,
            static_cast<void*>(view));
    return view;
}

// ---------------------------------------------------------------------------
//  State (VST2 chunk / parameter set)
// ---------------------------------------------------------------------------
namespace {
struct StateHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t mode;         // 0 = normalized params, 1 = VST2 program chunk
    uint32_t numParams;
    int32_t  program;
    uint32_t payloadBytes;
    uint32_t reserved[2];
};
constexpr uint32_t kStateMagic = 0x5342504A;  // 'JPBS'
constexpr uint32_t kStateVersion = 1;

bool readExact(IBStream* s, void* buf, int32 n) {
    int32 done = 0;
    while (done < n) {
        int32 r = 0;
        tresult tr = s->read(static_cast<char*>(buf) + done, n - done, &r);
        if ((tr != kResultOk && tr != kResultTrue) || r <= 0) return false;
        done += r;
    }
    return true;
}
bool writeAll(IBStream* s, const void* buf, int32 n) {
    int32 w = 0;
    tresult tr = s->write(const_cast<void*>(buf), n, &w);
    return (tr == kResultOk || tr == kResultTrue) && w == n;
}
}  // namespace

tresult PLUGIN_API BridgeComponent::getState(IBStream* state) {
    if (!state) return kInvalidArgument;
    ensureBackendLoaded();
    StateHeader hdr{};
    hdr.magic = kStateMagic;
    hdr.version = kStateVersion;
    hdr.numParams = mNumParams;
    hdr.program = mReady ? backendGetProgram() : 0;

    std::vector<uint8_t> payload;
    bool useChunk = false;
    if (mReady && !mFaulted && mProgramChunks) {
        if (backendGetChunk(1, payload) && !payload.empty()) useChunk = true;
        else if (backendGetChunk(0, payload) && !payload.empty()) useChunk = true;
    }
    if (useChunk) {
        hdr.mode = 1;
    } else {
        hdr.mode = 0;
        payload.resize(static_cast<std::size_t>(mNumParams) * sizeof(float));
        std::vector<float> vals;
        if (mReady && !mFaulted) {
            backendRefreshParams(vals);
        }
        vals.resize(mNumParams, 0.0f);
        for (uint32_t i = 0; i < mNumParams; ++i) {
            const float v = vals[i];
            std::memcpy(payload.data() + static_cast<std::size_t>(i) * sizeof(float), &v, sizeof(float));
        }
    }
    if (payload.size() > kChunkCapacity) payload.resize(kChunkCapacity);
    hdr.payloadBytes = static_cast<uint32_t>(payload.size());
    JPB_LOG("wrapper", "getState: mode=%u params=%u payload=%u ready=%d", hdr.mode, hdr.numParams,
            hdr.payloadBytes, mReady ? 1 : 0);
    if (!writeAll(state, &hdr, static_cast<int32>(sizeof(hdr)))) return kResultFalse;
    if (!payload.empty() && !writeAll(state, payload.data(), static_cast<int32>(payload.size())))
        return kResultFalse;
    return kResultOk;
}

void BridgeComponent::finishStateUpdate(const std::vector<float>& vals) {
    const uint32_t n = std::min<uint32_t>(mNumParams, static_cast<uint32_t>(vals.size()));
    for (uint32_t i = 0; i < n; ++i) {
        const float v = clamp01f(vals[i]);
        mParamValues[i].store(v, std::memory_order_release);
        if (Parameter* p = parameters.getParameter(static_cast<ParamID>(i))) p->setNormalized(v);
    }
}

tresult PLUGIN_API BridgeComponent::setState(IBStream* state) {
    if (!state) return kInvalidArgument;
    ensureBackendLoaded();
    StateHeader hdr{};
    if (!readExact(state, &hdr, static_cast<int32>(sizeof(hdr)))) return kResultFalse;
    JPB_LOG("wrapper", "setState: mode=%u params=%u program=%d payload=%u", hdr.mode, hdr.numParams,
            hdr.program, hdr.payloadBytes);
    if (hdr.magic != kStateMagic || hdr.version != kStateVersion || hdr.payloadBytes > kChunkCapacity)
        return kResultFalse;
    std::vector<uint8_t> payload(hdr.payloadBytes);
    if (hdr.payloadBytes > 0 && !readExact(state, payload.data(), static_cast<int32>(payload.size())))
        return kResultFalse;
    if (!mReady || mFaulted) {
        // restore local values only
        if (hdr.mode == 0) {
            std::vector<float> vals(hdr.payloadBytes / sizeof(float));
            if (!vals.empty()) std::memcpy(vals.data(), payload.data(), vals.size() * sizeof(float));
            finishStateUpdate(vals);
        }
        return kResultOk;
    }
    if (hdr.program >= 0) backendSetProgram(hdr.program);
    if (hdr.mode == 1) {
        if (!payload.empty()) backendSetChunk(1, payload);
    } else {
        std::vector<float> vals(hdr.payloadBytes / sizeof(float));
        if (!vals.empty()) std::memcpy(vals.data(), payload.data(), vals.size() * sizeof(float));
        backendSetParamBulk(vals);
        finishStateUpdate(vals);
        return kResultOk;
    }
    std::vector<float> vals;
    backendRefreshParams(vals);
    finishStateUpdate(vals);
    return kResultOk;
}

// ---------------------------------------------------------------------------
//  Audio processing helpers
// ---------------------------------------------------------------------------
void BridgeComponent::applyParamToBackend(int32_t index, float value) {
    if (index < 0 || static_cast<uint32_t>(index) >= mNumParams) return;
    const float v = clamp01f(value);
    mParamValues[index].store(v, std::memory_order_release);
    if (mMode == Mode::kHelper && mHelper.shm) {
        ParamChangeSlot p{};
        p.index = index;
        p.value = v;
        p.flags = 0;
        p.sampleOffset = 0;
        paramRingPush(mHelper.shm->paramIn, p);
    } else if (mMode == Mode::kInProcess && mEffect) {
        mEffect->setParameter(mEffect, index, v);
    }
}

void BridgeComponent::drainDirtyParams() {
    for (uint32_t w = 0; w < kDirtyWords; ++w) {
        uint32_t bits = mDirty[w].exchange(0u, std::memory_order_acq_rel);
        while (bits) {
            const uint32_t bit = countTrailingZeros(bits);
            const uint32_t idx = w * 32 + bit;
            bits &= bits - 1;
            if (idx < mNumParams) {
                applyParamToBackend(static_cast<int32_t>(idx), mParamValues[idx].load(std::memory_order_acquire));
            }
        }
    }
}

void BridgeComponent::collectInputParamChanges(IParameterChanges* changes) {
    if (!changes) return;
    const int32 count = changes->getParameterCount();
    for (int32 q = 0; q < count; ++q) {
        IParamValueQueue* queue = changes->getParameterData(q);
        if (!queue) continue;
        const ParamID id = queue->getParameterId();
        if (id >= mNumParams) continue;
        const int32 points = queue->getPointCount();
        if (points <= 0) continue;
        int32 sampleOffset = 0;
        ParamValue value = 0.0;
        queue->getPoint(points - 1, sampleOffset, value);
        applyParamToBackend(static_cast<int32_t>(id), static_cast<float>(value));
    }
}

void BridgeComponent::pushInMidi(uint8_t status, uint8_t d1, uint8_t d2, int32 deltaFrames) {
    if (mMode == Mode::kHelper && mHelper.shm) {
        MidiEventSlot slot{};
        slot.deltaFrames = deltaFrames;
        slot.type = static_cast<uint32_t>(vst2::kVstMidiType);
        slot.flags = 0;
        slot.noteLength = 0;
        slot.noteOffset = 0;
        slot.data = static_cast<uint32_t>(status) | (static_cast<uint32_t>(d1) << 8) |
                    (static_cast<uint32_t>(d2) << 16);
        slot.detuneVelocity = 0;
        slot.id = 0;
        midiRingPush(mHelper.shm->midiIn, slot);
    } else if (mMode == Mode::kInProcess) {
        if (mInMidi.size() >= kMidiQueueCapacity) return;
        VstMidiEvent me{};
        me.type = vst2::kVstMidiType;
        me.byteSize = static_cast<vst2::VstInt32>(sizeof(VstMidiEvent));
        me.deltaFrames = deltaFrames;
        me.midiData[0] = static_cast<char>(status);
        me.midiData[1] = static_cast<char>(d1);
        me.midiData[2] = static_cast<char>(d2);
        me.midiData[3] = 0;
        mInMidi.push_back(me);  // capacity reserved at init
    }
}

void BridgeComponent::buildMidiFromEvents(IEventList* events) {
    if (mMode == Mode::kInProcess) mInMidi.clear();
    if (!events) return;
    const int32 n = events->getEventCount();
    for (int32 i = 0; i < n; ++i) {
        Event ev{};
        if (events->getEvent(i, ev) != kResultOk) continue;
        uint8_t bytes[4]{};
        int len = 0;
        switch (ev.type) {
            case Event::kNoteOnEvent: {
                const int ch = ev.noteOn.channel & 0x0F;
                int vel = static_cast<int>(std::lround(std::clamp(ev.noteOn.velocity, 0.0f, 1.0f) * 127.0f));
                vel = std::clamp(vel, 0, 127);
                bytes[0] = static_cast<uint8_t>(0x90 | ch);
                bytes[1] = static_cast<uint8_t>(ev.noteOn.pitch & 0x7F);
                bytes[2] = static_cast<uint8_t>(vel);
                len = 3;
                break;
            }
            case Event::kNoteOffEvent: {
                const int ch = ev.noteOff.channel & 0x0F;
                int vel = static_cast<int>(std::lround(std::clamp(ev.noteOff.velocity, 0.0f, 1.0f) * 127.0f));
                vel = std::clamp(vel, 0, 127);
                bytes[0] = static_cast<uint8_t>(0x80 | ch);
                bytes[1] = static_cast<uint8_t>(ev.noteOff.pitch & 0x7F);
                bytes[2] = static_cast<uint8_t>(vel);
                len = 3;
                break;
            }
            case Event::kPolyPressureEvent: {
                const int ch = ev.polyPressure.channel & 0x0F;
                int p = static_cast<int>(std::lround(std::clamp(ev.polyPressure.pressure, 0.0f, 1.0f) * 127.0f));
                bytes[0] = static_cast<uint8_t>(0xA0 | ch);
                bytes[1] = static_cast<uint8_t>(ev.polyPressure.pitch & 0x7F);
                bytes[2] = static_cast<uint8_t>(std::clamp(p, 0, 127));
                len = 3;
                break;
            }
            case Event::kLegacyMIDICCOutEvent: {
                const int ch = ev.midiCCOut.channel & 0x0F;
                const int cn = ev.midiCCOut.controlNumber;
                if (cn < 128) {
                    bytes[0] = static_cast<uint8_t>(0xB0 | ch);
                    bytes[1] = static_cast<uint8_t>(cn);
                    bytes[2] = static_cast<uint8_t>(ev.midiCCOut.value & 0x7F);
                    len = 3;
                } else if (cn == 129) {  // kPitchBend
                    bytes[0] = static_cast<uint8_t>(0xE0 | ch);
                    bytes[1] = static_cast<uint8_t>(ev.midiCCOut.value & 0x7F);
                    bytes[2] = static_cast<uint8_t>(ev.midiCCOut.value2 & 0x7F);
                    len = 3;
                } else if (cn == 128) {  // kAfterTouch
                    bytes[0] = static_cast<uint8_t>(0xD0 | ch);
                    bytes[1] = static_cast<uint8_t>(ev.midiCCOut.value & 0x7F);
                    len = 2;
                }
                break;
            }
            default:
                continue;
        }
        if (len >= 2) {
            pushInMidi(bytes[0], bytes[1], len >= 3 ? bytes[2] : 0, ev.sampleOffset);
            if (!mLoggedFirstMidi.exchange(true, std::memory_order_acq_rel)) {
                JPB_LOG("wrapper", "midi in: first event type=%d status=0x%02X d1=%u d2=%u at=%d mode=%s",
                        static_cast<int>(ev.type), static_cast<unsigned>(bytes[0]),
                        static_cast<unsigned>(bytes[1]),
                        static_cast<unsigned>(len >= 3 ? bytes[2] : 0), static_cast<int>(ev.sampleOffset),
                        mMode == Mode::kHelper ? "helper" : "in-process");
            }
        }
    }
}

void BridgeComponent::fillTimeSnapshot(ProcessContext* pc) {
    VstTimeInfo ti{};
    ti.sampleRate = mSampleRate > 0 ? mSampleRate : 48000.0;
    if (mSampleRate <= 0) ti.sampleRate = 48000.0;
    ti.tempo = 120.0;
    if (pc) {
        ti.samplePos = static_cast<double>(pc->projectTimeSamples);
        if (pc->sampleRate > 0) ti.sampleRate = pc->sampleRate;
        ti.nanoSeconds = static_cast<double>(pc->systemTime);
        ti.ppqPos = pc->projectTimeMusic;
        ti.tempo = pc->tempo;
        ti.barStartPos = pc->barPositionMusic;
        ti.cycleStartPos = pc->cycleStartMusic;
        ti.cycleEndPos = pc->cycleEndMusic;
        ti.timeSigNumerator = pc->timeSigNumerator;
        ti.timeSigDenominator = pc->timeSigDenominator;
        ti.smpteOffset = pc->smpteOffsetSubframes;
        const int fps = pc->frameRate.framesPerSecond;
        ti.smpteFrameRate = fps == 24 ? 0 : fps == 25 ? 1 : fps == 30 ? 3 : fps == 60 ? 13 : 3;
        ti.samplesToNextClock = pc->samplesToNextClock;
        int32 f = 0;
        if (pc->state & ProcessContext::kPlaying) f |= vst2::kVstTransportPlaying;
        if (pc->state & ProcessContext::kCycleActive) f |= vst2::kVstTransportCycleActive;
        if (pc->state & ProcessContext::kRecording) f |= vst2::kVstTransportRecording;
        if (pc->state & ProcessContext::kSystemTimeValid) f |= vst2::kVstNanosValid;
        if (pc->state & ProcessContext::kProjectTimeMusicValid) f |= vst2::kVstPpqPosValid;
        if (pc->state & ProcessContext::kTempoValid) f |= vst2::kVstTempoValid;
        if (pc->state & ProcessContext::kBarPositionValid) f |= vst2::kVstBarsValid;
        if (pc->state & ProcessContext::kCycleValid) f |= vst2::kVstCyclePosValid;
        if (pc->state & ProcessContext::kTimeSigValid) f |= vst2::kVstTimeSigValid;
        if (pc->state & ProcessContext::kSmpteValid) f |= vst2::kVstSmpteValid;
        if (pc->state & ProcessContext::kClockValid) f |= vst2::kVstClockValid;
        ti.flags = f;
    }
    if (mMode == Mode::kHelper && mHelper.shm) {
        std::memcpy(&mHelper.shm->time, &ti, sizeof(VstTimeInfo));
    } else {
        mTimeInfo = ti;
    }
}

void BridgeComponent::appendMidiOut(IEventList* out, const VstMidiEvent& me) {
    if (!out) return;
    const unsigned char b0 = static_cast<unsigned char>(me.midiData[0]);
    const unsigned char status = b0 & 0xF0;
    const int ch = b0 & 0x0F;
    const int d1 = static_cast<unsigned char>(me.midiData[1]) & 0x7F;
    const int d2 = static_cast<unsigned char>(me.midiData[2]) & 0x7F;
    Event ev{};
    ev.busIndex = 0;
    ev.sampleOffset = me.deltaFrames;
    ev.ppqPosition = 0;
    ev.flags = 0;
    if (status == 0x90 && d2 > 0) {
        ev.type = Event::kNoteOnEvent;
        ev.noteOn.channel = static_cast<int16>(ch);
        ev.noteOn.pitch = static_cast<int16>(d1);
        ev.noteOn.velocity = static_cast<float>(d2) / 127.0f;
        ev.noteOn.length = me.noteLength > 0 ? me.noteLength : 0;
        ev.noteOn.noteId = -1;
        ev.noteOn.tuning = 0.0f;
    } else if (status == 0x90 || status == 0x80) {
        ev.type = Event::kNoteOffEvent;
        ev.noteOff.channel = static_cast<int16>(ch);
        ev.noteOff.pitch = static_cast<int16>(d1);
        ev.noteOff.velocity = static_cast<float>(d2) / 127.0f;
        ev.noteOff.noteId = -1;
        ev.noteOff.tuning = 0.0f;
    } else if (status == 0xB0) {
        ev.type = Event::kLegacyMIDICCOutEvent;
        ev.midiCCOut.controlNumber = static_cast<uint8>(d1);
        ev.midiCCOut.channel = static_cast<int8>(ch);
        ev.midiCCOut.value = static_cast<int8>(d2);
        ev.midiCCOut.value2 = 0;
    } else if (status == 0xE0) {
        ev.type = Event::kLegacyMIDICCOutEvent;
        ev.midiCCOut.controlNumber = 129;  // kPitchBend
        ev.midiCCOut.channel = static_cast<int8>(ch);
        ev.midiCCOut.value = static_cast<int8>(d1);
        ev.midiCCOut.value2 = static_cast<int8>(d2);
    } else if (status == 0xD0) {
        ev.type = Event::kLegacyMIDICCOutEvent;
        ev.midiCCOut.controlNumber = 128;  // kAfterTouch
        ev.midiCCOut.channel = static_cast<int8>(ch);
        ev.midiCCOut.value = static_cast<int8>(d1);
        ev.midiCCOut.value2 = 0;
    } else {
        return;
    }
    out->addEvent(ev);
}

bool BridgeComponent::backendProcessHelper(ProcessData& data, bool useDouble, int32 n) {
    SharedState& s = *mHelper.shm;
    // double check liveness cheaply every call (WaitForSingleObject is fast)
    if (!mHelper.checkAlive()) {
        mFaulted = true;
        return false;
    }
    const uint32_t ins = std::min<uint32_t>(mNumInputs, kMaxChannels);
    const uint32_t outs = std::min<uint32_t>(mNumOutputs, kMaxChannels);
    AudioBuffers& ab = s.audioBufs;
    const bool haveInputBus = data.numInputs > 0 && data.inputs && data.inputs[0].numChannels > 0;
    const bool haveOutputBus = data.numOutputs > 0 && data.outputs && data.outputs[0].numChannels > 0;
    const uint32_t hostInCh =
        haveInputBus ? static_cast<uint32_t>(std::clamp<int32>(data.inputs[0].numChannels, 0, static_cast<int32>(kMaxChannels))) : 0u;
    const uint32_t hostOutCh =
        haveOutputBus ? static_cast<uint32_t>(std::clamp<int32>(data.outputs[0].numChannels, 0, static_cast<int32>(kMaxChannels))) : 0u;

    // Copy only the channels the plug-in actually consumes (0..ins). Host
    // channels beyond ins are never read by the helper (it points them at its
    // silence buffers) and host channels beyond hostInCh are zero-filled, so
    // the previous per-block copies of unused channels are gone.
    if (useDouble) {
        const double* const* src =
            (haveInputBus && data.inputs[0].channelBuffers64) ? data.inputs[0].channelBuffers64 : nullptr;
        for (uint32_t ch = 0; ch < ins; ++ch) {
            double* dst = ab.inD[ch];
            const double* from = (src && ch < hostInCh) ? src[ch] : nullptr;
            if (from) std::memcpy(dst, from, sizeof(double) * n);
            else std::memset(dst, 0, sizeof(double) * n);
        }
    } else {
        const float* const* src =
            (haveInputBus && data.inputs[0].channelBuffers32) ? data.inputs[0].channelBuffers32 : nullptr;
        for (uint32_t ch = 0; ch < ins; ++ch) {
            float* dst = ab.inF[ch];
            const float* from = (src && ch < hostInCh) ? src[ch] : nullptr;
            if (from) std::memcpy(dst, from, sizeof(float) * n);
            else std::memset(dst, 0, sizeof(float) * n);
        }
    }

    uint32_t flags = 0;
    if (useDouble) flags |= kAudioDouble;
    if (data.inputs==nullptr || data.numInputs == 0) flags |= kAudioSilentInput;

    // ---- v1.2 hybrid spin-wait handshake ---------------------------------
    // 1) publish the block (seq_cst store of audioSeq)
    const uint64_t seq = beginAudioBlock(s, static_cast<uint32_t>(n), flags);
    ++mHelper.audioBlocks;
    // 2) wake the helper through the kernel ONLY if it is actually blocked on
    //    the audioReq event; a helper that is spinning sees audioSeq directly
    //    (Dekker-style ordering, no lost wakeup - see BridgeProtocol.h).
    if (hostMustSignalAudioReq(s)) {
        SetEvent(mHelper.audioReq);
        ++mHelper.audioReqEvents;
    } else {
        ++mHelper.audioReqDirect;
    }

    const ULONGLONG deadline = GetTickCount64() + mHelper.rtTimeoutMs;
    bool done = false;

    // 3) user-mode spin up to kAudioHostSpinMaxUs (120 us): when the helper
    //    answers inside this window the kernel wake-up is skipped entirely.
    {
        const uint64_t spinDeadline = hostQpcNow() + hostQpcTicksForUs(kAudioHostSpinMaxUs);
        uint32_t iters = 0;
        for (;;) {
            if (isAudioBlockDone(s, seq)) {
                done = true;
                break;
            }
            hostCpuPause();
            if ((++iters & 31u) == 0 && hostQpcNow() >= spinDeadline) break;
        }
        if (done) ++mHelper.audioSpinHits;
    }

    // 4) fallback: kernel event wait on audioAck until the RT timeout deadline
    //    (keeps CPU usage and hang protection as in v1.1).
    if (!done) {
        ++mHelper.audioWaitFallbacks;
        for (;;) {
            if (isAudioBlockDone(s, seq)) {
                done = true;
                break;
            }
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) break;
            const DWORD waitMs = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, mHelper.rtTimeoutMs));
            DWORD w = WaitForSingleObject(mHelper.audioAck, waitMs);
            if (w == WAIT_TIMEOUT) {
                if (isAudioBlockDone(s, seq)) done = true;
                break;
            }
        }
    }
    if (!done && isAudioBlockDone(s, seq)) done = true;
    if (!done) {
        recordAudioTimeout(s);
        mLastHelperTimeoutCount = load32(s.header.timeoutCount, std::memory_order_acquire);
        mFaulted = true;
        mHelper.lastError = "real-time processing timed out";
        return false;
    }
    const uint32_t status = completeAudioBlock(s, seq);
    if (status != kAudioOk) {
        mFaulted = true;
        mHelper.faulted.store(true, std::memory_order_release);
        if (status == kAudioCrashed) mHelper.crashed.store(true, std::memory_order_release);
        mHelper.lastError = (status == kAudioCrashed) ? "plug-in crashed during processing"
                                                        : "plug-in processing error";
        return false;
    }

    // Copy back only host output channels (0..hostOutCh); channels the plug-in
    // does not produce are zero-filled.
    if (haveOutputBus) {
        if (useDouble) {
            double* const* dstArr = data.outputs[0].channelBuffers64;
            for (uint32_t ch = 0; ch < hostOutCh; ++ch) {
                double* dst = dstArr ? dstArr[ch] : nullptr;
                if (!dst) continue;
                if (ch < outs) std::memcpy(dst, ab.outD[ch], sizeof(double) * n);
                else std::memset(dst, 0, sizeof(double) * n);
            }
        } else {
            float* const* dstArr = data.outputs[0].channelBuffers32;
            for (uint32_t ch = 0; ch < hostOutCh; ++ch) {
                float* dst = dstArr ? dstArr[ch] : nullptr;
                if (!dst) continue;
                if (ch < outs) std::memcpy(dst, ab.outF[ch], sizeof(float) * n);
                else std::memset(dst, 0, sizeof(float) * n);
            }
        }
    }

    // plugin -> host MIDI out
    MidiEventSlot slot{};
    while (midiRingPop(s.midiOut, slot)) {
        if (data.outputEvents) {
            VstMidiEvent me{};
            me.type = vst2::kVstMidiType;
            me.deltaFrames = slot.deltaFrames;
            me.flags = static_cast<vst2::VstInt32>(slot.flags);
            me.noteLength = slot.noteLength;
            me.noteOffset = slot.noteOffset;
            for (int b = 0; b < 4; ++b) me.midiData[b] = static_cast<char>((slot.data >> (b * 8)) & 0xFF);
            appendMidiOut(data.outputEvents, me);
        }
    }
    return true;
}

bool BridgeComponent::backendProcessInProcess(ProcessData& data, bool useDouble, int32 n) {
    AEffect* e = mEffect;
    if (!e) return false;

    const uint32_t outs = std::min<uint32_t>(mNumOutputs, kMaxChannels);
    const bool haveInputBus = data.numInputs > 0 && data.inputs && data.inputs[0].numChannels > 0;
    const bool haveOutputBus = data.numOutputs > 0 && data.outputs && data.outputs[0].numChannels > 0;

    float* inPtrsF[kMaxChannels]{};
    float* outPtrsF[kMaxChannels]{};
    double* inPtrsD[kMaxChannels]{};
    double* outPtrsD[kMaxChannels]{};
    // scratch buffers reused across calls (allocated lazily once)
    thread_local std::vector<float> zeroF;
    thread_local std::vector<double> zeroD;
    thread_local std::vector<float> sinkF;
    thread_local std::vector<double> sinkD;
    if (zeroF.size() < static_cast<std::size_t>(n)) zeroF.assign(kMaxBlockSize, 0.0f);
    if (zeroD.size() < static_cast<std::size_t>(n)) zeroD.assign(kMaxBlockSize, 0.0);
    if (sinkF.size() < static_cast<std::size_t>(n)) sinkF.assign(kMaxBlockSize, 0.0f);
    if (sinkD.size() < static_cast<std::size_t>(n)) sinkD.assign(kMaxBlockSize, 0.0);

    auto inBufF = [&](uint32_t ch) -> float* {
        if (haveInputBus && static_cast<int>(ch) < data.inputs[0].numChannels && data.inputs[0].channelBuffers32 &&
            data.inputs[0].channelBuffers32[ch])
            return data.inputs[0].channelBuffers32[ch];
        return zeroF.data();
    };
    auto outBufF = [&](uint32_t ch) -> float* {
        if (haveOutputBus && static_cast<int>(ch) < data.outputs[0].numChannels &&
            data.outputs[0].channelBuffers32 && data.outputs[0].channelBuffers32[ch])
            return data.outputs[0].channelBuffers32[ch];
        return sinkF.data();
    };
    auto inBufD = [&](uint32_t ch) -> double* {
        if (haveInputBus && static_cast<int>(ch) < data.inputs[0].numChannels && data.inputs[0].channelBuffers64 &&
            data.inputs[0].channelBuffers64[ch])
            return data.inputs[0].channelBuffers64[ch];
        return zeroD.data();
    };
    auto outBufD = [&](uint32_t ch) -> double* {
        if (haveOutputBus && static_cast<int>(ch) < data.outputs[0].numChannels &&
            data.outputs[0].channelBuffers64 && data.outputs[0].channelBuffers64[ch])
            return data.outputs[0].channelBuffers64[ch];
        return sinkD.data();
    };

    for (uint32_t ch = 0; ch < kMaxChannels; ++ch) {
        inPtrsF[ch] = inBufF(ch);
        outPtrsF[ch] = outBufF(ch);
        inPtrsD[ch] = inBufD(ch);
        outPtrsD[ch] = outBufD(ch);
    }
    // zero host output channels beyond the plug-in's output count
    if (haveOutputBus) {
        if (useDouble) {
            for (int ch = static_cast<int>(outs); ch < data.outputs[0].numChannels &&
                                                   ch < static_cast<int>(kMaxChannels);
                 ++ch) {
                if (data.outputs[0].channelBuffers64 && data.outputs[0].channelBuffers64[ch])
                    std::memset(data.outputs[0].channelBuffers64[ch], 0, sizeof(double) * n);
            }
        } else {
            for (int ch = static_cast<int>(outs); ch < data.outputs[0].numChannels &&
                                                   ch < static_cast<int>(kMaxChannels);
                 ++ch) {
                if (data.outputs[0].channelBuffers32 && data.outputs[0].channelBuffers32[ch])
                    std::memset(data.outputs[0].channelBuffers32[ch], 0, sizeof(float) * n);
            }
        }
    }

    mOutMidiCount.store(0, std::memory_order_relaxed);
    tlsSelf = this;
    DWORD pcode = 0;

    // MIDI input
    const std::size_t eventsNeed = offsetof(vst2::VstEvents, events) +
                                   sizeof(VstEvent*) * kMidiQueueCapacity;
    if (!mInMidi.empty() && mInEventsBuf.size() >= eventsNeed) {
        VstEvents* evs = reinterpret_cast<VstEvents*>(mInEventsBuf.data());
        evs->numEvents = static_cast<vst2::VstInt32>(mInMidi.size());
        evs->reserved = 0;
        VstEvent** ptrArr = reinterpret_cast<VstEvent**>(mInEventsBuf.data() +
                                                           offsetof(vst2::VstEvents, events));
        for (std::size_t i = 0; i < mInMidi.size(); ++i) ptrArr[i] = reinterpret_cast<VstEvent*>(&mInMidi[i]);
        sehDispatch(e, vst2::effProcessEvents, 0, 0, evs, 0.0f, pcode);
    }

    if (pcode == 0) {
        if (useDouble && e->processDoubleReplacing) {
            sehProcessD(e, inPtrsD, outPtrsD, n, pcode);
        } else if (e->processReplacing) {
            sehProcessF(e, inPtrsF, outPtrsF, n, pcode);
        } else if (e->process) {
            // Legacy accumulating process(): VST2 expects the output buffers to
            // start with the input signal (the plug-in adds its result to them).
            const uint32_t copyCh = std::min<uint32_t>(std::min<uint32_t>(mNumInputs, outs), kMaxChannels);
            for (uint32_t ch = 0; ch < copyCh; ++ch)
                std::memcpy(outBufF(ch), inBufF(ch), sizeof(float) * static_cast<std::size_t>(n));
            for (uint32_t ch = copyCh; ch < outs; ++ch) std::memset(outBufF(ch), 0, sizeof(float) * n);
            sehProcessLegacy(e, inPtrsF, outPtrsF, n, pcode);
        } else {
            for (uint32_t ch = 0; ch < outs; ++ch) std::memset(outBufF(ch), 0, sizeof(float) * n);
        }
    }

    // MIDI out collected by the callback
    const uint32_t outCount = mOutMidiCount.load(std::memory_order_relaxed);
    if (data.outputEvents && pcode == 0) {
        for (uint32_t i = 0; i < outCount && i < mOutMidi.size(); ++i) appendMidiOut(data.outputEvents, mOutMidi[i]);
    }
    tlsSelf = nullptr;
    if (pcode != 0) {
        mFaulted = true;
        JPB_LOG("wrapper", "in-process process crashed (SEH %s)", sehHex(pcode).c_str());
        return false;
    }
    return true;
}

bool BridgeComponent::backendProcess(ProcessData& data, bool useDouble, int32 n) {
    if (mMode == Mode::kHelper) return backendProcessHelper(data, useDouble, n);
    if (mMode == Mode::kInProcess) return backendProcessInProcess(data, useDouble, n);
    return false;
}

static void silenceVst3Outputs(ProcessData& data) {
    if (!data.outputs) return;
    for (int b = 0; b < data.numOutputs; ++b) {
        AudioBusBuffers& bus = data.outputs[b];
        if (data.symbolicSampleSize == kSample64) {
            if (!bus.channelBuffers64) continue;
            for (int ch = 0; ch < bus.numChannels; ++ch)
                if (bus.channelBuffers64[ch])
                    std::memset(bus.channelBuffers64[ch], 0, sizeof(double) * static_cast<std::size_t>(data.numSamples));
        } else {
            if (!bus.channelBuffers32) continue;
            for (int ch = 0; ch < bus.numChannels; ++ch)
                if (bus.channelBuffers32[ch])
                    std::memset(bus.channelBuffers32[ch], 0, sizeof(float) * static_cast<std::size_t>(data.numSamples));
        }
    }
}

// ---------------------------------------------------------------------------
//  Event list adapters used when an oversized host block is split into
//  <= kMaxBlockSize chunks.
// ---------------------------------------------------------------------------
namespace {
class InputEventSlice final : public IEventList {
public:
    InputEventSlice(IEventList* src, int32 start, int32 end) {
        if (!src) return;
        const int32 count = src->getEventCount();
        mEvents.reserve(static_cast<std::size_t>(std::max<int32>(0, count)));
        Event e{};
        for (int32 i = 0; i < count; ++i) {
            if (src->getEvent(i, e) != kResultOk) continue;
            if (e.sampleOffset >= start && e.sampleOffset < end) {
                e.sampleOffset -= start;
                mEvents.push_back(e);
            }
        }
    }
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override {
        if (obj) *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    int32 PLUGIN_API getEventCount() override { return static_cast<int32>(mEvents.size()); }
    tresult PLUGIN_API getEvent(int32 index, Event& e) override {
        if (index < 0 || index >= static_cast<int32>(mEvents.size())) return kInvalidArgument;
        e = mEvents[static_cast<std::size_t>(index)];
        return kResultOk;
    }
    tresult PLUGIN_API addEvent(Event& e) override {
        mEvents.push_back(e);
        return kResultOk;
    }

private:
    std::vector<Event> mEvents;
};

class OutputEventOffset final : public IEventList {
public:
    OutputEventOffset(IEventList* dst, int32 offset) : mDst(dst), mOffset(offset) {}
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override {
        if (obj) *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    int32 PLUGIN_API getEventCount() override { return mDst ? mDst->getEventCount() : 0; }
    tresult PLUGIN_API getEvent(int32 index, Event& e) override {
        return mDst ? mDst->getEvent(index, e) : kInvalidArgument;
    }
    tresult PLUGIN_API addEvent(Event& e) override {
        if (!mDst) return kResultFalse;
        Event copy = e;
        copy.sampleOffset += mOffset;
        return mDst->addEvent(copy);
    }

private:
    IEventList* mDst = nullptr;
    int32 mOffset = 0;
};
}  // namespace

tresult BridgeComponent::processChunk(ProcessData& data) {
    const int32 n = std::min<int32>(data.numSamples, static_cast<int32>(kMaxBlockSize));
    if (mFaulted || !mReady || n <= 0) {
        silenceVst3Outputs(data);
        return kResultOk;
    }
    const bool useDouble = (data.symbolicSampleSize == kSample64);
    if (useDouble && !mUseDouble) {
        silenceVst3Outputs(data);
        return kResultOk;
    }

    tlsSelf = (mMode == Mode::kInProcess) ? this : nullptr;
    drainDirtyParams();
    collectInputParamChanges(data.inputParameterChanges);
    fillTimeSnapshot(data.processContext);
    buildMidiFromEvents(data.inputEvents);

    const bool ok = backendProcess(data, useDouble, n);
    tlsSelf = nullptr;
    if (!mLoggedFirstProcess.exchange(true, std::memory_order_acq_rel)) {
        const int32 evCount = data.inputEvents ? data.inputEvents->getEventCount() : -1;
        int32 outCh = 0;
        if (data.outputs && data.numOutputs > 0) outCh = data.outputs[0].numChannels;
        JPB_LOG("wrapper",
                "process: first block n=%d in=%d out=%d hostOutCh=%d useDouble=%d events=%d ok=%d",
                static_cast<int>(n), static_cast<int>(data.numInputs),
                static_cast<int>(data.numOutputs), static_cast<int>(outCh), useDouble ? 1 : 0,
                static_cast<int>(evCount), ok ? 1 : 0);
    }
    if (!ok) {
        silenceVst3Outputs(data);
        if (mMode == Mode::kHelper && mHelper.shm) {
            // drop any queued MIDI/param leftovers
            midiRingClear(mHelper.shm->midiIn);
        }
    }
    return kResultOk;
}

tresult PLUGIN_API BridgeComponent::process(ProcessData& data) {
    if (data.numSamples <= 0) return kResultOk;
    if (mFaulted || !mReady) {
        silenceVst3Outputs(data);
        return kResultOk;
    }
    const bool useDouble = (data.symbolicSampleSize == kSample64);
    if (useDouble && !mUseDouble) {
        silenceVst3Outputs(data);
        return kResultOk;
    }
    if (data.numSamples <= static_cast<int32>(kMaxBlockSize)) return processChunk(data);

    // ---- oversized host block (> kMaxBlockSize): process in slices --------
    static constexpr int32 kMaxBuses = 8;
    static constexpr int32 kMaxBusCh = 16;
    const int32 total = data.numSamples;
    Sample32* in32[kMaxBuses][kMaxBusCh]{};
    Sample32* out32[kMaxBuses][kMaxBusCh]{};
    Sample64* in64[kMaxBuses][kMaxBusCh]{};
    Sample64* out64[kMaxBuses][kMaxBusCh]{};
    AudioBusBuffers inB[kMaxBuses]{};
    AudioBusBuffers outB[kMaxBuses]{};
    const int32 nin = std::clamp<int32>(data.numInputs, 0, kMaxBuses);
    const int32 nout = std::clamp<int32>(data.numOutputs, 0, kMaxBuses);

    for (int32 off = 0; off < total; off += static_cast<int32>(kMaxBlockSize)) {
        const int32 count = std::min<int32>(static_cast<int32>(kMaxBlockSize), total - off);
        ProcessData slice = data;
        slice.numSamples = count;
        if (data.inputs && nin > 0) {
            for (int32 b = 0; b < nin; ++b) {
                inB[b] = data.inputs[b];
                const int32 chs = std::clamp<int32>(data.inputs[b].numChannels, 0, kMaxBusCh);
                if (useDouble) {
                    for (int32 c = 0; c < chs; ++c)
                        in64[b][c] = (data.inputs[b].channelBuffers64 && data.inputs[b].channelBuffers64[c])
                                         ? data.inputs[b].channelBuffers64[c] + off
                                         : nullptr;
                    inB[b].channelBuffers64 = in64[b];
                } else {
                    for (int32 c = 0; c < chs; ++c)
                        in32[b][c] = (data.inputs[b].channelBuffers32 && data.inputs[b].channelBuffers32[c])
                                         ? data.inputs[b].channelBuffers32[c] + off
                                         : nullptr;
                    inB[b].channelBuffers32 = in32[b];
                }
            }
            slice.inputs = inB;
        }
        if (data.outputs && nout > 0) {
            for (int32 b = 0; b < nout; ++b) {
                outB[b] = data.outputs[b];
                const int32 chs = std::clamp<int32>(data.outputs[b].numChannels, 0, kMaxBusCh);
                if (useDouble) {
                    for (int32 c = 0; c < chs; ++c)
                        out64[b][c] = (data.outputs[b].channelBuffers64 && data.outputs[b].channelBuffers64[c])
                                          ? data.outputs[b].channelBuffers64[c] + off
                                          : nullptr;
                    outB[b].channelBuffers64 = out64[b];
                } else {
                    for (int32 c = 0; c < chs; ++c)
                        out32[b][c] = (data.outputs[b].channelBuffers32 && data.outputs[b].channelBuffers32[c])
                                          ? data.outputs[b].channelBuffers32[c] + off
                                          : nullptr;
                    outB[b].channelBuffers32 = out32[b];
                }
            }
            slice.outputs = outB;
        }

        InputEventSlice inEvents(data.inputEvents, off, off + count);
        OutputEventOffset outEvents(data.outputEvents, off);
        slice.inputEvents = data.inputEvents ? &inEvents : nullptr;
        slice.outputEvents = data.outputEvents ? &outEvents : nullptr;

        ProcessContext pc{};
        if (data.processContext) {
            pc = *data.processContext;
            pc.projectTimeSamples += off;
            slice.processContext = &pc;
        }
        processChunk(slice);
        if (mFaulted) {
            // silence the remaining tail of the host buffer
            if (data.outputs) {
                for (int32 b = 0; b < nout; ++b) {
                    const int32 chs = std::clamp<int32>(data.outputs[b].numChannels, 0, kMaxBusCh);
                    for (int32 c = 0; c < chs; ++c) {
                        if (useDouble && data.outputs[b].channelBuffers64 && data.outputs[b].channelBuffers64[c])
                            std::memset(data.outputs[b].channelBuffers64[c] + off, 0, sizeof(double) * (total - off));
                        else if (!useDouble && data.outputs[b].channelBuffers32 && data.outputs[b].channelBuffers32[c])
                            std::memset(data.outputs[b].channelBuffers32[c] + off, 0, sizeof(float) * (total - off));
                    }
                }
            }
            break;
        }
    }
    return kResultOk;
}

// ---------------------------------------------------------------------------
//  Factory / module entry
//
//  Hand-rolled IPluginFactory3 rather than the SDK's CPluginFactory:
//  CPluginFactory returns kResultFalse from getClassInfo()/getClassInfo2()
//  once a class was registered through the Unicode overload, which makes
//  hosts that probe those (Cubase's vst3scanner, older wrappers) skip the
//  class entirely. This implementation answers all three v1 / v2 / Unicode
//  queries with valid data.
// ---------------------------------------------------------------------------
namespace {
std::string toAsciiLossy(const std::string& utf8) {
    std::string out;
    out.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size();) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
        } else {
            out.push_back('?');
            ++i;
            while (i < utf8.size() && (static_cast<unsigned char>(utf8[i]) & 0xC0) == 0x80) ++i;
        }
    }
    return out;
}

std::string sanitizeSubCategories(const std::string& pipeSeparated) {
    // VST3 subCategories: ASCII tokens separated by '|'. Strip anything odd.
    std::string out;
    for (char ch : pipeSeparated) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '|' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out.push_back(ch);
    }
    if (out.empty()) out = "Fx";
    if (out.size() >= PClassInfoW::kSubCategoriesSize) out.resize(PClassInfoW::kSubCategoriesSize - 1);
    return out;
}

static IPluginFactory3* g_factory = nullptr;

class BridgePluginFactory final : public IPluginFactory3 {
public:
    explicit BridgePluginFactory(const ModuleConfig& m) : mModule(m) {
        const BridgeConfig& cfg = m.cfg;
        mName = cfg.name.empty() ? std::string("JasonPark Bridge") : cfg.name;
        mVendor = cfg.vendor.empty() ? std::string("JasonPark Audio") : cfg.vendor;
        mVersion = cfg.version.empty() ? std::string("1.0.0") : cfg.version;
        mSubCats = sanitizeSubCategories(cfg.category.empty() ? std::string("Fx") : cfg.category);

        std::memset(&mFactoryInfo, 0, sizeof(mFactoryInfo));
        const std::string vAscii = toAsciiLossy(mVendor);
        std::strncpy(mFactoryInfo.vendor, vAscii.c_str(), sizeof(mFactoryInfo.vendor) - 1);
        std::strncpy(mFactoryInfo.url, "https://github.com/realjasonpark-star",
                     sizeof(mFactoryInfo.url) - 1);
        mFactoryInfo.flags = PFactoryInfo::kUnicode;

        copyUtf8ToChar16(mName, mName16, PClassInfo::kNameSize);
        copyUtf8ToChar16(mVendor, mVendor16, PClassInfoW::kVendorSize);
        copyUtf8ToChar16(mVersion, mVersion16, PClassInfoW::kVersionSize);
        copyUtf8ToChar16(kVstVersionString, mSdk16, PClassInfoW::kVersionSize);
        mNameAscii = toAsciiLossy(mName);
        mVersionAscii = toAsciiLossy(mVersion);
    }

    ~BridgePluginFactory() {
        // Like the SDK's CPluginFactory: never leave the global pointing at a
        // deleted factory (a later GetPluginFactory() would call addRef() on
        // freed memory -> jump through a dangling vtable inside Cubase).
        if (g_factory == this) g_factory = nullptr;
    }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = static_cast<IPluginFactory*>(this);
            addRef();
            return kResultOk;
        }
        if (FUnknownPrivate::iidEqual(iid, IPluginFactory::iid)) {
            *obj = static_cast<IPluginFactory*>(this);
            addRef();
            return kResultOk;
        }
        if (FUnknownPrivate::iidEqual(iid, IPluginFactory2::iid)) {
            *obj = static_cast<IPluginFactory2*>(this);
            addRef();
            return kResultOk;
        }
        if (FUnknownPrivate::iidEqual(iid, IPluginFactory3::iid)) {
            *obj = static_cast<IPluginFactory3*>(this);
            addRef();
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++mRefCount; }
    uint32 PLUGIN_API release() override {
        const uint32 r = --mRefCount;
        if (r == 0) delete this;
        return r;
    }

    tresult PLUGIN_API getFactoryInfo(PFactoryInfo* info) override {
        if (!info) return kInvalidArgument;
        *info = mFactoryInfo;
        return kResultOk;
    }
    int32 PLUGIN_API countClasses() override { return 1; }

    tresult PLUGIN_API getClassInfo(int32 index, PClassInfo* info) override {
        if (!info || index != 0) return kInvalidArgument;
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, mModule.uid.b, 16);
        info->cardinality = PClassInfo::kManyInstances;
        std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
        std::strncpy(info->name, mNameAscii.c_str(), sizeof(info->name) - 1);
        return kResultOk;
    }

    tresult PLUGIN_API getClassInfo2(int32 index, PClassInfo2* info) override {
        if (!info || index != 0) return kInvalidArgument;
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, mModule.uid.b, 16);
        info->cardinality = PClassInfo::kManyInstances;
        std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
        std::strncpy(info->name, mNameAscii.c_str(), sizeof(info->name) - 1);
        info->classFlags = 0;  // single-component (non-distributable)
        std::strncpy(info->subCategories, mSubCats.c_str(), sizeof(info->subCategories) - 1);
        std::strncpy(info->vendor, mFactoryInfo.vendor, sizeof(info->vendor) - 1);
        std::strncpy(info->version, mVersionAscii.c_str(), sizeof(info->version) - 1);
        std::strncpy(info->sdkVersion, kVstVersionString, sizeof(info->sdkVersion) - 1);
        return kResultOk;
    }

    tresult PLUGIN_API getClassInfoUnicode(int32 index, PClassInfoW* info) override {
        if (!info || index != 0) return kInvalidArgument;
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, mModule.uid.b, 16);
        info->cardinality = PClassInfo::kManyInstances;
        std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
        for (int i = 0; i < PClassInfo::kNameSize; ++i) info->name[i] = mName16[i];
        info->classFlags = 0;
        std::strncpy(info->subCategories, mSubCats.c_str(), sizeof(info->subCategories) - 1);
        for (int i = 0; i < PClassInfoW::kVendorSize; ++i) info->vendor[i] = mVendor16[i];
        for (int i = 0; i < PClassInfoW::kVersionSize; ++i) {
            info->version[i] = mVersion16[i];
            info->sdkVersion[i] = mSdk16[i];
        }
        return kResultOk;
    }

    tresult PLUGIN_API createInstance(FIDString cid, FIDString _iid, void** obj) override {
        if (!cid || !_iid || !obj) return kInvalidArgument;
        if (std::memcmp(mModule.uid.b, cid, 16) != 0) {
            *obj = nullptr;
            return kNoInterface;
        }
        FUnknown* inst = BridgeComponent::createInstance(nullptr);
        if (!inst) {
            *obj = nullptr;
            return kResultFalse;
        }
        const tresult r = inst->queryInterface(_iid, obj);
        inst->release();
        return r;
    }

    tresult PLUGIN_API setHostContext(FUnknown*) override { return kNotImplemented; }

private:
    std::atomic<uint32> mRefCount{1};
    const ModuleConfig& mModule;
    PFactoryInfo mFactoryInfo{};
    std::string mName, mVendor, mVersion, mSubCats, mNameAscii, mVersionAscii;
    char16 mName16[PClassInfo::kNameSize]{};
    char16 mVendor16[PClassInfoW::kVendorSize]{};
    char16 mVersion16[PClassInfoW::kVersionSize]{};
    char16 mSdk16[PClassInfoW::kVersionSize]{};
};
}  // namespace

extern "C" SMTG_EXPORT_SYMBOL IPluginFactory* PLUGIN_API GetPluginFactory() {
    if (g_factory) {
        IPluginFactory3* existing = g_factory;
        existing->addRef();
        return existing;
    }
    ensureModuleConfig();
    const ModuleConfig& m = g_module;

    IPluginFactory3* created = new BridgePluginFactory(m);
    g_factory = created;
    JPB_LOG("factory", "GetPluginFactory -> name=\"%s\" vendor=\"%s\" uid=%s subCats=\"%s\" config=%s",
            m.cfg.name.c_str(), m.cfg.vendor.c_str(), fuidToHex(m.uid).c_str(),
            m.cfg.category.c_str(), m.configSource);
    return created;
}

}  // namespace jpb::wrapper

extern "C" {
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory();
SMTG_EXPORT_SYMBOL bool InitDll();
SMTG_EXPORT_SYMBOL bool ExitDll();

SMTG_EXPORT_SYMBOL bool InitDll() { return true; }
SMTG_EXPORT_SYMBOL bool ExitDll() { return true; }
}
