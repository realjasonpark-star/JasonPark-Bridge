# JasonPark Bridge — 32/64비트 VST2 → VST3.8 브릿지 (v1.3.0)

Windows 전용 VST2(2.4) 브릿지 유틸리티입니다. 32비트(x86) 또는 64비트(x64) VST2 `.dll`을
**VST 3.8.0(64비트) 단일 파일 `.vst3`** 로 감싸서 최신 DAW(Cubase 13+ 등)에서 불러올 수 있게 합니다.

- **x64 `.dll`**: 64비트 래퍼가 `LoadLibraryExW(LOAD_WITH_ALTERED_SEARCH_PATH)`로 직접 인프로세스 로드
  (SEH로 크래시 격리, 지연·오버헤드 최소). `sandbox_x64 = 1`이면 x64 헬퍼 격리 실행.
- **x86 `.dll`**: Win32 x86 격리 헬퍼 프로세스(`JasonParkBridgeHelper32.exe`)와 고정 레이아웃 공유 메모리
  + 하이브리드 스핀-웨이트 IPC(v1.2). 플러그인 크래시·타임아웃이 DAW를 죽이지 않고 **무음 출력 + 오류 상태**로 전환됩니다.
- **초저지연 IPC(v1.2)**: 오디오 블록 핸드셰이크를 캐시라인 분리 시퀀스 플래그(`AudioSpinChannel`, `alignas(64)` 2라인)로
  옮겨 호스트는 최대 **120 μs** `_mm_pause()` 스핀 후 커널 이벤트(`audioAck`)로 폴백, 헬퍼는 오디오 활성(재생) 상태에서만
  최대 **150 μs** 요청 스핀 후 `audioWaiterSleeping=1` 표시 + `WaitForMultipleObjects`(10 ms 안전 슬라이스). 커널 이벤트는
  헬퍼가 실제로 잠들어 있을 때만 `SetEvent`합니다(seq_cst Dekker 핸드셰이크로 lost wakeup 없음).
  추가로 헬퍼 오디오 스레드에 동적 로드 `avrt.dll` 기반 **MMCSS `Pro Audio` + `AVRT_PRIORITY_CRITICAL`**
  (실패 시 `THREAD_PRIORITY_TIME_CRITICAL` 폴백+로그), 헬퍼/래퍼 **제로카피·불필요 복사 제거**를 적용했습니다.
- **플랫 출력(신규)**: 선택한 출력 폴더 **바로 아래에 `플러그인명.vst3` 파일 1개**씩만 생성됩니다.
  하위 폴더(`Contents/…`), `bridge.ini`, `moduleinfo.json` 없이, 설정은 `.vst3` PE 안의
  `RCDATA("JPB_CONFIG")` 리소스에 임베드됩니다.
- **정적 CRT(`/MT`)**: 4개 바이너리 모두 CRT를 정적 링크해 `VCRUNTIME140.dll`/`MSVCP140.dll` 누락으로
  DAW 스캐너의 `LoadLibrary`가 실패하는 문제를 없앴습니다.
- **에디터 창(기본 = 독립 창/안정 모드, v1.3)**: 32비트(X86) 플러그인 에디터는 헬퍼 프로세스가 소유한
  **독립 플로팅 창(jBridge 방식)** 으로 열립니다. DAW 창에는 같은 프로세스의 작은 제어 패널(에디터 열기 버튼)만 붙기 때문에
  크로스프로세스 `SetParent`가 아예 없습니다. 창을 X로 닫아도 플러그인은 계속 동작하며 버튼으로 다시 표시할 수 있습니다.
  `editor_mode = "embedded"`로 예전 임베딩 방식을 선택할 수 있습니다.
- **진단 로그**: `%LOCALAPPDATA%\JasonParkBridge\bridge.log`에 스캔·설정·로딩 실패·SEH 크래시를 기록.
- **스캔 안전성**: `initialize()`는 설정만 읽어 즉시 응답하고, 실제 VST2 DLL/헬퍼 로딩은
  `setupProcessing` / `setActive(true)` / 에디터 / 상태 복원 시점으로 지연합니다 (Cubase `vst3scanner` 대응).

---

## 1. 구성요소

| 파일 | 산출물 | 설명 |
|---|---|---|
| `Source/Vst2Abi.h` | 헤더 | 클린룸 최소 VST 2.4 C ABI. `static_assert`로 x86/x64 오프셋·크기 검증 (`AEffect` 144/192바이트). |
| `Source/BridgeProtocol.h` | 헤더 | 버전 관리(`magic='JPB1'`, `version=1.1` 프로토콜/v1.2) 공유 메모리 IPC. 전 섹션 `alignas(64)`, 고정 폭 필드만 사용(포인터 없음), x86/x64 동일 레이아웃(`877,824`바이트). v1.2에서 `AudioSpinChannel`(128바이트, 2 캐시라인) 추가 — 기존 오프셋 0~877,695는 그대로입니다. |
| `Source/BridgeLog.h` | 헤더 | `%LOCALAPPDATA%\JasonParkBridge\bridge.log` 진단 로거 (wrapper·Helper32·Helper64 공용). |
| `Source/Helper32/main_helper32.cpp` (+ `Source/Helper/HelperCore.h`) | `JasonParkBridgeHelper32.exe` (Win32 x86) | `--shm/--req/--ack/--dll/--parent-pid`로 구동. MSVC SEH(`__try/__except`)로 플러그인 내부 크래시 포착 → `pluginCrashed=1`. 별도 오디오/컨트롤/GUI 스레드, MMCSS "Pro Audio" 우선순위(동적 `avrt.dll`), 하이브리드 스핀-웨이트 오디오 스레드(오디오 활성 시에만 150 μs 스핀), 부모 프로세스 `WaitForSingleObject(parent)` 고아 방지(실패 시 Job 객체에 위임), `--probe` 모드 포함. |
| `Source/Probe64/main_probe64.cpp` | `JasonParkBridgeProbe64.exe` (x64) | x64용 격리 프로브. 같은 소스가 x64 샌드박스 헬퍼(`sandbox_x64=1`)로도 동작. |
| `Source/Wrapper/BridgeWrapper.cpp` | `JasonParkBridge.vst3` (x64, VST 3.8.0 SDK MIT) | `SingleComponentEffect` 기반 `IAudioProcessor`+`IComponent`+`IEditController`+`IPlugView`. 자체 `BridgePluginFactory`(IPluginFactory3: `getClassInfo`/`getClassInfo2`/`getClassInfoUnicode` 모두 응답). RCDATA 임베드 설정 로드, 지연 백엔드 로딩, SEH 격리, 4096샘플 초과 블록 분할 처리. |
| `Source/Builder/BridgeBuilder.cpp` (+ `BuilderLayout.h`) | `JasonParkBridgeBuilder.exe` (x64 GUI) | 스캔→프로브→**플랫 `.vst3` 생성 + RCDATA 임베드**. EQ-01/Peak-01 가족룩의 앤티크 브론즈-샴페인 골드 테마. |
| `Source/BridgeConfig.*`, `Fuid.*`, `ModuleInfo.*`, `PeUtil.*`, `JsonUtil.*` | 공용 라이브러리 | `bridge.ini` 파서/직렬화(UTF-8, `helper_dir` 추가), 아키텍처·경로 포함 결정론적 FUID(v2), PE32/PE32+ 판별·VST2 엔트리 확인, JSON 유틸. |
| `tests/bridge_test.cpp` | 단위 테스트 | ABI 오프셋/크기, ini 왕복, FUID 충돌/결정성(x86/x64 구분·플랫 폴백), PE 판별, 공유메모리 IPC 모의 테스트. |
| `ci/build_bridge.ps1` + `.github/workflows/build-bridge.yml` | CI | `windows-latest`에서 x64/Win32 빌드 → 테스트 → `/MT` 정적 CRT 임포트 검증 → `dist/JasonPark_Bridge_Windows_x64.zip`. |

### 플랫 출력 구조 (빌더가 생성)

```
<선택한 출력 폴더>/
  TAL-Chorus-LX.vst3                ← 단일 파일 (래퍼 PE + RCDATA "JPB_CONFIG" 임베드)
  My Synth.vst3                     ← 단일 파일
  JasonParkBridgeHelper32.exe       ← 1개 공용 (x86 DLL을 하나라도 선택하면 복사)
  JasonParkBridgeHelper64.exe       ← (64비트 샌드박스 체크 시에만)
```

- 하위 폴더, `bridge.ini`, `moduleinfo.json`을 만들지 않습니다.
- `JPB_CONFIG` 임베드가 실패하면(파일 잠김 등) 같은 폴더에 `<이름>.bridge.ini` 사이드카로 대체 기록합니다.
- 설정(`dll_path`, `arch`, `name`, `vendor`, `uid`, `helper_dir`, 타임아웃 등)은 아래 예시와 같은 ini 텍스트 그대로입니다:

```ini
# JasonPark Bridge configuration (UTF-8)
[plugin]
dll_path = "C:\Program Files\VstPlugins\My Plug (x86).dll"
arch = "x86"
name = "My Plug"
vendor = "Acme Audio"
uid = "0123456789ABCDEF0123456789ABCDEF"
category = "Fx"
inputs = 2
outputs = 2
double_precision = 0
sandbox_x64 = 0
editor_mode = "detached"

[metadata]
version = "1.0.0"
product = "My Plug"
vst2_unique_id = 1163411792
num_params = 42
num_programs = 8
flags = 4161
vendor_version = 1203
plug_category = 1
is_synth = 0
has_editor = 1
initial_delay = 0
tail_size = 0
editor_width = 0
editor_height = 0

[timeouts]
rt_timeout_ms = 250
ctrl_timeout_ms = 5000
helper_dir = "C:\Users\...\Downloads\JasonPark_Bridge_Windows_x64"
```

### 래퍼의 설정 탐색 순서

1. 자기 HMODULE의 PE 리소스 `RCDATA / JPB_CONFIG` (플랫 단일 파일)
2. `<vst3 폴더>\<이름>.bridge.ini` (사이드카)
3. `<vst3 폴더>\bridge.ini`
4. (구버전 번들 호환) `<이름>.vst3\Contents\Resources\bridge.ini`, `<이름>.vst3\Resources\bridge.ini`

설정을 전혀 찾지 못해도 `GetPluginFactory`는 **항상 정상 팩토리를 반환**합니다. 이름은 파일 stem,
FUID는 모듈 전체 경로 해시로 빌드해 DAW 목록에 뜨긴 하되, `bridge.log`에 원인을 남기고 무음 상태가 됩니다.

---

## 2. IPC 프로토콜 요약 (`BridgeProtocol.h`)

| 섹션 | 오프셋 | 크기 | 내용 |
|---|---:|---:|---|
| `Header` | 0 | 128 | `magic`, `version`, `state`, `status`, `pluginCrashed`, `timeoutCount`, `parentPid`, `helperPid`, `seq`, `sampleRate`, `maxBlockSize`, `numInputs/Outputs`, `useDouble`, `heartbeat` 등 |
| `CallChannel` | 128 | 384 | 동기 컨트롤 RPC (`kind`, `state`, `index`, `value`, `result`, `text[256]`, `inText[64]`) |
| `GuiChannel` | 512 | 64 | 에디터 크기/`audioMasterSizeWindow` 동기화 (`resizeSeq`) |
| `AudioChannel` | 576 | 64 | 오디오 블록 핸드셰이크 (`requestSeq`/`doneSeq`, `status`, 계측 시간) |
| `TimeInfoSnapshot` | 640 | 128 | `VstTimeInfo` 88바이트 미러 + 패딩 |
| `ChunkChannel` | 768 | 64 | `effGetChunk`/`effSetChunk` 전송 기술자 |
| `ParamState` | 832 | 8,256 | 파라미터 스냅샷(`float[2048]`) + 변경 버전 + 제스처 알림 |
| `ParamQueue` ×2 | 9,088 / 17,344 | 8,256 | 호스트→헬퍼 / 헬퍼→호스트 파라미터 변경 링 (512) |
| `MidiQueue` ×2 | 25,600 / 58,432 | 32,832 | MIDI IN/OUT 락프리 링 (1024 × 32바이트) |
| `AudioBuffers` | 91,264 | 786,432 | Planar `float[8][4096]`×2 + `double[8][4096]`×2 |
| `AudioSpinChannel` (v1.2) | 877,696 | 128 | 2 캐시라인: 호스트→헬퍼 `audioSeq`/`audioNumSamples`/`audioFlags`, 헬퍼→호스트 `audioDoneSeq`/`audioStatus`/`audioWaiterSleeping`/`audioProcessTimeNs`/`audioHelperActive` |
| **합계** | | **877,824** | 상태 청크용 별도 매핑 `<shm>_chunk` (8 MiB) |

---

## 3. 빌드

### GitHub Actions (권장)

1. 새 퍼블릭 저장소 `JasonPark-Bridge`를 만들고 이 폴더의 파일을 푸시합니다.
2. `.github/workflows/build-bridge.yml`(워크플로)이 `windows-latest`에서:
   - `cmake -A x64` → `JasonParkBridge.vst3`, `JasonParkBridgeBuilder.exe`,
     `JasonParkBridgeProbe64.exe`, `JasonParkBridgeTests.exe` 빌드·테스트
   - `cmake -A Win32` → `JasonParkBridgeHelper32.exe` 빌드
   - `/MT` 정적 CRT 임포트 검증(`dumpbin /dependents`에 `VCRUNTIME/MSVCP` 없음 확인)
   - `dist/JasonPark_Bridge_Windows_x64.zip` 업로드

### 로컬 (Visual Studio 2022 이상)

```powershell
cmake -S . -B build_x64 -A x64 -DCMAKE_BUILD_TYPE=Release -DJASONPARK_BUILD_TESTS=ON
cmake --build build_x64 --config Release --parallel
cmake -S . -B build_x86 -A Win32 -DCMAKE_BUILD_TYPE=Release
cmake --build build_x86 --config Release --target JasonParkBridgeHelper32 --parallel
```

VST 3 SDK는 `FetchContent`로 `steinbergmedia/vst3sdk` 태그 `v3.8.0_build_66`(MIT)의
`base;pluginterfaces;public.sdk;cmake` 서브모듈만 받아 링크합니다.
`CMakeLists.txt` 상단에서 `CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>`로
모든 타깃(및 FetchContent SDK 정적 라이브러리)을 `/MT`로 빌드합니다.

---

## 4. 빌더 사용법

1. `JasonParkBridgeBuilder.exe` 실행 (같은 폴더에 `JasonParkBridge.vst3`,
   `JasonParkBridgeHelper32.exe`, `JasonParkBridgeProbe64.exe` 필요).
2. **소스 VST2 폴더** 선택 → 필요하면 `하위 폴더 포함` 체크 → **[스캔]**.
   - PE 헤더로 x86(`0x014c`)/x64(`0x8664`) 판별, `.dll` 아니거나 VST2 엔트리
     (`VSTPluginMain`/`main`)가 없는 파일은 사전 제외.
   - 격리 프로세스(`Helper32 --probe` / `Probe64 --probe`)가 JSON 메타데이터를 회수.
3. 목록에서 체크 선택 → **[BRIDGE 생성]** → 선택한 출력 폴더 바로 아래에 `<이름>.vst3` 파일이 생성됩니다.
   같은 이름의 구버전 `<이름>.vst3` **폴더**가 있으면 그 폴더만 지우고 플랫 파일로 대체합니다.
4. DAW에서 VST3 스캔(폴더 추가) 후 목록에서 확인합니다.

---

## 5. 진단 로그 (`bridge.log`)

- 위치: **`%LOCALAPPDATA%\JasonParkBridge\bridge.log`** (UTF-8, append).
- 기록 내용:
  - 래퍼: 모듈 경로, 설정 출처(`resource`/`ini`/`none`)·파싱 오류, 이름/벤더/FUID/버스/파라미터,
    `GetPluginFactory` 결과, 백엔드 로딩 시작·성공·실패 사유(`LoadLibrary` 오류 코드, DLL 없음,
    헬퍼 경로/실행 실패/초기화 타임아웃, SEH 예외 코드), 미지원 `audioMaster` opcode, 워치독 타임아웃.
  - Helper32/Helper64: `--dll` 로드 경로, `LoadLibrary`/엔트리/초기화 실패, SEH 크래시, 부모 감시 실패 시 대체 동작.
- 확인 예:
  ```powershell
  notepad "$env:LOCALAPPDATA\JasonParkBridge\bridge.log"
  Get-Content "$env:LOCALAPPDATA\JasonParkBridge\bridge.log" -Tail 60 -Encoding UTF8
  ```

---

## 6. 오디오 경로 최적화 요약 (v1.2)

- **하이브리드 스핀-웨이트 IPC (`AudioSpinChannel`)**: 오디오 블록 왕복에서 커널 이벤트 2회(`audioReq`/`audioAck`)를 제거.
  - 호스트: `beginAudioBlock`이 `audioSeq`를 seq_cst로 publish → `audioWaiterSleeping` 확인(0이면 `SetEvent(audioReq)` 생략) →
    최대 **120 μs**(QPC 기준, 32회 pause마다 QPC 확인) `_mm_pause()` 스핀으로 `audioDoneSeq` 대기 → 안 오면
    `WaitForSingleObject(audioAck, waitMs)`로 폴백(타임아웃 250 ms 유지).
  - 헬퍼: `effStartProcess`(mains on) 상태일 때만 최대 **150 μs** 요청 스핀. 잠들기 전 `audioWaiterSleeping=1`(seq_cst) 저장 후
    `audioSeq`(seq_cst) 재확인(더블 체크) → 없으면 `WaitForMultipleObjects({audioReqEvent, audioStopEvent}, 10 ms)`.
    유휴 타임아웃 후에는 스핀을 건너뛰고 바로 수면(코어 점유 방지). `audioStopEvent`/부모 프로세스 감시는 그대로 유지.
  - `seq_cst` 저장-로드 쌍(호스트: `audioSeq` 저장 → `audioWaiterSleeping` 로드 / 헬퍼: `audioWaiterSleeping` 저장 → `audioSeq` 로드)으로
    lost wakeup이 불가능. 요청 플래그와 완료 플래그는 서로 다른 캐시라인(offset 0 vs 64)에 있어 false sharing이 없습니다.
  - 진단: 헬퍼 종료 시 `audio handshake: spinBlocks=… sleepBlocks=…`, 래퍼 `stop()` 시
    `audio handshake: blocks=… spinHits=… waitFallbacks=… reqEvent=… reqDirect=…`를 `bridge.log`에 기록.
- **MMCSS `Pro Audio` 실시간 우선순위**: 헬퍼 오디오 스레드가 `LoadLibraryW(L"avrt.dll")`로 동적 로드한
  `AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex)` + `AvSetMmThreadPriority(handle, AVRT_PRIORITY_CRITICAL)` 적용,
  종료 시 `AvRevertMmThreadCharacteristics`+`FreeLibrary`. 실패 시 `THREAD_PRIORITY_TIME_CRITICAL` 폴백 + 로그. 링크 의존성 0.
- **제로카피 오디오 버퍼 경로**: 헬퍼는 로컬 스테이징 없이 `shared->audioBufs` 채널 포인터를 플러그인에 직접 전달하고(기존 유지),
  미사용 입력 채널 무음 버퍼는 첫 블록/채널 수 변경 시에만 0으로 채웁니다. 레거시 `process()` 누산 폴백·채널 수 불일치는 그대로 안전 처리.
  래퍼는 플러그인이 실제로 쓰는 입력 채널(0..`numInputs`)만 공유메모리로 복사하고(초과 호스트 채널 복사 제거), 출력도 호스트 채널 범위만 복사합니다.
- **주의**: 프로토콜 레이아웃이 바뀌어(1.0 → 1.1, 877,696 → 877,824바이트) v1.1 헬퍼/래퍼와 섞어 쓸 수 없습니다.
  새 빌더로 브릿지를 다시 생성(또는 새 `Helper32`를 사용)해야 합니다.

## 6-B. 치명적 크래시 수정 (v1.2.1 — Cubase 13.0.30 실측 덤프 기반)

Cubase 13에서 32비트 신스(`Memorymoon`/`Sylenth1`/`reFX Nexus`)를 올리면 `backend ready` 직후
Cubase 본체가 `0xC0000005`(DEP 실행 위반, `RIP=0` 또는 해제된 힙 주소)로 크래시하던 문제의 수정입니다.

- **[치명] `BridgePlugView` 초기 refcount 0 → 1**: VST3/COM 규약상 `createView()`가 돌려준 객체는
  호출자 몫의 참조 1개를 이미 가진 상태여야 합니다(`FObject`/`CPluginView`와 동일).
  초기값이 0이면 호스트가 `addRef()`+`release()`를 한 번 하는 순간 `delete this`가 실행되어
  호스트가 들고 있던 `IPlugView*`가 댕글링 포인터가 되고, 이후 가상함수 호출(슬롯 `+0x68` = `canResize` 등)이
  해제된 힙(할당기 free-list)이나 `0`으로 점프해 Cubase 본체가 DEP 크래시를 일으켰습니다. `queryInterface`도
  `FUnknown::iid`를 지원하고 실패 시 `*obj=nullptr`를 보장합니다.
- **[치명] `BridgePluginFactory` 수명**: 팩토리가 `release()`로 해제될 때 전역 `g_factory`를 `nullptr`로
  지우지 않아 다음 `GetPluginFactory()`가 해제된 메모리의 `addRef()`를 호출할 수 있었습니다(SDK `CPluginFactory`와 동일하게 수정).
- **[치명·스레드] 호스트 콜백을 UI 스레드에서만 호출**:
  - `restartComponent(kParamTitlesChanged|kParamValuesChanged)`를 백엔드 로딩(`setupProcessing`/`setActive`/`getState`
    스레드)에서 바로 호출하던 것을 제거하고, 호스트 UI 스레드에서 생성한 숨은 message-only 창(`JasonParkBridgeUiPump`)으로
    `PostMessage`하여 **호스트 메시지 루프가 도는 UI 스레드에서** 호출되게 했습니다.
  - 모니터 스레드가 `performEdit`/`beginEdit`/`endEdit`/`IPlugFrame::resizeView`를 직접 호출하던 것도 같은 창을 통해
    UI 스레드로 위임합니다(`BridgePlugView`는 lock + addRef로 수명 보호). Cubase 13의 플러그인 창/Quick Controls UI는
    다른 스레드에서의 콜백을 견디지 못합니다.
- **진단 로그 보강**: `setupProcessing` / `setActive` / `process: first block` / `midi in: first event` /
  `createView` / `attached(editOpen)` / `removed` / `getState` / `setState` / `restartComponent` / `resizeView`,
  그리고 컨트롤 RPC 실패·타임아웃(`control call TIMEOUT`)을 기록합니다. 헬퍼는 `mainsChanged`,
  `audio: first block`(피크값), `audio: first midi event`, `audio: plug-in SEH crash`를 기록합니다.
- **에디터 열기 타임아웃 정리**: 헬퍼의 `effEditOpen` 대기를 8초 → 4초로 줄여 호스트 컨트롤 타임아웃(5초)보다
  먼저 응답하도록 했습니다(에디터 초기화가 느린 플러그인이 브릿지 전체를 `faulted`로 만들지 않도록).
- **중요**: 래퍼와 헬퍼 바이너리가 함께 바뀌었으므로 새 zip의 **Builder로 `.vst3`를 다시 생성**하고
  같은 폴더의 `JasonParkBridgeHelper32.exe`도 새것으로 교체해야 합니다.

## 6-C. x86 에디터 검은 화면 수정 (v1.2.2 — 32/64비트 크로스프로세스 UI 임베딩)

Cubase 13에서 32비트 `Sylenth1`/`Memorymoon`이 크래시 없이 로드되고 창 크기·파라미터까지 맞게 떴지만
**창 내부가 완전히 검은색**으로 나오던 문제의 수정입니다.

- **원인**: 헬퍼 GUI 스레드가 64비트 Cubase의 `HWND`를 그대로 32비트 플러그인의 `effEditOpen(parent)`에 넘겨
  플러그인 창을 **다른 프로세스/스레드의 창 자식으로 직접 생성**했습니다. 호스트 슬롯 창(검은 배경)이 매 페인트마다
  덮어쓰고, 헬퍼 쪽에서는 창 표시·리사이즈·강제 리페인트가 전혀 없었습니다. 게다가 `effEditTop`을 보내지 않았습니다
  (SynthEdit 기반 `Memorymoon` 등은 `effEditTop`에서 UI를 실제로 표시/레이아웃함).
- **수정(정석 브릿지 패턴: jBridge/OpenMPT/BitBridge와 동일)**:
  1. 헬퍼 GUI 스레드가 **자기 프로세스 소유의 숨은 `WS_POPUP` 컨테이너 창**(`JasonParkBridgeEditorHost`)을 만들고
     그 안에서 `effEditOpen(container)`을 호출합니다(플러그인 UI가 같은 프로세스/스레드의 자식 창으로 생성).
  2. `WS_POPUP` 제거 → `WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN`로 변경(**`SetParent` 전에**) →
     `SetParent(container, host)` → `SetWindowPos(..., SWP_FRAMECHANGED | SWP_SHOWWINDOW)` → 자식 창 정규화/표시·
     `RedrawWindow(RDW_ALLCHILDREN | RDW_UPDATENOW)` → `effEditTop` → `effEditIdle`.
  3. 컨테이너는 배경 브러시로 지우지 않고(`WM_ERASEBKGND` → 1), `WM_SIZE`에서 플러그인 자식 창을 클라이언트에 맞춥니다.
  4. 컨테이너 DPI 인식 컨텍스트를 호스트 창과 일치시켜(Windows 10 1703+ 크로스프로세스 `SetParent`의 강제 리셋 방지).
  5. 래퍼: 호스트 슬롯 창에 `WS_CLIPCHILDREN`을 보장하고, `attached` 후 호스트 쪽에서 `RedrawWindow`로 리페인트.
     `IPlugView::onSize`를 무시하던 것을 `CallKind::kEditResize`로 헬퍼 컨테이너에 전달하도록 수정.
  6. 필수: `attached` 호스트 창 정보, 컨테이너 생성/스타일/`SetParent` 결과·`GetLastError`, `effEditOpen` 전후 자식 창
     (`EnumChildWindows`) 스타일·크기·가시성, 1초간 GUI 메시지 카운트(`WM_PAINT` 수신 여부)를 `bridge.log`에 기록합니다.
- **프로토콜**: `CallKind::kEditResize = 42` 추가만 있고 `SharedState` 레이아웃(877,824바이트)은 동일합니다.
- **중요**: 새 zip의 Builder로 `.vst3` 재생성 + 같은 폴더 `JasonParkBridgeHelper32.exe` 교체 후 Cubase에서 확인.

## 6-D. v1.3.0 — 안정 모드(독립 창) + `attached` 미호출 / Memorymoon 타임아웃 / Sylenth1 다운 수정

### 1) `attached()`가 전혀 호출되지 않던 원인 (v1.2.x 기존 버그)
- VST3의 `tresult`는 **`kResultTrue == kResultOk == 0`, `kResultFalse == 1`** 입니다.
  `BridgePlugView::attached()`가 `if (!isPlatformTypeSupported(type)) return kResultFalse;` 로 검사해서
  **지원한다는 결과(0)를 실패로 오해**하고 `"HWND"` 요청마다 `kResultFalse`를 반환했습니다.
  Cubase 13은 `attached()` 실패를 보면 에디터 부착을 포기합니다 → 호스트 창만 검고 `attached:` 로그 0줄.
- 수정: `isPlatformTypeSupported(type) != kResultTrue` 로 명시 비교.
- 진단: `IPlugView::isPlatformTypeSupported/attached/removed/getSize/setFrame/canResize/checkSizeConstraint/onSize/queryInterface`
  입구를 조건 검사 전에 무조건 로그로 남깁니다.

### 2) Memorymoon `effMainsChanged(1)` 5초 타임아웃
- 로그 근거: 헬퍼가 `mainsChanged: value=1`을 찍은 직후 **플러그인 내부 dispatcher(`effMainsChanged`/`effStartProcess`)**
  안에서 약 5.1초를 반환하지 않았고(타임아웃 100ms 후 첫 오디오 블록), 래퍼의 일반 컨트롤 5초 데드라인이 먼저
  만료되어 `faulted=true` → 이후 모든 컨트롤 호출(`getState`/`setState`/`refreshParams`)이 **영구히 무력화**(상태가 0으로 저장됨).
- 수정: ① `kMainsChanged`(resume) 전용 여유 타임아웃 `kResumeTimeoutMs = 20000`,
  ② 타임아웃은 더 이상 `faulted`로 영구 사망하지 않음 — 늦게 도착한 응답은 다음 호출 전에 `waitChannelIdle()`로 안전하게 소거
  (`kCtrlDrainTimeoutMs = 25000`), ③ 헬퍼 main 스레드에 메시지 펌프(`MsgWaitForMultipleObjectsEx`) + COM STA 초기화
  (VST2 플러그인의 "호스트 main 스레드"가 실제 호스트처럼 동작), ④ `effMainsChanged`/`effStartProcess` 각각의 소요 ms와
  250ms 이상 느린 컨트롤 호출을 로그로 기록.

### 3) Sylenth1 로드 직후 Cubase 전체 다운
- 원인: v1.2.x UI 펌프 메시지 전용 창(`JasonParkBridgeUiPump`)의 `GWLP_USERDATA`가 `BridgeComponent*` 였고,
  모니터 스레드가 25ms마다 `WM_APP+0x4A50`을 큐에 넣습니다. 악기 교체로 인스턴스가 `terminate()`→해제된 직후
  호스트 UI 스레드가 그 큐에 남은 펌프 메시지를 처리하면 **해제된 컴포넌트 메서드를 호출(UAF)** → Cubase UI 스레드 크래시
  (직전 Memorymoon/Nexus를 연달아 로드·언로드한 뒤 Sylenth1을 올린 18:32:33 로그와 일치).
- 수정: 펌프 창의 `GWLP_USERDATA`를 작은 `UiPumpState{atomic<BridgeComponent*> comp}`로 바꾸고,
  `terminate()`/소멸 시 `comp=nullptr`로 즉시 무력화한 뒤 UI 스레드에 동기 `SendMessageTimeout(kUiDestroyMsg)`로
  창을 파괴하고 대기 중인 펌프 메시지를 `PeekMessage`로 비웁니다. 늦게 배달되어도 절대 해제된 객체를 만지지 않습니다.

### 4) v1.3.0 독립 창(안정 모드) 구조 — 기본값 `editor_mode = "detached"`
- `BridgeConfig::editorMode` (`bridge.ini`/임베드 RCDATA `editor_mode`, 기본 `detached`). Builder에 "에디터 임베드" 체크박스(기본 꺼짐 = 독립 창).
- 헬퍼 GUI 스레드: `kEditOpen`에서 부모 HWND가 없으면(NULL) **자기 프로세스 소유의 최상위 플로팅 창**(캡션/최소화/닫기,
  `JasonParkBridgeEditorHost`, 제목 `"<플러그인명> · JasonParkBridge"`, 포그라운드 창 모니터 중앙)을 만들고 그 안에서 `effEditOpen`을 호출합니다.
  `WM_CLOSE`는 `effEditClose` 없이 **숨김만** 합니다. 다시 표시: `CallKind::kEditShow = 43`(필요 시 열고 bring-to-front),
  `CallKind::kEditHide = 44`. `audioMasterSizeWindow`는 헬퍼 GUI 스레드가 플로팅 창 클라이언트 크기로 직접 적용.
- 래퍼: 같은 프로세스(호스트) 안의 자식 **제어 패널**(`JasonParkBridgePanel`, 440×124)을 슬롯에 만들고
  "에디터 창 열기 / 표시" 버튼(더블클릭도 가능)으로 헬퍼에 `kEditShow`를 보냅니다(`AllowSetForegroundWindow(helperPid)` 포함).
  `removed()`에서는 패널만 제거하고 플로팅 에디터는 유지, `terminate()`에서 패널 정리.
  `editor_mode="embedded"`면 v1.2.2 임베딩 경로를 그대로 사용합니다. x64 인프로세스 플러그인은 항상 호스트 슬롯에 직접 표시.
- 프로토콜: `CallKind::kEditShow=43`, `kEditHide=44`, `GuiFlags::kGuiDetached=1<<3`, `kGuiWindowVisible=1<<4` **추가만** 있고
  `SharedState` 레이아웃(877,824바이트)과 `kProtocolVersion`은 그대로입니다.

## 7. 호환성 수정 요약 (v1.1)

- **치명적**: 래퍼가 번들의 `Contents\Resources\bridge.ini`가 아닌 `Resources\bridge.ini`를 찾아
  **모든 브릿지에서 설정 로드가 실패**하던 경로 버그 수정 → 전 플러그인이 같은 이름/"bridge.ini missing"으로
  표시되고 무음이 되던 원인.
- **치명적**: 32비트/64비트 같은 VST2 DLL이 동일 FUID로 충돌하던 문제 → FUID에 아키텍처 포함(v2) +
  빌더 배치 내 충돌 시 경로 솔트. 플랫 폴백 FUID는 폴더가 아닌 **파일 경로** 해시.
- **Cubase 13+**: `CPluginFactory`의 `getClassInfo`/`getClassInfo2`가 Unicode 등록 시 `kResultFalse`를
  반환하던 문제 → 자체 `IPluginFactory3` 구현으로 v1/v2/Unicode 모두 정상 응답.
- **Cubase 13+**: `moduleinfo.json`을 더 이상 생성하지 않고, `initialize()`에서 헬퍼/DLL을 띄우지 않도록
  **지연 로딩** (스캐너 타임아웃·블랙리스트 방지). 실제 로딩 후 파라미터 제목을 갱신하고
  `restartComponent(kParamTitlesChanged|kParamValuesChanged)`로 호스트에 알림.
- **정적 CRT `/MT`**: `VCRUNTIME140.dll`/`MSVCP140.dll` 누락으로 모듈 로드 실패하던 문제 제거.
- **x64 인프로세스**: `LoadLibrary`/`VSTPluginMain`/`dispatcher`/`process`/`get/setParameter` 전부 SEH 격리,
  `SetDllDirectoryW`로 DAW 전역 DLL 경로를 오염시키던 동작 제거(`LOAD_WITH_ALTERED_SEARCH_PATH`만 사용).
- **MIDI(신스)**: 인프로세스 경로에서 `mInMidi` 벡터를 미리 `resize`해 두어 **모든 MIDI 이벤트가 버려지던**
  버그 수정(`reserve`), `VstEvents` 이벤트 포인터 배열 오프셋(정렬 패딩 4바이트 누락) 수정 → x64/x86 모두 안전.
- **에디터**: 인프로세스 x64에서 `WM_TIMER`/`effEditIdle` 주기 호출이 없어 UI가 멈추던 문제 수정(모니터 스레드,
  25ms), `IPlugView::onKeyDown/onKeyUp` → `effEditKeyDown/Up` 전달, `canResize` 허용, 초기 에디터 크기 조회.
- **오디오**: 4096샘플 초과 블록을 청크로 분할(이벤트/타임인포 오프셋 보정), 레거시 `process()` 폴백 시
  출력 버퍼에 입력 프리필, `effStartProcess`/`effStopProcess` 호출, `effSetProcessPrecision` 순서 유지.
- **audioMaster**: `GetTime` 마스크 필터링, `WantMidi`, `GetNumAutomatableParameters`,
  `GetParameterQuantization`, `WillReplaceOrAccumulate`, `GetInput/OutputSpeakerArrangement`,
  `GetDirectory`(ANSI), 미지원 opcode 1회 로깅.
- **헬퍼**: `effSetParam` 인덱스 범위 확인, 프로브 콜백 `GetTime` 실반환(많은 VST2가 `effOpen` 중 역참조),
  헬퍼에서 `effStartProcess/StopProcess` 호출, 부모 프로세스 핸들 열기 실패 시에도 실행(Job 객체로 정리),
  MIDI 이벤트 포인터 배열 오프셋 수정.
- **진단**: `%LOCALAPPDATA%\JasonParkBridge\bridge.log` 전면 기록.

---

## 8. Cubase 13+ 사용 팁

- 이전 버전에서 이미 스캔했던 플러그인은 Cubase의 플러그인 블랙리스트에 남아 있을 수 있습니다.
  **스튜디오 → 스튜디오 설정 → VST 플러그인 관리자 → 블랙리스트 다시 검사(Rescan / Reset Blacklist)** 후
  플러그인 폴더를 다시 스캔하세요. 필요 시 Cubase 종료 상태에서
  `%APPDATA%\Steinberg\Cubase <버전>\_VST3Plugins.xml`(또는 Plugins.xml)을 백업 후 삭제하면
  스캔 캐시가 초기화됩니다.
- 출력 폴더 안에 구버전 `<이름>.vst3\` 폴더가 남아 있다면 새 빌더로 다시 생성하거나 수동 삭제 후 재스캔하세요.
- 로그에서 `config source=resource loaded=1`이 보이면 설정이 정상 인식된 것입니다.

## 라이선스

- 이 프로젝트 소스: JasonPark Audio.
- VST 3 SDK v3.8.0: MIT (Steinberg Media Technologies, FetchContent로만 취득).
- VST 2 SDK 코드는 포함하지 않음 (`Source/Vst2Abi.h`는 공개 ABI 사실 기반 클린룸 헤더).
