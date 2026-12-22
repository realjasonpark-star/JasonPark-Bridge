// ============================================================================
//  JasonPark Bridge - SehGuard.h
//  Structured Exception Handling macros for the 32/64-bit helper.
//    * MSVC (x86 / x64): real __try / __except SEH, catching access violations
//      and other faults raised inside third-party VST2 DLLs.
//    * Other compilers (e.g. Clang syntax-check builds): transparent fallback
//      so the same source still compiles; the handler branch is never taken.
// ============================================================================
#pragma once

#include <cstdint>

#if defined(_WIN32)
#  include <windows.h>
#endif

#if defined(_MSC_VER) && !defined(__clang__) && (defined(_M_IX86) || defined(_M_X64))
#  define JPB_USE_SEH 1
#  define JPB_SEH_TRY __try
#  define JPB_SEH_EXCEPT(codeVar) \
      __except (((codeVar) = GetExceptionCode()), EXCEPTION_EXECUTE_HANDLER)
#else
#  define JPB_USE_SEH 0
#  define JPB_SEH_TRY if (true)
#  define JPB_SEH_EXCEPT(codeVar) else if (((codeVar) = 0u) != 0u)
#endif
