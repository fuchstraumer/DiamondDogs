// Test-only child executable that crashes unconditionally to exercise cc::Executor broken-kind quarantine.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <cstdio>

int main()
{
    std::fputs("verity_crash_tool: intentional test crash\n", stderr);
    std::fflush(stderr);
#if defined(_WIN32)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    volatile int* target = nullptr;
    *target = 1;
    return 1;
#else
    __builtin_trap();
#endif
}
