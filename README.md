# JasonPark Bridge — 32/64비트 VST2 → VST3.8 브릿지

Windows 전용 VST2(2.4) 브릿지 유틸리티입니다. 32비트(x86) 또는 64비트(x64) VST2 `.dll`을
**VST 3.8.0(64비트) 플러그인 번들**로 감싸서 최신 DAW에서 불러올 수 있게 합니다.

- **x64 `.dll`**: 64비트 래퍼가 `LoadLibraryW`로 직접 인프로세스 로드 (지연·오버헤드 최소).
  원하면 `sandbox_x64 = 1`로 x64 헬퍼 격리 실행도 가능.
- **x86 `.dll`**: Win32 x86 격리 헬퍼 프로세스(`JasonParkBridgeHelper32.exe`)와
  고정 레이아웃 공유 메모리 + 이벤트 기반 IPC로 통신. 플러그인 크래시·타임아웃이
  DAW를 죽이지 않고 **무음 출력 + 오류 상태**로 안전 전환됩니다.
- **빌더 GUI**(`JasonParkBridgeBuilder.exe`): 폴더 스캔 → PE 헤더 사전 필터 →
  격리 프로브(`--probe`, JSON) → 원클릭 VST3 번들 생성. EQ-01/Peak-01 가족룩의
  앤티크 브론즈-샴페인 골드 테마.

---

## 1. 구성요소

| 파일 | 산출물 | 설명 |
|---|---|---|
| `Source/Vst2Abi.h` | 헤더 | 클린룸 최소 VST 2.4 C ABI. Steinberg VST2 SDK 헤더를 재배포/참조하지 않고 공개된 ABI 사실만으로 작성. `static_assert`로 x86/x64 오프셋·크기 검증 (`AEffect` 144/192바이트). |
| `Source/BridgeProtocol.h` | 헤더 | 버전 관리(`magic='JPB1'`, `version=1.0`) 공유 메모리 IPC. 전 섹션 `alignas(64)`, 고정 폭 필드만 사용(포인터 없음). x86/x64에서 필드 오프셋·전체 크기(`877,696`바이트)가 1바이트도 다르지 않음을 `static_assert`로 보장. |
| `Source/Helper32/main_helper32.cpp` (+ `Source/Helper/HelperCore.h`) | `JasonParkBridgeHelper32.exe` (Win32 x86) | `--shm/--req/--ack/--dll/--parent-pid`로 구동. MSVC SEH(`__try/__except`)로 플러그인 내부 크래시 포착 → `pluginCrashed=1`. 별도 오디오/컨트롤/GUI 스레드, `WaitForSingleObject(parent)` 고아 방지, `--probe` 모드 포함. |
| `Source/Probe64/main_probe64.cpp` | `JasonParkBridgeProbe64.exe` (x64) | x64용 격리 프로브. 같은 소스가 x64 샌드박스 헬퍼(`sandbox_x64=1`)로도 동작. |
| `Source/Wrapper/BridgeWrapper.cpp` | `JasonParkBridge.vst3` (x64, VST 3.8.0 SDK MIT) | `SingleComponentEffect` 기반 `IAudioProcessor`+`IComponent`+`IEditController`+`IPlugView`. 동적 `IPluginFactory3`(번들 옆 `bridge.ini`의 이름·벤더·FUID·카테고리 반영), `getState/setState`, MIDI/파라미터/타임인포/에디터 연동, 워치독·무음 폴백. |
| `Source/Builder/BridgeBuilder.cpp` (+ `BuilderLayout.h`) | `JasonParkBridgeBuilder.exe` (x64 GUI) | 스캔→프로브→번들 생성. 레이아웃·팔레트 상수는 `BuilderLayout.h` 한 곳에 정의(미리보기 렌더러와 1:1 공유). |
| `Source/BridgeConfig.*`, `Fuid.*`, `ModuleInfo.*`, `PeUtil.*`, `JsonUtil.*` | 공용 라이브러리 | `bridge.ini` 파서/직렬화(UTF-8, 한글·공백·특수문자 왕복), 결정론적 FUID, `moduleinfo.json` 생성, PE32/PE32+ 판별·VST2 엔트리 확인, JSON 유틸. |
| `tests/bridge_test.cpp` | 단위 테스트 | ABI 오프셋/크기, ini 왕복, FUID 충돌/결정성, moduleinfo, PE 판별(가짜 PE 생성), 공유메모리 링버퍼·오디오 핸드셰이크·타임아웃·크래시·고아 감지 모의 테스트. |
| `ci/build_bridge.ps1` + `.github/workflows/build-bridge.yml` | CI | `windows-latest`에서 x64/Win32 두 구성 빌드 → 테스트 → `dist/JasonPark_Bridge_Windows_x64.zip`. |

### 번들 구조 (빌더가 생성)

```
<출력 폴더>/
  TAL-Chorus-LX.vst3/
    Contents/
      x86_64-win/
        TAL-Chorus-LX.vst3               ← JasonParkBridge.vst3 템플릿 복사
        JasonParkBridgeHelper32.exe      ← 공용 헬퍼 동봉 (x86 플러그인용)
        (sandbox_x64=1이면) JasonParkBridgeHelper64.exe
      Resources/
        bridge.ini                       ← UTF-8 설정
        moduleinfo.json                  ← DAW 스캐너용 이름·벤더·FUID
```

### `bridge.ini` 예시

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
```

- 파서는 UTF-8 BOM, CRLF/LF, `#`/`;` 주석, 따옴표 이스케이프(`\\ \" \n \t \uXXXX`)와
  따옴표 없는 Windows 경로를 모두 지원합니다. 알 수 없는 키는 무시(전방 호환).
- `rt_timeout_ms`(오디오 스레드)와 `ctrl_timeout_ms`(컨트롤 RPC)는 분리된 워치독
  타임아웃입니다.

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
| **합계** | | **877,696** | 상태 청크용 별도 매핑 `<shm>_chunk` (8 MiB) |

- **오디오 스레드**: 할당 0건, 락 없음. 호스트가 버퍼를 채우고 `requestSeq`를 올린 뒤
  auto-reset 이벤트로 신호 → 헬퍼가 처리 후 `doneSeq` 설정 + ACK 이벤트. 대기는
  `WaitForSingleObject`(타임아웃)로만 이루어져 busy-wait를 하지 않습니다.
- **크래시 격리**: SEH 예외/타임아웃 시 `pluginCrashed=1`, `status |= kStCrashed|kStError`,
  호스트는 이후 블록을 무음으로 출력하고 컨트롤 호출은 즉시 오류를 반환합니다.
- **고아 방지**: 헬퍼는 `OpenProcess(SYNCHRONIZE, parentPid)` 핸들을 컨트롤 루프의
  `WaitForMultipleObjects`에 포함해 DAW 종료 시 스스로 정리합니다. 래퍼도
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` Job에 헬퍼를 묶어 이중 보호합니다.

---

## 3. 빌드

### GitHub Actions (권장)

1. 새 퍼블릭 저장소 `JasonPark-Bridge`를 만들고 이 폴더의 파일을 푸시합니다.
2. **`.github/workflows/build-bridge.yml`(14줄)** 을 저장소 웹 편집기에서 1회 커밋합니다.
   (Pickle의 GitHub App 토큰에는 `workflows` 권한이 없어 웹 커밋이 필요합니다.)
3. Actions가 `windows-latest`에서:
   - `cmake -A x64` → `JasonParkBridge.vst3`, `JasonParkBridgeBuilder.exe`,
     `JasonParkBridgeProbe64.exe`, `JasonParkBridgeTests.exe` 빌드·테스트
   - `cmake -A Win32` → `JasonParkBridgeHelper32.exe` 빌드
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

---

## 4. 빌더 사용법

1. `JasonParkBridgeBuilder.exe` 실행 (같은 폴더에 `JasonParkBridge.vst3`,
   `JasonParkBridgeHelper32.exe`, `JasonParkBridgeProbe64.exe` 필요).
2. **소스 VST2 폴더** 선택 → 필요하면 `하위 폴더 포함` 체크 → **[스캔]**.
   - PE 헤더로 x86(`0x014c`)/x64(`0x8664`) 판별, `.dll` 아니거나 VST2 엔트리
     (`VSTPluginMain`/`main`)가 없는 파일은 사전 제외.
   - 격리 프로세스(`Helper32 --probe` / `Probe64 --probe`)가 JSON 메타데이터를 회수.
     크래시·타임아웃 파일은 해당 행만 `오류 · 크래시/타임아웃`으로 표시.
3. 목록에서 체크 선택 → **[BRIDGE 생성]** → 지정한 출력 폴더에 VST3 번들 생성.
4. DAW에서 VST3 스캔 후 `JasonPark Bridged` 폴더를 추가.

---

## 5. 검증 결과 (빌드 전 로컬 검증)

- **Zig Clang 22.1.8** (`zig c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror`):
  - 공용 라이브러리 + `tests/bridge_test.cpp` 네이티브 빌드·실행: **PASS 3539 / FAIL 0**
  - ABI `static_assert` 교차 검증: `x86-windows-gnu`(32비트) 및 `x86_64-windows-gnu`,
    `x86_64-linux-gnu` 모두 **오류 0 · 경고 0**
  - `BridgeWrapper.cpp` (`-target x86_64-windows-gnu`, VST 3.8.0 SDK 헤더 포함):
    **오류 0 · 경고 0**
  - `main_helper32.cpp` (`-target x86-windows-gnu`): **오류 0 · 경고 0**
  - `main_probe64.cpp` (`-target x86_64-windows-gnu`): **오류 0 · 경고 0**
  - `BridgeBuilder.cpp` (`-target x86_64-windows-gnu`): **오류 0 · 경고 0**
- **UI 프리뷰**: `downloads/jasonpark_bridge_builder_ui_preview.png` (1200×780, 1:1) —
  `BuilderLayout.h` 상수를 스크립트가 직접 파싱해 렌더(`tools/make_builder_preview.py`).
- **소스 패키지**: `downloads/JasonPark_Bridge_소스.zip`.

> 참고: `BridgeWrapper.cpp`·헬퍼의 MSVC 전용 SEH(`__try/__except`)는 로컬 Clang
> 교차 컴파일에서 폴백 매크로로 문법 검증되었고, 실제 SEH 경로는 Windows CI에서
> MSVC로 빌드됩니다. CI 첫 실행에서 VST3 SDK FetchContent와 MSVC 빌드가 확인됩니다.

---

## 6. 남은 단계 (저장소 푸시 후)

1. `realjasonpark-star/JasonPark-Bridge` 저장소 생성 후 소스 푸시 (아직 미푸시).
2. `.github/workflows/build-bridge.yml`을 웹에서 1회 커밋 → Actions 빌드 확인.
3. 빌드 아티팩트(`JasonPark_Bridge_Windows_x64.zip`)를 받아 실제 32비트 VST2 DLL로
   DAW(VST3 호스트) 스캔·로드·오디오·에디터 동작 확인.

## 라이선스

- 이 프로젝트 소스: JasonPark Audio.
- VST 3 SDK v3.8.0: MIT (Steinberg Media Technologies, FetchContent로만 취득).
- VST 2 SDK 코드는 포함하지 않음 (`Source/Vst2Abi.h`는 공개 ABI 사실 기반 클린룸 헤더).
