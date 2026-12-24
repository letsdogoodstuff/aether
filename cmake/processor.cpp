// The first code of every Windows program of ours. All else is built for AVX2, FMA and BMI2 (cmake/windows.cmake) and would end at
// the first such instruction without a word on a processor that lacks them, so this file alone is built for any x64 processor. It
// runs before the C++ library has started: it may use the system's own functions and nothing else.
#include <windows.h>

#include <intrin.h>

#ifdef __AVX__
#error "this file has to be built without /arch and -march"
#endif

extern "C" int mainCRTStartup();

namespace {

// Null if all is there. AVX also needs the system to save its registers, which IsProcessorFeaturePresent knows.
const wchar_t* missing() {
    int first[4]{}, extended[4]{};
    __cpuid(first, 0);
    const int highest = first[0];
    __cpuid(first, 1);
    if (highest >= 7) __cpuidex(extended, 7, 0);
    const bool fma = (first[2] >> 12 & 1) != 0, bmi2 = (extended[1] >> 8 & 1) != 0;
#ifdef AETHER_PRETEND_OLD_PROCESSOR
    const bool avx2 = highest < 1;  // no x64 processor; the compiler does not know that, so the program is linked like any other
#else
    const bool avx2 = ::IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
#endif
    if (!avx2) return L"AVX2";
    if (!fma) return L"FMA";
    return bmi2 ? nullptr : L"BMI2";
}

void append(wchar_t (&text)[512], const wchar_t* more) {
    int at = ::lstrlenW(text);
    while (*more && at < 511) text[at++] = *more++;
    text[at] = L'\0';
}

void say(const wchar_t* what) {
    wchar_t text[512];
    text[0] = L'\0';  // not {}, which calls memset
    append(text, L"This program cannot run on this computer: its processor does not offer ");
    append(text, what);
    append(text, L". It needs an x64 processor with AVX2, FMA and BMI2.\n");
    char bytes[1024];
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, bytes, sizeof bytes, nullptr, nullptr);
    const HANDLE errors = ::GetStdHandle(STD_ERROR_HANDLE);
    DWORD written = 0;
    const bool told = errors && errors != INVALID_HANDLE_VALUE && size > 1 && ::WriteFile(errors, bytes, static_cast<DWORD>(size - 1), &written, nullptr);
    // A window as well where the text would be gone at once: without a console, or with one that opened for this program alone. Not
    // otherwise, because a program that another one started would wait for a click that nobody makes.
    DWORD users[2]{};
    if (!told || ::GetConsoleProcessList(users, 2) == 1) ::MessageBoxW(nullptr, text, L"Aether", MB_OK | MB_ICONERROR);
}

}  // namespace

extern "C" int aether_start() {
    if (const wchar_t* what = missing()) {
        say(what);
        ::ExitProcess(78);
    }
    return mainCRTStartup();
}
