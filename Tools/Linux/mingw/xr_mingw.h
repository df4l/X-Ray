/*
 * Force-included (-include xr_mingw.h) in every file built by Tools/Linux.
 * Bridges the MSVC-only constructs the X-Ray sources rely on when they are
 * compiled with clang for MinGW-w64, so that the sources need as few
 * changes as possible.
 */
#ifndef XR_MINGW_H
#define XR_MINGW_H

#if defined(__MINGW32__) && !defined(RC_INVOKED)

/*
 * The MinGW-w64 headers configure themselves (COM __uuidof emulation, ...)
 * from _MSC_VER: let them see a GCC-like compiler first.
 */
#include <_mingw.h>

/* Visual C++'s standard headers pull these in and the code relies on it
   (_control87, std::strlen...). */
#include <float.h>
#ifdef __cplusplus
#include <cstring>
#include <cstdlib>
#endif

/* Visual C++'s float.h also has these unprefixed aliases. */
#ifndef MCW_EM
#define MCW_EM _MCW_EM
#define MCW_IC _MCW_IC
#define MCW_RC _MCW_RC
#define EM_INVALID _EM_INVALID
#define EM_DENORMAL _EM_DENORMAL
#define EM_ZERODIVIDE _EM_ZERODIVIDE
#define EM_OVERFLOW _EM_OVERFLOW
#define EM_UNDERFLOW _EM_UNDERFLOW
#define EM_INEXACT _EM_INEXACT
#define IC_AFFINE _IC_AFFINE
#define IC_PROJECTIVE _IC_PROJECTIVE
#define RC_CHOP _RC_CHOP
#define RC_UP _RC_UP
#define RC_DOWN _RC_DOWN
#define RC_NEAR _RC_NEAR
#endif

/*
 * In multi-byte (_MBCS) mode MinGW-w64's tchar.h declares these _tcs*
 * functions without providing them (Visual C++ has them inline, over the
 * _mbs* functions): use the single-byte functions, which is what they amount
 * to for the code pages the game uses.
 */
#if defined(_MBCS) && !defined(_UNICODE)
#include <tchar.h>
#undef _tcschr
#define _tcschr strchr
#undef _tcsclen
#define _tcsclen strlen
#undef _tcscmp
#define _tcscmp strcmp
#undef _tcscoll
#define _tcscoll strcoll
#undef _tcscspn
#define _tcscspn strcspn
#undef _tcsicmp
#define _tcsicmp _stricmp
#undef _tcsicoll
#define _tcsicoll _stricoll
#undef _tcslwr
#define _tcslwr _strlwr
#undef _tcsncat
#define _tcsncat strncat
#undef _tcsnccat
#define _tcsnccat strncat
#undef _tcsnccmp
#define _tcsnccmp strncmp
#undef _tcsnccoll
#define _tcsnccoll _strncoll
#undef _tcsnccpy
#define _tcsnccpy strncpy
#undef _tcsncicmp
#define _tcsncicmp _strnicmp
#undef _tcsncicoll
#define _tcsncicoll _strnicoll
#undef _tcsncmp
#define _tcsncmp strncmp
#undef _tcsncoll
#define _tcsncoll _strncoll
#undef _tcsncpy
#define _tcsncpy strncpy
#undef _tcsncset
#define _tcsncset _strnset
#undef _tcsnicmp
#define _tcsnicmp _strnicmp
#undef _tcsnicoll
#define _tcsnicoll _strnicoll
#undef _tcsnset
#define _tcsnset _strnset
#undef _tcspbrk
#define _tcspbrk strpbrk
#undef _tcsrchr
#define _tcsrchr strrchr
#undef _tcsrev
#define _tcsrev _strrev
#undef _tcsset
#define _tcsset _strset
#undef _tcsspn
#define _tcsspn strspn
#undef _tcsstr
#define _tcsstr strstr
#undef _tcstok
#define _tcstok strtok
#undef _tcsupr
#define _tcsupr _strupr
#undef _tcsncat_s
#define _tcsncat_s strncat_s
#undef _tcsncpy_s
#define _tcsncpy_s strncpy_s
#undef _tcstok_s
#define _tcstok_s strtok_s
#undef _tcsnccat_s
#define _tcsnccat_s strncat_s
#undef _tcsnccpy_s
#define _tcsnccpy_s strncpy_s
#undef _tcslwr_s
#define _tcslwr_s _strlwr_s
#undef _tcsupr_s
#define _tcsupr_s _strupr_s
#undef _tcsset_s
#define _tcsset_s _strset_s
#undef _tcsnset_s
#define _tcsnset_s _strnset_s
#undef _tcsncset_s
#define _tcsncset_s _strnset_s
#endif

/* libtheora's x86_vc assembly uses MASM constructs clang's inline assembler
   rejects: use its portable C code instead (video decoding only). */
#undef OC_X86_ASM

/* What Visual C++ predefines for x86 and that clang does not for MinGW. */
#ifndef _M_IX86
#define _M_IX86 600
#endif
#ifndef _INTEGRAL_MAX_BITS
#define _INTEGRAL_MAX_BITS 64
#endif

/* DirectPlay address constants missing from MinGW-w64's dpaddr.h. */
#ifndef DPNA_TRAVERSALMODE_NONE
#define DPNA_TRAVERSALMODE_NONE 0
#define DPNA_TRAVERSALMODE_PORTREQUIRED 1
#define DPNA_TRAVERSALMODE_PORTRECOMMENDED 2
#endif

#ifdef __cplusplus
/*
 * The C++ engine code picks its code paths from _MSC_VER (M_VISUAL, ...).
 * The C libraries in Externals support GCC on their own and get confused if
 * they see both compilers, so they are left as plain MinGW code.
 */
#ifndef _MSC_VER
#define _MSC_VER 1940
#define _MSC_FULL_VER 194033811
#endif

/*
 * windows.h defines min() and max() macros, which libstdc++ turns off
 * (NOMINMAX) since they would break its own headers. Code written for
 * Visual C++ calls them, with mixed argument types too: provide them as
 * functions, through a using-directive so that a variable may still be named
 * max. std::min/std::max stay preferred when both apply.
 */
namespace xr_mingw_minmax {
template <class A, class B> inline auto min(A a, B b) -> decltype(true ? a : b) { return b < a ? b : a; }
template <class A, class B> inline auto max(A a, B b) -> decltype(true ? a : b) { return a < b ? b : a; }
}
using namespace xr_mingw_minmax;
#endif /* __cplusplus */

/*
 * Structured exception handling: clang has no __try/__except for 32-bit
 * MinGW. In C++ the guarded block becomes a try block whose handler catches
 * C++ exceptions only (libstdc++ itself defines __try as try); in C the
 * handler is compiled but never runs. Hardware exceptions are not caught
 * there: they reach the unhandled-exception filter (BugTrap / xrDebug).
 */
#ifdef __cplusplus
#define __try try
#define __except(filter) catch (...)
#else
#define __try if (1)
#define __except(filter) else if (0)
#endif
#define __leave
#ifndef GetExceptionInformation
#define GetExceptionInformation() ((struct _EXCEPTION_POINTERS *)0)
#endif
#ifndef GetExceptionCode
#define GetExceptionCode() 0
#endif

#endif /* __MINGW32__ && !RC_INVOKED */
#endif /* XR_MINGW_H */
