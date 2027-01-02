// Test-only child executable that crashes unconditionally to exercise cc::Executor broken-kind quarantine.
#include <cstdio>
#if !defined(__clang__)
#include <cstdlib>
#endif

int main()
{
    std::fputs("verity_crash_tool: intentional test crash\n", stderr);
    std::fflush(stderr);
#if defined(__clang__)
    __builtin_trap();
#else
    std::abort();
#endif
}
