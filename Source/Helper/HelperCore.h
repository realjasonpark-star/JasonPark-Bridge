// ============================================================================
//  JasonPark Bridge - HelperCore.h
//  Windows helper process implementation (compiled for Win32 x86 as
//  JasonParkBridgeHelper32.exe and for Win64 as JasonParkBridgeProbe64.exe).
//
//  Modes
//    --probe --dll <path> [--timeout ms]
//        Loads a VST2 DLL in this isolated process, reads metadata safely and
//        prints a single-line JSON object to stdout.
//    --shm <name> --req <ev> --ack <ev> --dll <path> --parent-pid <pid>
//        Bridges one VST2 plug-in for the 64-bit VST3 wrapper over the
//        BridgeProtocol.h shared memory + Win32 events.
//
//  Threads
//    control : dispatcher RPCs (engine of the main thread), parent watchdog
//    audio   : RT audio processing (lock-free, zero allocation in the loop)
//    gui     : effEditOpen / effEditIdle / effEditClose + message pump
// ============================================================================
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#  include <immintrin.h>
#  ifndef JPB_HELPER_X86_PAUSE
#    define JPB_HELPER_X86_PAUSE 1
#  endif
#endif

#include "BridgeConfig.h"
#include "BridgeLog.h"
#include "BridgeProtocol.h"
#include "Fuid.h"
#include "JsonUtil.h"
#include "ModuleInfo.h"
#include "SehGuard.h"
#include "Vst2Abi.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace jpb::helper {

using namespace jpb::vst2;

#if defined(JPB_HELPER_X64)
#define JPB_HTAG "helper64"
#else
#define JPB_HTAG "helper32"
#endif
#define JPB_HLOG(...) ::jpb::logbridge::write(JPB_HTAG, __VA_ARGS__)
#define JPB_HLOGW(...) ::jpb::logbridge::writeW(JPB_HTAG, __VA_ARGS__)

// ---------------------------------------------------------------------------
//  String conversion helpers
// ---------------------------------------------------------------------------
inline std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0,
                                nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

inline std::string wideToAnsi(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0,
                                nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

inline std::string ansiToUtf8(const char* s) {
    if (!s || !*s) return {};
    int wn = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (wn <= 0) return std::string(s);
    std::wstring w(static_cast<std::size_t>(wn), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), wn);
    if (!w.empty() && w.back() == L'\0') w.pop_back();
    std::string u = wideToUtf8(w);
    return u.empty() ? std::string(s) : u;
}

inline std::string fileStemUtf8(const std::wstring& path) {
    std::size_t slash = path.find_last_of(L"\\/");
    std::wstring name = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    std::size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.erase(dot);
    return wideToUtf8(name);
}

inline std::wstring directoryOf(const std::wstring& path) {
    std::size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? std::wstring(L".") : path.substr(0, slash);
}

inline float clamp01(float v) {
    if (std::isnan(v)) return 0.0f;
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

inline void copyCstr(char* dst, std::size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    std::size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    }
    dst[i] = 0;
}

// ---------------------------------------------------------------------------
//  Helper context (one plug-in instance per helper process)
// ---------------------------------------------------------------------------
struct HelperContext {
    SharedState* shm = nullptr;
    HANDLE shmMapping = nullptr;
    HANDLE chunkMapping = nullptr;
    uint8_t* chunk = nullptr;

    HANDLE reqEvent = nullptr;
    HANDLE ackEvent = nullptr;
    HANDLE audioReqEvent = nullptr;
    HANDLE audioAckEvent = nullptr;
    HANDLE guiReqEvent = nullptr;
    HANDLE parentProcess = nullptr;
    HANDLE stopEvent = nullptr;
    HANDLE guiWakeEvent = nullptr;
    HANDLE guiDoneEvent = nullptr;
    HANDLE audioStopEvent = nullptr;

    HANDLE audioThread = nullptr;
    HANDLE guiThread = nullptr;
    HANDLE controlThread = nullptr;  // unused (control runs on main thread)

    HMODULE pluginModule = nullptr;
    AEffect* effect = nullptr;
    VstPluginMainProc entry = nullptr;

    std::wstring dllPath;
    std::string dllDirAnsi;

    std::atomic<int> guiCommand{0};  // 0 none, 1 open, 2 close, 3 idle, 4 quit, 5 resize, 6 show, 7 hide
    HWND guiParentHwnd = nullptr;
    HWND guiContainer = nullptr;     // helper-owned editor host window (GUI thread only)
    HWND guiHostHwnd = nullptr;      // host HWND the container is embedded in
    bool guiDetached = false;        // v1.3: container is a helper-owned top-level floating window
    uint64_t lastGuiResizeSeq = 0;   // GUI thread: last applied audioMasterSizeWindow seq (detached)
    std::string pluginName;          // display name (floating window title)
    int32_t guiResizeW = 0;          // kGuiCmdResize request (set before signalling)
    int32_t guiResizeH = 0;
    uint64_t guiMsgCount = 0;        // diagnostics (GUI thread only)
    uint64_t guiPaintCount = 0;
    uint64_t guiEraseCount = 0;
    uint64_t guiShowCount = 0;
    uint64_t guiSizeCount = 0;
    bool guiLoggedFirstPaint = false;
    bool guiLoggedStats = false;
    ULONGLONG guiOpenTick = 0;
    std::atomic<uint32_t> guiResult{0};
    std::atomic<int32_t> guiRectTop{0};
    std::atomic<int32_t> guiRectLeft{0};
    std::atomic<int32_t> guiRectBottom{0};
    std::atomic<int32_t> guiRectRight{0};
    std::atomic<bool> editorOpen{false};
    std::atomic<bool> pluginDead{false};
    std::atomic<bool> shutdown{false};
    std::atomic<bool> audioActive{false};  // effStartProcess in effect (mains on)

    uint64_t lastCallSeq = 0;
    uint32_t numParams = 0;
    bool canDouble = false;
    bool canReplacing = false;
    bool useDouble = false;
    bool hasEditor = false;
    bool isSynth = false;
    bool probeMode = false;
    std::string lastError;
};

static HelperContext* g_ctx = nullptr;

constexpr int kGuiCmdOpen = 1;
constexpr int kGuiCmdClose = 2;
constexpr int kGuiCmdIdle = 3;
constexpr int kGuiCmdQuit = 4;
constexpr int kGuiCmdResize = 5;
constexpr int kGuiCmdShow = 6;   // v1.3 detached: show + foreground the floating window
constexpr int kGuiCmdHide = 7;   // v1.3 detached: hide the floating window (editor stays open)

// ---------------------------------------------------------------------------
//  audioMaster callback (helper side)
// ---------------------------------------------------------------------------
inline bool canDoSupported(const char* what) {
    if (!what) return false;
    static const char* kYes[] = {
        "sendVstEvents", "sendVstMidiEvent", "sendVstTimeInfo", "receiveVstEvents",
        "receiveVstMidiEvent", "supplyIdle", "sizeWindow", "startStopProcess"
    };
    for (const char* s : kYes)
        if (std::strcmp(what, s) == 0) return true;
    return false;
}

inline void refreshParamSnapshot(HelperContext& ctx) {
    if (!ctx.effect || !ctx.shm) return;
    uint32_t n = ctx.numParams;
    for (uint32_t i = 0; i < n; ++i) {
        float v = clamp01(ctx.effect->getParameter(ctx.effect, static_cast<VstInt32>(i)));
        ctx.shm->params.values[i] = v;
    }
    fetchAdd64(ctx.shm->params.version, 1, std::memory_order_acq_rel);
}

inline VstIntPtr JPB_VST_CALLBACK audioMasterProc(AEffect* effect, VstInt32 opcode, VstInt32 index,
                                                  VstIntPtr value, void* ptr, float opt) {
    HelperContext* ctx = g_ctx;
    if (!ctx || !ctx->shm) return 0;
    SharedState& s = *ctx->shm;

    switch (opcode) {
        case audioMasterAutomate: {
            if (index >= 0 && static_cast<uint32_t>(index) < kMaxParams) {
                s.params.values[index] = clamp01(opt);
                fetchAdd64(s.params.version, 1, std::memory_order_acq_rel);
                ParamChangeSlot p{};
                p.index = index;
                p.value = clamp01(opt);
                p.flags = 0;
                p.sampleOffset = 0;
                paramRingPush(s.paramOut, p);
                fetchOr32(s.header.status, kStParamUpdated, std::memory_order_acq_rel);
            }
            return 0;
        }
        case audioMasterVersion:
            return 2400;
        case audioMasterCurrentId:
            return effect ? static_cast<VstIntPtr>(effect->uniqueID) : 0;
        case audioMasterIdle:
            return 0;
        case audioMasterWantMidi:
            return 1;
        case audioMasterGetNumAutomatableParameters:
            return static_cast<VstIntPtr>(ctx->numParams);
        case audioMasterGetParameterQuantization:
            return 1;
        case audioMasterWillReplaceOrAccumulate:
            return 1;
        case audioMasterGetTime: {
            // VST2: `value` is a bitmask of requested fields. Also note that
            // TimeInfoSnapshot starts with the exact VstTimeInfo layout but is
            // not guaranteed to be 8-byte aligned for a direct double access;
            // copy it into a thread-local buffer first.
            const VstInt32 mask = static_cast<VstInt32>(value);
            const VstTimeInfo* src = reinterpret_cast<const VstTimeInfo*>(&s.time);
            thread_local VstTimeInfo ti{};
            ti = *src;
            const VstInt32 valid = ti.flags;
            if ((mask & kVstTempoValid) == 0 || (valid & kVstTempoValid) == 0) ti.tempo = 0.0;
            if ((mask & kVstPpqPosValid) == 0 || (valid & kVstPpqPosValid) == 0) ti.ppqPos = 0.0;
            if ((mask & kVstBarsValid) == 0 || (valid & kVstBarsValid) == 0) ti.barStartPos = 0.0;
            if ((mask & kVstCyclePosValid) == 0 || (valid & kVstCyclePosValid) == 0) {
                ti.cycleStartPos = 0.0;
                ti.cycleEndPos = 0.0;
            }
            if ((mask & kVstTimeSigValid) == 0 || (valid & kVstTimeSigValid) == 0) {
                ti.timeSigNumerator = 0;
                ti.timeSigDenominator = 0;
            }
            if ((mask & kVstNanosValid) == 0 || (valid & kVstNanosValid) == 0) ti.nanoSeconds = 0.0;
            if ((mask & kVstSmpteValid) == 0 || (valid & kVstSmpteValid) == 0) {
                ti.smpteOffset = 0;
                ti.smpteFrameRate = 0;
            }
            if ((mask & kVstClockValid) == 0 || (valid & kVstClockValid) == 0) ti.samplesToNextClock = 0;
            ti.flags = valid & (mask | kVstTransportChanged | kVstTransportPlaying |
                                kVstTransportRecording);
            return reinterpret_cast<VstIntPtr>(&ti);
        }
        case audioMasterGetInputSpeakerArrangement:
        case audioMasterGetOutputSpeakerArrangement: {
            if (!ptr) return 0;
            struct MinimalSpeakerArrangement {
                VstInt32 type;
                VstInt32 numChannels;
                uint8_t speakers[8 * 24];
            };
            MinimalSpeakerArrangement* arr = static_cast<MinimalSpeakerArrangement*>(ptr);
            const uint32_t ch = (opcode == audioMasterGetInputSpeakerArrangement)
                                    ? load32(s.header.numInputs)
                                    : load32(s.header.numOutputs);
            arr->type = 0;
            arr->numChannels = static_cast<VstInt32>(std::min<uint32_t>(ch, 8));
            std::memset(arr->speakers, 0, sizeof(arr->speakers));
            return 1;
        }
        case audioMasterProcessEvents: {
            if (!ptr) return 0;
            VstEvents* events = reinterpret_cast<VstEvents*>(ptr);
            for (VstInt32 i = 0; i < events->numEvents; ++i) {
                VstEvent* ev = events->events[i];
                if (!ev) continue;
                if (ev->type == kVstMidiType) {
                    VstMidiEvent* me = reinterpret_cast<VstMidiEvent*>(ev);
                    MidiEventSlot slot{};
                    slot.deltaFrames = me->deltaFrames;
                    slot.type = static_cast<uint32_t>(kVstMidiType);
                    slot.flags = static_cast<uint32_t>(me->flags);
                    slot.noteLength = me->noteLength;
                    slot.noteOffset = me->noteOffset;
                    uint32_t data = 0;
                    for (int b = 0; b < 4; ++b)
                        data |= static_cast<uint32_t>(static_cast<uint8_t>(me->midiData[b])) << (b * 8);
                    slot.data = data;
                    slot.detuneVelocity =
                        static_cast<uint32_t>(static_cast<uint8_t>(me->detune)) |
                        (static_cast<uint32_t>(static_cast<uint8_t>(me->noteOffVelocity)) << 8);
                    slot.id = 0;
                    midiRingPush(s.midiOut, slot);
                }
            }
            return 1;
        }
        case audioMasterIOChanged: {
            if (effect) {
                s.header.numInputs = static_cast<uint32_t>(std::max(0, effect->numInputs));
                s.header.numOutputs = static_cast<uint32_t>(std::max(0, effect->numOutputs));
                s.header.initialDelay = static_cast<uint32_t>(std::max(0, effect->initialDelay));
            }
            fetchOr32(s.header.status, kStIoChanged, std::memory_order_acq_rel);
            return 1;
        }
        case audioMasterSizeWindow: {
            const int32_t w = index > 0 ? index : 1;
            const int32_t h = static_cast<int32_t>(value) > 0 ? static_cast<int32_t>(value) : 1;
            s.gui.width = w;
            s.gui.height = h;
            s.gui.right = s.gui.left + w;
            s.gui.bottom = s.gui.top + h;
            fetchOr32(s.gui.flags, kGuiRectValid, std::memory_order_acq_rel);
            uint64_t seq = load64(s.gui.resizeSeq, std::memory_order_relaxed) + 1;
            store64(s.gui.resizeSeq, seq, std::memory_order_release);
            if (ctx->guiReqEvent) SetEvent(ctx->guiReqEvent);
            return 1;
        }
        case audioMasterGetSampleRate:
            return static_cast<VstIntPtr>(load32(s.header.sampleRate));
        case audioMasterGetBlockSize:
            return static_cast<VstIntPtr>(load32(s.header.blockSize));
        case audioMasterGetInputLatency:
        case audioMasterGetOutputLatency:
            return 0;
        case audioMasterGetCurrentProcessLevel:
            return kVstProcessLevelRealtime;
        case audioMasterGetAutomationState:
            return 1;  // kVstAutomationOff? 0=off,1=read,2=write,3=readwrite -> reading
        case audioMasterGetVendorString:
            if (ptr) copyCstr(static_cast<char*>(ptr), 64, "JasonPark Bridge");
            return 1;
        case audioMasterGetProductString:
            if (ptr) copyCstr(static_cast<char*>(ptr), 64, "JasonPark Bridge Helper");
            return 1;
        case audioMasterGetVendorVersion:
            return 1000;
        case audioMasterVendorSpecific:
            return 0;
        case audioMasterCanDo:
            return canDoSupported(static_cast<const char*>(ptr)) ? 1 : 0;
        case audioMasterGetLanguage:
            return kVstLangEnglish;
        case audioMasterGetDirectory:
            return reinterpret_cast<VstIntPtr>(ctx->dllDirAnsi.c_str());
        case audioMasterUpdateDisplay: {
            s.params.editState = 3;
            s.params.editIndex = 0;
            fetchAdd64(s.params.editSeq, 1, std::memory_order_acq_rel);
            refreshParamSnapshot(*ctx);
            fetchOr32(s.header.status, kStParamUpdated, std::memory_order_acq_rel);
            return 0;
        }
        case audioMasterBeginEdit:
            s.params.editIndex = static_cast<uint32_t>(index);
            s.params.editState = 1;
            fetchAdd64(s.params.editSeq, 1, std::memory_order_acq_rel);
            return 0;
        case audioMasterEndEdit:
            s.params.editIndex = static_cast<uint32_t>(index);
            s.params.editState = 2;
            fetchAdd64(s.params.editSeq, 1, std::memory_order_acq_rel);
            return 0;
        case audioMasterPinConnected:
            return 0;
        case audioMasterNeedIdle:
            return 1;
        case audioMasterSetTime:
        case audioMasterTempoAt:
        case audioMasterSetOutputSampleRate:
        case audioMasterSetIcon:
        case audioMasterGetPreviousPlug:
        case audioMasterGetNextPlug:
            return 0;
        default: {
            static std::atomic<uint64_t> logged{0};
            const uint64_t bit = (opcode >= 0 && opcode < 64) ? (1ULL << opcode) : 0ULL;
            if (bit == 0 || (logged.fetch_or(bit, std::memory_order_acq_rel) & bit) == 0) {
                JPB_HLOG("unsupported audioMaster opcode=%d index=%d", static_cast<int>(opcode),
                         static_cast<int>(index));
            }
            return 0;
        }
    }
}

// ---------------------------------------------------------------------------
//  Plugin load / metadata
// ---------------------------------------------------------------------------
inline std::string formatSeh(DWORD code) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "SEH 0x%08lX", static_cast<unsigned long>(code));
    return std::string(buf);
}

inline bool pluginDispatchString(AEffect* eff, VstInt32 opcode, int index, char* buf,
                                 std::size_t cap, DWORD& crashCode) {
    buf[0] = 0;
    crashCode = 0;
    JPB_SEH_TRY {
        eff->dispatcher(eff, opcode, index, 0, buf, 0.0f);
    }
    JPB_SEH_EXCEPT(crashCode) {
    }
    buf[cap - 1] = 0;
    return crashCode == 0;
}

// ---- SEH-isolated plug-in call helpers ------------------------------------
// MSVC forbids __try in functions that need C++ object unwinding (C2712), so
// every guarded third-party call lives in a tiny POD-only helper.
inline HMODULE sehLoadLibraryW(const wchar_t* path, DWORD& code) {
    code = 0;
    HMODULE m = nullptr;
    JPB_SEH_TRY {
        m = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    JPB_SEH_EXCEPT(code) { m = nullptr; }
    return m;
}

inline AEffect* sehCallEntry(VstPluginMainProc proc, audioMasterCallback cb, DWORD& code) {
    code = 0;
    AEffect* e = nullptr;
    JPB_SEH_TRY {
        e = proc(cb);
    }
    JPB_SEH_EXCEPT(code) { e = nullptr; }
    return e;
}

inline bool sehDispatchVoid(AEffect* e, VstInt32 op, VstInt32 idx, VstIntPtr val, void* ptr,
                            float opt, DWORD& code) {
    code = 0;
    JPB_SEH_TRY {
        e->dispatcher(e, op, idx, val, ptr, opt);
    }
    JPB_SEH_EXCEPT(code) { code = code ? code : 1; }
    return code == 0;
}

inline VstIntPtr sehDispatchRet(AEffect* e, VstInt32 op, VstInt32 idx, VstIntPtr val, void* ptr,
                                float opt, DWORD& code) {
    code = 0;
    VstIntPtr r = 0;
    JPB_SEH_TRY {
        r = e->dispatcher(e, op, idx, val, ptr, opt);
    }
    JPB_SEH_EXCEPT(code) { r = 0; }
    return r;
}

inline float sehGetParam(AEffect* e, VstInt32 idx, DWORD& code) {
    code = 0;
    float v = 0.0f;
    JPB_SEH_TRY {
        v = e->getParameter(e, idx);
    }
    JPB_SEH_EXCEPT(code) { v = 0.0f; }
    return v;
}

inline void sehSetParam(AEffect* e, VstInt32 idx, float v, DWORD& code) {
    code = 0;
    JPB_SEH_TRY {
        e->setParameter(e, idx, v);
    }
    JPB_SEH_EXCEPT(code) { code = code ? code : 1; }
}

// Loads the DLL and initialises the plug-in. On failure fills err and crash.
inline bool loadPlugin(HelperContext& ctx, std::string& err, bool& crash) {
    crash = false;
    DWORD code = 0;
    std::wstring dir = directoryOf(ctx.dllPath);
    ctx.dllDirAnsi = wideToAnsi(dir);
    SetDllDirectoryW(dir.c_str());
    JPB_HLOGW(L"loadPlugin dll=%ls", ctx.dllPath.c_str());

    HMODULE mod = sehLoadLibraryW(ctx.dllPath.c_str(), code);
    if (code != 0) {
        crash = true;
        err = formatSeh(code);
        JPB_HLOG("LoadLibrary crashed: %s", err.c_str());
        return false;
    }
    if (!mod) {
        const DWORD gle = GetLastError();
        err = "LoadLibrary failed (error " + std::to_string(gle) + ")";
        JPB_HLOG("LoadLibrary failed err=%lu", static_cast<unsigned long>(gle));
        return false;
    }
    ctx.pluginModule = mod;

    FARPROC procRaw = GetProcAddress(mod, "VSTPluginMain");
    if (!procRaw) procRaw = GetProcAddress(mod, "main");
    if (!procRaw) {
        err = "VSTPluginMain / main export not found";
        JPB_HLOG("%s", err.c_str());
        return false;
    }
    VstPluginMainProc proc = nullptr;
    static_assert(sizeof(proc) == sizeof(procRaw), "function pointer size");
    std::memcpy(&proc, &procRaw, sizeof(proc));
    ctx.entry = proc;

    AEffect* eff = sehCallEntry(proc, audioMasterProc, code);
    if (code != 0) {
        crash = true;
        err = formatSeh(code);
        JPB_HLOG("VSTPluginMain crashed: %s", err.c_str());
        return false;
    }
    if (!eff || eff->magic != kEffectMagic) {
        err = "VSTPluginMain returned an invalid AEffect";
        JPB_HLOG("%s", err.c_str());
        return false;
    }
    if (!eff->dispatcher) {
        err = "AEffect::dispatcher is null";
        JPB_HLOG("%s", err.c_str());
        return false;
    }
    ctx.effect = eff;
    AEffect* e = eff;

    // effOpen
    if (!sehDispatchVoid(e, effOpen, 0, 0, nullptr, 0.0f, code)) {
        crash = true;
        err = formatSeh(code);
        return false;
    }
    if (e->dispatcher) {
        // Some plug-ins allocate their AEffect during effOpen; re-read.
        ctx.effect = e;
    }

    SharedState& s = *ctx.shm;
    const uint32_t reqSampleRate = load32(s.header.sampleRate) ? load32(s.header.sampleRate) : 48000u;
    const uint32_t reqBlockSize = load32(s.header.maxBlockSize) ? load32(s.header.maxBlockSize) : 1024u;
    const bool wantDouble = load32(s.header.useDouble) != 0;

    ctx.canReplacing = (e->processReplacing != nullptr);
    ctx.canDouble = (e->processDoubleReplacing != nullptr) &&
                    ((e->flags & effFlagsCanDoubleReplacing) != 0);
    ctx.hasEditor = (e->flags & effFlagsHasEditor) != 0;
    ctx.isSynth = (e->flags & effFlagsIsSynth) != 0;
    ctx.useDouble = wantDouble && ctx.canDouble;

    uint32_t np = e->numParams > 0 ? static_cast<uint32_t>(e->numParams) : 0u;
    if (np > kMaxParams) np = kMaxParams;
    ctx.numParams = np;

    char nameBuf[64]{};
    char vendorBuf[96]{};
    char productBuf[96]{};
    if (!pluginDispatchString(e, effGetEffectName, 0, nameBuf, sizeof(nameBuf), code)) {
        crash = true;
    }
    if (!crash && !pluginDispatchString(e, effGetVendorString, 0, vendorBuf, sizeof(vendorBuf), code))
        crash = true;
    if (!crash && !pluginDispatchString(e, effGetProductString, 0, productBuf, sizeof(productBuf), code))
        crash = true;

    int64_t vendorVersion = 0, category = 0, tailSize = 0, vstVersion = 0;
    vendorVersion = sehDispatchRet(e, effGetVendorVersion, 0, 0, nullptr, 0.0f, code);
    if (code == 0) category = sehDispatchRet(e, effGetPlugCategory, 0, 0, nullptr, 0.0f, code);
    if (category == kPlugCategSynth) ctx.isSynth = true;
    if (code == 0) tailSize = sehDispatchRet(e, effGetTailSize, 0, 0, nullptr, 0.0f, code);
    if (code == 0) vstVersion = sehDispatchRet(e, effGetVstVersion, 0, 0, nullptr, 0.0f, code);
    if (code == 0)
        sehDispatchVoid(e, effSetSampleRate, 0, 0, nullptr, static_cast<float>(reqSampleRate), code);
    if (code == 0)
        sehDispatchVoid(e, effSetBlockSize, 0, static_cast<VstIntPtr>(reqBlockSize), nullptr, 0.0f, code);
    if (code == 0 && ctx.useDouble) {
        sehDispatchVoid(e, effSetProcessPrecision, 0, 1, nullptr, 0.0f, code);
    }
    if (code == 0) sehDispatchVoid(e, effMainsChanged, 0, 0, nullptr, 0.0f, code);
    if (code != 0) {
        crash = true;
        err = formatSeh(code);
        return false;
    }

    // Parameter snapshot
    s.params.count = np;
    for (uint32_t i = 0; i < np; ++i) {
        float v = sehGetParam(e, static_cast<VstInt32>(i), code);
        if (code != 0) {
            crash = true;
            err = formatSeh(code);
            return false;
        }
        s.params.values[i] = clamp01(v);
    }
    store64(s.params.version, 1, std::memory_order_release);

    // Header metadata
    s.header.helperPid = static_cast<uint32_t>(GetCurrentProcessId());
    s.header.sampleRate = reqSampleRate;
    s.header.maxBlockSize = reqBlockSize;
    s.header.blockSize = reqBlockSize;
    s.header.numInputs = static_cast<uint32_t>(std::max(0, e->numInputs));
    s.header.numOutputs = static_cast<uint32_t>(std::max(0, e->numOutputs));
    s.header.useDouble = ctx.useDouble ? 1u : 0u;
    s.header.numParams = np;
    s.header.numPrograms = static_cast<uint32_t>(std::max(0, e->numPrograms));
    s.header.plugCategory = static_cast<uint32_t>(category);
    s.header.uniqueID = e->uniqueID;
    s.header.vendorVersion = static_cast<int32_t>(vendorVersion);
    s.header.pluginFlags = static_cast<uint32_t>(e->flags);
    s.header.initialDelay = static_cast<uint32_t>(std::max(0, e->initialDelay));
    s.header.tailSize = static_cast<uint32_t>(tailSize > 0 ? tailSize : 0);
    s.header.hostVersion = 2400;
    s.header.protocolFlags = kPfHelper64;
#if !defined(JPB_HELPER_X64)
    s.header.protocolFlags = 0;
#endif
    (void)vstVersion;

    uint32_t status = kStReady | kStLoaded;
    if (ctx.useDouble) status |= kStDoublePref;
    if (ctx.canDouble) status |= kStCanDouble;
    if (ctx.canReplacing || e->process != nullptr) status |= kStCanReplacing;
    if (ctx.hasEditor) status |= kStHasEditor;
    if (ctx.isSynth || category == kPlugCategSynth) status |= kStIsSynth;
    if ((e->flags & effFlagsProgramChunks) != 0) status |= kStProgramChunks;
    store32(s.header.status, status, std::memory_order_release);

    // Keep name/vendor in call.text as fallback informational payload
    ctx.pluginName = ansiToUtf8(nameBuf);
    (void)vendorBuf;
    (void)productBuf;

    return true;
}

// ---------------------------------------------------------------------------
//  Audio thread
// ---------------------------------------------------------------------------
inline void markThreadCrash(HelperContext& ctx, DWORD code) {
    if (!ctx.shm) return;
    ctx.pluginDead.store(true, std::memory_order_release);
    ctx.shm->header.pluginCrashed = 1;
    fetchOr32(ctx.shm->header.status, kStCrashed | kStError, std::memory_order_acq_rel);
    ctx.shm->audio.reserved = static_cast<uint64_t>(code);
}

struct AudioScratch {
    VstMidiEvent* midiEvents = nullptr;
    VstEvent** midiPtrs = nullptr;
    uint8_t* vstEventsBuf = nullptr;
    float** inF = nullptr;
    float** outF = nullptr;
    double** inD = nullptr;
    double** outD = nullptr;
    float* zeroInF[kMaxChannels]{};    // silence buffers for unused inputs
    double* zeroInD[kMaxChannels]{};
    float* zeroOutF[kMaxChannels]{};
    double* zeroOutD[kMaxChannels]{};
};

inline bool allocAudioScratch(AudioScratch& sc) {
    sc.midiEvents = static_cast<VstMidiEvent*>(
        VirtualAlloc(nullptr, sizeof(VstMidiEvent) * kMidiQueueCapacity, MEM_COMMIT | MEM_RESERVE,
                     PAGE_READWRITE));
    sc.midiPtrs = static_cast<VstEvent**>(
        VirtualAlloc(nullptr, sizeof(VstEvent*) * kMidiQueueCapacity, MEM_COMMIT | MEM_RESERVE,
                     PAGE_READWRITE));
    // VstEvents header: numEvents + ptr-sized reserved + variable event pointer array
    const std::size_t hdr = sizeof(VstInt32) + sizeof(VstIntPtr) + 16;
    sc.vstEventsBuf = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, hdr + sizeof(VstEvent*) * kMidiQueueCapacity, MEM_COMMIT | MEM_RESERVE,
                     PAGE_READWRITE));
    sc.inF = static_cast<float**>(
        VirtualAlloc(nullptr, sizeof(float*) * kMaxChannels, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    sc.outF = static_cast<float**>(
        VirtualAlloc(nullptr, sizeof(float*) * kMaxChannels, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    sc.inD = static_cast<double**>(
        VirtualAlloc(nullptr, sizeof(double*) * kMaxChannels, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    sc.outD = static_cast<double**>(
        VirtualAlloc(nullptr, sizeof(double*) * kMaxChannels, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    for (uint32_t ch = 0; ch < kMaxChannels; ++ch) {
        sc.zeroInF[ch] = static_cast<float*>(VirtualAlloc(nullptr, sizeof(float) * kMaxBlockSize,
                                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        sc.zeroInD[ch] = static_cast<double*>(VirtualAlloc(nullptr, sizeof(double) * kMaxBlockSize,
                                                            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        sc.zeroOutF[ch] = static_cast<float*>(VirtualAlloc(nullptr, sizeof(float) * kMaxBlockSize,
                                                            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        sc.zeroOutD[ch] = static_cast<double*>(VirtualAlloc(nullptr, sizeof(double) * kMaxBlockSize,
                                                            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    }
    return sc.midiEvents && sc.midiPtrs && sc.vstEventsBuf && sc.inF && sc.outF && sc.inD &&
           sc.outD && sc.zeroInF[0] && sc.zeroInD[0] && sc.zeroOutF[0] && sc.zeroOutD[0];
}

inline void freeAudioScratch(AudioScratch& sc) {
    if (sc.midiEvents) VirtualFree(sc.midiEvents, 0, MEM_RELEASE);
    if (sc.midiPtrs) VirtualFree(sc.midiPtrs, 0, MEM_RELEASE);
    if (sc.vstEventsBuf) VirtualFree(sc.vstEventsBuf, 0, MEM_RELEASE);
    if (sc.inF) VirtualFree(sc.inF, 0, MEM_RELEASE);
    if (sc.outF) VirtualFree(sc.outF, 0, MEM_RELEASE);
    if (sc.inD) VirtualFree(sc.inD, 0, MEM_RELEASE);
    if (sc.outD) VirtualFree(sc.outD, 0, MEM_RELEASE);
    for (uint32_t ch = 0; ch < kMaxChannels; ++ch) {
        if (sc.zeroInF[ch]) VirtualFree(sc.zeroInF[ch], 0, MEM_RELEASE);
        if (sc.zeroInD[ch]) VirtualFree(sc.zeroInD[ch], 0, MEM_RELEASE);
        if (sc.zeroOutF[ch]) VirtualFree(sc.zeroOutF[ch], 0, MEM_RELEASE);
        if (sc.zeroOutD[ch]) VirtualFree(sc.zeroOutD[ch], 0, MEM_RELEASE);
    }
}

inline void silenceOutputs(HelperContext& ctx, uint32_t n, bool useDouble) {
    AudioBuffers& b = ctx.shm->audioBufs;
    const uint32_t outs = std::min<uint32_t>(load32(ctx.shm->header.numOutputs), kMaxChannels);
    if (useDouble) {
        for (uint32_t ch = 0; ch < outs; ++ch)
            for (uint32_t i = 0; i < n; ++i) b.outD[ch][i] = 0.0;
    } else {
        for (uint32_t ch = 0; ch < outs; ++ch)
            for (uint32_t i = 0; i < n; ++i) b.outF[ch][i] = 0.0f;
    }
}

// ---------------------------------------------------------------------------
//  QPC timing + MMCSS "Pro Audio" priority for the audio thread
// ---------------------------------------------------------------------------
inline uint64_t audioQpcFrequency() {
    static const uint64_t freq = []() -> uint64_t {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? static_cast<uint64_t>(f.QuadPart) : 10000000ULL;
    }();
    return freq;
}

inline uint64_t audioQpcNow() {
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<uint64_t>(c.QuadPart);
}

inline uint64_t audioQpcTicksForUs(uint32_t us) {
    return (audioQpcFrequency() * static_cast<uint64_t>(us)) / 1000000ULL;
}

inline void audioCpuPause() noexcept {
#if defined(JPB_HELPER_X86_PAUSE)
    _mm_pause();
#else
    YieldProcessor();
#endif
}

// MMCSS "Pro Audio" real-time priority. avrt.dll is loaded dynamically so the
// helper keeps zero link-time dependency on it; if loading or MMCSS fails the
// caller falls back to THREAD_PRIORITY_TIME_CRITICAL and logs the reason.
// POD state + free functions on purpose: audioThreadProc contains MSVC __try
// blocks, and C2712 forbids objects that need unwinding (destructors) there.
struct ProAudioState {
    HMODULE module;
    HANDLE task;
    DWORD taskIndex;
    bool critical;
    DWORD lastError;
    BOOL (WINAPI* revert)(HANDLE);
};

template <typename Fn>
inline Fn proAudioProcAddress(HMODULE mod, const char* name, const char* alt = nullptr) {
    FARPROC raw = GetProcAddress(mod, name);
    if (!raw && alt) raw = GetProcAddress(mod, alt);
    Fn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(raw), "function pointer size");
    std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

inline void proAudioRelease(ProAudioState& st) {
    if (st.revert && st.task) st.revert(st.task);
    st.task = nullptr;
    st.revert = nullptr;
    if (st.module) {
        FreeLibrary(st.module);
        st.module = nullptr;
    }
}

inline bool proAudioAcquire(ProAudioState& st) {
    st = ProAudioState{};
    st.module = LoadLibraryW(L"avrt.dll");
    if (!st.module) {
        st.lastError = GetLastError();
        return false;
    }
    using SetChFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
    using SetPriFn = BOOL(WINAPI*)(HANDLE, int);
    using RevertFn = BOOL(WINAPI*)(HANDLE);
    constexpr int kAvrtPriorityCritical = 2;  // AVRT_PRIORITY_CRITICAL
    // x86 stdcall exports may be decorated on some builds; try both names.
    auto setChar = proAudioProcAddress<SetChFn>(st.module, "AvSetMmThreadCharacteristicsW",
                                                "_AvSetMmThreadCharacteristicsW@8");
    auto setPri = proAudioProcAddress<SetPriFn>(st.module, "AvSetMmThreadPriority",
                                               "_AvSetMmThreadPriority@8");
    st.revert = proAudioProcAddress<RevertFn>(st.module, "AvRevertMmThreadCharacteristics",
                                              "_AvRevertMmThreadCharacteristics@4");
    if (!setChar || !setPri || !st.revert) {
        st.lastError = ERROR_PROC_NOT_FOUND;
        proAudioRelease(st);
        return false;
    }
    DWORD idx = 0;
    st.task = setChar(L"Pro Audio", &idx);
    if (!st.task) {
        st.lastError = GetLastError();
        proAudioRelease(st);
        return false;
    }
    st.taskIndex = idx;
    st.critical = setPri(st.task, kAvrtPriorityCritical) != FALSE;
    return true;
}

inline DWORD WINAPI audioThreadProc(LPVOID param) {
    HelperContext& ctx = *reinterpret_cast<HelperContext*>(param);

    // MMCSS "Pro Audio" + AVRT_PRIORITY_CRITICAL; THREAD_PRIORITY_TIME_CRITICAL
    // fallback when avrt.dll / MMCSS is unavailable.
    ProAudioState mmcss{};
    if (proAudioAcquire(mmcss)) {
        JPB_HLOG("audio thread: MMCSS Pro Audio priority (taskIndex=%lu, AVRT_PRIORITY_CRITICAL=%d)",
                 static_cast<unsigned long>(mmcss.taskIndex), mmcss.critical ? 1 : 0);
    } else {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        JPB_HLOG("audio thread: MMCSS Pro Audio unavailable (err=%lu) -> "
                 "THREAD_PRIORITY_TIME_CRITICAL fallback",
                 static_cast<unsigned long>(mmcss.lastError));
    }

    AudioScratch sc;
    if (!allocAudioScratch(sc)) {
        markThreadCrash(ctx, 0xE0000001u);
        proAudioRelease(mmcss);
        return 1;
    }

    SharedState& s = *ctx.shm;
    AudioSpinChannel& sp = s.spin;
    HANDLE handles[2] = {ctx.audioReqEvent, ctx.audioStopEvent};
    uint64_t lastSeq = 0;
    uint32_t zeroedIns = kMaxChannels + 1;  // silence buffers cleared once (and on channel change)
    bool spinNext = true;                   // idle-timeout loops skip the request spin
    bool loggedFirstBlock = false;
    bool loggedFirstMidi = false;
    uint64_t blocksDone = 0;

    for (;;) {
        if (ctx.shutdown.load(std::memory_order_acquire)) break;

        uint64_t seq = 0;
        bool fromSpin = false;

        // ---- 1) user-mode spin for the next request ------------------------
        // Only while the plug-in is started (mains on); an idle / stopped
        // helper goes straight to the kernel wait so it never burns a core.
        if (spinNext && ctx.audioActive.load(std::memory_order_acquire)) {
            const uint64_t spinDeadline = audioQpcNow() + audioQpcTicksForUs(kAudioHelperSpinMaxUs);
            uint32_t iters = 0;
            for (;;) {
                seq = helperPeekAudioSeq(s);
                if (seq != 0 && seq != lastSeq) {
                    fromSpin = true;
                    break;
                }
                audioCpuPause();
                if ((++iters & 63u) == 0) {
                    if (ctx.shutdown.load(std::memory_order_acquire)) break;
                    if (audioQpcNow() >= spinDeadline) break;
                }
            }
            if (ctx.shutdown.load(std::memory_order_acquire)) break;
        }

        if (seq == 0 || seq == lastSeq) {
            // ---- 2) sleep transition (Dekker seq_cst sleep/wake handshake) --
            seq = 0;
            fromSpin = false;
            helperSetAudioWaiterSleeping(s);
            seq = helperRecheckAudioSeq(s, lastSeq);
            if (seq != 0) {
                helperClearAudioWaiterSleeping(s);
            } else {
                const DWORD w = WaitForMultipleObjects(2, handles, FALSE, kAudioHelperWaitMs);
                helperClearAudioWaiterSleeping(s);
                if (w == WAIT_OBJECT_0 + 1) break;  // audioStopEvent
                if (w == WAIT_OBJECT_0 || w == WAIT_TIMEOUT) {
                    if (WaitForSingleObject(ctx.audioStopEvent, 0) == WAIT_OBJECT_0) break;
                    seq = helperPeekAudioSeq(s);
                    // after an idle wait timeout skip the spin until a request arrives
                    spinNext = (w == WAIT_OBJECT_0) || (seq != 0 && seq != lastSeq);
                } else {
                    break;  // wait failed (handle closed) -> exit, never hang
                }
                if (seq == 0 || seq == lastSeq) continue;
            }
        }
        lastSeq = seq;
        if (fromSpin)
            sp.audioSpinBlocks = load64(sp.audioSpinBlocks, std::memory_order_relaxed) + 1;
        else
            sp.audioSleepBlocks = load64(sp.audioSleepBlocks, std::memory_order_relaxed) + 1;

        if (ctx.pluginDead.load(std::memory_order_acquire) || !ctx.effect) {
            helperFinishAudioBlock(s, seq, kAudioCrashed, 0);
            SetEvent(ctx.audioAckEvent);
            continue;
        }

        const uint32_t flags = load32(sp.audioFlags, std::memory_order_relaxed);
        uint32_t n = load32(sp.audioNumSamples, std::memory_order_relaxed);
        if (n > kMaxBlockSize) n = kMaxBlockSize;
        const uint32_t ins = std::min<uint32_t>(load32(s.header.numInputs), kMaxChannels);
        const uint32_t outs = std::min<uint32_t>(load32(s.header.numOutputs), kMaxChannels);
        const bool useDouble = ctx.useDouble && (flags & kAudioDouble) != 0;
        const LARGE_INTEGER t0 = [] { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q; }();

        // 1) parameter changes queued by the host
        ParamChangeSlot pc{};
        while (paramRingPop(s.paramIn, pc)) {
            if (pc.index >= 0 && static_cast<uint32_t>(pc.index) < ctx.numParams) {
                float v = clamp01(pc.value);
                s.params.values[pc.index] = v;
                DWORD pcCode = 0;
                JPB_SEH_TRY {
                    ctx.effect->setParameter(ctx.effect, pc.index, v);
                }
                JPB_SEH_EXCEPT(pcCode) {
                    markThreadCrash(ctx, pcCode);
                }
                if (ctx.pluginDead.load(std::memory_order_acquire)) break;
            }
        }
        if (ctx.pluginDead.load(std::memory_order_acquire)) {
            silenceOutputs(ctx, n, useDouble);
            markThreadCrash(ctx, static_cast<DWORD>(s.audio.reserved));
            helperFinishAudioBlock(s, seq, kAudioCrashed, 0);
            SetEvent(ctx.audioAckEvent);
            continue;
        }

        // 2) MIDI events queued by the host
        uint32_t eventCount = 0;
        MidiEventSlot slot{};
        while (midiRingPop(s.midiIn, slot)) {
            if (eventCount >= kMidiQueueCapacity) break;
            if (slot.type == static_cast<uint32_t>(kVstMidiType)) {
                VstMidiEvent& me = sc.midiEvents[eventCount];
                std::memset(&me, 0, sizeof(me));
                me.type = kVstMidiType;
                me.byteSize = static_cast<VstInt32>(sizeof(VstMidiEvent));
                me.deltaFrames = slot.deltaFrames;
                me.flags = static_cast<VstInt32>(slot.flags);
                me.noteLength = slot.noteLength;
                me.noteOffset = slot.noteOffset;
                for (int b = 0; b < 4; ++b)
                    me.midiData[b] = static_cast<char>((slot.data >> (b * 8)) & 0xFF);
                me.detune = static_cast<char>(slot.detuneVelocity & 0xFF);
                me.noteOffVelocity = static_cast<char>((slot.detuneVelocity >> 8) & 0xFF);
                sc.midiPtrs[eventCount] = reinterpret_cast<VstEvent*>(&me);
                ++eventCount;
            }
        }
        if (eventCount > 0 && !loggedFirstMidi) {
            loggedFirstMidi = true;
            const VstMidiEvent& m0 = sc.midiEvents[0];
            JPB_HLOG("audio: first midi event count=%u type=%d data=%02X %02X %02X at=%d",
                     eventCount, static_cast<int>(m0.type),
                     static_cast<unsigned>(static_cast<unsigned char>(m0.midiData[0])),
                     static_cast<unsigned>(static_cast<unsigned char>(m0.midiData[1])),
                     static_cast<unsigned>(static_cast<unsigned char>(m0.midiData[2])),
                     static_cast<int>(m0.deltaFrames));
        }

        // 3) build planar pointer tables pointing straight at the shared buffers
        //    (zero-copy: the plug-in reads ab.in* and writes ab.out* in place;
        //    there is no local staging copy on the helper side)
        AudioBuffers& ab = s.audioBufs;
        for (uint32_t ch = 0; ch < kMaxChannels; ++ch) {
            sc.inF[ch] = (ch < ins) ? ab.inF[ch] : sc.zeroInF[ch];
            sc.outF[ch] = (ch < outs) ? ab.outF[ch] : sc.zeroOutF[ch];
            sc.inD[ch] = (ch < ins) ? ab.inD[ch] : sc.zeroInD[ch];
            sc.outD[ch] = (ch < outs) ? ab.outD[ch] : sc.zeroOutD[ch];
        }
        // Zero the unused-input silence buffers once (and again only when the
        // channel count changes) instead of re-clearing them on every block.
        if (ins != zeroedIns) {
            for (uint32_t ch = ins; ch < kMaxChannels; ++ch) {
                std::memset(sc.zeroInF[ch], 0, sizeof(float) * kMaxBlockSize);
                std::memset(sc.zeroInD[ch], 0, sizeof(double) * kMaxBlockSize);
            }
            zeroedIns = ins;
        }

        DWORD crashCode = 0;
        bool crashed = false;
        AEffect* e = ctx.effect;

        JPB_SEH_TRY {
            if (eventCount > 0) {
                VstEvents* evs = reinterpret_cast<VstEvents*>(sc.vstEventsBuf);
                evs->numEvents = static_cast<VstInt32>(eventCount);
                evs->reserved = 0;
                VstEvent** ptrArr = reinterpret_cast<VstEvent**>(sc.vstEventsBuf +
                                                                 offsetof(VstEvents, events));
                for (uint32_t i = 0; i < eventCount; ++i) ptrArr[i] = sc.midiPtrs[i];
                e->dispatcher(e, effProcessEvents, 0, 0, evs, 0.0f);
            }
            if (useDouble && e->processDoubleReplacing) {
                e->processDoubleReplacing(e, sc.inD, sc.outD, static_cast<VstInt32>(n));
            } else if (e->processReplacing) {
                e->processReplacing(e, sc.inF, sc.outF, static_cast<VstInt32>(n));
            } else if (e->process) {
                // Legacy accumulating process(): output must start with input.
                const uint32_t copyCh = std::min<uint32_t>(std::min<uint32_t>(ins, outs), kMaxChannels);
                for (uint32_t ch = 0; ch < copyCh; ++ch)
                    std::memcpy(sc.outF[ch], sc.inF[ch], sizeof(float) * n);
                for (uint32_t ch = copyCh; ch < outs; ++ch)
                    std::memset(sc.outF[ch], 0, sizeof(float) * n);
                e->process(e, sc.inF, sc.outF, static_cast<VstInt32>(n));
            } else {
                for (uint32_t ch = 0; ch < outs; ++ch)
                    std::memset(ab.outF[ch], 0, sizeof(float) * n);
            }
        }
        JPB_SEH_EXCEPT(crashCode) {
            crashed = true;
        }

        if (crashed || crashCode != 0) {
            JPB_HLOG("audio: plug-in SEH crash 0x%08lX (n=%u ins=%u outs=%u events=%u) -> silence",
                     static_cast<unsigned long>(crashCode), n, ins, outs, eventCount);
            silenceOutputs(ctx, n, useDouble);
            ctx.pluginDead.store(true, std::memory_order_release);
            s.header.pluginCrashed = 1;
            fetchOr32(s.header.status, kStCrashed | kStError, std::memory_order_acq_rel);
            s.audio.reserved = static_cast<uint64_t>(crashCode);
            helperFinishAudioBlock(s, seq, kAudioCrashed, 0);
            SetEvent(ctx.audioAckEvent);
            continue;
        }

        if (!loggedFirstBlock) {
            loggedFirstBlock = true;
            double peak = 0.0;
            for (uint32_t ch = 0; ch < outs; ++ch) {
                for (uint32_t i = 0; i < n; ++i) {
                    const double v = useDouble ? ab.outD[ch][i] : static_cast<double>(ab.outF[ch][i]);
                    if (v > peak) peak = v;
                    else if (-v > peak) peak = -v;
                }
            }
            JPB_HLOG("audio: first block n=%u ins=%u outs=%u events=%u useDouble=%d peak=%.6f", n,
                     ins, outs, eventCount, useDouble ? 1 : 0, peak);
        }
        ++blocksDone;
        if (blocksDone == 5000) {
            JPB_HLOG("audio: 5000 blocks processed (last n=%u events=%u)", n, eventCount);
        }

        LARGE_INTEGER t1;
        QueryPerformanceCounter(&t1);
        const uint64_t freq = audioQpcFrequency();
        const uint64_t ns =
            freq > 0
                ? static_cast<uint64_t>((t1.QuadPart - t0.QuadPart) * 1000000000LL /
                                        static_cast<LONGLONG>(freq))
                : 0;
        helperFinishAudioBlock(s, seq, kAudioOk, ns);
        SetEvent(ctx.audioAckEvent);
    }

    freeAudioScratch(sc);
    proAudioRelease(mmcss);
    return 0;
}

// ---------------------------------------------------------------------------
//  GUI thread
// ---------------------------------------------------------------------------
inline void guiThreadCrash(HelperContext& ctx, DWORD code) {
    markThreadCrash(ctx, code);
    fetchOr32(ctx.shm->header.status, kStEditorFault, std::memory_order_acq_rel);
}

// ---------------------------------------------------------------------------
//  Cross-process editor embedding
//
//  A 32-bit VST2 editor must NOT be created directly inside the 64-bit host's
//  HWND (effEditOpen with a foreign-process parent). Windows technically
//  allows the cross-process parent/child link, but the host's slot window
//  (painted black by Cubase) then covers/outlives the helper-owned child:
//  the editor gets never shown or repainted -> the classic right-sized "black
//  rectangle" every 32->64-bit VST bridge hits (jBridge / OpenMPT / BitBridge
//  all use the same workaround).
//
//  Canonical pattern used here:
//    1. The helper creates its own hidden borderless top-level window
//       (same process/thread as the plug-in).
//    2. effEditOpen(container): the editor creates its UI inside our window,
//       so its parent, DC and clipping regions are in-process.
//    3. Convert WS_POPUP -> WS_CHILD (before SetParent!), SetParent(container,
//       host), SetWindowPos(SWP_FRAMECHANGED | SWP_SHOWWINDOW), show/redraw the
//       container and its children, then effEditTop + effEditIdle (SynthEdit
//       plug-ins such as Memorymoon actually show their UI on effEditTop).
//    4. kGuiCmdClose detaches the container from the host BEFORE destroying it.
// ---------------------------------------------------------------------------
constexpr wchar_t kEditorContainerClass[] = L"JasonParkBridgeEditorHost";

inline LRESULT CALLBACK editorContainerWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCCREATE: {
            const CREATESTRUCTW* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs ? cs->lpCreateParams : nullptr));
            return TRUE;
        }
        case WM_CLOSE: {
            // v1.3 stable mode: closing the floating window only hides it. The
            // plug-in editor stays open inside the helper process (effEditClose
            // is NOT sent) and the host-side control panel can bring it back.
            HelperContext* c = reinterpret_cast<HelperContext*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (c && c->guiDetached) {
                ShowWindow(hwnd, SW_HIDE);
                if (c->shm) {
                    fetchAnd32(c->shm->gui.flags,
                               ~static_cast<uint32_t>(kGuiWindowVisible),
                               std::memory_order_acq_rel);
                }
                JPB_HLOG("gui: detached window closed -> hidden (plug-in editor stays open)");
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_ERASEBKGND:
            // The editor paints every pixel of its own UI. Never erase with a
            // background brush (that is what turned the slot solid black).
            return 1;
        case WM_SIZE: {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int w = static_cast<int>(rc.right - rc.left);
            const int h = static_cast<int>(rc.bottom - rc.top);
            for (HWND c = GetWindow(hwnd, GW_CHILD); c;) {
                HWND next = GetWindow(c, GW_HWNDNEXT);
                if (GetParent(c) == hwnd && (GetWindowLongPtrW(c, GWL_STYLE) & WS_CHILD)) {
                    SetWindowPos(c, nullptr, 0, 0, w, h,
                                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                }
                c = next;
            }
            return 0;
        }
        case WM_SETFOCUS: {
            HWND c = GetWindow(hwnd, GW_CHILD);
            if (c && (GetWindowLongPtrW(c, GWL_STYLE) & WS_CHILD)) SetFocus(c);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

inline bool ensureEditorContainerClass() {
    static bool registered = false;
    static bool failed = false;
    if (registered) return true;
    if (failed) return false;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = 0;
    wc.lpfnWndProc = &editorContainerWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;  // no erase brush: the plug-in paints its UI
    wc.lpszClassName = kEditorContainerClass;
    if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        registered = true;
        return true;
    }
    JPB_HLOG("gui: RegisterClassExW(container) failed err=%lu",
             static_cast<unsigned long>(GetLastError()));
    failed = true;
    return false;
}

using GetWindowDpiAwarenessContextProc = HANDLE(WINAPI*)(HWND);
using SetThreadDpiAwarenessContextProc = HANDLE(WINAPI*)(HANDLE);

// Match the helper GUI thread's DPI awareness to the host window BEFORE the
// container is created. On Windows 10 1703+ a cross-process SetParent between
// different DPI awareness modes forcibly resets the child window's process
// (and scales the UI), which is another source of mis-sized / unpainted UIs.
inline void matchThreadDpiToHost(HWND host) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    FARPROC rawGet = GetProcAddress(user32, "GetWindowDpiAwarenessContext");
    FARPROC rawSet = GetProcAddress(user32, "SetThreadDpiAwarenessContext");
    GetWindowDpiAwarenessContextProc getCtx = nullptr;
    SetThreadDpiAwarenessContextProc setCtx = nullptr;
    if (rawGet) std::memcpy(&getCtx, &rawGet, sizeof(getCtx));
    if (rawSet) std::memcpy(&setCtx, &rawSet, sizeof(setCtx));
    if (!setCtx) return;
    HANDLE target = reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4));  // PER_MONITOR_AWARE_V2
    if (host && IsWindow(host) && getCtx) {
        HANDLE hostCtx = getCtx(host);
        if (hostCtx) {
            target = hostCtx;
            JPB_HLOG("gui: host window DPI awareness context=%p", hostCtx);
        }
    }
    setCtx(target);
}

inline std::string windowClassUtf8(HWND h) {
    wchar_t cls[128]{};
    if (h && GetClassNameW(h, cls, 127) > 0) return wideToUtf8(cls);
    return {};
}

inline void logWindowInfo(const char* tag, HWND h) {
    if (!h) {
        JPB_HLOG("%s hwnd=(null)", tag);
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
    HWND parent = valid ? GetParent(h) : nullptr;
    DWORD pid = 0;
    const DWORD tid = valid ? GetWindowThreadProcessId(h, &pid) : 0;
    JPB_HLOG("%s hwnd=%p valid=%d vis=%d class=\"%s\" pid=%lu tid=%lu parent=%p style=0x%llX "
             "exstyle=0x%llX wrect=(%ld,%ld,%ld,%ld) crect=%dx%d",
             tag, static_cast<void*>(h), valid ? 1 : 0,
             valid && IsWindowVisible(h) ? 1 : 0, windowClassUtf8(h).c_str(),
             static_cast<unsigned long>(pid), static_cast<unsigned long>(tid),
             static_cast<void*>(parent),
             static_cast<unsigned long long>(static_cast<ULONG_PTR>(st)),
             static_cast<unsigned long long>(static_cast<ULONG_PTR>(ex)), wr.left, wr.top, wr.right,
             wr.bottom, static_cast<int>(cr.right - cr.left), static_cast<int>(cr.bottom - cr.top));
}

struct ChildLogCtx {
    int maxChildren;
    int count;
    HWND container;
};

inline BOOL CALLBACK logChildProc(HWND child, LPARAM lp) {
    ChildLogCtx* c = reinterpret_cast<ChildLogCtx*>(lp);
    if (!c) return FALSE;
    ++c->count;
    if (c->count <= c->maxChildren) {
        RECT wr{}, cr{};
        GetWindowRect(child, &wr);
        GetClientRect(child, &cr);
        const LONG_PTR st = GetWindowLongPtrW(child, GWL_STYLE);
        const LONG_PTR ex = GetWindowLongPtrW(child, GWL_EXSTYLE);
        JPB_HLOG("gui: child[%d] hwnd=%p class=\"%s\" direct=%d vis=%d style=0x%llX exstyle=0x%llX "
                 "wrect=(%ld,%ld,%ld,%ld) crect=%dx%d",
                 c->count - 1, static_cast<void*>(child), windowClassUtf8(child).c_str(),
                 GetParent(child) == c->container ? 1 : 0, IsWindowVisible(child) ? 1 : 0,
                 static_cast<unsigned long long>(static_cast<ULONG_PTR>(st)),
                 static_cast<unsigned long long>(static_cast<ULONG_PTR>(ex)), wr.left, wr.top,
                 wr.right, wr.bottom, static_cast<int>(cr.right - cr.left),
                 static_cast<int>(cr.bottom - cr.top));
    }
    return TRUE;
}

inline int logChildWindows(const char* tag, HWND root, int maxChildren) {
    ChildLogCtx c{maxChildren, 0, root};
    if (root && IsWindow(root)) EnumChildWindows(root, &logChildProc, reinterpret_cast<LPARAM>(&c));
    JPB_HLOG("%s root=%p childCount=%d", tag, static_cast<void*>(root), c.count);
    return c.count;
}

// Some old VST2 editors (SynthEdit / VSTGUI 3.x) create their window as a
// popup or forget WS_VISIBLE. Normalise every direct child of the container
// so it becomes a visible child filling the container, then force a repaint.
inline void normalizePluginChildWindows(HWND container, int w, int h) {
    int idx = 0;
    HWND child = GetWindow(container, GW_CHILD);
    while (child) {
        HWND next = GetWindow(child, GW_HWNDNEXT);  // capture before any change
        if (GetParent(child) == container) {
            LONG_PTR st = GetWindowLongPtrW(child, GWL_STYLE);
            const bool wasPopup = (st & WS_POPUP) != 0 && (st & WS_CHILD) == 0;
            if (wasPopup) {
                st = (st & ~static_cast<LONG_PTR>(WS_POPUP)) |
                     static_cast<LONG_PTR>(WS_CHILD | WS_VISIBLE);
                SetWindowLongPtrW(child, GWL_STYLE, st);
                JPB_HLOG("gui: child[%d] popup -> WS_CHILD (hwnd=%p)", idx,
                         static_cast<void*>(child));
            } else if ((st & WS_VISIBLE) == 0) {
                st |= static_cast<LONG_PTR>(WS_VISIBLE);
                SetWindowLongPtrW(child, GWL_STYLE, st);
                JPB_HLOG("gui: child[%d] added WS_VISIBLE (hwnd=%p)", idx,
                         static_cast<void*>(child));
            }
            RECT cr{};
            GetClientRect(child, &cr);
            const int cw = static_cast<int>(cr.right - cr.left);
            const int ch = static_cast<int>(cr.bottom - cr.top);
            if (wasPopup || cw <= 0 || ch <= 0) {
                SetWindowPos(child, nullptr, 0, 0, w, h,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            }
            ShowWindow(child, SW_SHOWNA);
            RedrawWindow(child, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_FRAME);
            UpdateWindow(child);
            ++idx;
        }
        child = next;
    }
}

inline bool embedContainerInHost(HWND container, HWND host, int w, int h) {
    if (!container || !host || !IsWindow(container) || !IsWindow(host)) return false;

    // 1) WS_POPUP -> WS_CHILD BEFORE SetParent (SetParent does not touch styles).
    const LONG_PTR kChildStyle =
        static_cast<LONG_PTR>(WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
    const LONG_PTR kDropStyle =
        static_cast<LONG_PTR>(WS_POPUP) | static_cast<LONG_PTR>(WS_CAPTION | WS_THICKFRAME |
                                                              WS_SYSMENU | WS_MINIMIZEBOX |
                                                              WS_MAXIMIZEBOX);
    LONG_PTR st = GetWindowLongPtrW(container, GWL_STYLE);
    st = (st & ~kDropStyle) | kChildStyle;
    SetLastError(0);
    const LONG_PTR prevSt = SetWindowLongPtrW(container, GWL_STYLE, st);
    const DWORD stErr = GetLastError();
    const LONG_PTR kDropEx = static_cast<LONG_PTR>(WS_EX_APPWINDOW) |
                             static_cast<LONG_PTR>(WS_EX_TOOLWINDOW | WS_EX_WINDOWEDGE |
                                                   WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME);
    LONG_PTR ex = GetWindowLongPtrW(container, GWL_EXSTYLE);
    ex &= ~kDropEx;
    SetWindowLongPtrW(container, GWL_EXSTYLE, ex);
    JPB_HLOG("gui: embed style prev=0x%llX err=%lu -> style=0x%llX exstyle=0x%llX",
             static_cast<unsigned long long>(static_cast<ULONG_PTR>(prevSt)),
             static_cast<unsigned long>(stErr),
             static_cast<unsigned long long>(static_cast<ULONG_PTR>(st)),
             static_cast<unsigned long long>(static_cast<ULONG_PTR>(ex)));

    // 2) Pre-size while still top-level, then reparent into the host window.
    SetLastError(0);
    BOOL posOk = SetWindowPos(container, nullptr, 0, 0, w, h,
                              SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    const DWORD posErr = GetLastError();
    SetLastError(0);
    HWND prevParent = SetParent(container, host);
    const DWORD parentErr = GetLastError();
    JPB_HLOG("gui: SetWindowPos(pre) ok=%d err=%lu | SetParent(container=%p, host=%p) prev=%p err=%lu",
             posOk ? 1 : 0, static_cast<unsigned long>(posErr), static_cast<void*>(container),
             static_cast<void*>(host), static_cast<void*>(prevParent),
             static_cast<unsigned long>(parentErr));
    if (!prevParent && parentErr != 0) {
        JPB_HLOG("gui: SetParent(container -> host) failed err=%lu",
                 static_cast<unsigned long>(parentErr));
        return false;
    }

    // 3) Apply the frame change, show the container, fit/redraw the plug-in UI.
    SetLastError(0);
    posOk = SetWindowPos(container, HWND_TOP, 0, 0, w, h,
                         SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    const DWORD embedErr = GetLastError();
    ShowWindow(container, SW_SHOWNA);
    normalizePluginChildWindows(container, w, h);
    RedrawWindow(container, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_FRAME);
    UpdateWindow(container);
    JPB_HLOG("gui: embedded container=%p parent=%p posOk=%d err=%lu size=%dx%d",
             static_cast<void*>(container), static_cast<void*>(GetParent(container)), posOk ? 1 : 0,
             static_cast<unsigned long>(embedErr), w, h);
    return true;
}

inline void destroyEditorContainer(HelperContext& ctx) {
    HWND c = ctx.guiContainer;
    ctx.guiContainer = nullptr;
    ctx.guiHostHwnd = nullptr;
    ctx.guiDetached = false;
    if (!c || !IsWindow(c)) return;
    ShowWindow(c, SW_HIDE);
    HWND hostParent = GetParent(c);
    if (hostParent) {
        // Disconnect the cross-process parent link before destroying the window
        // (avoids cross-process destroy/wait hangs).
        SetLastError(0);
        HWND prev = SetParent(c, nullptr);
        JPB_HLOG("gui: detach container=%p from host=%p prev=%p err=%lu", static_cast<void*>(c),
                 static_cast<void*>(hostParent), static_cast<void*>(prev),
                 static_cast<unsigned long>(GetLastError()));
        LONG_PTR st = GetWindowLongPtrW(c, GWL_STYLE);
        st &= ~static_cast<LONG_PTR>(WS_CHILD | WS_VISIBLE);
        st |= static_cast<LONG_PTR>(WS_POPUP);
        SetWindowLongPtrW(c, GWL_STYLE, st);
    }
    DestroyWindow(c);
    JPB_HLOG("gui: container destroyed %p", static_cast<void*>(c));
}

inline void pumpGuiMessages(HelperContext& ctx) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        ++ctx.guiMsgCount;
        switch (msg.message) {
            case WM_PAINT:
                ++ctx.guiPaintCount;
                if (!ctx.guiLoggedFirstPaint && ctx.guiOpenTick != 0) {
                    ctx.guiLoggedFirstPaint = true;
                    JPB_HLOG("gui: first WM_PAINT dispatched hwnd=%p tid=%lu",
                             static_cast<void*>(msg.hwnd),
                             static_cast<unsigned long>(GetCurrentThreadId()));
                }
                break;
            case WM_ERASEBKGND: ++ctx.guiEraseCount; break;
            case WM_SHOWWINDOW: ++ctx.guiShowCount; break;
            case WM_SIZE: ++ctx.guiSizeCount; break;
            default: break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

inline void queryEditorRectGui(HelperContext& ctx) {
    if (!ctx.effect || !ctx.effect->dispatcher) return;
    void* rectPtr = nullptr;
    DWORD code = 0;
    JPB_SEH_TRY {
        ctx.effect->dispatcher(ctx.effect, effEditGetRect, 0, 0, &rectPtr, 0.0f);
    }
    JPB_SEH_EXCEPT(code) {
        rectPtr = nullptr;
    }
    if (rectPtr) {
        ERect* r = reinterpret_cast<ERect*>(rectPtr);
        const int32_t w = static_cast<int32_t>(r->right) - static_cast<int32_t>(r->left);
        const int32_t h = static_cast<int32_t>(r->bottom) - static_cast<int32_t>(r->top);
        if (w > 0 && h > 0) {
            ctx.guiRectTop.store(r->top);
            ctx.guiRectLeft.store(r->left);
            ctx.guiRectBottom.store(r->bottom);
            ctx.guiRectRight.store(r->right);
            GuiChannel& g = ctx.shm->gui;
            g.top = r->top;
            g.left = r->left;
            g.bottom = r->bottom;
            g.right = r->right;
            g.width = w;
            g.height = h;
            fetchOr32(g.flags, kGuiRectValid, std::memory_order_acq_rel);
        }
    }
}

// v1.3 stable mode: resize the helper-owned top-level editor window so its
// CLIENT area becomes cw x ch (the caption/frame is kept).
inline void resizeDetachedWindow(HWND h, int cw, int ch) {
    if (!h || !IsWindow(h) || cw <= 0 || ch <= 0) return;
    RECT rc{0, 0, cw, ch};
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(h, GWL_STYLE));
    const DWORD ex = static_cast<DWORD>(GetWindowLongPtrW(h, GWL_EXSTYLE));
    AdjustWindowRectEx(&rc, style, FALSE, ex);
    const int outW = rc.right - rc.left;
    const int outH = rc.bottom - rc.top;
    SetWindowPos(h, nullptr, 0, 0, outW, outH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    JPB_HLOG("gui: detached window resized hwnd=%p client=%dx%d outer=%dx%d", static_cast<void*>(h), cw,
             ch, outW, outH);
}

// Builds the floating window title into a fixed buffer (no C++ objects: the
// GUI thread contains MSVC __try blocks, and C2712 forbids unwinding objects).
inline void buildDetachedTitle(const char* pluginNameUtf8, wchar_t* dst, int cap) {
    if (!dst || cap <= 0) return;
    dst[0] = 0;
    const char* src = (pluginNameUtf8 && pluginNameUtf8[0]) ? pluginNameUtf8 : "Plug-in";
    int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, cap - 1);
    if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, src, -1, dst, cap - 1);
    if (n <= 0) n = 0;
    int len = n > 0 ? (n - 1) : 0;  // exclude the terminating NUL
    if (len > cap - 1) len = cap - 1;
    static const wchar_t kSuffix[] = L"  \u00B7  JasonPark Bridge";
    for (int i = 0; kSuffix[i] && len < cap - 1; ++i) dst[len++] = kSuffix[i];
    dst[len] = 0;
}

inline DWORD WINAPI guiThreadProc(LPVOID param) {
    HelperContext& ctx = *reinterpret_cast<HelperContext*>(param);

    // Per-monitor-v2 DPI awareness until the first effEditOpen, where the
    // thread is switched to the host window's own DPI awareness context.
    matchThreadDpiToHost(nullptr);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool editorOpen = false;
    HANDLE handles[2] = {ctx.guiWakeEvent, ctx.stopEvent};

    for (;;) {
        const DWORD waitMs = editorOpen ? 25 : INFINITE;
        DWORD w = WaitForMultipleObjects(2, handles, FALSE, waitMs);
        if (w == WAIT_OBJECT_0 + 1) break;

        if (w == WAIT_TIMEOUT) {
            pumpGuiMessages(ctx);
            if (editorOpen && ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
                DWORD code = 0;
                JPB_SEH_TRY {
                    ctx.effect->dispatcher(ctx.effect, effEditIdle, 0, 0, nullptr, 0.0f);
                }
                JPB_SEH_EXCEPT(code) {
                    guiThreadCrash(ctx, code);
                    editorOpen = false;
                }
            }
            if (editorOpen && ctx.guiDetached && ctx.guiContainer && IsWindow(ctx.guiContainer) &&
                ctx.shm) {
                // v1.3 stable mode: follow audioMasterSizeWindow requests by
                // resizing the helper-owned floating window directly.
                const uint64_t rs = load64(ctx.shm->gui.resizeSeq, std::memory_order_acquire);
                if (rs != ctx.lastGuiResizeSeq && rs != 0) {
                    ctx.lastGuiResizeSeq = rs;
                    const int rw = ctx.shm->gui.width;
                    const int rh = ctx.shm->gui.height;
                    if (rw > 0 && rh > 0 &&
                        (rw != ctx.guiRectRight.load() || rh != ctx.guiRectBottom.load())) {
                        ctx.guiRectLeft.store(0);
                        ctx.guiRectTop.store(0);
                        ctx.guiRectRight.store(rw);
                        ctx.guiRectBottom.store(rh);
                        resizeDetachedWindow(ctx.guiContainer, rw, rh);
                    }
                }
            }
            if (editorOpen && ctx.guiOpenTick != 0 && !ctx.guiLoggedStats &&
                GetTickCount64() - ctx.guiOpenTick >= 1000) {
                ctx.guiLoggedStats = true;
                const HWND c = ctx.guiContainer;
                logWindowInfo("gui: 1s container", c);
                const int cc = logChildWindows("gui: 1s children", c, 16);
                JPB_HLOG("gui: 1s stats msgs=%llu paint=%llu erase=%llu show=%llu size=%llu "
                         "containerVisible=%d childCount=%d",
                         static_cast<unsigned long long>(ctx.guiMsgCount),
                         static_cast<unsigned long long>(ctx.guiPaintCount),
                         static_cast<unsigned long long>(ctx.guiEraseCount),
                         static_cast<unsigned long long>(ctx.guiShowCount),
                         static_cast<unsigned long long>(ctx.guiSizeCount),
                         (c && IsWindow(c) && IsWindowVisible(c)) ? 1 : 0, cc);
            }
            continue;
        }
        if (w != WAIT_OBJECT_0) break;

        pumpGuiMessages(ctx);

        int cmd = ctx.guiCommand.exchange(0);
        if (cmd == kGuiCmdQuit) break;
        if (cmd == 0) continue;

        if (cmd == kGuiCmdOpen) {
            DWORD code = 0;
            VstIntPtr ret = 0;
            HWND host = ctx.guiParentHwnd;
            HWND container = nullptr;
            int ew = 0;
            int eh = 0;
            const bool hostValid = host && IsWindow(host);
            // v1.3 stable mode: no valid host parent window -> the editor is
            // opened in a helper-owned top-level floating window (no
            // cross-process SetParent at all).
            const bool detached = !hostValid;
            if (editorOpen && detached && ctx.guiContainer && IsWindow(ctx.guiContainer)) {
                // The editor is already open in its floating window (the host
                // re-opened its plug-in window): never call effEditOpen twice,
                // just bring the existing window back.
                ShowWindow(ctx.guiContainer, SW_SHOWNORMAL);
                SetWindowPos(ctx.guiContainer, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(ctx.guiContainer);
                if (ctx.shm) {
                    fetchOr32(ctx.shm->gui.flags, kGuiEditorOpen | kGuiDetached | kGuiWindowVisible,
                              std::memory_order_acq_rel);
                }
                JPB_HLOG("gui: detached editor already open -> shown again (hwnd=%p)",
                         static_cast<void*>(ctx.guiContainer));
                ctx.guiResult.store(1);
                SetEvent(ctx.guiDoneEvent);
                continue;
            }
            if (ctx.guiContainer) destroyEditorContainer(ctx);
            ctx.guiDetached = detached;
            logWindowInfo("gui: editOpen host", host);
            matchThreadDpiToHost(hostValid ? host : nullptr);

            if (ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
                queryEditorRectGui(ctx);
                ew = static_cast<int>(ctx.guiRectRight.load() - ctx.guiRectLeft.load());
                eh = static_cast<int>(ctx.guiRectBottom.load() - ctx.guiRectTop.load());
                if (ew <= 0 || eh <= 0) {
                    ew = 480;
                    eh = 320;
                }
                if (ensureEditorContainerClass()) {
                    SetLastError(0);
                    if (detached) {
                        const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                                            WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
                        const DWORD exstyle = WS_EX_APPWINDOW;
                        RECT wr{0, 0, ew, eh};
                        AdjustWindowRectEx(&wr, style, FALSE, exstyle);
                        const int outW = wr.right - wr.left;
                        const int outH = wr.bottom - wr.top;
                        // Center on the monitor of the foreground window (the DAW).
                        HWND fg = GetForegroundWindow();
                        HMONITOR mon = MonitorFromWindow(fg ? fg : GetDesktopWindow(),
                                                         MONITOR_DEFAULTTONEAREST);
                        MONITORINFO mi{};
                        mi.cbSize = sizeof(mi);
                        int x = 120;
                        int y = 120;
                        if (mon && GetMonitorInfoW(mon, &mi)) {
                            x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - outW) / 2;
                            y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - outH) / 2;
                        }
                        wchar_t titleBuf[200];
                        buildDetachedTitle(ctx.pluginName.c_str(), titleBuf, 200);
                        container = CreateWindowExW(exstyle, kEditorContainerClass, titleBuf,
                                                    style, x, y, outW, outH, nullptr, nullptr,
                                                    GetModuleHandleW(nullptr), &ctx);
                        JPB_HLOG("gui: detached window created hwnd=%p client=%dx%d outer=%dx%d "
                                 "at=(%d,%d)",
                                 static_cast<void*>(container), ew, eh, outW, outH, x, y);
                    } else {
                        container = CreateWindowExW(0, kEditorContainerClass, L"",
                                                    WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                                    -32000, -32000, ew, eh, nullptr, nullptr,
                                                    GetModuleHandleW(nullptr), &ctx);
                    }
                    if (container) {
                        ctx.guiContainer = container;
                        ctx.guiHostHwnd = hostValid ? host : nullptr;
                        JPB_HLOG("gui: container created hwnd=%p size=%dx%d detached=%d",
                                 static_cast<void*>(container), ew, eh, detached ? 1 : 0);
                    } else {
                        JPB_HLOG("gui: CreateWindowExW(container) failed err=%lu",
                                 static_cast<unsigned long>(GetLastError()));
                    }
                }
                HWND parentForPlugin = container ? container : host;
                SetLastError(0);
                JPB_SEH_TRY {
                    ret = ctx.effect->dispatcher(ctx.effect, effEditOpen, 0, 0, parentForPlugin,
                                                 0.0f);
                }
                JPB_SEH_EXCEPT(code) {
                    ret = 0;
                }
                const DWORD openErr = GetLastError();
                JPB_HLOG("gui: effEditOpen parent=%p (ownContainer=%d hostValid=%d detached=%d) "
                         "ret=%lld err=%lu",
                         static_cast<void*>(parentForPlugin), container ? 1 : 0,
                         hostValid ? 1 : 0, detached ? 1 : 0, static_cast<long long>(ret),
                         static_cast<unsigned long>(openErr));
            }
            if (code != 0) {
                guiThreadCrash(ctx, code);
                ret = 0;
            }
            editorOpen = (ret != 0);
            if (editorOpen && container) {
                logChildWindows("gui: children after effEditOpen", container, 16);
                bool embedded = false;
                if (detached) {
                    // v1.3 stable mode: the editor lives in the helper's own
                    // top-level window. Nothing is reparented into the host.
                    ctx.guiHostHwnd = nullptr;
                    ctx.lastGuiResizeSeq = ctx.shm ? load64(ctx.shm->gui.resizeSeq,
                                                           std::memory_order_acquire)
                                                   : 0;
                } else if (hostValid) {
                    embedded = embedContainerInHost(container, host, ew, eh);
                    if (embedded) ctx.guiHostHwnd = host;
                } else {
                    JPB_HLOG("gui: host hwnd invalid (%p): container stays hidden top-level",
                             static_cast<void*>(host));
                }
                // Some editors report their final size only after effEditOpen.
                queryEditorRectGui(ctx);
                const int ew2 = static_cast<int>(ctx.guiRectRight.load() - ctx.guiRectLeft.load());
                const int eh2 = static_cast<int>(ctx.guiRectBottom.load() - ctx.guiRectTop.load());
                if (ew2 > 0 && eh2 > 0 && (ew2 != ew || eh2 != eh)) {
                    ew = ew2;
                    eh = eh2;
                    if (detached) {
                        resizeDetachedWindow(container, ew, eh);
                    } else if (embedded) {
                        SetWindowPos(container, nullptr, 0, 0, ew, eh,
                                     SWP_NOZORDER | SWP_NOACTIVATE);
                        JPB_HLOG("gui: container resized after open to %dx%d", ew, eh);
                    }
                }
                if (ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
                    // Many VST2 editors (SynthEdit, old VSTGUI) show or lay out
                    // their UI on effEditTop: always send it right after open.
                    DWORD topCode = 0;
                    JPB_SEH_TRY {
                        ctx.effect->dispatcher(ctx.effect, effEditTop, 0, 0, nullptr, 0.0f);
                    }
                    JPB_SEH_EXCEPT(topCode) {
                    }
                    DWORD idleCode = 0;
                    JPB_SEH_TRY {
                        ctx.effect->dispatcher(ctx.effect, effEditIdle, 0, 0, nullptr, 0.0f);
                    }
                    JPB_SEH_EXCEPT(idleCode) {
                    }
                    JPB_HLOG("gui: effEditTop/effEditIdle sent (topSEH=0x%lX idleSEH=0x%lX)",
                             static_cast<unsigned long>(topCode),
                             static_cast<unsigned long>(idleCode));
                    if (topCode != 0) guiThreadCrash(ctx, topCode);
                    if (idleCode != 0) guiThreadCrash(ctx, idleCode);
                }
                if (detached) {
                    // Stable mode: fit the plug-in child window(s), then show the
                    // floating editor and bring it to the front.
                    normalizePluginChildWindows(container, ew, eh);
                    ShowWindow(container, SW_SHOWNORMAL);
                    SetWindowPos(container, HWND_TOP, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                    SetForegroundWindow(container);
                    RedrawWindow(container, nullptr, nullptr,
                                 RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
                    UpdateWindow(container);
                    if (ctx.shm) {
                        fetchOr32(ctx.shm->gui.flags,
                                  kGuiDetached | kGuiWindowVisible,
                                  std::memory_order_acq_rel);
                    }
                    JPB_HLOG("gui: detached window shown hwnd=%p visible=%d foreground=%d",
                             static_cast<void*>(container), IsWindowVisible(container) ? 1 : 0,
                             GetForegroundWindow() == container ? 1 : 0);
                }
                if (embedded) {
                    logChildWindows("gui: children after embed", container, 16);
                    RedrawWindow(container, nullptr, nullptr,
                                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW |
                                     RDW_FRAME);
                    UpdateWindow(container);
                }
                ctx.guiOpenTick = GetTickCount64();
                ctx.guiMsgCount = 0;
                ctx.guiPaintCount = 0;
                ctx.guiEraseCount = 0;
                ctx.guiShowCount = 0;
                ctx.guiSizeCount = 0;
                ctx.guiLoggedFirstPaint = false;
                ctx.guiLoggedStats = false;
            } else if (!editorOpen) {
                if (container) {
                    ctx.guiContainer = container;
                    destroyEditorContainer(ctx);
                }
            }
            ctx.editorOpen.store(editorOpen);
            ctx.guiResult.store(static_cast<uint32_t>(ret));
            if (editorOpen) {
                uint32_t openFlags = kGuiEditorOpen;
                if (detached) openFlags |= kGuiDetached | kGuiWindowVisible;
                fetchOr32(ctx.shm->gui.flags, openFlags, std::memory_order_acq_rel);
                queryEditorRectGui(ctx);
            }
        } else if (cmd == kGuiCmdClose) {
            if (editorOpen && ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
                DWORD code = 0;
                JPB_SEH_TRY {
                    ctx.effect->dispatcher(ctx.effect, effEditClose, 0, 0, nullptr, 0.0f);
                }
                JPB_SEH_EXCEPT(code) {
                    guiThreadCrash(ctx, code);
                }
            }
            destroyEditorContainer(ctx);
            editorOpen = false;
            ctx.guiOpenTick = 0;
            ctx.editorOpen.store(false);
            ctx.guiResult.store(1);
            fetchAnd32(ctx.shm->gui.flags,
                       ~static_cast<uint32_t>(kGuiEditorOpen | kGuiDetached | kGuiWindowVisible),
                       std::memory_order_acq_rel);
        } else if (cmd == kGuiCmdShow) {
            // v1.3 detached: show + foreground the floating editor window.
            if (editorOpen && ctx.guiContainer && IsWindow(ctx.guiContainer)) {
                ShowWindow(ctx.guiContainer, SW_SHOWNORMAL);
                SetWindowPos(ctx.guiContainer, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(ctx.guiContainer);
                if (ctx.shm) {
                    fetchOr32(ctx.shm->gui.flags, kGuiWindowVisible, std::memory_order_acq_rel);
                }
                JPB_HLOG("gui: detached window shown/foreground hwnd=%p",
                         static_cast<void*>(ctx.guiContainer));
                ctx.guiResult.store(1);
            } else {
                ctx.guiResult.store(0);
            }
        } else if (cmd == kGuiCmdHide) {
            if (ctx.guiContainer && IsWindow(ctx.guiContainer)) {
                ShowWindow(ctx.guiContainer, SW_HIDE);
                if (ctx.shm) {
                    fetchAnd32(ctx.shm->gui.flags, ~static_cast<uint32_t>(kGuiWindowVisible),
                               std::memory_order_acq_rel);
                }
                JPB_HLOG("gui: detached window hidden hwnd=%p", static_cast<void*>(ctx.guiContainer));
            }
            ctx.guiResult.store(1);
        } else if (cmd == kGuiCmdResize) {
            const int rw = ctx.guiResizeW;
            const int rh = ctx.guiResizeH;
            if (rw > 0 && rh > 0) {
                ctx.guiRectLeft.store(0);
                ctx.guiRectTop.store(0);
                ctx.guiRectRight.store(rw);
                ctx.guiRectBottom.store(rh);
                if (ctx.shm) {
                    GuiChannel& g = ctx.shm->gui;
                    g.width = rw;
                    g.height = rh;
                    g.right = g.left + rw;
                    g.bottom = g.top + rh;
                    fetchOr32(g.flags, kGuiRectValid, std::memory_order_acq_rel);
                }
                if (ctx.guiContainer && IsWindow(ctx.guiContainer)) {
                    if (ctx.guiDetached) {
                        resizeDetachedWindow(ctx.guiContainer, rw, rh);
                    } else {
                        SetWindowPos(ctx.guiContainer, nullptr, 0, 0, rw, rh,
                                     SWP_NOZORDER | SWP_NOACTIVATE);
                    }
                    RedrawWindow(ctx.guiContainer, nullptr, nullptr,
                                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
                    JPB_HLOG("gui: host resize container=%p -> %dx%d detached=%d",
                             static_cast<void*>(ctx.guiContainer), rw, rh, ctx.guiDetached ? 1 : 0);
                }
                if (editorOpen && ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
                    DWORD idleCode = 0;
                    JPB_SEH_TRY {
                        ctx.effect->dispatcher(ctx.effect, effEditIdle, 0, 0, nullptr, 0.0f);
                    }
                    JPB_SEH_EXCEPT(idleCode) {
                        guiThreadCrash(ctx, idleCode);
                    }
                }
            }
            ctx.guiResult.store(1);
        } else if (cmd == kGuiCmdIdle) {
            if (editorOpen && ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
                DWORD code = 0;
                JPB_SEH_TRY {
                    ctx.effect->dispatcher(ctx.effect, effEditIdle, 0, 0, nullptr, 0.0f);
                }
                JPB_SEH_EXCEPT(code) {
                    guiThreadCrash(ctx, code);
                    editorOpen = false;
                }
            }
            ctx.guiResult.store(1);
        }
        SetEvent(ctx.guiDoneEvent);
    }

    if (editorOpen && ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
        DWORD code = 0;
        JPB_SEH_TRY {
            ctx.effect->dispatcher(ctx.effect, effEditClose, 0, 0, nullptr, 0.0f);
        }
        JPB_SEH_EXCEPT(code) {
        }
    }
    destroyEditorContainer(ctx);
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
//  Control request execution
// ---------------------------------------------------------------------------
inline void writeCallText(HelperContext& ctx, const char* text) {
    CallChannel& c = ctx.shm->call;
    copyCstr(c.text, sizeof(c.text), text);
}

inline void finishCall(HelperContext& ctx, uint64_t reqSeq, uint32_t state) {
    CallChannel& c = ctx.shm->call;
    store32(c.state, state, std::memory_order_relaxed);
    store64(c.ackSeq, reqSeq, std::memory_order_release);
    if (ctx.ackEvent) SetEvent(ctx.ackEvent);
}

inline bool sendGuiCommand(HelperContext& ctx, int cmd, HWND parent, uint32_t timeoutMs,
                           uint32_t& result) {
    result = 0;
    if (!ctx.guiThread || !ctx.guiWakeEvent || !ctx.guiDoneEvent) return false;
    // Always overwrite: nullptr means "detached" for kGuiCmdOpen.
    ctx.guiParentHwnd = parent;
    ResetEvent(ctx.guiDoneEvent);
    ctx.guiCommand.store(cmd);
    SetEvent(ctx.guiWakeEvent);
    DWORD w = WaitForSingleObject(ctx.guiDoneEvent, timeoutMs);
    if (w != WAIT_OBJECT_0) return false;
    result = ctx.guiResult.load(std::memory_order_acquire);
    return true;
}

inline void serviceControlRequest(HelperContext& ctx) {
    CallChannel& c = ctx.shm->call;
    const uint64_t reqSeq = load64(c.reqSeq, std::memory_order_acquire);
    if (reqSeq == ctx.lastCallSeq) return;
    ctx.lastCallSeq = reqSeq;
    const ULONGLONG callT0 = GetTickCount64();

    const uint32_t kind = load32(c.kind, std::memory_order_relaxed);
    const int32_t opcode = c.opcode;
    const int32_t index = c.index;
    const int64_t value = c.value;
    const float opt = c.opt;
    const uint32_t dataBytes = c.dataBytes;

    int64_t result = 0;
    int32_t result32 = 0;
    uint32_t outBytes = 0;
    char reply[256];
    reply[0] = 0;
    uint32_t finalState = kCallDone;
    bool crashed = false;

    auto appendReply = [&](const char* s) { copyCstr(reply, sizeof(reply), s); };

    if (ctx.pluginDead.load(std::memory_order_acquire) ||
        (kind != static_cast<uint32_t>(CallKind::kQueryStatus) &&
         kind != static_cast<uint32_t>(CallKind::kShutdown) && ctx.shm->header.pluginCrashed)) {
        finalState = kCallCrashed;
        appendReply("plug-in crashed");
    } else if (kind == static_cast<uint32_t>(CallKind::kNone) ||
               kind == static_cast<uint32_t>(CallKind::kQueryStatus)) {
        appendReply("ready");
        result = static_cast<int64_t>(load32(ctx.shm->header.status));
    } else if (kind == static_cast<uint32_t>(CallKind::kShutdown)) {
        ctx.shutdown.store(true);
        appendReply("bye");
        result = 1;
    } else if (!ctx.effect) {
        finalState = kCallError;
        appendReply("plug-in not loaded");
    } else {
        AEffect* e = ctx.effect;
        SharedState& s = *ctx.shm;
        const CallKind ck = static_cast<CallKind>(kind);
        DWORD code = 0;

        JPB_SEH_TRY {
            switch (ck) {
                case CallKind::kClose:
                    e->dispatcher(e, effClose, 0, 0, nullptr, 0.0f);
                    result = 1;
                    break;
                case CallKind::kSetProgram:
                    e->dispatcher(e, effSetProgram, 0, static_cast<VstIntPtr>(value), nullptr, 0.0f);
                    refreshParamSnapshot(ctx);
                    result = 1;
                    break;
                case CallKind::kGetProgram:
                    result = e->dispatcher(e, effGetProgram, 0, 0, nullptr, 0.0f);
                    break;
                case CallKind::kSetSampleRate: {
                    const uint32_t sr = static_cast<uint32_t>(opt > 0 ? opt + 0.5f : 0.0f);
                    if (sr > 0) store32(s.header.sampleRate, sr, std::memory_order_release);
                    e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, opt);
                    refreshParamSnapshot(ctx);
                    result = 1;
                    break;
                }
                case CallKind::kSetBlockSize: {
                    const uint32_t bs = value > 0 ? static_cast<uint32_t>(value) : 1024u;
                    store32(s.header.blockSize, bs, std::memory_order_release);
                    e->dispatcher(e, effSetBlockSize, 0, static_cast<VstIntPtr>(bs), nullptr, 0.0f);
                    result = 1;
                    break;
                }
                case CallKind::kMainsChanged: {
                    // audioActive gates the helper's user-mode request spin:
                    // started -> short spin before sleeping, stopped -> sleep at once.
                    JPB_HLOG("mainsChanged: value=%lld start", static_cast<long long>(value));
                    const ULONGLONG mainT0 = GetTickCount64();
                    ctx.audioActive.store(value != 0, std::memory_order_release);
                    helperSetAudioActive(s, value != 0);
                    if (value != 0) {
                        e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0.0f);
                        const ULONGLONG t1 = GetTickCount64();
                        e->dispatcher(e, effStartProcess, 0, 0, nullptr, 0.0f);
                        const ULONGLONG t2 = GetTickCount64();
                        JPB_HLOG("mainsChanged: value=1 done in %llu ms (effMainsChanged=%llu ms, "
                                 "effStartProcess=%llu ms)",
                                 static_cast<unsigned long long>(t2 - mainT0),
                                 static_cast<unsigned long long>(t1 - mainT0),
                                 static_cast<unsigned long long>(t2 - t1));
                    } else {
                        e->dispatcher(e, effStopProcess, 0, 0, nullptr, 0.0f);
                        e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0.0f);
                        JPB_HLOG("mainsChanged: value=0 done in %llu ms",
                                 static_cast<unsigned long long>(GetTickCount64() - mainT0));
                    }
                    result = 1;
                    break;
                }
                case CallKind::kGetChunk: {
                    void* ptr = nullptr;
                    int64_t n = e->dispatcher(e, effGetChunk, index, 0,
                                              &ptr, 0.0f);
                    s.chunk.index = static_cast<uint32_t>(index);
                    s.chunk.direction = kChunkHelperToHost;
                    s.chunk.reqSeq = reqSeq;
                    s.chunk.doneSeq = reqSeq;
                    if (n > 0 && ptr && ctx.chunk) {
                        uint32_t bytes = static_cast<uint32_t>(n);
                        if (bytes > kChunkCapacity) {
                            bytes = kChunkCapacity;
                            appendReply("chunk truncated to 8 MiB");
                        }
                        std::memcpy(ctx.chunk, ptr, bytes);
                        s.chunk.bytes = bytes;
                        s.chunk.status = 0;
                        outBytes = bytes;
                        result = n;
                        result32 = static_cast<int32_t>(bytes);
                    } else {
                        s.chunk.bytes = 0;
                        s.chunk.status = 1;
                        result = 0;
                        appendReply("no chunk");
                    }
                    break;
                }
                case CallKind::kSetChunk: {
                    uint32_t bytes = std::min<uint32_t>(dataBytes, kChunkCapacity);
                    VstIntPtr ret = e->dispatcher(e, effSetChunk, index,
                                                  static_cast<VstIntPtr>(bytes), ctx.chunk, 0.0f);
                    s.chunk.index = static_cast<uint32_t>(index);
                    s.chunk.direction = kChunkHostToHelper;
                    s.chunk.reqSeq = reqSeq;
                    s.chunk.doneSeq = reqSeq;
                    s.chunk.bytes = bytes;
                    s.chunk.status = static_cast<uint32_t>(ret != 0 ? 0 : 1);
                    refreshParamSnapshot(ctx);
                    result = ret;
                    break;
                }
                case CallKind::kCanBeAutomated:
                    result = e->dispatcher(e, effCanBeAutomated, index, 0, nullptr, 0.0f);
                    break;
                case CallKind::kGetProgramName:
                case CallKind::kSetProgramName:
                case CallKind::kGetProgramNameIndexed: {
                    char buf[64]{};
                    if (ck == CallKind::kGetProgramName) {
                        e->dispatcher(e, effGetProgramName, 0, 0, buf, 0.0f);
                        copyCstr(reply, sizeof(reply), buf);
                    } else if (ck == CallKind::kSetProgramName) {
                        c.inText[63] = 0;
                        e->dispatcher(e, effSetProgramName, 0, 0, c.inText, 0.0f);
                        result = 1;
                    } else {
                        result = e->dispatcher(e, effGetProgramNameIndexed, index, 0, buf, 0.0f);
                        copyCstr(reply, sizeof(reply), buf);
                    }
                    break;
                }
                case CallKind::kGetParamName:
                case CallKind::kGetParamLabel:
                case CallKind::kGetParamDisplay: {
                    char buf[64]{};
                    VstInt32 op = (ck == CallKind::kGetParamName)    ? effGetParamName
                                  : (ck == CallKind::kGetParamLabel) ? effGetParamLabel
                                                                      : effGetParamDisplay;
                    if (index >= 0 && static_cast<uint32_t>(index) < ctx.numParams) {
                        e->dispatcher(e, op, index, 0, buf, 0.0f);
                    }
                    copyCstr(reply, sizeof(reply), buf);
                    result = 1;
                    break;
                }
                case CallKind::kGetParamMetaAll: {
                    const uint32_t np = ctx.numParams;
                    if (ctx.chunk) {
                        ParamMetaRecord* recs = reinterpret_cast<ParamMetaRecord*>(ctx.chunk);
                        for (uint32_t i = 0; i < np; ++i) {
                            ParamMetaRecord r{};
                            r.index = i;
                            r.stepCount = 0;
                            r.minInteger = 0;
                            r.maxInteger = 0;
                            char nbuf[32]{};
                            char lbuf[32]{};
                            char dbuf[32]{};
                            e->dispatcher(e, effGetParamName, static_cast<VstInt32>(i), 0, nbuf, 0.0f);
                            e->dispatcher(e, effGetParamLabel, static_cast<VstInt32>(i), 0, lbuf, 0.0f);
                            e->dispatcher(e, effGetParamDisplay, static_cast<VstInt32>(i), 0, dbuf, 0.0f);
                            copyCstr(r.name, sizeof(r.name), nbuf);
                            copyCstr(r.label, sizeof(r.label), lbuf);
                            copyCstr(r.display, sizeof(r.display), dbuf);
                            VstParameterProperties props{};
                            VstIntPtr pr = e->dispatcher(e, effGetParameterProperties,
                                                         static_cast<VstInt32>(i), 0, &props, 0.0f);
                            if (pr > 0) {
                                r.propsValid = 1;
                                r.flags = static_cast<uint32_t>(props.flags);
                                r.minInteger = props.minInteger;
                                r.maxInteger = props.maxInteger;
                                copyCstr(r.shortLabel, sizeof(r.shortLabel), props.shortLabel);
                                if (props.flags & kVstParameterIsSwitch) {
                                    r.stepCount = 1;
                                } else if (props.flags & kVstParameterUsesIntegerMinMax) {
                                    int32_t steps = props.maxInteger - props.minInteger;
                                    r.stepCount = steps > 0 ? steps : 0;
                                } else {
                                    r.stepCount = 0;
                                }
                            }
                            r.canAutomate = e->dispatcher(e, effCanBeAutomated,
                                                          static_cast<VstInt32>(i), 0, nullptr,
                                                          0.0f) != 0
                                                ? 1u
                                                : 0u;
                            recs[i] = r;
                        }
                        outBytes = np * static_cast<uint32_t>(sizeof(ParamMetaRecord));
                        s.chunk.direction = kChunkHelperToHost;
                        s.chunk.bytes = outBytes;
                        s.chunk.reqSeq = reqSeq;
                        s.chunk.doneSeq = reqSeq;
                        s.chunk.status = 0;
                        result = static_cast<int64_t>(np);
                    }
                    break;
                }
                case CallKind::kSetParam: {
                    if (index >= 0 && static_cast<uint32_t>(index) < ctx.numParams) {
                        const float v = clamp01(opt);
                        e->setParameter(e, index, v);
                        s.params.values[index] = v;
                        fetchAdd64(s.params.version, 1, std::memory_order_acq_rel);
                        result = 1;
                    }
                    break;
                }
                case CallKind::kSetParamBulk: {
                    if (ctx.chunk) {
                        uint32_t count = std::min<uint32_t>(dataBytes / sizeof(float), ctx.numParams);
                        const float* vals = reinterpret_cast<const float*>(ctx.chunk);
                        for (uint32_t i = 0; i < count; ++i) {
                            const float v = clamp01(vals[i]);
                            e->setParameter(e, static_cast<VstInt32>(i), v);
                            s.params.values[i] = v;
                        }
                        fetchAdd64(s.params.version, 1, std::memory_order_acq_rel);
                        result = static_cast<int64_t>(count);
                    }
                    break;
                }
                case CallKind::kRefreshParams:
                    refreshParamSnapshot(ctx);
                    result = static_cast<int64_t>(ctx.numParams);
                    break;
                case CallKind::kString2Param: {
                    if (index >= 0 && static_cast<uint32_t>(index) < ctx.numParams) {
                        c.inText[63] = 0;
                        result = e->dispatcher(e, effString2Parameter, index, 0, c.inText, 0.0f);
                        if (result != 0) {
                            float v = clamp01(e->getParameter(e, index));
                            s.params.values[index] = v;
                            fetchAdd64(s.params.version, 1, std::memory_order_acq_rel);
                        }
                    }
                    break;
                }
                case CallKind::kGetEffectName:
                case CallKind::kGetVendorString:
                case CallKind::kGetProductString:
                case CallKind::kCanDo: {
                    char buf[128]{};
                    if (ck == CallKind::kCanDo) {
                        c.inText[63] = 0;
                        result = e->dispatcher(e, effCanDo, 0, 0, c.inText, 0.0f);
                    } else {
                        VstInt32 op = (ck == CallKind::kGetEffectName)       ? effGetEffectName
                                      : (ck == CallKind::kGetVendorString)   ? effGetVendorString
                                                                             : effGetProductString;
                        e->dispatcher(e, op, 0, 0, buf, 0.0f);
                        copyCstr(reply, sizeof(reply), buf);
                        result = 1;
                    }
                    break;
                }
                case CallKind::kGetVendorVersion:
                    result = e->dispatcher(e, effGetVendorVersion, 0, 0, nullptr, 0.0f);
                    break;
                case CallKind::kGetTailSize:
                    result = e->dispatcher(e, effGetTailSize, 0, 0, nullptr, 0.0f);
                    break;
                case CallKind::kGetParameterProperties: {
                    VstParameterProperties props{};
                    result = e->dispatcher(e, effGetParameterProperties, index, 0, &props, 0.0f);
                    if (result != 0 && ctx.chunk) {
                        std::memcpy(ctx.chunk, &props, sizeof(props));
                        outBytes = static_cast<uint32_t>(sizeof(props));
                        s.chunk.direction = kChunkHelperToHost;
                        s.chunk.bytes = outBytes;
                        s.chunk.reqSeq = reqSeq;
                        s.chunk.doneSeq = reqSeq;
                    }
                    break;
                }
                case CallKind::kGetVstVersion:
                    result = e->dispatcher(e, effGetVstVersion, 0, 0, nullptr, 0.0f);
                    break;
                case CallKind::kGetPlugCategory:
                    result = e->dispatcher(e, effGetPlugCategory, 0, 0, nullptr, 0.0f);
                    break;
                case CallKind::kEditGetRect: {
                    void* rectPtr = nullptr;
                    e->dispatcher(e, effEditGetRect, 0, 0, &rectPtr, 0.0f);
                    if (rectPtr) {
                        ERect* r = reinterpret_cast<ERect*>(rectPtr);
                        s.gui.top = r->top;
                        s.gui.left = r->left;
                        s.gui.bottom = r->bottom;
                        s.gui.right = r->right;
                        s.gui.width = static_cast<int32_t>(r->right) - static_cast<int32_t>(r->left);
                        s.gui.height = static_cast<int32_t>(r->bottom) - static_cast<int32_t>(r->top);
                        fetchOr32(s.gui.flags, kGuiRectValid, std::memory_order_acq_rel);
                        result32 = s.gui.width;
                        result = s.gui.height;
                    }
                    break;
                }
                case CallKind::kEditOpen: {
                    HWND parent = reinterpret_cast<HWND>(static_cast<uintptr_t>(value));
                    uint32_t ok = 0;
                    // Keep the helper-side wait shorter than the host control
                    // timeout (5 s default) so a slow plug-in UI init returns a
                    // clean error instead of marking the whole bridge faulted.
                    bool sent = sendGuiCommand(ctx, kGuiCmdOpen, parent, 4000, ok);
                    JPB_HLOG("editOpen: parent=%p sent=%d ok=%u", static_cast<void*>(parent),
                             sent ? 1 : 0, ok);
                    if (!sent) {
                        finalState = kCallError;
                        appendReply("editor open timeout");
                        result = 0;
                    } else if (!ok) {
                        appendReply("effEditOpen failed");
                        result = 0;
                    } else {
                        result = 1;
                    }
                    break;
                }
                case CallKind::kEditClose: {
                    uint32_t ok = 0;
                    bool sent = sendGuiCommand(ctx, kGuiCmdClose, nullptr, 5000, ok);
                    fetchAnd32(s.gui.flags,
                               ~static_cast<uint32_t>(kGuiEditorOpen | kGuiDetached | kGuiWindowVisible));
                    result = (sent && ok) ? 1 : 0;
                    if (!sent) appendReply("editor close timeout");
                    break;
                }
                case CallKind::kEditShow: {
                    // v1.3 stable mode: open the detached editor if needed, then
                    // show + foreground its floating window.
                    uint32_t ok = 0;
                    bool sent = false;
                    if (!ctx.editorOpen.load(std::memory_order_acquire)) {
                        sent = sendGuiCommand(ctx, kGuiCmdOpen, nullptr, 4000, ok);
                    } else {
                        sent = sendGuiCommand(ctx, kGuiCmdShow, nullptr, 2000, ok);
                    }
                    JPB_HLOG("editShow: sent=%d ok=%u", sent ? 1 : 0, ok ? 1u : 0u);
                    result = (sent && ok) ? 1 : 0;
                    if (!sent) {
                        finalState = kCallError;
                        appendReply("editor show timeout");
                    }
                    break;
                }
                case CallKind::kEditHide: {
                    uint32_t ok = 0;
                    bool sent = sendGuiCommand(ctx, kGuiCmdHide, nullptr, 2000, ok);
                    JPB_HLOG("editHide: sent=%d ok=%u", sent ? 1 : 0, ok ? 1u : 0u);
                    result = (sent && ok) ? 1 : 0;
                    break;
                }
                case CallKind::kEditResize: {
                    // index = width, value = height (IPlugView::onSize from the host)
                    ctx.guiResizeW = index;
                    ctx.guiResizeH = static_cast<int32_t>(value);
                    uint32_t ok = 0;
                    bool sent = sendGuiCommand(ctx, kGuiCmdResize, nullptr, 2000, ok);
                    JPB_HLOG("editResize: %dx%d sent=%d ok=%u", index,
                             static_cast<int>(value), sent ? 1 : 0, ok);
                    result = (sent && ok) ? 1 : 0;
                    if (!sent) appendReply("editor resize timeout");
                    break;
                }
                case CallKind::kEditIdle: {
                    uint32_t ok = 0;
                    bool sent = sendGuiCommand(ctx, kGuiCmdIdle, nullptr, 3000, ok);
                    result = (sent && ok) ? 1 : 0;
                    break;
                }
                case CallKind::kEditKeyDown:
                case CallKind::kEditKeyUp: {
                    const VstInt32 op = (ck == CallKind::kEditKeyDown) ? effEditKeyDown : effEditKeyUp;
                    result = e->dispatcher(e, op, index, static_cast<VstIntPtr>(value), nullptr, opt);
                    break;
                }
                case CallKind::kSetBypass:
                    e->dispatcher(e, effSetBypass, 0, static_cast<VstIntPtr>(value), nullptr, 0.0f);
                    result = 1;
                    break;
                case CallKind::kGetInitialDelay:
                    result = e->initialDelay;
                    break;
                case CallKind::kRawDispatcher: {
                    if (opcode < 0) {
                        finalState = kCallError;
                        appendReply("invalid raw opcode");
                        break;
                    }
                    char buf[160]{};
                    const bool stringOp =
                        opcode == effGetEffectName || opcode == effGetVendorString ||
                        opcode == effGetProductString || opcode == effCanDo ||
                        opcode == effGetProgramName;
                    void* ptr = nullptr;
                    if (stringOp) {
                        if (ctx.chunk) {
                            uint32_t n = std::min<uint32_t>(dataBytes, sizeof(buf) - 1);
                            std::memcpy(buf, ctx.chunk, n);
                            buf[n] = 0;
                        }
                        ptr = buf;
                    } else if (dataBytes > 0) {
                        ptr = ctx.chunk;
                    }
                    result = e->dispatcher(e, opcode, index, static_cast<VstIntPtr>(value), ptr, opt);
                    if (stringOp) copyCstr(reply, sizeof(reply), buf);
                    break;
                }
                default:
                    finalState = kCallError;
                    appendReply("unknown control kind");
                    break;
            }
        }
        JPB_SEH_EXCEPT(code) {
            crashed = true;
        }

        if (crashed || code != 0) {
            const uint32_t exc = static_cast<uint32_t>(code);
            ctx.pluginDead.store(true, std::memory_order_release);
            ctx.shm->header.pluginCrashed = 1;
            fetchOr32(ctx.shm->header.status, kStCrashed | kStError, std::memory_order_acq_rel);
            finalState = kCallCrashed;
            result = 0;
            outBytes = 0;
            char sbuf[64];
            std::snprintf(sbuf, sizeof(sbuf), "SEH 0x%08lX", static_cast<unsigned long>(exc));
            appendReply(sbuf);
        }
    }

    // publish response
    const ULONGLONG callMs = GetTickCount64() - callT0;
    if (callMs >= 250) {
        JPB_HLOG("slow control call: kind=%u index=%d took %llu ms (state=%u)", kind,
                 index, static_cast<unsigned long long>(callMs), finalState);
    }
    c.result = result;
    c.result32 = result32;
    c.dataBytes = outBytes;
    writeCallText(ctx, reply);
    finishCall(ctx, reqSeq, finalState);
    (void)opcode;
    (void)dataBytes;
    (void)opt;
    (void)value;
    (void)index;
}

// ---------------------------------------------------------------------------
//  Probe mode
// ---------------------------------------------------------------------------
struct ProbeResult {
    bool ok = false;
    bool crash = false;
    std::string error;
    std::string arch;
    std::string dll;
    std::string name;
    std::string vendor;
    std::string product;
    std::string category;
    int32_t plugCategory = 0;
    int32_t uniqueID = 0;
    int32_t version = 0;
    int32_t vendorVersion = 0;
    int32_t numParams = 0;
    int32_t numPrograms = 0;
    int32_t numInputs = 0;
    int32_t numOutputs = 0;
    uint32_t flags = 0;
    int32_t initialDelay = 0;
    int32_t tailSize = 0;
    int32_t vstVersion = 0;
    bool hasEditor = false;
    bool isSynth = false;
    bool canReplacing = false;
    bool canDouble = false;
};

static std::string g_probeDirAnsi;

inline VstTimeInfo& probeTimeInfo() {
    static VstTimeInfo ti = [] {
        VstTimeInfo t{};
        t.samplePos = 0.0;
        t.sampleRate = 48000.0;
        t.nanoSeconds = 0.0;
        t.ppqPos = 0.0;
        t.tempo = 120.0;
        t.barStartPos = 0.0;
        t.timeSigNumerator = 4;
        t.timeSigDenominator = 4;
        t.flags = kVstTempoValid | kVstPpqPosValid | kVstBarsValid | kVstTimeSigValid |
                  kVstNanosValid;
        return t;
    }();
    return ti;
}

inline VstIntPtr JPB_VST_CALLBACK probeAudioMaster(AEffect* effect, VstInt32 opcode, VstInt32 index,
                                                    VstIntPtr value, void* ptr, float opt) {
    (void)index;
    (void)value;
    (void)opt;
    switch (opcode) {
        case audioMasterVersion: return 2400;
        case audioMasterIdle: return 0;
        // Returning 0 here crashes many VST2 plug-ins that dereference the
        // time-info pointer during effOpen. Provide a real static snapshot.
        case audioMasterGetTime: return reinterpret_cast<VstIntPtr>(&probeTimeInfo());
        case audioMasterGetSampleRate: return 48000;
        case audioMasterGetBlockSize: return 1024;
        case audioMasterGetInputLatency:
        case audioMasterGetOutputLatency: return 0;
        case audioMasterGetCurrentProcessLevel: return kVstProcessLevelRealtime;
        case audioMasterGetAutomationState: return 1;
        case audioMasterGetLanguage: return kVstLangEnglish;
        case audioMasterWantMidi: return 1;
        case audioMasterProcessEvents: return 1;
        case audioMasterIOChanged: return 1;
        case audioMasterSizeWindow: return 1;
        case audioMasterUpdateDisplay: return 0;
        case audioMasterBeginEdit:
        case audioMasterEndEdit: return 0;
        case audioMasterPinConnected: return 0;
        case audioMasterNeedIdle: return 1;
        case audioMasterGetNumAutomatableParameters:
            return effect ? effect->numParams : 0;
        case audioMasterGetParameterQuantization: return 1;
        case audioMasterWillReplaceOrAccumulate: return 1;
        case audioMasterGetVendorString:
            if (ptr) copyCstr(static_cast<char*>(ptr), 64, "JasonPark Bridge Probe");
            return 1;
        case audioMasterGetProductString:
            if (ptr) copyCstr(static_cast<char*>(ptr), 64, "JasonPark Bridge Probe");
            return 1;
        case audioMasterGetVendorVersion: return 1000;
        case audioMasterCanDo:
            return canDoSupported(static_cast<const char*>(ptr)) ? 1 : 0;
        case audioMasterGetDirectory:
            return reinterpret_cast<VstIntPtr>(g_probeDirAnsi.c_str());
        case audioMasterCurrentId:
            return effect ? static_cast<VstIntPtr>(effect->uniqueID) : 0;
        default: return 0;
    }
}

inline std::string probeJson(const ProbeResult& r) {
    std::string j;
    j.reserve(1024);
    j += "{";
    j += std::string("\"ok\":") + (r.ok ? "true" : "false") + ",";
    j += std::string("\"crash\":") + (r.crash ? "true" : "false") + ",";
    j += "\"arch\":\"" + jsonEscape(r.arch) + "\",";
    j += "\"dll\":\"" + jsonEscape(r.dll) + "\",";
    j += "\"name\":\"" + jsonEscape(r.name) + "\",";
    j += "\"vendor\":\"" + jsonEscape(r.vendor) + "\",";
    j += "\"product\":\"" + jsonEscape(r.product) + "\",";
    j += "\"category\":\"" + jsonEscape(r.category) + "\",";
    j += "\"plugCategory\":" + std::to_string(r.plugCategory) + ",";
    j += "\"uniqueID\":" + std::to_string(r.uniqueID) + ",";
    j += "\"version\":" + std::to_string(r.version) + ",";
    j += "\"vendorVersion\":" + std::to_string(r.vendorVersion) + ",";
    j += "\"numParams\":" + std::to_string(r.numParams) + ",";
    j += "\"numPrograms\":" + std::to_string(r.numPrograms) + ",";
    j += "\"numInputs\":" + std::to_string(r.numInputs) + ",";
    j += "\"numOutputs\":" + std::to_string(r.numOutputs) + ",";
    j += "\"flags\":" + std::to_string(r.flags) + ",";
    j += "\"initialDelay\":" + std::to_string(r.initialDelay) + ",";
    j += "\"tailSize\":" + std::to_string(r.tailSize) + ",";
    j += "\"vstVersion\":" + std::to_string(r.vstVersion) + ",";
    j += std::string("\"hasEditor\":") + (r.hasEditor ? "true" : "false") + ",";
    j += std::string("\"isSynth\":") + (r.isSynth ? "true" : "false") + ",";
    j += std::string("\"canReplacing\":") + (r.canReplacing ? "true" : "false") + ",";
    j += std::string("\"canDouble\":") + (r.canDouble ? "true" : "false") + ",";
    j += "\"error\":\"" + jsonEscape(r.error) + "\"";
    j += "}";
    return j;
}

struct ProbeRawMeta {
    char name[64];
    char vendor[96];
    char product[96];
    int64_t vendorVersion;
    int64_t category;
    int64_t tailSize;
    int64_t vstVersion;
    int64_t numParams;
    int64_t numPrograms;
    int64_t numInputs;
    int64_t numOutputs;
    int64_t uniqueID;
    int64_t version;
    int64_t initialDelay;
    uint32_t flags;
    bool canReplacing;
    bool canDouble;
};

inline bool sehProbeReadMeta(AEffect* eff, ProbeRawMeta& out, DWORD& code) {
    code = 0;
    bool ok = true;
    JPB_SEH_TRY {
        eff->dispatcher(eff, effOpen, 0, 0, nullptr, 0.0f);
        eff->dispatcher(eff, effGetEffectName, 0, 0, out.name, 0.0f);
        eff->dispatcher(eff, effGetVendorString, 0, 0, out.vendor, 0.0f);
        eff->dispatcher(eff, effGetProductString, 0, 0, out.product, 0.0f);
        out.vendorVersion = eff->dispatcher(eff, effGetVendorVersion, 0, 0, nullptr, 0.0f);
        out.category = eff->dispatcher(eff, effGetPlugCategory, 0, 0, nullptr, 0.0f);
        out.tailSize = eff->dispatcher(eff, effGetTailSize, 0, 0, nullptr, 0.0f);
        out.vstVersion = eff->dispatcher(eff, effGetVstVersion, 0, 0, nullptr, 0.0f);
        out.numParams = eff->numParams;
        out.numPrograms = eff->numPrograms;
        out.numInputs = eff->numInputs;
        out.numOutputs = eff->numOutputs;
        out.uniqueID = eff->uniqueID;
        out.version = eff->version;
        out.initialDelay = eff->initialDelay;
        out.flags = static_cast<uint32_t>(eff->flags);
        out.canReplacing = eff->processReplacing != nullptr;
        out.canDouble = eff->processDoubleReplacing != nullptr &&
                        (eff->flags & effFlagsCanDoubleReplacing) != 0;
        eff->dispatcher(eff, effClose, 0, 0, nullptr, 0.0f);
    }
    JPB_SEH_EXCEPT(code) { ok = false; }
    return ok && code == 0;
}

inline ProbeResult runProbeBody(const std::wstring& dllPath) {
    ProbeResult r;
    r.dll = wideToUtf8(dllPath);
#if defined(JPB_HELPER_X64)
    r.arch = "x64";
#else
    r.arch = "x86";
#endif
    std::wstring dir = directoryOf(dllPath);
    g_probeDirAnsi = wideToAnsi(dir);
    SetDllDirectoryW(dir.c_str());

    DWORD code = 0;
    HMODULE mod = sehLoadLibraryW(dllPath.c_str(), code);
    if (code != 0) {
        r.crash = true;
        r.error = formatSeh(code);
        return r;
    }
    if (!mod) {
        r.error = "LoadLibrary failed (error " + std::to_string(GetLastError()) + ")";
        return r;
    }

    FARPROC procRaw = GetProcAddress(mod, "VSTPluginMain");
    if (!procRaw) procRaw = GetProcAddress(mod, "main");
    if (!procRaw) {
        r.error = "VSTPluginMain / main export not found";
        FreeLibrary(mod);
        return r;
    }
    VstPluginMainProc proc = nullptr;
    std::memcpy(&proc, &procRaw, sizeof(proc));

    AEffect* eff = sehCallEntry(proc, probeAudioMaster, code);
    if (code != 0) {
        r.crash = true;
        r.error = formatSeh(code);
        FreeLibrary(mod);
        return r;
    }
    if (!eff || eff->magic != kEffectMagic || !eff->dispatcher) {
        r.error = "VSTPluginMain returned an invalid AEffect";
        FreeLibrary(mod);
        return r;
    }

    // Read metadata inside SEH (POD-only helper)
    ProbeRawMeta raw{};
    if (!sehProbeReadMeta(eff, raw, code)) {
        r.crash = true;
        r.error = formatSeh(code);
        FreeLibrary(mod);
        return r;
    }
    raw.name[sizeof(raw.name) - 1] = 0;
    raw.vendor[sizeof(raw.vendor) - 1] = 0;
    raw.product[sizeof(raw.product) - 1] = 0;

    r.name = ansiToUtf8(raw.name);
    if (r.name.empty()) r.name = fileStemUtf8(dllPath);
    r.vendor = ansiToUtf8(raw.vendor);
    if (r.vendor.empty()) r.vendor = "Unknown";
    r.product = ansiToUtf8(raw.product);
    r.plugCategory = static_cast<int32_t>(raw.category);
    r.isSynth = (raw.flags & static_cast<uint32_t>(effFlagsIsSynth)) != 0 ||
                r.plugCategory == kPlugCategSynth;
    r.category = vst3CategoriesFromVst2(r.plugCategory, r.isSynth);
    r.uniqueID = static_cast<int32_t>(raw.uniqueID);
    r.version = static_cast<int32_t>(raw.version);
    r.vendorVersion = static_cast<int32_t>(raw.vendorVersion);
    r.numParams = static_cast<int32_t>(raw.numParams);
    r.numPrograms = static_cast<int32_t>(raw.numPrograms);
    r.numInputs = static_cast<int32_t>(raw.numInputs);
    r.numOutputs = static_cast<int32_t>(raw.numOutputs);
    r.flags = raw.flags;
    r.initialDelay = static_cast<int32_t>(raw.initialDelay);
    r.tailSize = static_cast<int32_t>(raw.tailSize);
    r.vstVersion = static_cast<int32_t>(raw.vstVersion);
    r.hasEditor = (raw.flags & static_cast<uint32_t>(effFlagsHasEditor)) != 0;
    r.canReplacing = raw.canReplacing;
    r.canDouble = raw.canDouble;
    r.ok = true;

    FreeLibrary(mod);
    return r;
}

struct ProbeWatchdog {
    std::atomic<bool> done{false};
    DWORD timeoutMs = kProbeTimeoutMs;
};

inline DWORD WINAPI probeWatchdogProc(LPVOID param) {
    ProbeWatchdog* wd = reinterpret_cast<ProbeWatchdog*>(param);
    const ULONGLONG start = GetTickCount64();
    while (!wd->done.load(std::memory_order_acquire)) {
        if (GetTickCount64() - start >= wd->timeoutMs) {
            // Hard kill: the probe process exists only for this DLL.
            TerminateProcess(GetCurrentProcess(), 5);
            return 0;
        }
        Sleep(20);
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  Wide command-line parsing
// ---------------------------------------------------------------------------
struct Args {
    bool probe = false;
    std::wstring shmName;
    std::wstring reqEventName;
    std::wstring ackEventName;
    std::wstring dllPath;
    uint32_t parentPid = 0;
    uint32_t timeoutMs = kProbeTimeoutMs;
};

inline bool parseArgs(Args& a) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    for (int i = 1; i < argc; ++i) {
        std::wstring s = argv[i];
        auto next = [&](std::wstring& out) -> bool {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        if (s == L"--probe") a.probe = true;
        else if (s == L"--shm") { if (!next(a.shmName)) return false; }
        else if (s == L"--req") { if (!next(a.reqEventName)) return false; }
        else if (s == L"--ack") { if (!next(a.ackEventName)) return false; }
        else if (s == L"--dll") { if (!next(a.dllPath)) return false; }
        else if (s == L"--parent-pid") {
            std::wstring v;
            if (!next(v)) return false;
            a.parentPid = static_cast<uint32_t>(_wtoi(v.c_str()));
        } else if (s == L"--timeout") {
            std::wstring v;
            if (!next(v)) return false;
            a.timeoutMs = static_cast<uint32_t>(_wtoi(v.c_str()));
            if (a.timeoutMs < 100) a.timeoutMs = 100;
        }
    }
    LocalFree(argv);
    if (a.dllPath.empty()) return false;
    if (!a.probe && (a.shmName.empty() || a.reqEventName.empty() || a.ackEventName.empty())) {
        // Allow Probe64 to be launched as a helper without --probe? No: helper
        // mode always requires shm arguments.
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
//  Helper mode entry
// ---------------------------------------------------------------------------
// v1.3: the helper's main thread is the thread that called VSTPluginMain /
// effOpen, i.e. the plug-in's "host main thread". Real hosts pump messages on
// that thread, and some plug-ins (SynthEdit based ones such as Memorymoon
// create hidden notify windows there) rely on it. Pump everything that was
// posted to a window owned by this thread.
inline void pumpControlThreadMessages() {
    MSG msg;
    int n = 0;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (++n >= 64) break;  // keep the control loop responsive
    }
}

inline int runHelperMode(const Args& args) {
    HelperContext ctx;
    ctx.dllPath = args.dllPath;
    g_ctx = &ctx;
    // Give the plug-in the same COM apartment a normal host main thread has.
    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    ctx.shmMapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, args.shmName.c_str());
    if (!ctx.shmMapping) return 1;
    ctx.shm = static_cast<SharedState*>(
        MapViewOfFile(ctx.shmMapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(SharedState)));
    if (!ctx.shm) return 1;
    if (!validateSharedState(*ctx.shm)) return 1;

    std::wstring chunkName = args.shmName + L"_chunk";
    ctx.chunkMapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, chunkName.c_str());
    if (ctx.chunkMapping) {
        ctx.chunk = static_cast<uint8_t*>(
            MapViewOfFile(ctx.chunkMapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kChunkCapacity));
    }

    std::wstring audioReqName = args.shmName + L"_areq";
    std::wstring audioAckName = args.shmName + L"_aack";
    std::wstring guiReqName = args.shmName + L"_greq";

    ctx.reqEvent = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, args.reqEventName.c_str());
    ctx.ackEvent = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, args.ackEventName.c_str());
    ctx.audioReqEvent = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, audioReqName.c_str());
    ctx.audioAckEvent = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, audioAckName.c_str());
    ctx.guiReqEvent = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, guiReqName.c_str());

    if (!ctx.reqEvent || !ctx.ackEvent || !ctx.audioReqEvent || !ctx.audioAckEvent) return 1;

    // Parent watchdog handle: when the DAW dies this handle becomes signaled.
    ctx.parentProcess = OpenProcess(SYNCHRONIZE, FALSE, args.parentPid);
    if (!ctx.parentProcess && args.parentPid != 0) {
        // Access denied (e.g. protected / elevated host) must not prevent the
        // helper from working: the wrapper's Job object (KILL_ON_JOB_CLOSE)
        // still guarantees the helper dies with the DAW process.
        JPB_HLOG("OpenProcess(parent %u) failed err=%lu; continuing without watchdog",
                 args.parentPid, static_cast<unsigned long>(GetLastError()));
    }

    ctx.stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ctx.audioStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ctx.guiWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ctx.guiDoneEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    SharedState& s = *ctx.shm;
    s.header.helperPid = static_cast<uint32_t>(GetCurrentProcessId());
    s.header.bootTickMs = GetTickCount64();
    store64(s.header.heartbeat, 0, std::memory_order_relaxed);
    store32(s.header.state, kStateLoading, std::memory_order_release);

    // GUI + audio threads exist even if loading fails, so control RPCs that
    // arrive while the plug-in is failing get quick answers.
    ctx.guiThread = CreateThread(nullptr, 0, guiThreadProc, &ctx, 0, nullptr);

    std::string err;
    bool crash = false;
    bool loaded = loadPlugin(ctx, err, crash);

    if (!loaded) {
        std::string msg = err.empty() ? "plug-in load failed" : err;
        writeCallText(ctx, msg.c_str());
        if (crash) {
            s.header.pluginCrashed = 1;
            fetchOr32(s.header.status, kStCrashed | kStError, std::memory_order_acq_rel);
        }
        fetchOr32(s.header.status, kStError, std::memory_order_acq_rel);
        JPB_HLOG("plugin load failed: %s", msg.c_str());
        store32(s.header.state, kStateFailed, std::memory_order_release);
        ctx.pluginDead.store(true, std::memory_order_release);
        if (ctx.ackEvent) SetEvent(ctx.ackEvent);  // wake host waiting for init
    } else {
        store32(s.header.state, kStateReady, std::memory_order_release);
        if (ctx.ackEvent) SetEvent(ctx.ackEvent);
        JPB_HLOG("plugin ready: params=%u programs=%u in=%u out=%u synth=%d editor=%d", ctx.numParams,
                 static_cast<uint32_t>(std::max(0, ctx.effect ? ctx.effect->numPrograms : 0)),
                 static_cast<uint32_t>(std::max(0, ctx.effect ? ctx.effect->numInputs : 0)),
                 static_cast<uint32_t>(std::max(0, ctx.effect ? ctx.effect->numOutputs : 0)),
                 ctx.isSynth ? 1 : 0, ctx.hasEditor ? 1 : 0);
        ctx.audioThread = CreateThread(nullptr, 0, audioThreadProc, &ctx, 0, nullptr);
    }

    // ---- control loop + parent watchdog + heartbeat -----------------------
    HANDLE waitHandles[3] = {ctx.reqEvent, ctx.stopEvent, ctx.parentProcess};
    const int handleCount = ctx.parentProcess ? 3 : 2;
    if (ctx.parentProcess) {
        waitHandles[0] = ctx.reqEvent;
        waitHandles[1] = ctx.stopEvent;
        waitHandles[2] = ctx.parentProcess;
    } else {
        waitHandles[0] = ctx.reqEvent;
        waitHandles[1] = ctx.stopEvent;
    }

    bool parentGone = false;
    for (;;) {
        // v1.3: pump messages posted to windows owned by this thread (the
        // plug-in's "host main thread") while waiting for control requests.
        DWORD w = MsgWaitForMultipleObjectsEx(static_cast<DWORD>(handleCount), waitHandles, 500,
                                              QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (w == WAIT_OBJECT_0 + static_cast<DWORD>(handleCount)) {
            pumpControlThreadMessages();
            continue;
        }
        if (w == WAIT_TIMEOUT) {
            store64(s.header.heartbeat, GetTickCount64() - s.header.bootTickMs,
                    std::memory_order_relaxed);
            continue;
        }
        if (w == WAIT_OBJECT_0 + 1) break;  // explicit stop
        if (ctx.parentProcess && w == WAIT_OBJECT_0 + 2) {
            parentGone = true;
            break;
        }
        if (w == WAIT_OBJECT_0) {
            serviceControlRequest(ctx);
            if (ctx.shutdown.load(std::memory_order_acquire)) break;
            pumpControlThreadMessages();
            continue;
        }
        break;  // WAIT_FAILED / unexpected: handles closed -> exit, never hang
    }
    (void)parentGone;

    // ---- shutdown ---------------------------------------------------------
    fetchOr32(s.header.status, kStShuttingDown, std::memory_order_acq_rel);
    ctx.shutdown.store(true, std::memory_order_release);
    ctx.audioActive.store(false, std::memory_order_release);
    helperSetAudioActive(s, false);
    SetEvent(ctx.stopEvent);
    if (ctx.audioStopEvent) SetEvent(ctx.audioStopEvent);

    if (ctx.audioThread) {
        WaitForSingleObject(ctx.audioThread, 2000);
        CloseHandle(ctx.audioThread);
        JPB_HLOG("audio handshake: spinBlocks=%llu sleepBlocks=%llu",
                 static_cast<unsigned long long>(load64(s.spin.audioSpinBlocks, std::memory_order_relaxed)),
                 static_cast<unsigned long long>(load64(s.spin.audioSleepBlocks, std::memory_order_relaxed)));
    }
    if (ctx.guiThread) {
        // gui thread waits on stopEvent too; give it time to close editor
        WaitForSingleObject(ctx.guiThread, 3000);
        if (WaitForSingleObject(ctx.guiThread, 0) != WAIT_OBJECT_0) {
            ctx.guiCommand.store(kGuiCmdQuit);
            SetEvent(ctx.guiWakeEvent);
            WaitForSingleObject(ctx.guiThread, 2000);
        }
        CloseHandle(ctx.guiThread);
    }

    if (ctx.effect && !ctx.pluginDead.load(std::memory_order_acquire)) {
        DWORD code = 0;
        AEffect* e = ctx.effect;
        if (e->dispatcher) sehDispatchVoid(e, effClose, 0, 0, nullptr, 0.0f, code);
        ctx.effect = nullptr;
    }
    if (ctx.pluginModule) {
        FreeLibrary(ctx.pluginModule);
        ctx.pluginModule = nullptr;
    }

    store32(s.header.state, kStateClosed, std::memory_order_release);

    if (ctx.chunk) UnmapViewOfFile(ctx.chunk);
    if (ctx.chunkMapping) CloseHandle(ctx.chunkMapping);
    if (ctx.shm) UnmapViewOfFile(ctx.shm);
    if (ctx.shmMapping) CloseHandle(ctx.shmMapping);
    if (ctx.reqEvent) CloseHandle(ctx.reqEvent);
    if (ctx.ackEvent) CloseHandle(ctx.ackEvent);
    if (ctx.audioReqEvent) CloseHandle(ctx.audioReqEvent);
    if (ctx.audioAckEvent) CloseHandle(ctx.audioAckEvent);
    if (ctx.guiReqEvent) CloseHandle(ctx.guiReqEvent);
    if (ctx.parentProcess) CloseHandle(ctx.parentProcess);
    if (ctx.stopEvent) CloseHandle(ctx.stopEvent);
    if (ctx.audioStopEvent) CloseHandle(ctx.audioStopEvent);
    if (ctx.guiWakeEvent) CloseHandle(ctx.guiWakeEvent);
    if (ctx.guiDoneEvent) CloseHandle(ctx.guiDoneEvent);
    g_ctx = nullptr;
    if (SUCCEEDED(comInit)) CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
//  Entry point shared by main_helper32.cpp and main_probe64.cpp
// ---------------------------------------------------------------------------
inline int runHelperMain() {
    Args args;
    if (!parseArgs(args)) {
        std::fputs("{\"ok\":false,\"crash\":false,\"error\":\"invalid arguments\"}\n", stdout);
        return 64;
    }
    if (args.probe) {
        ProbeWatchdog wd;
        wd.timeoutMs = args.timeoutMs;
        HANDLE th = CreateThread(nullptr, 0, probeWatchdogProc, &wd, 0, nullptr);
        ProbeResult r = runProbeBody(args.dllPath);
        wd.done.store(true, std::memory_order_release);
        if (th) {
            WaitForSingleObject(th, 200);
            CloseHandle(th);
        }
        const std::string out = probeJson(r);
        std::fwrite(out.data(), 1, out.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        if (r.ok) return 0;
        return r.crash ? 3 : 4;
    }
    return runHelperMode(args);
}

}  // namespace jpb::helper
