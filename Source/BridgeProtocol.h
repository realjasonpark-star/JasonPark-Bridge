// ============================================================================
//  JasonPark Bridge - BridgeProtocol.h
//  Versioned, fixed-layout shared-memory protocol between the 64-bit VST3
//  wrapper (host side) and the isolated 32-bit helper process.
//
//  Design rules
//    * Plain fixed-width fields only: uint32_t / int32_t / uint64_t / int64_t /
//      float / double. No pointers, no size_t, no long, no bool.
//    * Every section is alignas(64) and has an explicit, hand-counted layout so
//      the offsets and total size are bit-identical on x86 and x64.
//    * Audio thread: zero allocations, zero locks. One request is in flight at
//      a time. v1.2 hands the block over with a cache-line-isolated hybrid
//      spin-wait handshake (AudioSpinChannel): the host and helper poll two
//      user-mode sequence flags and only fall back to the auto-reset Win32
//      events (audioReq/audioAck) when the helper is actually blocked.
//    * All cross-thread/cross-process mutations use acquire/release (and
//      seq_cst where the sleep/wake handshake requires it) through
//      std::atomic_ref (fields remain plain data in memory).
// ============================================================================
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace jpb {

inline constexpr uint32_t kProtocolMagic   = 0x4A504231u;  // 'JPB1'
inline constexpr uint32_t kProtocolVersion = 0x00010001u;  // major 1, minor 1 (v1.2: AudioSpinChannel)

inline constexpr uint32_t kMaxChannels           = 8;
inline constexpr uint32_t kMaxBlockSize          = 4096;
inline constexpr uint32_t kMaxParams             = 2048;
inline constexpr uint32_t kMidiQueueCapacity     = 1024;  // power of two
inline constexpr uint32_t kParamQueueCapacity    = 512;   // power of two
inline constexpr uint32_t kChunkCapacity         = 8u * 1024u * 1024u;  // 8 MiB

inline constexpr uint32_t kMidiQueueMask  = kMidiQueueCapacity - 1;
inline constexpr uint32_t kParamQueueMask = kParamQueueCapacity - 1;

inline constexpr char kChunkSuffix[]     = "_chunk";
inline constexpr char kAudioReqSuffix[]  = "_areq";
inline constexpr char kAudioAckSuffix[]  = "_aack";
inline constexpr char kGuiReqSuffix[]    = "_greq";

// ---------------------------------------------------------------------------
//  Header state / status bits
// ---------------------------------------------------------------------------
enum HeaderState : uint32_t {
    kStateBooting  = 0,
    kStateLoading  = 1,
    kStateReady    = 2,
    kStateFailed   = 3,
    kStateClosed   = 4
};

enum StatusFlag : uint32_t {
    kStReady            = 1u << 0,
    kStLoaded           = 1u << 1,
    kStCrashed          = 1u << 2,
    kStTimeout          = 1u << 3,
    kStEditorOpen       = 1u << 4,
    kStShuttingDown     = 1u << 5,
    kStDoublePref       = 1u << 6,
    kStHasEditor        = 1u << 7,
    kStCanReplacing     = 1u << 8,
    kStCanDouble        = 1u << 9,
    kStIsSynth          = 1u << 10,
    kStProgramChunks    = 1u << 11,
    kStError            = 1u << 12,
    kStEditorFault      = 1u << 13,
    kStIoChanged        = 1u << 14,
    kStParamUpdated     = 1u << 15
};

enum ProtocolFlags : uint32_t {
    kPfSandboxX64 = 1u << 0,
    kPfHelper64   = 1u << 1
};

// ---------------------------------------------------------------------------
//  Control RPC kinds
// ---------------------------------------------------------------------------
enum class CallKind : uint32_t {
    kNone = 0,
    kClose = 1,
    kSetProgram = 2,
    kGetProgram = 3,
    kSetSampleRate = 4,
    kSetBlockSize = 5,
    kMainsChanged = 6,
    kGetChunk = 7,
    kSetChunk = 8,
    kCanBeAutomated = 9,
    kGetProgramName = 10,
    kSetProgramName = 11,
    kGetProgramNameIndexed = 12,
    kGetParamName = 13,
    kGetParamLabel = 14,
    kGetParamDisplay = 15,
    kGetParamMetaAll = 16,
    kSetParam = 17,
    kSetParamBulk = 18,
    kRefreshParams = 19,
    kString2Param = 20,
    kGetEffectName = 21,
    kGetVendorString = 22,
    kGetProductString = 23,
    kGetVendorVersion = 24,
    kCanDo = 25,
    kGetTailSize = 26,
    kGetParameterProperties = 27,
    kGetVstVersion = 28,
    kGetPlugCategory = 29,
    kEditGetRect = 30,
    kEditOpen = 31,
    kEditClose = 32,
    kEditIdle = 33,
    kSetBypass = 34,
    kGetInitialDelay = 35,
    kRawDispatcher = 36,
    kShutdown = 37,
    kQueryStatus = 38,
    kSetProgramNameByPtr = 39,
    kEditKeyDown = 40,   // index = char16, value = virtual key, opt = modifiers
    kEditKeyUp = 41,
    kEditResize = 42,    // index = width, value = height (IPlugView::onSize)
    kEditShow = 43,      // v1.3: stable mode - open (if needed) and bring the detached editor window to front
    kEditHide = 44       // v1.3: stable mode - hide the detached editor window (editor stays open)
};

enum CallState : uint32_t {
    kCallIdle    = 0,
    kCallBusy    = 1,
    kCallDone    = 2,
    kCallError   = 3,
    kCallCrashed = 4,
    kCallTimeout = 5
};

enum AudioBlockFlags : uint32_t {
    kAudioSilentInput  = 1u << 0,
    kAudioBypass       = 1u << 1,
    kAudioDouble       = 1u << 2
};

enum AudioStatus : uint32_t {
    kAudioOk = 0,
    kAudioError = 1,
    kAudioCrashed = 2,
    kAudioBadRequest = 3
};

enum GuiFlags : uint32_t {
    kGuiEditorOpen   = 1u << 0,
    kGuiRectValid    = 1u << 1,
    kGuiClosePending = 1u << 2,
    kGuiDetached     = 1u << 3,   // v1.3: editor lives in a helper-owned top-level window
    kGuiWindowVisible = 1u << 4   // v1.3: detached window is currently shown
};

enum ChunkDirection : uint32_t {
    kChunkNone = 0,
    kChunkHostToHelper = 1,
    kChunkHelperToHost = 2
};

// ---------------------------------------------------------------------------
//  Header - cache line 0 + 1 (128 bytes)
// ---------------------------------------------------------------------------
struct alignas(64) Header {
    // -- line 0 (0..63) --
    uint32_t magic;              // 0   kProtocolMagic
    uint32_t version;            // 4   kProtocolVersion
    uint32_t structSize;         // 8   sizeof(SharedState)
    uint32_t state;              // 12  HeaderState
    uint32_t status;             // 16  StatusFlag bitfield
    uint32_t pluginCrashed;      // 20  0/1 sticky crash flag
    uint32_t timeoutCount;       // 24  audio (RT) timeouts
    uint32_t ctrlTimeoutCount;   // 28  control RPC timeouts
    uint32_t parentPid;          // 32  host/DAW pid (helper watches it)
    uint32_t helperPid;          // 36  helper pid (written by helper)
    uint64_t seq;                // 40  global request sequence
    uint32_t sampleRate;         // 48  integer Hz (double copy lives in time)
    uint32_t maxBlockSize;       // 52  host max block size
    uint32_t numInputs;          // 56
    uint32_t numOutputs;         // 60
    // -- line 1 (64..127) --
    uint32_t useDouble;          // 64  1 if host/plugin agreed on double
    uint32_t numParams;          // 68
    uint32_t numPrograms;        // 72
    uint32_t plugCategory;       // 76  VST2 VstPlugCategory
    int32_t  uniqueID;           // 80  VST2 uniqueID (4CC)
    int32_t  vendorVersion;      // 84  effGetVendorVersion
    uint32_t pluginFlags;        // 88  AEffect::flags
    uint32_t initialDelay;       // 92
    uint32_t tailSize;           // 96
    uint32_t blockSize;          // 100 current block size
    uint32_t hostVersion;        // 104 2400
    uint32_t protocolFlags;      // 108 ProtocolFlags
    uint64_t heartbeat;          // 112 helper ticks it (ms since helper boot)
    uint64_t bootTickMs;         // 120 helper GetTickCount64 at start
};

// ---------------------------------------------------------------------------
//  Control RPC channel (synchronous, host-mutex protected) - 384 bytes
// ---------------------------------------------------------------------------
struct alignas(64) CallChannel {
    uint64_t reqSeq;      // 0   host bumps before signalling req event
    uint64_t ackSeq;      // 8   helper copies reqSeq after reply
    int64_t  value;       // 16  VstIntPtr request argument
    int64_t  result;      // 24  VstIntPtr dispatcher result
    uint32_t kind;        // 32  CallKind
    uint32_t state;       // 36  CallState
    int32_t  opcode;      // 40  raw opcode (kRawDispatcher)
    int32_t  index;       // 44
    float    opt;         // 48
    uint32_t dataBytes;   // 52  payload size in chunk mapping
    int32_t  result32;    // 56
    uint32_t flags;       // 60
    char     text[256];   // 64  reply string (UTF-8/raw)
    uint8_t  inText[64];  // 320 request string
};

// ---------------------------------------------------------------------------
//  GUI channel - 64 bytes
// ---------------------------------------------------------------------------
struct alignas(64) GuiChannel {
    uint64_t resizeSeq;       // 0   helper bumps on audioMasterSizeWindow
    uint64_t resizeAckedSeq;  // 8   host copies after applying the resize
    int32_t  width;           // 16
    int32_t  height;          // 20
    int32_t  top;             // 24  editor rect (ERect order: top,left,bottom,right)
    int32_t  left;            // 28
    int32_t  bottom;          // 32
    int32_t  right;           // 36
    uint32_t flags;           // 40  GuiFlags
    uint32_t reserved;        // 44
    uint32_t pad[4];          // 48
};

// ---------------------------------------------------------------------------
//  Audio hand-shake channel - 64 bytes
// ---------------------------------------------------------------------------
struct alignas(64) AudioChannel {
    uint64_t requestSeq;    // 0  host writes (release) before signalling
    uint64_t doneSeq;       // 8  helper writes (release) after processing
    uint32_t numSamples;    // 16
    uint32_t flags;         // 20 AudioBlockFlags
    uint32_t status;        // 24 AudioStatus
    uint32_t droppedMidi;   // 28
    uint64_t processTimeNs; // 32 helper measured
    uint64_t reserved;      // 40
    uint32_t pad[4];        // 48
};

// ---------------------------------------------------------------------------
//  VstTimeInfo snapshot - 128 bytes (first 88 bytes mirror VstTimeInfo)
// ---------------------------------------------------------------------------
struct alignas(64) TimeInfoSnapshot {
    double samplePos;
    double sampleRate;
    double nanoSeconds;
    double ppqPos;
    double tempo;
    double barStartPos;
    double cycleStartPos;
    double cycleEndPos;
    int32_t timeSigNumerator;
    int32_t timeSigDenominator;
    int32_t smpteOffset;
    int32_t smpteFrameRate;
    int32_t samplesToNextClock;
    int32_t flags;
    uint32_t pad[10];
};

// ---------------------------------------------------------------------------
//  State chunk transfer descriptor - 64 bytes (data in <shm>_chunk mapping)
// ---------------------------------------------------------------------------
struct alignas(64) ChunkChannel {
    uint64_t reqSeq;     // 0
    uint64_t doneSeq;    // 8
    uint32_t index;      // 16  0 = bank, 1 = program
    uint32_t direction;  // 20  ChunkDirection
    uint32_t bytes;      // 24  valid payload bytes
    uint32_t capacity;   // 28  kChunkCapacity
    uint32_t status;     // 32  0 ok, 1 error
    uint32_t reserved;   // 36
    uint32_t pad[6];     // 40
};

// ---------------------------------------------------------------------------
//  Parameter snapshot + UI gesture notifications - 8256 bytes
// ---------------------------------------------------------------------------
struct alignas(64) ParamState {
    float values[kMaxParams];  // 0..8191      normalized 0..1
    uint64_t version;          // 8192..8199   bumped on any change
    uint64_t editSeq;          // 8200..8207   bumped on begin/end/updateDisplay
    uint32_t editIndex;        // 8208
    uint32_t editState;        // 8212         1=begin, 2=end, 3=updateDisplay
    uint32_t count;            // 8216         valid parameter count
    uint32_t reserved;         // 8220
    uint32_t pad[8];           // 8224..8255
};

// ---------------------------------------------------------------------------
//  Parameter change queue slot + ring - 8256 bytes
// ---------------------------------------------------------------------------
struct alignas(8) ParamChangeSlot {
    int32_t  index;         // 0
    float    value;         // 4
    uint32_t flags;         // 8
    uint32_t sampleOffset;  // 12
};

// Bulk parameter metadata record written into the chunk mapping by
// CallKind::kGetParamMetaAll (one record per parameter).
inline constexpr uint32_t kParamMetaTextLen = 32;
struct alignas(4) ParamMetaRecord {
    uint32_t index;                       // 0
    int32_t  stepCount;                   // 4   -1 = unknown/invalid
    int32_t  minInteger;                  // 8
    int32_t  maxInteger;                  // 12
    uint32_t flags;                       // 16  VstParameterFlags (if propsValid)
    uint32_t canAutomate;                 // 20  1/0
    uint32_t propsValid;                  // 24  1/0
    char     name[kParamMetaTextLen];     // 28
    char     label[kParamMetaTextLen];    // 60
    char     display[kParamMetaTextLen];  // 92
    char     shortLabel[16];              // 124
};  // 140 bytes
static_assert(sizeof(ParamMetaRecord) == 140, "ParamMetaRecord must be 140 bytes");

struct alignas(64) ParamQueue {
    uint32_t head;      // 0 producer
    uint32_t tail;      // 4 consumer
    uint32_t capacity;  // 8 = kParamQueueCapacity
    uint32_t dropped;   // 12
    uint32_t reserved[12];  // 16..63
    ParamChangeSlot slots[kParamQueueCapacity];  // 64..8255
};

// ---------------------------------------------------------------------------
//  MIDI event slot + ring - 32832 bytes
// ---------------------------------------------------------------------------
struct alignas(8) MidiEventSlot {
    int32_t  deltaFrames;    // 0
    uint32_t type;           // 4  kVstMidiType / kVstSysExType
    uint32_t flags;          // 8
    int32_t  noteLength;     // 12
    int32_t  noteOffset;     // 16
    uint32_t data;           // 20 midiData[0..3], little-endian bytes
    uint32_t detuneVelocity; // 24 byte0=int8 detune, byte1=noteOffVelocity, 2=rsvd
    uint32_t id;             // 28 optional event id
};

struct alignas(64) MidiQueue {
    uint32_t head;      // 0 producer
    uint32_t tail;      // 4 consumer
    uint32_t capacity;  // 8 = kMidiQueueCapacity
    uint32_t dropped;   // 12
    uint32_t reserved[12];  // 16..63
    MidiEventSlot slots[kMidiQueueCapacity];  // 64..32831
};

// ---------------------------------------------------------------------------
//  Planar audio buffers - 786432 bytes
// ---------------------------------------------------------------------------
struct alignas(64) AudioBuffers {
    alignas(64) float inF[kMaxChannels][kMaxBlockSize];
    alignas(64) float outF[kMaxChannels][kMaxBlockSize];
    alignas(64) double inD[kMaxChannels][kMaxBlockSize];
    alignas(64) double outD[kMaxChannels][kMaxBlockSize];
};

// ---------------------------------------------------------------------------
//  v1.2 low-latency audio handshake - 128 bytes (2 dedicated cache lines)
//
//  v1.0/1.1 made every audio block pay two kernel transitions through the
//  auto-reset events audioReq/audioAck. v1.2 moves the hot handshake onto two
//  cache-line-isolated sequence flags that each side polls in user mode:
//
//    line 0 (offset 0..63)   written by the HOST   -> polled by the helper
//      audioSeq              request sequence (seq_cst publish)
//      audioNumSamples       block length
//      audioFlags            AudioBlockFlags
//    line 1 (offset 64..127) written by the HELPER -> polled by the host
//      audioDoneSeq          completion sequence (release store)
//      audioStatus           AudioStatus
//      audioWaiterSleeping   1 while the helper is blocked in WaitForMultipleObjects
//      audioProcessTimeNs    helper measured DSP time
//      audioHelperActive     1 while the plug-in is started (mains on)
//      audioSpinBlocks /
//      audioSleepBlocks      diagnostic: blocks picked up from spin / kernel wait
//
//  Host and helper never write the same cache line, so the polling does not
//  bounce a line between cores. AudioChannel (offset 576) keeps its original
//  layout for ABI compatibility and mirrors the host-side request fields for
//  diagnostics; its doneSeq/status are only touched on cold crash paths.
//
//  Sleep/wake (Dekker, seq_cst on both sides - no lost wakeup):
//    host  : store audioSeq = seq (seq_cst); load audioWaiterSleeping (seq_cst)
//            -> nonzero: SetEvent(audioReq); zero: helper is spinning and will
//               observe audioSeq, skip the kernel transition.
//    helper: store audioWaiterSleeping = 1 (seq_cst); load audioSeq (seq_cst)
//            -> new seq: do not sleep; else WaitForMultipleObjects(...).
// ---------------------------------------------------------------------------
struct alignas(64) AudioSpinChannel {
    // -- line 0 (0..63): host writes, helper polls --
    uint64_t audioSeq;            // 0   latest request sequence (seq_cst)
    uint32_t audioNumSamples;     // 8
    uint32_t audioFlags;          // 12  AudioBlockFlags
    uint64_t pad0[6];             // 16..63
    // -- line 1 (64..127): helper writes, host polls --
    uint64_t audioDoneSeq;        // 64  latest completed sequence (release)
    uint32_t audioStatus;         // 72  AudioStatus
    uint32_t audioWaiterSleeping; // 76  1 = helper blocked on the kernel event
    uint64_t audioProcessTimeNs;  // 80  helper measured
    uint32_t audioHelperActive;   // 88  1 = plug-in started (mains on)
    uint32_t audioDroppedMidi;    // 92
    uint64_t audioSpinBlocks;     // 96  diagnostic: blocks picked up from spin
    uint64_t audioSleepBlocks;    // 104 diagnostic: blocks picked up after kernel wait
    uint64_t pad1[2];             // 112..127
};

// ---------------------------------------------------------------------------
//  Full shared block - 877824 bytes (v1.0-1.1 prefix 877696 + v1.2 spin 128)
// ---------------------------------------------------------------------------
struct alignas(64) SharedState {
    Header header;           // 0
    CallChannel call;        // 128
    GuiChannel gui;          // 512
    AudioChannel audio;      // 576
    TimeInfoSnapshot time;   // 640
    ChunkChannel chunk;      // 768
    ParamState params;       // 832
    ParamQueue paramIn;      // 9088
    ParamQueue paramOut;     // 17344
    MidiQueue  midiIn;       // 25600
    MidiQueue  midiOut;      // 58432
    AudioBuffers audioBufs;  // 91264
    AudioSpinChannel spin;   // 877696  (v1.2, 2 cache lines)
};

// ---------------------------------------------------------------------------
//  Layout verification (identical constants required on x86 and x64)
// ---------------------------------------------------------------------------
static_assert(sizeof(Header) == 128, "Header must be 128 bytes");
static_assert(sizeof(CallChannel) == 384, "CallChannel must be 384 bytes");
static_assert(sizeof(GuiChannel) == 64, "GuiChannel must be 64 bytes");
static_assert(sizeof(AudioChannel) == 64, "AudioChannel must be 64 bytes");
static_assert(sizeof(TimeInfoSnapshot) == 128, "TimeInfoSnapshot must be 128 bytes");
static_assert(sizeof(ChunkChannel) == 64, "ChunkChannel must be 64 bytes");
static_assert(sizeof(ParamState) == 8256, "ParamState must be 8256 bytes");
static_assert(sizeof(ParamQueue) == 8256, "ParamQueue must be 8256 bytes");
static_assert(sizeof(MidiQueue) == 32832, "MidiQueue must be 32832 bytes");
static_assert(sizeof(AudioBuffers) == 786432, "AudioBuffers must be 786432 bytes");
static_assert(sizeof(AudioSpinChannel) == 128, "AudioSpinChannel must be 128 bytes");
static_assert(sizeof(SharedState) == 877824, "SharedState must be 877824 bytes");

static_assert(offsetof(Header, magic) == 0, "Header::magic");
static_assert(offsetof(Header, seq) == 40, "Header::seq");
static_assert(offsetof(Header, sampleRate) == 48, "Header::sampleRate");
static_assert(offsetof(Header, maxBlockSize) == 52, "Header::maxBlockSize");
static_assert(offsetof(Header, numInputs) == 56, "Header::numInputs");
static_assert(offsetof(Header, numOutputs) == 60, "Header::numOutputs");
static_assert(offsetof(Header, useDouble) == 64, "Header::useDouble");
static_assert(offsetof(Header, parentPid) == 32, "Header::parentPid");
static_assert(offsetof(Header, pluginCrashed) == 20, "Header::pluginCrashed");
static_assert(offsetof(Header, timeoutCount) == 24, "Header::timeoutCount");
static_assert(offsetof(Header, heartbeat) == 112, "Header::heartbeat");

static_assert(offsetof(CallChannel, state) == 36, "CallChannel::state");
static_assert(offsetof(CallChannel, text) == 64, "CallChannel::text");
static_assert(offsetof(CallChannel, inText) == 320, "CallChannel::inText");

static_assert(offsetof(AudioChannel, doneSeq) == 8, "AudioChannel::doneSeq");
static_assert(offsetof(TimeInfoSnapshot, timeSigNumerator) == 64, "TimeInfoSnapshot ints");
static_assert(offsetof(TimeInfoSnapshot, flags) == 84, "TimeInfoSnapshot flags");
static_assert(offsetof(ParamState, values) == 0, "ParamState::values");
static_assert(offsetof(ParamState, version) == 8192, "ParamState::version");
static_assert(offsetof(ParamQueue, slots) == 64, "ParamQueue::slots");
static_assert(offsetof(MidiQueue, slots) == 64, "MidiQueue::slots");
static_assert(offsetof(MidiEventSlot, data) == 20, "MidiEventSlot::data");
static_assert(sizeof(MidiEventSlot) == 32, "MidiEventSlot must be 32 bytes");
static_assert(sizeof(ParamChangeSlot) == 16, "ParamChangeSlot must be 16 bytes");

static_assert(offsetof(SharedState, header) == 0, "SharedState::header");
static_assert(offsetof(SharedState, call) == 128, "SharedState::call");
static_assert(offsetof(SharedState, gui) == 512, "SharedState::gui");
static_assert(offsetof(SharedState, audio) == 576, "SharedState::audio");
static_assert(offsetof(SharedState, time) == 640, "SharedState::time");
static_assert(offsetof(SharedState, chunk) == 768, "SharedState::chunk");
static_assert(offsetof(SharedState, params) == 832, "SharedState::params");
static_assert(offsetof(SharedState, paramIn) == 9088, "SharedState::paramIn");
static_assert(offsetof(SharedState, paramOut) == 17344, "SharedState::paramOut");
static_assert(offsetof(SharedState, midiIn) == 25600, "SharedState::midiIn");
static_assert(offsetof(SharedState, midiOut) == 58432, "SharedState::midiOut");
static_assert(offsetof(SharedState, audioBufs) == 91264, "SharedState::audioBufs");
static_assert(offsetof(SharedState, spin) == 877696, "SharedState::spin");

static_assert((offsetof(SharedState, audioBufs) % 64) == 0, "audioBufs must be cache aligned");
static_assert((offsetof(SharedState, spin) % 64) == 0, "spin must be cache aligned");
static_assert(sizeof(SharedState) % 64 == 0, "SharedState must be a multiple of 64 bytes");

static_assert(offsetof(AudioSpinChannel, audioSeq) == 0, "AudioSpinChannel::audioSeq");
static_assert(offsetof(AudioSpinChannel, audioNumSamples) == 8, "AudioSpinChannel::audioNumSamples");
static_assert(offsetof(AudioSpinChannel, audioFlags) == 12, "AudioSpinChannel::audioFlags");
static_assert(offsetof(AudioSpinChannel, audioDoneSeq) == 64, "AudioSpinChannel::audioDoneSeq");
static_assert(offsetof(AudioSpinChannel, audioStatus) == 72, "AudioSpinChannel::audioStatus");
static_assert(offsetof(AudioSpinChannel, audioWaiterSleeping) == 76, "AudioSpinChannel::audioWaiterSleeping");
static_assert(offsetof(AudioSpinChannel, audioProcessTimeNs) == 80, "AudioSpinChannel::audioProcessTimeNs");
static_assert(offsetof(AudioSpinChannel, audioHelperActive) == 88, "AudioSpinChannel::audioHelperActive");
static_assert(offsetof(AudioSpinChannel, audioSpinBlocks) == 96, "AudioSpinChannel::audioSpinBlocks");
static_assert(alignof(AudioSpinChannel) == 64, "AudioSpinChannel must be cache-line aligned");
// Producer (host) and consumer (helper) sequence flags must live on different
// cache lines: host writes audioSeq (line 0), helper writes doneSeq (line 1).
static_assert((offsetof(AudioSpinChannel, audioSeq) / 64) !=
                  (offsetof(AudioSpinChannel, audioDoneSeq) / 64),
              "request/completion flags must not share a cache line");
static_assert((offsetof(AudioSpinChannel, audioDoneSeq) / 64) ==
                  (offsetof(AudioSpinChannel, audioWaiterSleeping) / 64),
              "doneSeq and waiterSleeping share the helper-written line");

// ---------------------------------------------------------------------------
//  Atomic access helpers (fields stay plain data in the mapping)
// ---------------------------------------------------------------------------
inline uint32_t load32(const uint32_t& v, std::memory_order mo = std::memory_order_acquire) {
    return std::atomic_ref<uint32_t>(const_cast<uint32_t&>(v)).load(mo);
}
inline void store32(uint32_t& v, uint32_t x, std::memory_order mo = std::memory_order_release) {
    std::atomic_ref<uint32_t>(v).store(x, mo);
}
inline uint64_t load64(const uint64_t& v, std::memory_order mo = std::memory_order_acquire) {
    return std::atomic_ref<uint64_t>(const_cast<uint64_t&>(v)).load(mo);
}
inline void store64(uint64_t& v, uint64_t x, std::memory_order mo = std::memory_order_release) {
    std::atomic_ref<uint64_t>(v).store(x, mo);
}
inline uint64_t fetchAdd64(uint64_t& v, uint64_t add,
                           std::memory_order mo = std::memory_order_acq_rel) {
    return std::atomic_ref<uint64_t>(v).fetch_add(add, mo);
}
inline uint32_t fetchAdd32(uint32_t& v, uint32_t add,
                           std::memory_order mo = std::memory_order_acq_rel) {
    return std::atomic_ref<uint32_t>(v).fetch_add(add, mo);
}
inline uint32_t fetchOr32(uint32_t& v, uint32_t bits,
                          std::memory_order mo = std::memory_order_acq_rel) {
    return std::atomic_ref<uint32_t>(v).fetch_or(bits, mo);
}
inline uint32_t fetchAnd32(uint32_t& v, uint32_t mask,
                           std::memory_order mo = std::memory_order_acq_rel) {
    return std::atomic_ref<uint32_t>(v).fetch_and(mask, mo);
}

// ---------------------------------------------------------------------------
//  Shared state initialisation
// ---------------------------------------------------------------------------
inline void initSharedState(SharedState& s, uint32_t parentPid, uint32_t sampleRate = 48000,
                            uint32_t maxBlockSize = 1024, uint32_t numInputs = 2,
                            uint32_t numOutputs = 2) {
    std::memset(&s, 0, sizeof(SharedState));
    s.header.magic = kProtocolMagic;
    s.header.version = kProtocolVersion;
    s.header.structSize = static_cast<uint32_t>(sizeof(SharedState));
    s.header.state = kStateBooting;
    s.header.parentPid = parentPid;
    s.header.sampleRate = sampleRate;
    s.header.maxBlockSize = maxBlockSize;
    s.header.blockSize = maxBlockSize;
    s.header.numInputs = numInputs;
    s.header.numOutputs = numOutputs;
    s.header.hostVersion = 2400;
    s.chunk.capacity = kChunkCapacity;
    s.params.count = 0;
    s.paramIn.capacity = kParamQueueCapacity;
    s.paramOut.capacity = kParamQueueCapacity;
    s.midiIn.capacity = kMidiQueueCapacity;
    s.midiOut.capacity = kMidiQueueCapacity;
    s.time.sampleRate = static_cast<double>(sampleRate);
}

inline bool validateSharedState(const SharedState& s) {
    return s.header.magic == kProtocolMagic && s.header.version == kProtocolVersion &&
           s.header.structSize == static_cast<uint32_t>(sizeof(SharedState));
}

// ---------------------------------------------------------------------------
//  Lock-free SPSC ring buffers (single producer, single consumer)
// ---------------------------------------------------------------------------
inline bool midiRingPush(MidiQueue& q, const MidiEventSlot& ev) {
    uint32_t head = load32(q.head, std::memory_order_relaxed);
    uint32_t tail = load32(q.tail, std::memory_order_acquire);
    if (head - tail >= kMidiQueueCapacity) {
        fetchAdd32(q.dropped, 1, std::memory_order_relaxed);
        return false;
    }
    q.slots[head & kMidiQueueMask] = ev;
    store32(q.head, head + 1, std::memory_order_release);
    return true;
}

inline bool midiRingPop(MidiQueue& q, MidiEventSlot& out) {
    uint32_t tail = load32(q.tail, std::memory_order_relaxed);
    uint32_t head = load32(q.head, std::memory_order_acquire);
    if (head == tail) return false;
    out = q.slots[tail & kMidiQueueMask];
    store32(q.tail, tail + 1, std::memory_order_release);
    return true;
}

inline uint32_t midiRingCount(const MidiQueue& q) {
    uint32_t head = load32(q.head, std::memory_order_acquire);
    uint32_t tail = load32(q.tail, std::memory_order_acquire);
    return head - tail;
}

inline void midiRingClear(MidiQueue& q) {
    store32(q.tail, load32(q.head, std::memory_order_acquire), std::memory_order_release);
}

inline bool paramRingPush(ParamQueue& q, const ParamChangeSlot& ev) {
    uint32_t head = load32(q.head, std::memory_order_relaxed);
    uint32_t tail = load32(q.tail, std::memory_order_acquire);
    if (head - tail >= kParamQueueCapacity) {
        fetchAdd32(q.dropped, 1, std::memory_order_relaxed);
        return false;
    }
    q.slots[head & kParamQueueMask] = ev;
    store32(q.head, head + 1, std::memory_order_release);
    return true;
}

inline bool paramRingPop(ParamQueue& q, ParamChangeSlot& out) {
    uint32_t tail = load32(q.tail, std::memory_order_relaxed);
    uint32_t head = load32(q.head, std::memory_order_acquire);
    if (head == tail) return false;
    out = q.slots[tail & kParamQueueMask];
    store32(q.tail, tail + 1, std::memory_order_release);
    return true;
}

inline uint32_t paramRingCount(const ParamQueue& q) {
    uint32_t head = load32(q.head, std::memory_order_acquire);
    uint32_t tail = load32(q.tail, std::memory_order_acquire);
    return head - tail;
}

// ---------------------------------------------------------------------------
//  Audio handshake helpers (v1.2: hybrid user-mode spin-wait + kernel fallback)
// ---------------------------------------------------------------------------
// Spin budgets (microseconds). The host spins up to 120 us for the completion
// flag so a typical DSP block is answered without any kernel wake-up; the
// helper spins up to 150 us for the next request only while the plug-in is
// started (mains on) and otherwise blocks on the kernel events immediately.
inline constexpr uint32_t kAudioHostSpinMaxUs   = 120;  // host: max spin for audioDoneSeq
inline constexpr uint32_t kAudioHelperSpinMaxUs = 150;  // helper: max idle spin (active only)
inline constexpr uint32_t kAudioHelperWaitMs    = 10;   // helper: kernel wait slice (hang safety net)

// Host side: publish inputs (already written to audioBufs / queues) and bump
// the request sequence. Returns the new sequence number. The seq_cst store of
// audioSeq both publishes the request (release) and acts as the StoreLoad
// barrier required by the Dekker sleep/wake handshake below.
inline uint64_t beginAudioBlock(SharedState& s, uint32_t numSamples, uint32_t flags) {
    AudioSpinChannel& sp = s.spin;
    const uint64_t seq = load64(sp.audioSeq, std::memory_order_relaxed) + 1;
    store32(sp.audioNumSamples, numSamples, std::memory_order_relaxed);
    store32(sp.audioFlags, flags, std::memory_order_relaxed);
    // Legacy AudioChannel mirror (host-owned on the hot path; diagnostics and
    // v1.x readers). Its status/doneSeq are only written on cold crash paths.
    store32(s.audio.numSamples, numSamples, std::memory_order_relaxed);
    store32(s.audio.flags, flags, std::memory_order_relaxed);
    store64(s.audio.requestSeq, seq, std::memory_order_relaxed);
    store64(sp.audioSeq, seq, std::memory_order_seq_cst);
    fetchAdd64(s.header.seq, 1, std::memory_order_acq_rel);
    return seq;
}

// Host side: after beginAudioBlock(), true => the helper is asleep on the
// kernel event and the host must SetEvent(audioReq). false => the helper is
// spinning (or is about to re-check audioSeq in helperRecheckAudioSeq) and
// will observe the request without a kernel transition.
//   No lost wakeup: host does store(audioSeq, seq_cst) then load(waiterSleeping,
//   seq_cst); helper does store(waiterSleeping=1, seq_cst) then load(audioSeq,
//   seq_cst). In the seq_cst total order at least one side sees the other.
inline bool hostMustSignalAudioReq(const SharedState& s) {
    return load32(s.spin.audioWaiterSleeping, std::memory_order_seq_cst) != 0;
}

inline bool isAudioBlockDone(const SharedState& s, uint64_t seq) {
    return load64(s.spin.audioDoneSeq, std::memory_order_acquire) == seq;
}

// Host side: consume result. Returns AudioStatus.
inline uint32_t completeAudioBlock(SharedState& s, uint64_t seq) {
    if (load64(s.spin.audioDoneSeq, std::memory_order_acquire) != seq) return kAudioBadRequest;
    return load32(s.spin.audioStatus, std::memory_order_acquire);
}

// Helper side: poll the request sequence (acquire).
inline uint64_t helperPeekAudioSeq(const SharedState& s) {
    return load64(s.spin.audioSeq, std::memory_order_acquire);
}

// Helper side: sleep transition step 1 - announce "I am going to block".
inline void helperSetAudioWaiterSleeping(SharedState& s) {
    store32(s.spin.audioWaiterSleeping, 1, std::memory_order_seq_cst);
}

// Helper side: sleep transition step 2 - re-check for a request published
// between the last poll and step 1. Returns the pending seq or 0.
inline uint64_t helperRecheckAudioSeq(const SharedState& s, uint64_t lastSeq) {
    const uint64_t seq = load64(s.spin.audioSeq, std::memory_order_seq_cst);
    return (seq != 0 && seq != lastSeq) ? seq : 0;
}

// Helper side: awake again (after WaitForMultipleObjects returned or the
// re-check found a request).
inline void helperClearAudioWaiterSleeping(SharedState& s) {
    store32(s.spin.audioWaiterSleeping, 0, std::memory_order_seq_cst);
}

// Helper side: publish the completed block (status/time relaxed, then doneSeq
// release store so the host's acquire load sees status and buffers).
inline void helperFinishAudioBlock(SharedState& s, uint64_t seq, uint32_t status,
                                   uint64_t processTimeNs) {
    AudioSpinChannel& sp = s.spin;
    store64(sp.audioProcessTimeNs, processTimeNs, std::memory_order_relaxed);
    store32(sp.audioStatus, status, std::memory_order_relaxed);
    store64(sp.audioDoneSeq, seq, std::memory_order_release);
}

// Helper side: publish whether the audio path is started (mains on).
inline void helperSetAudioActive(SharedState& s, bool active) {
    store32(s.spin.audioHelperActive, active ? 1u : 0u, std::memory_order_relaxed);
}

// Host side: record an RT timeout (helper did not answer in time).
inline void recordAudioTimeout(SharedState& s) {
    fetchAdd32(s.header.timeoutCount, 1, std::memory_order_acq_rel);
    fetchOr32(s.header.status, kStTimeout, std::memory_order_acq_rel);
}

inline void recordControlTimeout(SharedState& s) {
    fetchAdd32(s.header.ctrlTimeoutCount, 1, std::memory_order_acq_rel);
    fetchOr32(s.header.status, kStTimeout, std::memory_order_acq_rel);
}

// Helper side: helper crashed inside the plug-in; publish and unblock host.
inline void markPluginCrashed(SharedState& s, uint64_t seq, uint32_t code) {
    s.header.pluginCrashed = 1;
    fetchOr32(s.header.status, kStCrashed | kStError, std::memory_order_acq_rel);
    store32(s.audio.status, kAudioCrashed, std::memory_order_relaxed);
    s.audio.reserved = code;
    store64(s.audio.doneSeq, seq, std::memory_order_release);
    store32(s.spin.audioStatus, kAudioCrashed, std::memory_order_relaxed);
    store64(s.spin.audioDoneSeq, seq, std::memory_order_release);
}

// ---------------------------------------------------------------------------
//  Health / watchdog classification (pure logic, unit-testable)
// ---------------------------------------------------------------------------
enum class BridgeHealth : uint32_t {
    kOk = 0,
    kNotReady = 1,
    kProtocolMismatch = 2,
    kPluginCrashed = 3,
    kAudioTimeout = 4,
    kControlTimeout = 5,
    kHelperExited = 6,
    kOrphanDetected = 7
};

inline const char* healthName(BridgeHealth h) {
    switch (h) {
        case BridgeHealth::kOk: return "ok";
        case BridgeHealth::kNotReady: return "not-ready";
        case BridgeHealth::kProtocolMismatch: return "protocol-mismatch";
        case BridgeHealth::kPluginCrashed: return "plugin-crashed";
        case BridgeHealth::kAudioTimeout: return "audio-timeout";
        case BridgeHealth::kControlTimeout: return "control-timeout";
        case BridgeHealth::kHelperExited: return "helper-exited";
        case BridgeHealth::kOrphanDetected: return "orphan-detected";
    }
    return "unknown";
}

// Watchdog used by the wrapper monitor and the helper's parent watch.
inline BridgeHealth classifyHealth(const SharedState& s, bool helperAlive, bool parentAlive,
                                   bool audioTimedOut, bool controlTimedOut) {
    if (!validateSharedState(s)) return BridgeHealth::kProtocolMismatch;
    if (!parentAlive) return BridgeHealth::kOrphanDetected;
    if (s.header.pluginCrashed != 0 || (s.header.status & kStCrashed) != 0)
        return BridgeHealth::kPluginCrashed;
    if (!helperAlive) return BridgeHealth::kHelperExited;
    if (audioTimedOut) return BridgeHealth::kAudioTimeout;
    if (controlTimedOut) return BridgeHealth::kControlTimeout;
    if (s.header.state != kStateReady) return BridgeHealth::kNotReady;
    return BridgeHealth::kOk;
}

// Helper side: should the helper terminate because the parent DAW is gone?
inline bool shouldHelperExit(bool parentProcessSignaled, bool shutdownRequested) {
    return parentProcessSignaled || shutdownRequested;
}

// ---------------------------------------------------------------------------
//  Watchdog timeout defaults (milliseconds)
// ---------------------------------------------------------------------------
inline constexpr uint32_t kDefaultRtTimeoutMs   = 250;
inline constexpr uint32_t kDefaultCtrlTimeoutMs = 5000;
inline constexpr uint32_t kInitTimeoutMs        = 15000;
inline constexpr uint32_t kProbeTimeoutMs       = 5000;

// v1.3: a plug-in's effMainsChanged(1) / effStartProcess (resume) is allowed to
// take much longer than a normal control RPC. SynthEdit-based plug-ins such as
// Memorymoon block for ~5 s inside resume while the wrapper's generic 5 s
// control timeout would expire and (before v1.3) permanently fault the bridge.
// Resume therefore gets its own, generous deadline and a timeout no longer
// bricks the control channel.
inline constexpr uint32_t kResumeTimeoutMs     = 20000;
// How long the host waits for an in-flight (previously timed-out) control call
// to finish before reusing the shared call channel for the next request.
inline constexpr uint32_t kCtrlDrainTimeoutMs  = 25000;

}  // namespace jpb
