// ============================================================================
//  JasonPark Bridge - Builder/BridgeBuilder.cpp
//  Windows x64 GUI utility: scans VST2 .dll files, probes metadata in a
//  separate helper process (PE pre-filter -> isolated --probe), then creates
//  flat single-file VST3 modules directly in the chosen output folder:
//      <Out>\<Name>.vst3                 (wrapper PE + embedded RCDATA config)
//      <Out>\JasonParkBridgeHelper32.exe  (shared by all x86 bridges, once)
//      <Out>\JasonParkBridgeHelper64.exe  (only when 64-bit sandbox is used)
//  No per-plugin subfolders and no moduleinfo.json are produced.
//
//  UI look: antique bronze / champagne gold "JasonPark" family (same palette
//  and 1:1 geometry as BuilderLayout.h and the preview renderer).
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <objbase.h>

#include "BridgeConfig.h"
#include "BridgeProtocol.h"
#include "BuilderLayout.h"
#include "Fuid.h"
#include "JsonUtil.h"
#include "ModuleInfo.h"
#include "PeUtil.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace jpb;
using namespace jpb::ui;

// ---------------------------------------------------------------------------
//  Text conversion helpers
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

static std::wstring dirnameOf(const std::wstring& path) {
    std::size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring(L".") : path.substr(0, pos);
}

static std::wstring filenameOf(const std::wstring& path) {
    std::size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

static std::wstring trimW(std::wstring s) {
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r' || s[b] == L'\n')) ++b;
    while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r' || s[e - 1] == L'\n')) --e;
    return s.substr(b, e - b);
}

static bool endsWithNoCase(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        wchar_t a = s[s.size() - suffix.size() + i];
        wchar_t b = suffix[i];
        if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a - L'A' + L'a');
        if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b - L'A' + L'a');
        if (a != b) return false;
    }
    return true;
}

static bool fileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool dirExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static bool readFileAll(const std::wstring& path, std::vector<uint8_t>& out, std::size_t maxBytes) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || static_cast<uint64_t>(sz.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<std::size_t>(sz.QuadPart));
    DWORD read = 0;
    const BOOL ok = sz.QuadPart == 0 ||
                    ReadFile(h, out.data(), static_cast<DWORD>(sz.QuadPart), &read, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    out.resize(read);
    return true;
}

static bool writeFileAll(const std::wstring& path, const void* data, std::size_t size) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = size == 0 || (WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr) && written == size);
    CloseHandle(h);
    return ok;
}

static bool ensureDirectory(const std::wstring& path) {
    if (path.empty()) return false;
    if (dirExistsW(path)) return true;
    std::wstring parent = dirnameOf(path);
    if (!parent.empty() && parent != path) {
        if (!ensureDirectory(parent)) return false;
    }
    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS && dirExistsW(path);
}

// ---------------------------------------------------------------------------
//  Application state
// ---------------------------------------------------------------------------
enum EntryStatus { kEntryReady = 0, kEntryBuilt, kEntryError, kEntrySkipped };

struct PluginEntry {
    std::wstring dllPath;
    std::string name;
    std::string vendor;
    std::string product;
    std::string category;
    std::string arch;  // "x86" / "x64"
    int32_t uniqueID = 0;
    int32_t version = 0;
    int32_t vendorVersion = 0;
    int32_t plugCategory = 0;
    int numParams = 0;
    int numPrograms = 0;
    int numInputs = 2;
    int numOutputs = 2;
    int initialDelay = 0;
    int tailSize = 0;
    uint32_t flags = 0;
    bool hasEditor = false;
    bool isSynth = false;
    bool canReplacing = false;
    bool canDouble = false;
    std::string uid;
    bool checked = true;
    bool built = false;
    EntryStatus status = kEntryReady;
    std::string statusText;
};

struct AppState {
    HWND hwnd = nullptr;
    HWND editSrc = nullptr;
    HWND editOut = nullptr;
    HFONT fontBrand = nullptr;
    HFONT fontSubtitle = nullptr;
    HFONT fontLabel = nullptr;
    HFONT fontBody = nullptr;
    HFONT fontBodyBold = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontSmallBold = nullptr;
    HFONT fontMono = nullptr;
    HFONT fontButton = nullptr;
    HFONT fontEdit = nullptr;
    HBRUSH editBrush = nullptr;

    std::wstring exeDir;
    std::wstring outDir;

    std::vector<PluginEntry> entries;
    std::vector<PluginEntry> pendingEntries;
    std::mutex entriesMutex;
    int selectedRow = 4;
    int hoverRow = -1;
    int scroll = 0;

    bool recursive = true;
    bool sandboxX64 = false;
    bool embedEditor = false;   // v1.3: unchecked = detached floating editor (stable mode)
    bool scanning = false;
    std::atomic<bool> scanCancel{false};
    std::thread scanThread;
    std::atomic<int> scanSkipped{0};

    std::string log1;
    std::string log2;
    std::string footerInfo;
    float progress = 0.0f;

    int hoverControl = 0;   // control id under cursor
    int pressedControl = 0;
    int hoverLink = 0;
};
static AppState g_app;
static wchar_t g_className[] = L"JasonParkBridgeBuilderWindow";

// control ids for hit-testing
enum ControlId {
    kCtlNone = 0,
    kCtlSrcBrowse,
    kCtlOutBrowse,
    kCtlRecursive,
    kCtlScan,
    kCtlOpenFolder,
    kCtlSandbox,
    kCtlSelAll,
    kCtlSelNone,
    kCtlTableHeaderCheck,
    kCtlRowCheck,     // + row index passed via pressedRow
    kCtlLogClear,
    kCtlOpenOut,
    kCtlBuild,
    kCtlEmbedEditor
};
static int g_pressedRow = -1;

static void setLog(const std::string& line) {
    g_app.log2 = g_app.log1;
    g_app.log1 = line;
    if (g_app.hwnd) InvalidateRect(g_app.hwnd, nullptr, FALSE);
}

static std::string timestamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u  ", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

static void logLine(const std::string& line) { setLog(timestamp() + line); }

static std::wstring uiWide(const char* s) { return utf8ToWide(s); }

static int checkedCount() {
    int n = 0;
    for (const auto& e : g_app.entries)
        if (e.checked) ++n;
    return n;
}

static bool allChecked() {
    if (g_app.entries.empty()) return false;
    for (const auto& e : g_app.entries)
        if (!e.checked) return false;
    return true;
}

static void updateFooterSummary() {
    int total = static_cast<int>(g_app.entries.size());
    if (total == 0) {
        g_app.footerInfo = "스캔된 플러그인이 없습니다. 소스 폴더를 선택하고 [스캔]을 눌러 주세요.";
        g_app.progress = 0.0f;
        return;
    }
    int sel = checkedCount();
    int built = 0, failed = 0;
    for (const auto& e : g_app.entries) {
        if (e.status == kEntryBuilt) ++built;
        if (e.status == kEntryError) ++failed;
    }
    char buf[256];
    if (built > 0) {
        std::snprintf(buf, sizeof(buf), "완료: %d개 생성 · 실패 %d · 선택 %d / 전체 %d", built, failed,
                      sel, total);
        g_app.progress = 1.0f;
    } else {
        std::snprintf(buf, sizeof(buf), "선택 %d / 전체 %d  ·  [BRIDGE 생성]을 눌러 출력 폴더에 .vst3 파일을 만듭니다", sel,
                      total);
    }
    g_app.footerInfo = buf;
}

// ---------------------------------------------------------------------------
//  GDI helpers
// ---------------------------------------------------------------------------
static COLORREF col(unsigned rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

static void fillRounded(HDC dc, int x, int y, int w, int h, int r, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBr = SelectObject(dc, br);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, x, y, x + w, y + h, r, r);
    SelectObject(dc, oldBr);
    SelectObject(dc, oldPen);
    DeleteObject(br);
    DeleteObject(pen);
}

static void fillSolid(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r{x, y, x + w, y + h};
    HBRUSH br = CreateSolidBrush(c);
    FillRect(dc, &r, br);
    DeleteObject(br);
}

static void gradientV(HDC dc, int x, int y, int w, int h, COLORREF top, COLORREF bottom) {
    TRIVERTEX tv[2]{};
    tv[0].x = x;
    tv[0].y = y;
    tv[0].Red = static_cast<COLOR16>(((top >> 16) & 0xFF) << 8);
    tv[0].Green = static_cast<COLOR16>(((top >> 8) & 0xFF) << 8);
    tv[0].Blue = static_cast<COLOR16>((top & 0xFF) << 8);
    tv[0].Alpha = 0xFF00;
    tv[1].x = x + w;
    tv[1].y = y + h;
    tv[1].Red = static_cast<COLOR16>(((bottom >> 16) & 0xFF) << 8);
    tv[1].Green = static_cast<COLOR16>(((bottom >> 8) & 0xFF) << 8);
    tv[1].Blue = static_cast<COLOR16>((bottom & 0xFF) << 8);
    tv[1].Alpha = 0xFF00;
    GRADIENT_RECT gr{0, 1};
    GradientFill(dc, tv, 2, &gr, 1, GRADIENT_FILL_RECT_V);
}

static RECT rectOf(int x, int y, int w, int h) { return RECT{x, y, x + w, y + h}; }

static void drawTextW(HDC dc, HFONT font, COLORREF color, int x, int y, int w, int h,
                      const std::wstring& text, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    HGDIOBJ old = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    RECT r = rectOf(x, y, w, h);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &r, flags);
    SelectObject(dc, old);
}

static void drawTextA(HDC dc, HFONT font, COLORREF color, int x, int y, int w, int h,
                      const std::string& utf8, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    drawTextW(dc, font, color, x, y, w, h, uiWide(utf8.c_str()), flags);
}

static void paintCheckbox(HDC dc, int x, int y, int s, bool checked, bool hovered) {
    COLORREF border = hovered ? col(kColGoldBright) : col(kColBronze);
    fillRounded(dc, x, y, s, s, 5, checked ? col(kColGoldMid) : col(kColPanelAlt), border);
    if (checked) {
        HPEN pen = CreatePen(PS_SOLID, 2, col(kColBtnTextDark));
        HGDIOBJ old = SelectObject(dc, pen);
        POINT pts[4] = {{x + s * 22 / 100, y + s * 52 / 100},
                        {x + s * 42 / 100, y + s * 72 / 100},
                        {x + s * 78 / 100, y + s * 30 / 100},
                        {0, 0}};
        POINT p3[3] = {pts[0], pts[1], pts[2]};
        Polyline(dc, p3, 3);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
}

enum ButtonStyle { kBtnNormal, kBtnGold, kBtnDisabled, kBtnDanger };

static void paintButton(HDC dc, int x, int y, int w, int h, const std::wstring& label, ButtonStyle style,
                        bool hovered, bool pressed) {
    const int r = 8;
    if (style == kBtnGold) {
        COLORREF top = hovered ? col(0xFBEAC2) : col(kColGoldBright);
        COLORREF bot = pressed ? col(0xA98544) : col(kColGoldMid);
        // base fill + border
        fillRounded(dc, x, y, w, h, r, col(kColGoldMid), col(0xFFF2D0));
        // gradient inside (clipped by rounded rect)
        HRGN rgn = CreateRoundRectRgn(x + 1, y + 1, x + w - 1, y + h - 1, r, r);
        SelectClipRgn(dc, rgn);
        gradientV(dc, x + 1, y + 1, w - 2, h - 2, top, bot);
        SelectClipRgn(dc, nullptr);
        DeleteObject(rgn);
        drawTextW(dc, g_app.fontButton, col(kColBtnTextDark), x, y - 1, w, h, label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (style == kBtnDisabled) {
        fillRounded(dc, x, y, w, h, r, col(kColPanel), col(kColBorderSoft));
        drawTextW(dc, g_app.fontButton, col(kColTextDim), x, y, w, h, label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        COLORREF fill = pressed ? col(0x231B12) : (hovered ? col(0x352A1D) : col(kColPanelRaised));
        COLORREF border = hovered ? col(kColGold) : col(kColBronze);
        fillRounded(dc, x, y, w, h, r, fill, border);
        drawTextW(dc, g_app.fontButton, hovered ? col(kColGoldBright) : col(kColGold), x, y, w, h, label,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

// ---------------------------------------------------------------------------
//  Painting
// ---------------------------------------------------------------------------
static std::wstring archText(const std::string& arch) { return arch == "x64" ? L"64-bit" : L"32-bit"; }

static std::wstring typeText(const PluginEntry& e) {
    if (e.isSynth) return L"Instrument";
    if (!e.category.empty()) {
        std::size_t bar = e.category.find('|');
        std::string first = bar == std::string::npos ? e.category : e.category.substr(0, bar);
        if (first == "Instrument") return L"Instrument";
    }
    return L"Fx";
}

static void paintUi(HDC dc) {
    AppState& a = g_app;
    const int W = kWinW, H = kWinH;

    // 1) background
    gradientV(dc, 0, 0, W, H, col(kColBgTop), col(kColBgBottom));

    // 2) header
    gradientV(dc, 0, 0, W, kHeaderH, col(kColHeaderTop), col(kColHeaderBottom));
    fillSolid(dc, 0, kHeaderH - 1, W, 1, col(kColBorder));
    fillSolid(dc, 0, kHeaderH - 2, W, 1, col(kColBorderSoft));

    // logo diamond emblem
    {
        const int cx = kLogoX + kLogoSize / 2;
        const int cy = kLogoY + kLogoSize / 2;
        const int d = kLogoSize / 2;
        POINT outer[4] = {{cx, cy - d}, {cx + d, cy}, {cx, cy + d}, {cx - d, cy}};
        POINT inner[4] = {{cx, cy - d + 5}, {cx + d - 5, cy}, {cx, cy + d - 5}, {cx - d + 5, cy}};
        HBRUSH br = CreateSolidBrush(col(0x30251A));
        HPEN pen = CreatePen(PS_SOLID, 2, col(kColGold));
        HGDIOBJ ob = SelectObject(dc, br);
        HGDIOBJ op = SelectObject(dc, pen);
        Polygon(dc, outer, 4);
        SelectObject(dc, ob);
        DeleteObject(br);
        DeleteObject(pen);
        br = CreateSolidBrush(col(kColBronze));
        pen = CreatePen(PS_SOLID, 1, col(kColGoldMid));
        ob = SelectObject(dc, br);
        op = SelectObject(dc, pen);
        Polygon(dc, inner, 4);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(br);
        DeleteObject(pen);
        drawTextW(dc, a.fontSubtitle, col(kColGoldBright), cx - 24, cy - 10, 48, 20, L"JP",
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    drawTextW(dc, a.fontBrand, col(kColText), kBrandX, kBrandY, 620, 38, L"JasonPark Bridge");
    drawTextW(dc, a.fontSubtitle, col(kColGoldMid), kSubtitleX, kSubtitleY, 620, 18,
              L"VST2  →  VST3   BRIDGE BUILDER");

    // header pill
    fillRounded(dc, kPillX, kPillY, kPillW, kPillH, kPillH / 2, col(kColPanelRaised), col(kColBronze));
    drawTextW(dc, a.fontSmallBold, col(kColGold), kPillX, kPillY, kPillW, kPillH,
              L"32 / 64-BIT   ·   VST 3.8.0", DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 3) source row
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kSrcLabelX, kSrcLabelY, 400, 16, "소스 VST2 폴더  (.dll)");
    fillRounded(dc, kSrcEditX, kSrcEditY, kSrcEditW, kSrcEditH, 6, col(kColPanelAlt), col(kColBorderSoft));
    paintButton(dc, kSrcBrowseX, kSrcBrowseY, kSrcBrowseW, kSrcBrowseH, L"찾아보기…", kBtnNormal,
                a.hoverControl == kCtlSrcBrowse, a.pressedControl == kCtlSrcBrowse);
    paintCheckbox(dc, kRecursiveBoxX, kRecursiveBoxY, kRecursiveBoxS, a.recursive,
                  a.hoverControl == kCtlRecursive);
    drawTextA(dc, a.fontBody, col(kColText), kRecursiveLabelX, kRecursiveLabelY, 140, 22, "하위 폴더 포함");
    paintButton(dc, kScanBtnX, kScanBtnY, kScanBtnW, kScanBtnH, a.scanning ? L"스캔 중…" : L"스캔",
                a.scanning ? kBtnDisabled : kBtnGold, a.hoverControl == kCtlScan,
                a.pressedControl == kCtlScan);

    // 4) output row
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kOutLabelX, kOutLabelY, 400, 16, "출력 VST3 폴더");
    fillRounded(dc, kOutEditX, kOutEditY, kOutEditW, kOutEditH, 6, col(kColPanelAlt), col(kColBorderSoft));
    paintButton(dc, kOutBrowseX, kOutBrowseY, kOutBrowseW, kOutBrowseH, L"찾아보기…", kBtnNormal,
                a.hoverControl == kCtlOutBrowse, a.pressedControl == kCtlOutBrowse);
    paintButton(dc, kOpenFolderX, kOpenFolderY, kOpenFolderW, kOpenFolderH, L"출력 폴더 열기", kBtnNormal,
                a.hoverControl == kCtlOpenFolder, a.pressedControl == kCtlOpenFolder);
    paintCheckbox(dc, kSandboxBoxX, kSandboxBoxY, kSandboxBoxS, a.sandboxX64, a.hoverControl == kCtlSandbox);
    drawTextA(dc, a.fontSmall, col(kColText), kSandboxLabelX, kSandboxLabelY, 120, 22, "64비트 샌드박스");

    // 5) stats bar
    fillRounded(dc, kStatsX, kStatsY, kStatsW, kStatsH, 6, col(kColPanel), col(kColBorderSoft));
    // v1.3: editor window mode (unchecked = detached floating window, stable mode)
    paintCheckbox(dc, kEmbedBoxX, kEmbedBoxY, kEmbedBoxS, a.embedEditor,
                  a.hoverControl == kCtlEmbedEditor);
    drawTextA(dc, a.fontSmall, col(kColTextMuted), kEmbedLabelX, kEmbedLabelY, 110, 22,
              "에디터 임베드");
    {
        int total = static_cast<int>(a.entries.size());
        int c32 = 0, c64 = 0;
        for (const auto& e : a.entries) {
            if (e.arch == "x64") ++c64;
            else ++c32;
        }
        char line[256];
        if (a.scanning) {
            std::snprintf(line, sizeof(line), "스캔 중…  ·  감지 %d  ·  32-bit %d / 64-bit %d  ·  건너뜀 %d", total,
                          c32, c64, a.scanSkipped.load());
        } else if (total == 0) {
            std::snprintf(line, sizeof(line), "감지된 플러그인 없음  ·  소스 폴더를 선택하고 스캔을 눌러 주세요");
        } else {
            std::snprintf(line, sizeof(line), "감지된 VST2 플러그인 %d   ·   선택 %d   ·   32-bit %d / 64-bit %d   ·   스캔 완료",
                          total, checkedCount(), c32, c64);
        }
        drawTextA(dc, a.fontBody, col(kColText), kStatsTextX, kStatsTextY, 760, 22, line);
        if (total > 0) {
            drawTextW(dc, a.fontSmallBold, a.hoverLink == 1 ? col(kColGoldBright) : col(kColGold), kSelAllX,
                      kSelAllY, 84, 22, L"모두 선택", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            drawTextW(dc, a.fontSmallBold, a.hoverLink == 2 ? col(kColGoldBright) : col(kColGold), kSelNoneX,
                      kSelNoneY, 84, 22, L"모두 해제", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    // 6) table header
    fillRounded(dc, kTableX, kTableHeaderY, kStatsW, kTableHeaderH, 6, col(kColPanelAlt), col(kColBorderSoft));
    paintCheckbox(dc, kColCheckX, kTableHeaderY + 7, kColCheckS, allChecked(), a.hoverControl == kCtlTableHeaderCheck);
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kColNameX, kTableHeaderY, 300, kTableHeaderH, "플러그인 이름");
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kColVendorX, kTableHeaderY, 180, kTableHeaderH, "벤더");
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kColArchX, kTableHeaderY, 90, kTableHeaderH, "아키텍처");
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kColTypeX, kTableHeaderY, 100, kTableHeaderH, "종류");
    drawTextA(dc, a.fontSmallBold, col(kColTextMuted), kColStatusX, kTableHeaderY, 240, kTableHeaderH, "상태");

    // 7) rows
    const int total = static_cast<int>(a.entries.size());
    const int first = std::clamp(a.scroll, 0, std::max(0, total - kVisibleRows));
    if (total == 0) {
        drawTextA(dc, a.fontBody, col(kColTextDim), kTableX + 16, kTableRowsY + 40, kStatsW - 32, 24,
                  "스캔된 플러그인이 없습니다 — 소스 폴더를 선택하고 [스캔]을 눌러 주세요.",
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    for (int vi = 0; vi < kVisibleRows; ++vi) {
        const int idx = first + vi;
        if (idx >= total) break;
        PluginEntry e;
        {
            std::lock_guard<std::mutex> lk(a.entriesMutex);
            e = a.entries[idx];
        }
        const int y = kTableRowsY + vi * kRowH;
        if (idx == a.selectedRow) {
            fillSolid(dc, kTableX, y, kStatsW, kRowH, col(kColRowSelected));
            fillSolid(dc, kTableX, y, 3, kRowH, col(kColGold));
        } else if (idx == a.hoverRow) {
            fillSolid(dc, kTableX, y, kStatsW, kRowH, col(kColRowHover));
        } else if (vi & 1) {
            fillSolid(dc, kTableX, y, kStatsW, kRowH, col(kColRowOdd));
        }
        fillSolid(dc, kTableX, y + kRowH - 1, kStatsW, 1, col(kColBorderSoft));

        paintCheckbox(dc, kColCheckX, y + (kRowH - kColCheckS) / 2, kColCheckS, e.checked,
                      idx == a.hoverRow);
        drawTextA(dc, a.fontBodyBold, col(kColText), kColNameX, y, 360, kRowH, e.name,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        drawTextA(dc, a.fontBody, col(kColTextMuted), kColVendorX, y, 210, kRowH, e.vendor,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        // arch pill
        {
            const bool x64 = e.arch == "x64";
            fillRounded(dc, kColArchX, y + (kRowH - kColArchH) / 2, kColArchW, kColArchH, kColArchH / 2,
                        col(x64 ? kColArch64Bg : kColArch32Bg), col(x64 ? kColGold : kColBronze));
            drawTextW(dc, a.fontSmallBold, col(x64 ? kColArch64Text : kColArch32Text), kColArchX,
                      y + (kRowH - kColArchH) / 2, kColArchW, kColArchH, archText(e.arch),
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        drawTextW(dc, a.fontBody, e.isSynth ? col(kColGold) : col(kColTextMuted), kColTypeX, y, 110, kRowH,
                  typeText(e));
        // status
        COLORREF stc = col(kColTextMuted);
        std::string st = e.statusText;
        if (e.status == kEntryBuilt) { stc = col(kColSuccess); if (st.empty()) st = "생성됨"; }
        else if (e.status == kEntryError) { stc = col(kColError); if (st.empty()) st = "오류"; }
        else if (e.status == kEntrySkipped) { stc = col(kColWarn); }
        else if (st.empty()) st = "준비됨";
        drawTextA(dc, a.fontBody, stc, kColStatusX, y, 270, kRowH, st,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    // scrollbar
    if (total > kVisibleRows) {
        const int trackY = kTableRowsY;
        const int trackH = kVisibleRows * kRowH;
        fillRounded(dc, kScrollbarX, trackY, kScrollbarW, trackH, 4, col(kColPanelAlt), col(kColBorderSoft));
        const int thumbH = std::max(30, trackH * kVisibleRows / total);
        const int maxScroll = total - kVisibleRows;
        const int thumbY = trackY + (trackH - thumbH) * first / std::max(1, maxScroll);
        fillRounded(dc, kScrollbarX, thumbY, kScrollbarW, thumbH, 4, col(kColBronze), col(kColGoldMid));
    }

    // 8) footer
    drawTextA(dc, a.fontBody, a.progress >= 1.0f ? col(kColGoldBright) : col(kColText), kFooterInfoX,
              kFooterInfoY, 660, 20, a.footerInfo, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    fillRounded(dc, kProgressX, kProgressY, kProgressW, kProgressH, 4, col(kColProgressTrack), col(kColBorderSoft));
    if (a.progress > 0.0f) {
        int pw = static_cast<int>(kProgressW * std::clamp(a.progress, 0.0f, 1.0f));
        if (pw > 2) fillRounded(dc, kProgressX, kProgressY, pw, kProgressH, 4, col(kColGoldMid), col(kColGold));
    }
    paintButton(dc, kLogClearX, kLogClearY, kLogClearW, kLogClearH, L"로그 지우기", kBtnNormal,
                a.hoverControl == kCtlLogClear, a.pressedControl == kCtlLogClear);
    paintButton(dc, kOpenOutBtnX, kOpenOutBtnY, kOpenOutBtnW, kOpenOutBtnH, L"출력 폴더 열기", kBtnNormal,
                a.hoverControl == kCtlOpenOut, a.pressedControl == kCtlOpenOut);
    {
        const bool canBuild = !a.scanning && checkedCount() > 0;
        paintButton(dc, kBuildBtnX, kBuildBtnY, kBuildBtnW, kBuildBtnH, L"BRIDGE 생성",
                    canBuild ? kBtnGold : kBtnDisabled, a.hoverControl == kCtlBuild,
                    a.pressedControl == kCtlBuild);
    }

    // 9) log panel
    fillRounded(dc, kLogX, kLogY, kLogW, kLogH, 6, col(kColPanelAlt), col(kColBorderSoft));
    drawTextA(dc, a.fontMono, col(kColTextMuted), kLogLine1X, kLogLine1Y, kLogW - 28, 20,
              a.log1.empty() ? "준비 완료 — 소스 폴더를 선택하고 [스캔]을 누르세요." : a.log1,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    drawTextA(dc, a.fontMono, col(kColTextDim), kLogLine1X, kLogLine2Y, kLogW - 28, 20, a.log2,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 10) status bar
    fillSolid(dc, 0, kStatusBarY - 1, W, 1, col(kColBorderSoft));
    drawTextW(dc, a.fontSmall, col(kColTextDim), kStatusLeftX, kStatusLeftY, 760, 16,
              L"JasonPark Audio  ·  VST 3.8.0 (MIT SDK)  ·  JasonParkBridgeHelper32.exe 동봉");
    drawTextW(dc, a.fontSmall, col(kColTextDim), kStatusRightX, kStatusRightY, 140, 16, L"Builder 1.0.0",
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

// ---------------------------------------------------------------------------
//  Folder picker / shell
// ---------------------------------------------------------------------------
static bool pickFolder(HWND owner, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                out = p;
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

static void openFolder(const std::wstring& dir) {
    if (dir.empty()) return;
    ShellExecuteW(g_app.hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------------------
//  Probe process
// ---------------------------------------------------------------------------
static bool runProbeProcess(const std::wstring& exe, const std::wstring& dllPath, uint32_t timeoutMs,
                            std::string& outJson, bool& timedOut) {
    outJson.clear();
    timedOut = false;
    if (!fileExistsW(exe)) return false;
    std::wstring cmd = L"\"" + exe + L"\" --probe --dll \"" + dllPath + L"\" --timeout " +
                       std::to_wstring(timeoutMs);
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    const BOOL created = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!created) {
        CloseHandle(readPipe);
        return false;
    }

    char buf[4096];
    auto drain = [&]() {
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
            DWORD got = 0;
            if (!ReadFile(readPipe, buf, std::min<DWORD>(avail, sizeof(buf) - 1), &got, nullptr) || got == 0)
                break;
            outJson.append(buf, got);
        }
    };

    const ULONGLONG deadline = GetTickCount64() + timeoutMs + 800;
    for (;;) {
        drain();
        DWORD w = WaitForSingleObject(pi.hProcess, 10);
        if (w == WAIT_OBJECT_0) break;
        if (GetTickCount64() >= deadline) {
            timedOut = true;
            TerminateProcess(pi.hProcess, 5);
            WaitForSingleObject(pi.hProcess, 500);
            break;
        }
    }
    drain();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(readPipe);
    return true;
}

// ---------------------------------------------------------------------------
//  Scanning
// ---------------------------------------------------------------------------
static void enumerateDlls(const std::wstring& dir, bool recursive, std::vector<std::wstring>& out,
                          int depth = 0) {
    if (depth > 32) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                enumerateDlls(full, recursive, out, depth + 1);
        } else {
            if (endsWithNoCase(fd.cFileName, L".dll")) out.push_back(full);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool parseProbeJson(const std::string& json, PluginEntry& e, std::string& err, bool& crash) {
    bool ok = false;
    crash = false;
    if (!jsonGetBool(json, "ok", ok)) {
        err = "프로브 응답 해석 실패";
        return false;
    }
    jsonGetBool(json, "crash", crash);
    if (!ok) {
        std::string e2;
        if (jsonGetString(json, "error", e2)) err = e2;
        else err = crash ? "플러그인 크래시" : "프로브 실패";
        return false;
    }
    auto getStr = [&](const char* key, std::string& dst) {
        std::string v;
        if (jsonGetString(json, key, v)) dst = v;
    };
    auto getInt = [&](const char* key, int32_t& dst) {
        int64_t v = 0;
        if (jsonGetInt(json, key, v)) dst = static_cast<int32_t>(v);
    };
    auto getBool = [&](const char* key, bool& dst) {
        bool v = false;
        if (jsonGetBool(json, key, v)) dst = v;
    };
    getStr("name", e.name);
    getStr("vendor", e.vendor);
    getStr("product", e.product);
    getStr("category", e.category);
    getInt("plugCategory", e.plugCategory);
    getInt("uniqueID", e.uniqueID);
    getInt("version", e.version);
    getInt("vendorVersion", e.vendorVersion);
    getInt("numParams", e.numParams);
    getInt("numPrograms", e.numPrograms);
    getInt("numInputs", e.numInputs);
    getInt("numOutputs", e.numOutputs);
    {
        int64_t fl = 0;
        if (jsonGetInt(json, "flags", fl)) e.flags = static_cast<uint32_t>(fl);
    }
    getInt("initialDelay", e.initialDelay);
    getInt("tailSize", e.tailSize);
    getBool("hasEditor", e.hasEditor);
    getBool("isSynth", e.isSynth);
    getBool("canReplacing", e.canReplacing);
    getBool("canDouble", e.canDouble);
    if (e.name.empty()) e.name = "Bridged Plugin";
    if (e.vendor.empty()) e.vendor = "Unknown";
    if (e.category.empty()) e.category = e.isSynth ? "Instrument|Synth" : "Fx";
    return true;
}

static void scanWorker(std::vector<std::wstring> files) {
    AppState& a = g_app;
    const std::wstring helper32 = a.exeDir + L"\\JasonParkBridgeHelper32.exe";
    const std::wstring probe64a = a.exeDir + L"\\JasonParkBridgeProbe64.exe";
    const std::wstring probe64b = a.exeDir + L"\\JasonParkBridgeHelper64.exe";

    int processed = 0;
    for (const std::wstring& file : files) {
        if (a.scanCancel.load(std::memory_order_acquire)) break;
        ++processed;

        std::vector<uint8_t> bytes;
        PeInfo pe;
        bool havePe = readFileAll(file, bytes, 256u * 1024u * 1024u) &&
                      parsePe(bytes.data(), bytes.size(), pe);
        if (!havePe || pe.arch == PeArch::Unknown) {
            a.scanSkipped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (pe.hasExportDirectory && !pe.hasVst2Entry) {
            a.scanSkipped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        PluginEntry entry;
        {
            // Store an absolute path: the wrapper reads dll_path from the
            // embedded config at load time, possibly with a different cwd.
            wchar_t full[MAX_PATH * 4]{};
            const DWORD fn = GetFullPathNameW(file.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr);
            entry.dllPath = (fn > 0 && fn < std::size(full)) ? std::wstring(full) : file;
        }
        entry.arch = pe.arch == PeArch::X64 ? "x64" : "x86";
        entry.name = wideToUtf8(filenameOf(file));

        const std::wstring& helperExe = (pe.arch == PeArch::X64)
                                            ? (fileExistsW(probe64a) ? probe64a : probe64b)
                                            : helper32;
        if (!fileExistsW(helperExe)) {
            entry.status = kEntryError;
            entry.statusText = "오류 · 프로브 실행 파일 없음";
            entry.checked = false;
            std::lock_guard<std::mutex> lk(a.entriesMutex);
            a.pendingEntries.push_back(entry);
            PostMessageW(a.hwnd, kMsgScanProgress, 0, 0);
            continue;
        }

        std::string json;
        bool timedOut = false;
        const bool ran = runProbeProcess(helperExe, file, kProbeTimeoutMs, json, timedOut);
        std::string err;
        bool crash = false;
        bool ok = ran && !timedOut && parseProbeJson(json, entry, err, crash);
        if (!ran) {
            entry.status = kEntryError;
            entry.statusText = "오류 · 프로브 실행 실패";
            entry.checked = false;
        } else if (timedOut) {
            entry.status = kEntryError;
            entry.statusText = "오류 · 타임아웃";
            entry.checked = false;
        } else if (!ok) {
            entry.status = kEntryError;
            entry.statusText = crash ? "오류 · 크래시" : ("오류 · " + err);
            entry.checked = false;
        } else {
            entry.status = kEntryReady;
            entry.statusText = "준비됨";
            entry.checked = true;
            entry.uid = fuidToHex(makePluginFuid(entry.name, entry.vendor, entry.uniqueID,
                                                 wideToUtf8(entry.dllPath), entry.arch));
        }

        {
            std::lock_guard<std::mutex> lk(a.entriesMutex);
            a.pendingEntries.push_back(entry);
        }
        PostMessageW(a.hwnd, kMsgScanProgress, 0, 0);
    }
    PostMessageW(a.hwnd, kMsgScanDone, processed, a.scanSkipped.load());
}

static void startScan() {
    AppState& a = g_app;
    if (a.scanning) return;
    wchar_t buf[2048]{};
    GetWindowTextW(a.editSrc, buf, 2047);
    std::wstring src = trimW(buf);
    if (src.empty() || !dirExistsW(src)) {
        logLine("[오류] 소스 폴더를 확인해 주세요.");
        a.footerInfo = "소스 폴더가 없습니다 — [찾아보기…]로 폴더를 선택하세요.";
        a.progress = 0.0f;
        InvalidateRect(a.hwnd, nullptr, FALSE);
        return;
    }
    GetWindowTextW(a.editOut, buf, 2047);
    a.outDir = trimW(buf);
    if (a.outDir.empty()) {
        a.outDir = src + L"\\VST3_Bridged";
        SetWindowTextW(a.editOut, a.outDir.c_str());
    }

    if (a.scanThread.joinable()) a.scanThread.join();
    {
        std::lock_guard<std::mutex> lk(a.entriesMutex);
        a.entries.clear();
        a.pendingEntries.clear();
    }
    a.selectedRow = -1;
    a.hoverRow = -1;
    a.scroll = 0;
    a.scanSkipped.store(0);
    a.progress = 0.2f;
    a.footerInfo = "스캔 중…  VST2 DLL을 찾는 중입니다.";
    a.scanCancel.store(false);
    a.scanning = true;
    logLine("[스캔] " + wideToUtf8(src) + (a.recursive ? "  (하위 폴더 포함)" : ""));
    InvalidateRect(a.hwnd, nullptr, FALSE);

    std::vector<std::wstring> files;
    enumerateDlls(src, a.recursive, files);
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        a.scanning = false;
        a.progress = 0.0f;
        a.footerInfo = "스캔된 플러그인이 없습니다. 소스 폴더를 선택하고 [스캔]을 눌러 주세요.";
        logLine("[스캔] .dll 파일을 찾지 못했습니다.");
        InvalidateRect(a.hwnd, nullptr, FALSE);
        return;
    }
    a.scanThread = std::thread(scanWorker, std::move(files));
}

// ---------------------------------------------------------------------------
//  Building VST3 bundles
// ---------------------------------------------------------------------------
static std::wstring sanitizeFileName(const std::string& utf8Name, const std::string& arch) {
    std::wstring w = utf8ToWide(utf8Name);
    std::wstring out;
    for (wchar_t c : w) {
        if (c < 32) continue;
        if (c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' || c == L'|' ||
            c == L'?' || c == L'*')
            continue;
        out.push_back(c);
    }
    out = trimW(out);
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
    if (out.empty()) out = arch == "x64" ? L"Bridged Plugin (x64)" : L"Bridged Plugin (x86)";
    if (out.size() > 120) out.resize(120);
    return out;
}

static std::wstring lowerWide(std::wstring s) {
    for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return s;
}

static std::string versionStringFromInt(int32_t v) {
    if (v <= 0) return "1.0.0";
    char buf[32];
    const int major = v / 1000;
    const int minor = (v / 100) % 10;
    const int patch = v % 100;
    std::snprintf(buf, sizeof(buf), "%d.%d.%d", major > 0 ? major : 1, minor, patch);
    return buf;
}

// Recursive directory removal (only used for old v1 bundle folders that
// belong to this Builder: <Out>\<Name>.vst3 directories).
static bool removeTree(const std::wstring& path) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring child = path + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!removeTree(child)) {
                    FindClose(h);
                    return false;
                }
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(child.c_str())) {
                    FindClose(h);
                    return false;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != 0;
}

// Embeds the bridge config into the copied .vst3 PE image as an RCDATA
// resource named "JPB_CONFIG" (read back by the wrapper via FindResourceW on
// its own HMODULE).
static bool embedConfigResource(const std::wstring& exePath, const std::string& text) {
    if (text.empty() || text.size() > 0xFFFF) return false;
    HANDLE h = BeginUpdateResourceW(exePath.c_str(), FALSE);
    if (!h) return false;
    const BOOL updated = UpdateResourceW(h, RT_RCDATA, L"JPB_CONFIG",
                                         MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
                                         const_cast<char*>(text.data()),
                                         static_cast<DWORD>(text.size()));
    const BOOL ended = EndUpdateResourceW(h, updated ? FALSE : TRUE);
    return updated != FALSE && ended != FALSE;
}

static void buildSelected() {
    AppState& a = g_app;
    if (a.scanning) return;
    wchar_t buf[2048]{};
    GetWindowTextW(a.editOut, buf, 2047);
    std::wstring outDir = trimW(buf);
    if (outDir.empty()) {
        GetWindowTextW(a.editSrc, buf, 2047);
        outDir = trimW(buf) + L"\\VST3_Bridged";
        SetWindowTextW(a.editOut, outDir.c_str());
    }
    a.outDir = outDir;
    if (!ensureDirectory(outDir)) {
        logLine("[오류] 출력 폴더를 만들 수 없습니다: " + wideToUtf8(outDir));
        a.footerInfo = "출력 폴더를 만들 수 없습니다.";
        InvalidateRect(a.hwnd, nullptr, FALSE);
        return;
    }
    const std::wstring tpl = a.exeDir + L"\\JasonParkBridge.vst3";
    if (!fileExistsW(tpl)) {
        logLine("[오류] 템플릿 JasonParkBridge.vst3 를 찾을 수 없습니다 (Builder와 같은 폴더).");
        a.footerInfo = "템플릿 JasonParkBridge.vst3 가 없습니다.";
        InvalidateRect(a.hwnd, nullptr, FALSE);
        return;
    }
    const std::wstring helper32 = a.exeDir + L"\\JasonParkBridgeHelper32.exe";
    const std::wstring probe64 = fileExistsW(a.exeDir + L"\\JasonParkBridgeProbe64.exe")
                                     ? a.exeDir + L"\\JasonParkBridgeProbe64.exe"
                                     : a.exeDir + L"\\JasonParkBridgeHelper64.exe";

    // The helper executable(s) are shared by every bridged .vst3 in the same
    // flat output folder: copy them once beside the .vst3 files.
    bool needHelper32 = false, needHelper64 = false;
    for (const PluginEntry& e : a.entries) {
        if (!e.checked) continue;
        if (e.arch == "x64") {
            if (a.sandboxX64) needHelper64 = true;
        } else {
            needHelper32 = true;
        }
    }
    if (needHelper32 && fileExistsW(helper32)) {
        const std::wstring dst = outDir + L"\\JasonParkBridgeHelper32.exe";
        if (!CopyFileW(helper32.c_str(), dst.c_str(), FALSE)) {
            logLine("[경고] Helper32 복사 실패 (실행 중이면 종료 후 다시 생성하세요): err " +
                    std::to_string(GetLastError()));
        }
    }
    if (needHelper64 && fileExistsW(probe64)) {
        CopyFileW(probe64.c_str(), (outDir + L"\\JasonParkBridgeHelper64.exe").c_str(), FALSE);
    }

    std::set<std::wstring> usedNames;
    std::set<std::string> usedUids;
    int built = 0, failed = 0, selected = 0;
    for (PluginEntry& e : a.entries) {
        if (!e.checked) continue;
        ++selected;
        std::wstring baseName = sanitizeFileName(e.name, e.arch);
        std::wstring safeName = baseName;
        std::wstring lowerKey = lowerWide(safeName);
        if (usedNames.count(lowerKey)) {
            std::wstring tag = e.arch == "x64" ? L" (x64)" : L" (x86)";
            safeName = baseName + tag;
            lowerKey = lowerWide(safeName);
            int n = 2;
            while (usedNames.count(lowerKey)) {
                safeName = baseName + tag + L" " + std::to_wstring(n++);
                lowerKey = lowerWide(safeName);
            }
        }
        usedNames.insert(lowerKey);

        // Flat single-file output: <Out>\<Name>.vst3 (no subfolders).
        const std::wstring outFile = outDir + L"\\" + safeName + L".vst3";

        // If a v1 bundle folder with the same name exists, remove our old
        // bundle so the flat file can take its place.
        const DWORD attr = GetFileAttributesW(outFile.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            const std::wstring oldBin = outFile + L"\\Contents\\x86_64-win";
            std::wstring oldBinFile = oldBin + L"\\" + safeName + L".vst3";
            if (!fileExistsW(oldBinFile)) {
                ++failed;
                e.status = kEntryError;
                e.statusText = "오류 · 같은 이름의 폴더 존재";
                logLine("[오류] " + wideToUtf8(safeName) + ".vst3 폴더가 이미 있어 덮어쓸 수 없습니다.");
                continue;
            }
            if (!removeTree(outFile)) {
                ++failed;
                e.status = kEntryError;
                e.statusText = "오류 · 기존 번들 삭제 실패";
                logLine("[오류] " + wideToUtf8(safeName) + " · 기존 v1 번들 폴더 삭제 실패");
                continue;
            }
        }

        if (!CopyFileW(tpl.c_str(), outFile.c_str(), FALSE)) {
            ++failed;
            e.status = kEntryError;
            e.statusText = "오류 · 복사 실패";
            logLine("[오류] " + wideToUtf8(safeName) + " · 템플릿 복사 실패 (err " +
                    std::to_string(GetLastError()) + ")");
            continue;
        }

        BridgeConfig cfg;
        cfg.dllPath = wideToUtf8(e.dllPath);
        cfg.arch = e.arch;
        cfg.name = wideToUtf8(safeName);
        cfg.vendor = e.vendor;
        cfg.uid = e.uid;
        // Guarantee a unique 16-byte class ID across this batch: Cubase hides
        // plug-ins that share a CID.
        if (cfg.uid.empty() || usedUids.count(cfg.uid)) {
            const std::string salted = "JPB|dup|" + cfg.uid + "|" + wideToUtf8(e.dllPath) + "|" + e.arch;
            cfg.uid = fuidToHex(hashFuid128(salted));
        }
        usedUids.insert(cfg.uid);
        cfg.category = e.category.empty() ? (e.isSynth ? "Instrument|Synth" : "Fx") : e.category;
        cfg.inputs = std::clamp(e.numInputs, 0, 8);
        cfg.outputs = std::clamp(e.numOutputs, 0, 8);
        cfg.doublePrecision = e.canDouble;
        cfg.sandboxX64 = a.sandboxX64 && e.arch == "x64";
        cfg.editorMode = a.embedEditor ? "embedded" : "detached";
        cfg.version = versionStringFromInt(e.version);
        cfg.product = e.product;
        cfg.vst2UniqueId = e.uniqueID;
        cfg.numParams = std::clamp(e.numParams, 0, static_cast<int>(kMaxParams));
        cfg.numPrograms = e.numPrograms;
        cfg.vst2Flags = e.flags;
        cfg.vendorVersion = e.vendorVersion;
        cfg.plugCategory = e.plugCategory;
        cfg.isSynth = e.isSynth;
        cfg.hasEditor = e.hasEditor;
        cfg.initialDelay = e.initialDelay;
        cfg.tailSize = e.tailSize;
        cfg.helperDir = wideToUtf8(a.exeDir);

        const std::string ini = serializeBridgeIni(cfg);
        bool embedded = embedConfigResource(outFile, ini);
        if (!embedded) {
            // PE resource update can fail (e.g. file locked / unusual PE).
            // Fall back to a sidecar ini in the same flat folder.
            const std::wstring sidecar = outDir + L"\\" + safeName + L".bridge.ini";
            if (!writeFileAll(sidecar, ini.data(), ini.size())) {
                ++failed;
                e.status = kEntryError;
                e.statusText = "오류 · 설정 기록 실패";
                logLine("[오류] " + wideToUtf8(safeName) + " · 설정 임베드/사이드카 모두 실패");
                continue;
            }
            logLine("[경고] " + wideToUtf8(safeName) + " · RCDATA 임베드 실패 -> " + wideToUtf8(safeName) +
                    ".bridge.ini 사이드카로 기록");
        }
        ++built;
        e.built = true;
        e.status = kEntryBuilt;
        e.statusText = "생성됨";
        logLine("[OK] " + wideToUtf8(safeName) + ".vst3  ←  " + wideToUtf8(filenameOf(e.dllPath)) + "  (" +
                e.arch + ")");
    }
    if (selected == 0) {
        logLine("[안내] 선택된 플러그인이 없습니다.");
        a.footerInfo = "선택된 플러그인이 없습니다. 목록에서 체크해 주세요.";
    } else {
        char fbuf[256];
        std::snprintf(fbuf, sizeof(fbuf), "완료: %d개 생성 · 실패 %d · 선택 %d / 전체 %d", built, failed,
                      selected, static_cast<int>(a.entries.size()));
        a.footerInfo = fbuf;
        a.progress = 1.0f;
    }
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
//  Hit testing / input
// ---------------------------------------------------------------------------
struct HitResult {
    int control = kCtlNone;
    int row = -1;
};

static bool inside(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static int visibleFirstRow() {
    int total = static_cast<int>(g_app.entries.size());
    return std::clamp(g_app.scroll, 0, std::max(0, total - kVisibleRows));
}

static HitResult hitTest(int x, int y) {
    HitResult h;
    if (inside(x, y, kSrcBrowseX, kSrcBrowseY, kSrcBrowseW, kSrcBrowseH)) { h.control = kCtlSrcBrowse; return h; }
    if (inside(x, y, kOutBrowseX, kOutBrowseY, kOutBrowseW, kOutBrowseH)) { h.control = kCtlOutBrowse; return h; }
    if (inside(x, y, kRecursiveBoxX - 4, kRecursiveBoxY - 6, 150, 30)) { h.control = kCtlRecursive; return h; }
    if (inside(x, y, kScanBtnX, kScanBtnY, kScanBtnW, kScanBtnH)) { h.control = kCtlScan; return h; }
    if (inside(x, y, kOpenFolderX, kOpenFolderY, kOpenFolderW, kOpenFolderH)) { h.control = kCtlOpenFolder; return h; }
    if (inside(x, y, kSandboxBoxX - 4, kSandboxBoxY - 6, 150, 30)) { h.control = kCtlSandbox; return h; }
    if (inside(x, y, kEmbedBoxX - 4, kEmbedBoxY - 4, 136, 28)) { h.control = kCtlEmbedEditor; return h; }
    if (inside(x, y, kSelAllX, kSelAllY, 84, 22)) { h.control = kCtlSelAll; return h; }
    if (inside(x, y, kSelNoneX, kSelNoneY, 84, 22)) { h.control = kCtlSelNone; return h; }
    if (inside(x, y, kColCheckX, kTableHeaderY + 7, kColCheckS, kColCheckS)) { h.control = kCtlTableHeaderCheck; return h; }
    if (inside(x, y, kTableX, kTableRowsY, kStatsW, kVisibleRows * kRowH)) {
        const int first = visibleFirstRow();
        const int row = first + (y - kTableRowsY) / kRowH;
        if (row >= 0 && row < static_cast<int>(g_app.entries.size())) {
            h.control = kCtlRowCheck;
            h.row = row;
            return h;
        }
    }
    if (inside(x, y, kLogClearX, kLogClearY, kLogClearW, kLogClearH)) { h.control = kCtlLogClear; return h; }
    if (inside(x, y, kOpenOutBtnX, kOpenOutBtnY, kOpenOutBtnW, kOpenOutBtnH)) { h.control = kCtlOpenOut; return h; }
    if (inside(x, y, kBuildBtnX, kBuildBtnY, kBuildBtnW, kBuildBtnH)) { h.control = kCtlBuild; return h; }
    return h;
}

static void onMouseDown(int x, int y) {
    AppState& a = g_app;
    HitResult h = hitTest(x, y);
    a.pressedControl = h.control;
    g_pressedRow = h.row;
    if (h.control == kCtlRowCheck && h.row >= 0) a.selectedRow = h.row;
    SetCapture(a.hwnd);
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void onMouseUp(int x, int y) {
    AppState& a = g_app;
    HitResult h = hitTest(x, y);
    const int pressed = a.pressedControl;
    const int pressedRow = g_pressedRow;
    a.pressedControl = kCtlNone;
    g_pressedRow = -1;
    if (GetCapture() == a.hwnd) ReleaseCapture();

    if (pressed == kCtlNone) { InvalidateRect(a.hwnd, nullptr, FALSE); return; }
    if (h.control != pressed) {
        if (!(pressed == kCtlRowCheck && h.control == kCtlRowCheck)) {
            InvalidateRect(a.hwnd, nullptr, FALSE);
            return;
        }
    }

    switch (pressed) {
        case kCtlSrcBrowse: {
            std::wstring dir;
            if (pickFolder(a.hwnd, dir)) {
                SetWindowTextW(a.editSrc, dir.c_str());
                wchar_t outBuf[2048]{};
                GetWindowTextW(a.editOut, outBuf, 2047);
                const std::wstring curOut = trimW(outBuf);
                const std::wstring oldAuto = a.exeDir + L"\\VST3_Bridged";
                if (curOut.empty() || curOut == oldAuto) {
                    std::wstring def = dir + L"\\VST3_Bridged";
                    SetWindowTextW(a.editOut, def.c_str());
                }
            }
            break;
        }
        case kCtlOutBrowse: {
            std::wstring dir;
            if (pickFolder(a.hwnd, dir)) SetWindowTextW(a.editOut, dir.c_str());
            break;
        }
        case kCtlRecursive:
            a.recursive = !a.recursive;
            break;
        case kCtlSandbox:
            a.sandboxX64 = !a.sandboxX64;
            break;
        case kCtlEmbedEditor:
            a.embedEditor = !a.embedEditor;
            break;
        case kCtlScan:
            startScan();
            break;
        case kCtlOpenFolder:
        case kCtlOpenOut: {
            wchar_t buf[2048]{};
            GetWindowTextW(a.editOut, buf, 2047);
            std::wstring dir = trimW(buf);
            if (!dir.empty()) {
                if (!dirExistsW(dir)) ensureDirectory(dir);
                openFolder(dir);
            }
            break;
        }
        case kCtlSelAll: {
            std::lock_guard<std::mutex> lk(a.entriesMutex);
            for (auto& e : a.entries) e.checked = true;
            updateFooterSummary();
            break;
        }
        case kCtlSelNone: {
            std::lock_guard<std::mutex> lk(a.entriesMutex);
            for (auto& e : a.entries) e.checked = false;
            updateFooterSummary();
            break;
        }
        case kCtlTableHeaderCheck: {
            const bool target = !allChecked();
            std::lock_guard<std::mutex> lk(a.entriesMutex);
            for (auto& e : a.entries) e.checked = target;
            updateFooterSummary();
            break;
        }
        case kCtlRowCheck: {
            const int row = pressedRow >= 0 ? pressedRow : h.row;
            if (row >= 0 && row < static_cast<int>(a.entries.size())) {
                {
                    std::lock_guard<std::mutex> lk(a.entriesMutex);
                    a.entries[row].checked = !a.entries[row].checked;
                }
                a.selectedRow = row;
                updateFooterSummary();
            }
            break;
        }
        case kCtlLogClear:
            a.log1.clear();
            a.log2.clear();
            break;
        case kCtlBuild:
            buildSelected();
            break;
        default:
            break;
    }
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void onMouseMove(int x, int y) {
    AppState& a = g_app;
    HitResult h = hitTest(x, y);
    int newHoverControl = h.control;
    int newHoverRow = (h.control == kCtlRowCheck) ? h.row : -1;
    int newHoverLink = (h.control == kCtlSelAll) ? 1 : (h.control == kCtlSelNone) ? 2 : 0;
    if (newHoverControl != a.hoverControl || newHoverRow != a.hoverRow || newHoverLink != a.hoverLink) {
        a.hoverControl = newHoverControl;
        a.hoverRow = newHoverRow;
        a.hoverLink = newHoverLink;
        InvalidateRect(a.hwnd, nullptr, FALSE);
    }
    TRACKMOUSEEVENT tme{};
    tme.cbSize = sizeof(tme);
    tme.dwFlags = TME_LEAVE;
    tme.hwndTrack = a.hwnd;
    TrackMouseEvent(&tme);
}

static void onMouseWheel(int delta) {
    AppState& a = g_app;
    const int total = static_cast<int>(a.entries.size());
    const int maxScroll = std::max(0, total - kVisibleRows);
    if (maxScroll <= 0) return;
    const int step = delta > 0 ? -1 : 1;
    int ns = std::clamp(a.scroll + step, 0, maxScroll);
    if (ns != a.scroll) {
        a.scroll = ns;
        InvalidateRect(a.hwnd, nullptr, FALSE);
    }
}

// ---------------------------------------------------------------------------
//  Window procedure
// ---------------------------------------------------------------------------
static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppState& a = g_app;
    switch (msg) {
        case WM_CREATE: {
            a.hwnd = hwnd;
            auto makeFont = [](int height, int weight, const wchar_t* face) {
                return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH | FF_DONTCARE, face);
            };
            a.fontBrand = makeFont(30, FW_BOLD, L"Georgia");
            a.fontSubtitle = makeFont(12, FW_BOLD, L"Georgia");
            a.fontLabel = makeFont(13, FW_SEMIBOLD, L"Malgun Gothic");
            a.fontBody = makeFont(15, FW_NORMAL, L"Malgun Gothic");
            a.fontBodyBold = makeFont(15, FW_BOLD, L"Malgun Gothic");
            a.fontSmall = makeFont(13, FW_NORMAL, L"Malgun Gothic");
            a.fontSmallBold = makeFont(13, FW_BOLD, L"Malgun Gothic");
            a.fontMono = makeFont(13, FW_NORMAL, L"Consolas");
            a.fontButton = makeFont(15, FW_BOLD, L"Malgun Gothic");
            a.fontEdit = makeFont(15, FW_NORMAL, L"Malgun Gothic");
            a.editBrush = CreateSolidBrush(col(kColPanelAlt));

            a.editSrc = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, kSrcEditX + 10,
                                        kSrcEditY + 5, kSrcEditW - 20, kSrcEditH - 10, hwnd,
                                        reinterpret_cast<HMENU>(101), GetModuleHandleW(nullptr), nullptr);
            a.editOut = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, kOutEditX + 10,
                                        kOutEditY + 5, kOutEditW - 20, kOutEditH - 10, hwnd,
                                        reinterpret_cast<HMENU>(102), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(a.editSrc, WM_SETFONT, reinterpret_cast<WPARAM>(a.fontEdit), TRUE);
            SendMessageW(a.editOut, WM_SETFONT, reinterpret_cast<WPARAM>(a.fontEdit), TRUE);

            // Default paths
            wchar_t selfPath[MAX_PATH * 4]{};
            GetModuleFileNameW(nullptr, selfPath, static_cast<DWORD>(std::size(selfPath)));
            a.exeDir = dirnameOf(selfPath);
            std::wstring docs;
            wchar_t profile[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH)) {
                std::wstring common = std::wstring(profile) + L"\\Documents\\VST Plugins";
                if (dirExistsW(common)) docs = common;
            }
            if (docs.empty()) docs = a.exeDir;
            SetWindowTextW(a.editSrc, docs.c_str());
            std::wstring defOut = a.exeDir + L"\\VST3_Bridged";
            SetWindowTextW(a.editOut, defOut.c_str());
            a.outDir = defOut;
            a.footerInfo = "스캔된 플러그인이 없습니다. 소스 폴더를 선택하고 [스캔]을 눌러 주세요.";
            a.progress = 0.0f;
            a.log1 = "준비 완료 — 소스 폴더를 선택하고 [스캔]을 누르세요.";
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, col(kColText));
            SetBkColor(dc, col(kColPanelAlt));
            return reinterpret_cast<LRESULT>(a.editBrush);
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            HDC mem = CreateCompatibleDC(dc);
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = kWinW;
            bmi.bmiHeader.biHeight = -kWinH;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
            HGDIOBJ oldBmp = SelectObject(mem, bmp);
            paintUi(mem);
            BitBlt(dc, 0, 0, kWinW, kWinH, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN:
            SetFocus(hwnd);
            onMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_LBUTTONUP:
            onMouseUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSEMOVE:
            onMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSELEAVE:
            if (a.hoverControl || a.hoverRow != -1) {
                a.hoverControl = 0;
                a.hoverRow = -1;
                a.hoverLink = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEWHEEL:
            onMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam));
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) DestroyWindow(hwnd);
            return 0;
        case kMsgScanProgress: {
            {
                std::lock_guard<std::mutex> lk(a.entriesMutex);
                if (!a.pendingEntries.empty()) {
                    a.entries.insert(a.entries.end(), a.pendingEntries.begin(), a.pendingEntries.end());
                    a.pendingEntries.clear();
                }
            }
            const int total = static_cast<int>(a.entries.size());
            a.progress = std::min(0.95f, 0.2f + total * 0.03f);
            a.footerInfo = "스캔 중…  감지 " + std::to_string(total) + "개";
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kMsgScanDone: {
            const int processed = static_cast<int>(wParam);
            const int skipped = static_cast<int>(lParam);
            {
                std::lock_guard<std::mutex> lk(a.entriesMutex);
                if (!a.pendingEntries.empty()) {
                    a.entries.insert(a.entries.end(), a.pendingEntries.begin(), a.pendingEntries.end());
                    a.pendingEntries.clear();
                }
            }
            a.scanSkipped.store(skipped);
            a.scanning = false;
            if (a.scanThread.joinable()) a.scanThread.join();
            a.progress = 1.0f;
            updateFooterSummary();
            char buf[256];
            std::snprintf(buf, sizeof(buf), "[완료] %d개 검사 · %d개 VST2 감지 · %d개 제외",
                          processed, static_cast<int>(a.entries.size()), skipped);
            logLine(buf);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_SIZE: {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_DESTROY: {
            a.scanCancel.store(true);
            if (a.scanThread.joinable()) {
                // Give the probe up to a few seconds to finish cleanly.
                a.scanThread.join();
            }
            if (a.fontBrand) DeleteObject(a.fontBrand);
            if (a.fontSubtitle) DeleteObject(a.fontSubtitle);
            if (a.fontLabel) DeleteObject(a.fontLabel);
            if (a.fontBody) DeleteObject(a.fontBody);
            if (a.fontBodyBold) DeleteObject(a.fontBodyBold);
            if (a.fontSmall) DeleteObject(a.fontSmall);
            if (a.fontSmallBold) DeleteObject(a.fontSmallBold);
            if (a.fontMono) DeleteObject(a.fontMono);
            if (a.fontButton) DeleteObject(a.fontButton);
            if (a.fontEdit) DeleteObject(a.fontEdit);
            if (a.editBrush) DeleteObject(a.editBrush);
            PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
//  Entry point
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    // Per-monitor-v2 DPI awareness when available (Windows 10 1703+)
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        FARPROC rawDpi = GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        SetProcessDpiAwarenessContextFn setDpi = nullptr;
        if (rawDpi) std::memcpy(&setDpi, &rawDpi, sizeof(setDpi));
        if (setDpi) setDpi(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)));
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = g_className;
    if (!RegisterClassExW(&wc)) return 1;

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, kWinW, kWinH};
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(0, g_className, L"JasonPark Bridge Builder", style, CW_USEDEFAULT,
                                CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr,
                                hInst, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
