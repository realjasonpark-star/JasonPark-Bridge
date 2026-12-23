// ============================================================================
//  JasonPark Bridge - BridgeLog.h
//  Tiny diagnostic logger shared by the wrapper, helper and probe processes.
//
//  Writes to:  %LOCALAPPDATA%\JasonParkBridge\bridge.log
//  (falls back to %TEMP%\JasonParkBridge\bridge.log if LOCALAPPDATA is unset)
//
//  Design notes
//    * Header-only, no CRT static init, no heap-owned global state.
//    * Opens/appends/closes per line so wrapper, Helper32 and Probe64 can all
//      write to the same file concurrently without a shared mutex.
//    * Never throws; safe to call from DllMain-adjacent code and SEH handlers.
//    * Only a persistent failure during the scan/load paths calls this; the
//      real-time audio loop never logs (except on a crash transition).
// ============================================================================
#pragma once

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

#  include <cstdarg>
#  include <cstdio>
#  include <cstring>
#  include <cwchar>
#  include <string>

namespace jpb::logbridge {

inline std::wstring logDirectory() {
    wchar_t base[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, static_cast<DWORD>(std::size(base)));
    std::wstring dir;
    if (n > 0 && n < std::size(base)) {
        dir.assign(base, n);
    } else {
        wchar_t tmp[MAX_PATH * 2]{};
        DWORD tn = GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
        if (tn > 0 && tn < std::size(tmp)) dir.assign(tmp, tn);
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
        if (dir.empty()) dir = L".";
    }
    dir += L"\\JasonParkBridge";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

inline std::wstring logFilePath() { return logDirectory() + L"\\bridge.log"; }

inline void writeRawLine(const char* tag, const char* text) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char head[128];
    std::snprintf(head, sizeof(head), "[%04u-%02u-%02u %02u:%02u:%02u.%03u][pid %lu][%s] ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                  static_cast<unsigned long>(GetCurrentProcessId()), tag ? tag : "bridge");
    const std::wstring path = logFilePath();
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointerEx(h, LARGE_INTEGER{}, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(h, head, static_cast<DWORD>(std::strlen(head)), &written, nullptr);
    if (text) WriteFile(h, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    WriteFile(h, "\r\n", 2, &written, nullptr);
    CloseHandle(h);
}

// printf-style UTF-8 logger. Silent no-op if the log cannot be opened.
inline void write(const char* tag, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    writeRawLine(tag, buf);
}

// Wide printf-style logger (used for paths that may contain non-ANSI text).
inline void writeW(const char* tag, const wchar_t* fmt, ...) {
    wchar_t wbuf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vswprintf(wbuf, sizeof(wbuf) / sizeof(wbuf[0]), fmt, ap);
    va_end(ap);
    wbuf[sizeof(wbuf) / sizeof(wbuf[0]) - 1] = 0;
    char utf8[3072];
    int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, utf8, static_cast<int>(sizeof(utf8)), nullptr,
                                nullptr);
    if (n <= 0) return;
    writeRawLine(tag, utf8);
}

}  // namespace jpb::logbridge
#endif  // _WIN32
