// cpuid.h — UWP/MSVC stub (Option B). The pinned Clang/llvm-mingw toolchain ships a
// <cpuid.h> that defines __cpuid_count (GCC/Clang spelling); MSVC ships NO <cpuid.h> at
// all, and its <intrin.h> only provides __cpuid / __cpuidex. host_cpu_baseline.cpp
// includes <cpuid.h> and calls __cpuid_count, so this stub (found first via the /I
// stubs dir that precedes the SDK on the UWP include path) bridges the spelling.
// C- and C++-compatible; a no-op where the real header already provides the name.
#ifndef _MKW_STUB_CPUID_H
#define _MKW_STUB_CPUID_H

#if defined(_MSC_VER)
#include <intrin.h>
#ifndef __cpuid_count
// GCC/Clang's <cpuid.h> defines __cpuid_count as a macro that writes through its
// last four lvalue arguments; mirror that spelling for MSVC's __cpuidex.
#define __cpuid_count(leaf, subleaf, eax, ebx, ecx, edx) \
    do { \
        int _mkw_cpuid_buf[4] = {0, 0, 0, 0}; \
        __cpuidex(_mkw_cpuid_buf, (int)(leaf), (int)(subleaf)); \
        (eax) = (unsigned int)_mkw_cpuid_buf[0]; \
        (ebx) = (unsigned int)_mkw_cpuid_buf[1]; \
        (ecx) = (unsigned int)_mkw_cpuid_buf[2]; \
        (edx) = (unsigned int)_mkw_cpuid_buf[3]; \
    } while (0)
#endif
#endif  // _MSC_VER

#endif  // _MKW_STUB_CPUID_H
