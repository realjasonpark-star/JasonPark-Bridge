// ============================================================================
//  JasonPark Bridge - Vst2Abi.h
//  Clean-room, minimal VST 2.4 C ABI description for interoperability.
//
//  This header was written from publicly documented binary-interface facts
//  (struct layouts, opcode numbers, flag bits). It contains no code from
//  Steinberg's proprietary VST 2 SDK and does not require or redistribute it.
//
//  Layout rules (verified by static_assert below on x86 and x64):
//    * VstIntPtr is pointer-sized (32-bit on x86, 64-bit on x64).
//    * Calling convention on Windows is __cdecl; natural <= 8 byte packing.
//    * AEffect is 144 bytes (x86) / 192 bytes (x64).
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace jpb::vst2 {

using VstInt8  = std::int8_t;
using VstInt16 = std::int16_t;
using VstInt32 = std::int32_t;
using VstInt64 = std::int64_t;
using VstUInt32 = std::uint32_t;
using VstUInt64 = std::uint64_t;
using VstIntPtr = std::intptr_t;   // 32-bit on x86, 64-bit on x64

#if defined(_WIN32)
#  define JPB_VST_CALLBACK __cdecl
#else
#  define JPB_VST_CALLBACK
#endif

inline constexpr VstInt32 kEffectMagic = 0x56737450;  // 'VstP'
inline constexpr VstInt32 kVstVersion24 = 2400;

// ---------------------------------------------------------------------------
//  String length limits (characters excluding the terminating NUL)
// ---------------------------------------------------------------------------
inline constexpr int kVstMaxProgNameLen   = 24;
inline constexpr int kVstMaxParamStrLen   = 8;
inline constexpr int kVstMaxVendorStrLen  = 64;
inline constexpr int kVstMaxProductStrLen = 64;
inline constexpr int kVstMaxEffectNameLen = 32;
inline constexpr int kVstMaxLabelLen      = 64;
inline constexpr int kVstMaxShortLabelLen = 8;
inline constexpr int kVstMaxCategLabelLen = 24;

// ---------------------------------------------------------------------------
//  AEffect flags
// ---------------------------------------------------------------------------
inline constexpr VstInt32 effFlagsHasEditor          = 1 << 0;
inline constexpr VstInt32 effFlagsCanReplacing       = 1 << 4;
inline constexpr VstInt32 effFlagsProgramChunks      = 1 << 5;
inline constexpr VstInt32 effFlagsIsSynth            = 1 << 8;
inline constexpr VstInt32 effFlagsNoSoundInStop      = 1 << 9;
inline constexpr VstInt32 effFlagsCanDoubleReplacing = 1 << 12;

// ---------------------------------------------------------------------------
//  AEffect opcodes (Host -> Plug-in dispatcher), VST 2.4 numbering
// ---------------------------------------------------------------------------
enum AEffectOpcodes : VstInt32 {
    effOpen                    = 0,
    effClose                   = 1,
    effSetProgram              = 2,
    effGetProgram              = 3,
    effSetProgramName          = 4,
    effGetProgramName          = 5,
    effGetParamLabel           = 6,
    effGetParamDisplay         = 7,
    effGetParamName            = 8,
    effGetVu                   = 9,   // deprecated, still occupies the slot
    effSetSampleRate           = 10,
    effSetBlockSize            = 11,
    effMainsChanged            = 12,
    effEditGetRect             = 13,
    effEditOpen                = 14,
    effEditClose               = 15,
    effEditDraw                = 16,
    effEditMouse               = 17,
    effEditKey                 = 18,
    effEditIdle                = 19,
    effEditTop                 = 20,
    effEditSleep               = 21,
    effIdentify                = 22,
    effGetChunk                = 23,
    effSetChunk                = 24,
    effProcessEvents           = 25,
    effCanBeAutomated          = 26,
    effString2Parameter        = 27,
    effGetNumProgramCategories = 28,
    effGetProgramNameIndexed   = 29,
    effCopyProgram             = 30,
    effConnectInput            = 31,
    effConnectOutput           = 32,
    effGetInputProperties      = 33,
    effGetOutputProperties     = 34,
    effGetPlugCategory         = 35,
    effGetCurrentPosition      = 36,
    effGetDestinationBuffer    = 37,
    effOfflineNotify           = 38,
    effOfflinePrepare          = 39,
    effOfflineRun              = 40,
    effProcessVarIo            = 41,
    effSetSpeakerArrangement   = 42,
    effSetBlockSizeAndSampleRate = 43,
    effSetBypass               = 44,
    effGetEffectName           = 45,
    effGetErrorText            = 46,
    effGetVendorString         = 47,
    effGetProductString        = 48,
    effGetVendorVersion        = 49,
    effVendorSpecific          = 50,
    effCanDo                   = 51,
    effGetTailSize             = 52,
    effIdle                    = 53,
    effGetIcon                 = 54,
    effSetViewPosition         = 55,
    effGetParameterProperties  = 56,
    effKeysRequired            = 57,
    effGetVstVersion           = 58,
    effEditKeyDown             = 59,
    effEditKeyUp               = 60,
    effSetEditKnobMode         = 61,
    effGetMidiProgramName      = 62,
    effGetCurrentMidiProgram   = 63,
    effGetMidiProgramCategory  = 64,
    effHasMidiProgramsChanged  = 65,
    effGetMidiKeyName          = 66,
    effBeginSetProgram         = 67,
    effEndSetProgram           = 68,
    effGetSpeakerArrangement   = 69,
    effShellGetNextPlugin      = 70,
    effStartProcess            = 71,
    effStopProcess             = 72,
    effSetTotalSampleToProcess = 73,
    effSetPanLaw               = 74,
    effBeginLoadBank           = 75,
    effBeginLoadProgram        = 76,
    effSetProcessPrecision     = 77,
    effGetNumMidiInputChannels = 78,
    effGetNumMidiOutputChannels = 79,

    // Not part of VST 2.4: there is no host->plugin effGetFlags opcode, the
    // flags live in AEffect::flags. This internal sentinel is used only as a
    // metadata identifier inside the bridge and is never dispatched to a DLL.
    effGetFlags                = -1
};

// ---------------------------------------------------------------------------
//  audioMaster opcodes (Plug-in -> Host callback), VST 2.4 numbering
// ---------------------------------------------------------------------------
enum AudioMasterOpcodes : VstInt32 {
    audioMasterAutomate              = 0,
    audioMasterVersion               = 1,
    audioMasterCurrentId             = 2,
    audioMasterIdle                  = 3,
    audioMasterPinConnected          = 4,
    audioMasterWantMidi              = 6,
    audioMasterGetTime               = 7,
    audioMasterProcessEvents         = 8,
    audioMasterSetTime               = 9,
    audioMasterTempoAt               = 10,
    audioMasterGetNumAutomatableParameters = 11,
    audioMasterGetParameterQuantization = 12,
    audioMasterIOChanged             = 13,
    audioMasterNeedIdle              = 14,
    audioMasterSizeWindow            = 15,
    audioMasterGetSampleRate         = 16,
    audioMasterGetBlockSize          = 17,
    audioMasterGetInputLatency       = 18,
    audioMasterGetOutputLatency      = 19,
    audioMasterGetPreviousPlug       = 20,
    audioMasterGetNextPlug           = 21,
    audioMasterWillReplaceOrAccumulate = 22,
    audioMasterGetCurrentProcessLevel = 23,
    audioMasterGetAutomationState    = 24,
    audioMasterOfflineStart          = 25,
    audioMasterOfflineRead           = 26,
    audioMasterOfflineWrite          = 27,
    audioMasterOfflineGetCurrentPass = 28,
    audioMasterOfflineGetCurrentMetaPass = 29,
    audioMasterSetOutputSampleRate   = 30,
    audioMasterGetOutputSpeakerArrangement = 31,
    audioMasterGetVendorString       = 32,
    audioMasterGetProductString      = 33,
    audioMasterGetVendorVersion      = 34,
    audioMasterVendorSpecific        = 35,
    audioMasterSetIcon               = 36,
    audioMasterCanDo                 = 37,
    audioMasterGetLanguage           = 38,
    audioMasterOpenWindow            = 39,
    audioMasterCloseWindow           = 40,
    audioMasterGetDirectory          = 41,
    audioMasterUpdateDisplay         = 42,
    audioMasterBeginEdit             = 43,
    audioMasterEndEdit               = 44,
    audioMasterOpenFileSelector      = 45,
    audioMasterCloseFileSelector     = 46,
    audioMasterEditFile              = 47,
    audioMasterGetChunkFile          = 48,
    audioMasterGetInputSpeakerArrangement = 49
};

// ---------------------------------------------------------------------------
//  VstTimeInfo flags and process levels
// ---------------------------------------------------------------------------
enum VstTimeInfoFlags : VstInt32 {
    kVstTransportChanged     = 1 << 0,
    kVstTransportPlaying     = 1 << 1,
    kVstTransportCycleActive = 1 << 2,
    kVstTransportRecording   = 1 << 3,
    kVstAutomationWriting    = 1 << 6,
    kVstAutomationReading    = 1 << 7,
    kVstNanosValid           = 1 << 8,
    kVstPpqPosValid          = 1 << 9,
    kVstTempoValid           = 1 << 10,
    kVstBarsValid            = 1 << 11,
    kVstCyclePosValid        = 1 << 12,
    kVstTimeSigValid         = 1 << 13,
    kVstSmpteValid           = 1 << 14,
    kVstClockValid           = 1 << 15
};

enum VstProcessLevels : VstInt32 {
    kVstProcessLevelUnknown  = 0,
    kVstProcessLevelUser     = 1,
    kVstProcessLevelRealtime = 2,
    kVstProcessLevelOffline  = 3,
    kVstProcessLevelPrefetch = 4
};

enum VstHostLanguage : VstInt32 {
    kVstLangEnglish = 1,
    kVstLangGerman,
    kVstLangFrench,
    kVstLangItalian,
    kVstLangSpanish,
    kVstLangJapanese
};

// ---------------------------------------------------------------------------
//  VstPlugCategory (effGetPlugCategory return values)
// ---------------------------------------------------------------------------
enum VstPlugCategory : VstInt32 {
    kPlugCategUnknown = 0,
    kPlugCategEffect,
    kPlugCategSynth,
    kPlugCategAnalysis,
    kPlugCategMastering,
    kPlugCategSpacializer,
    kPlugCategRoomFx,
    kPlugSurroundFx,
    kPlugCategRestoration,
    kPlugCategOfflineProcess,
    kPlugCategShell,
    kPlugCategGenerator,
    kPlugCategMaxCount
};

// ---------------------------------------------------------------------------
//  Event types / flags
// ---------------------------------------------------------------------------
enum VstEventTypes : VstInt32 {
    kVstMidiType    = 1,
    kVstSysExType   = 6
};

enum VstMidiEventFlags : VstInt32 {
    kVstMidiEventIsRealtime = 1 << 0
};

enum VstParameterFlags : VstInt32 {
    kVstParameterIsSwitch                 = 1 << 0,
    kVstParameterUsesIntegerMinMax        = 1 << 1,
    kVstParameterUsesFloatStep            = 1 << 2,
    kVstParameterUsesIntStep              = 1 << 3,
    kVstParameterSupportsDisplayIndex     = 1 << 4,
    kVstParameterSupportsDisplayCategory  = 1 << 5,
    kVstParameterCanRamp                  = 1 << 6
};

// ---------------------------------------------------------------------------
//  Structs
// ---------------------------------------------------------------------------
struct ERect {
    VstInt16 top;
    VstInt16 left;
    VstInt16 bottom;
    VstInt16 right;
};

struct VstEvent {
    VstInt32 type;
    VstInt32 byteSize;
    VstInt32 deltaFrames;
    VstInt32 flags;
};

struct VstEvents {
    VstInt32 numEvents;
    VstIntPtr reserved;
    VstEvent* events[2];   // variable length array in memory; at least 2 slots
};

struct VstMidiEvent {
    VstInt32 type;            // kVstMidiType
    VstInt32 byteSize;        // sizeof(VstMidiEvent)
    VstInt32 deltaFrames;
    VstInt32 flags;
    VstInt32 noteLength;
    VstInt32 noteOffset;
    char midiData[4];
    char detune;
    char noteOffVelocity;
    char reserved1;
    char reserved2;
};

struct VstMidiSysexEvent {
    VstInt32 type;            // kVstSysExType
    VstInt32 byteSize;
    VstInt32 deltaFrames;
    VstInt32 flags;
    VstInt32 dumpBytes;
    VstIntPtr resvd1;
    char* sysexDump;
    VstIntPtr resvd2;
};

struct VstTimeInfo {
    double samplePos;
    double sampleRate;
    double nanoSeconds;
    double ppqPos;
    double tempo;
    double barStartPos;
    double cycleStartPos;
    double cycleEndPos;
    VstInt32 timeSigNumerator;
    VstInt32 timeSigDenominator;
    VstInt32 smpteOffset;
    VstInt32 smpteFrameRate;
    VstInt32 samplesToNextClock;
    VstInt32 flags;
};

struct VstParameterProperties {
    float stepFloat;
    float smallStepFloat;
    float largeStepFloat;
    char label[kVstMaxLabelLen];
    VstInt32 flags;
    VstInt32 minInteger;
    VstInt32 maxInteger;
    VstInt32 stepInteger;
    VstInt32 largeStepInteger;
    char shortLabel[kVstMaxShortLabelLen];
    VstInt16 displayIndex;
    VstInt16 category;
    VstInt16 numParametersInCategory;
    VstInt16 reserved;
    char categoryLabel[kVstMaxCategLabelLen];
    char future[16];
};

struct VstPinProperties {
    char label[64];
    VstInt32 flags;
    VstInt32 arrangementType;
    VstInt32 shortLabel[8];
};

// ---------------------------------------------------------------------------
//  Function pointer types
// ---------------------------------------------------------------------------
struct AEffect;

using audioMasterCallback = VstIntPtr (JPB_VST_CALLBACK*)(AEffect* effect, VstInt32 opcode,
                                                          VstInt32 index, VstIntPtr value,
                                                          void* ptr, float opt);
using AEffectDispatcherProc = VstIntPtr (JPB_VST_CALLBACK*)(AEffect* effect, VstInt32 opcode,
                                                            VstInt32 index, VstIntPtr value,
                                                            void* ptr, float opt);
using AEffectProcessProc = void (JPB_VST_CALLBACK*)(AEffect* effect, float** inputs,
                                                    float** outputs, VstInt32 sampleFrames);
using AEffectProcessDoubleProc = void (JPB_VST_CALLBACK*)(AEffect* effect, double** inputs,
                                                          double** outputs, VstInt32 sampleFrames);
using AEffectSetParameterProc = void (JPB_VST_CALLBACK*)(AEffect* effect, VstInt32 index,
                                                         float parameter);
using AEffectGetParameterProc = float (JPB_VST_CALLBACK*)(AEffect* effect, VstInt32 index);

// ---------------------------------------------------------------------------
//  AEffect (VST 2.4 layout)
// ---------------------------------------------------------------------------
struct AEffect {
    VstInt32 magic;                                     // must be kEffectMagic
    AEffectDispatcherProc dispatcher;
    AEffectProcessProc process;                         // deprecated accumulating mode
    AEffectSetParameterProc setParameter;
    AEffectGetParameterProc getParameter;
    VstInt32 numPrograms;
    VstInt32 numParams;
    VstInt32 numInputs;
    VstInt32 numOutputs;
    VstInt32 flags;
    VstIntPtr resvd1;                                   // reserved for host, must be 0
    VstIntPtr resvd2;                                   // reserved for host, must be 0
    VstInt32 initialDelay;
    VstInt32 realQualities;                             // deprecated
    VstInt32 offQualities;                              // deprecated
    float ioRatio;                                      // deprecated
    void* object;                                       // plug-in private
    void* user;                                         // host private
    VstInt32 uniqueID;
    VstInt32 version;
    AEffectProcessProc processReplacing;
    AEffectProcessDoubleProc processDoubleReplacing;
    char future[56];
};

using VstPluginMainProc = AEffect* (JPB_VST_CALLBACK*)(audioMasterCallback host);

// ---------------------------------------------------------------------------
//  Compile-time layout verification
// ---------------------------------------------------------------------------
inline constexpr std::size_t kExpectedAEffectSize = (sizeof(void*) == 8) ? 192u : 144u;
inline constexpr std::size_t kExpectedIntPtrSize  = sizeof(void*);

static_assert(sizeof(VstInt32) == 4, "VstInt32 must be 32-bit");
static_assert(sizeof(VstInt64) == 8, "VstInt64 must be 64-bit");
static_assert(sizeof(VstIntPtr) == kExpectedIntPtrSize, "VstIntPtr must be pointer-sized");
static_assert(sizeof(ERect) == 8, "ERect must be 8 bytes");
static_assert(sizeof(VstEvent) == 16, "VstEvent must be 16 bytes");
static_assert(sizeof(VstMidiEvent) == 32, "VstMidiEvent must be 32 bytes");
static_assert(sizeof(VstTimeInfo) == 88, "VstTimeInfo must be 88 bytes");
static_assert(sizeof(VstParameterProperties) == 152, "VstParameterProperties must be 152 bytes");
static_assert(sizeof(VstPinProperties) == 104, "VstPinProperties must be 104 bytes");
static_assert(sizeof(AEffect) == kExpectedAEffectSize, "AEffect size mismatch");

// Common offsets shared by x86 and x64 (fields before the first pointer)
static_assert(offsetof(AEffect, magic) == 0, "AEffect::magic");
static_assert(offsetof(AEffect, dispatcher) == sizeof(void*), "AEffect::dispatcher");

#if defined(_WIN64) || (defined(__LP64__) && !defined(_WIN32)) || defined(__x86_64__)
// ---- 64-bit layout (verified on x86_64) -----------------------------------
static_assert(sizeof(VstEvents) == 32, "VstEvents x64 size");
static_assert(offsetof(AEffect, dispatcher) == 8, "x64 dispatcher");
static_assert(offsetof(AEffect, process) == 16, "x64 process");
static_assert(offsetof(AEffect, setParameter) == 24, "x64 setParameter");
static_assert(offsetof(AEffect, getParameter) == 32, "x64 getParameter");
static_assert(offsetof(AEffect, numPrograms) == 40, "x64 numPrograms");
static_assert(offsetof(AEffect, numParams) == 44, "x64 numParams");
static_assert(offsetof(AEffect, numInputs) == 48, "x64 numInputs");
static_assert(offsetof(AEffect, numOutputs) == 52, "x64 numOutputs");
static_assert(offsetof(AEffect, flags) == 56, "x64 flags");
static_assert(offsetof(AEffect, resvd1) == 64, "x64 resvd1");
static_assert(offsetof(AEffect, resvd2) == 72, "x64 resvd2");
static_assert(offsetof(AEffect, initialDelay) == 80, "x64 initialDelay");
static_assert(offsetof(AEffect, realQualities) == 84, "x64 realQualities");
static_assert(offsetof(AEffect, offQualities) == 88, "x64 offQualities");
static_assert(offsetof(AEffect, ioRatio) == 92, "x64 ioRatio");
static_assert(offsetof(AEffect, object) == 96, "x64 object");
static_assert(offsetof(AEffect, user) == 104, "x64 user");
static_assert(offsetof(AEffect, uniqueID) == 112, "x64 uniqueID");
static_assert(offsetof(AEffect, version) == 116, "x64 version");
static_assert(offsetof(AEffect, processReplacing) == 120, "x64 processReplacing");
static_assert(offsetof(AEffect, processDoubleReplacing) == 128, "x64 processDoubleReplacing");
static_assert(offsetof(AEffect, future) == 136, "x64 future");
#else
// ---- 32-bit layout (verified on i386) -------------------------------------
static_assert(sizeof(VstEvents) == 16, "VstEvents x86 size");
static_assert(offsetof(AEffect, dispatcher) == 4, "x86 dispatcher");
static_assert(offsetof(AEffect, process) == 8, "x86 process");
static_assert(offsetof(AEffect, setParameter) == 12, "x86 setParameter");
static_assert(offsetof(AEffect, getParameter) == 16, "x86 getParameter");
static_assert(offsetof(AEffect, numPrograms) == 20, "x86 numPrograms");
static_assert(offsetof(AEffect, numParams) == 24, "x86 numParams");
static_assert(offsetof(AEffect, numInputs) == 28, "x86 numInputs");
static_assert(offsetof(AEffect, numOutputs) == 32, "x86 numOutputs");
static_assert(offsetof(AEffect, flags) == 36, "x86 flags");
static_assert(offsetof(AEffect, resvd1) == 40, "x86 resvd1");
static_assert(offsetof(AEffect, resvd2) == 44, "x86 resvd2");
static_assert(offsetof(AEffect, initialDelay) == 48, "x86 initialDelay");
static_assert(offsetof(AEffect, realQualities) == 52, "x86 realQualities");
static_assert(offsetof(AEffect, offQualities) == 56, "x86 offQualities");
static_assert(offsetof(AEffect, ioRatio) == 60, "x86 ioRatio");
static_assert(offsetof(AEffect, object) == 64, "x86 object");
static_assert(offsetof(AEffect, user) == 68, "x86 user");
static_assert(offsetof(AEffect, uniqueID) == 72, "x86 uniqueID");
static_assert(offsetof(AEffect, version) == 76, "x86 version");
static_assert(offsetof(AEffect, processReplacing) == 80, "x86 processReplacing");
static_assert(offsetof(AEffect, processDoubleReplacing) == 84, "x86 processDoubleReplacing");
static_assert(offsetof(AEffect, future) == 88, "x86 future");
#endif

static_assert(offsetof(VstTimeInfo, timeSigNumerator) == 64, "VstTimeInfo ints");
static_assert(offsetof(VstTimeInfo, flags) == 84, "VstTimeInfo flags");
static_assert(offsetof(VstEvents, events) == (sizeof(void*) == 8 ? 16u : 8u), "VstEvents::events");

// ---------------------------------------------------------------------------
//  Small helpers
// ---------------------------------------------------------------------------
template <typename T>
inline T* fromVstPtr(VstIntPtr& arg) {
    return reinterpret_cast<T*>(arg);
}
template <typename T>
inline VstIntPtr toVstPtr(T* ptr) {
    return reinterpret_cast<VstIntPtr>(ptr);
}
inline char* vstStrncpy(char* dst, const char* src, std::size_t maxLen) {
    std::strncpy(dst, src, maxLen);
    dst[maxLen] = 0;
    return dst;
}
inline const char* plugCategoryName(VstInt32 cat) {
    switch (cat) {
        case kPlugCategEffect: return "Effect";
        case kPlugCategSynth: return "Instrument";
        case kPlugCategAnalysis: return "Analyzer";
        case kPlugCategMastering: return "Mastering";
        case kPlugCategSpacializer: return "Spatial";
        case kPlugCategRoomFx: return "Reverb";
        case kPlugSurroundFx: return "Surround";
        case kPlugCategRestoration: return "Restoration";
        case kPlugCategOfflineProcess: return "Offline";
        case kPlugCategShell: return "Shell";
        case kPlugCategGenerator: return "Generator";
        default: return "Unknown";
    }
}

}  // namespace jpb::vst2
