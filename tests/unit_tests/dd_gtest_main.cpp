#include <gmock/gmock.h>
#include <gtest/gtest.h>

#if defined(_WIN32)
#include "process/CrashReport.hpp"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(_MSC_VER)
#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#endif

#if defined(_MSC_VER) && defined(__MSVC_RUNTIME_CHECKS)
#include <cstdarg>
#include <rtcapi.h>
#endif

#if defined(_MSC_VER) && (defined(_DEBUG) || defined(__MSVC_RUNTIME_CHECKS))
namespace
{
#if defined(_DEBUG)
    int __cdecl HandleDebugCrtReport(int report_type, char* message, int* return_value) noexcept
    {
        if (report_type == _CRT_ERROR || report_type == _CRT_ASSERT)
        {
            if (message != nullptr && message[0] != '\0')
            {
                std::fputs(message, stderr);
                std::fflush(stderr);
            }

            if (return_value != nullptr)
            {
                *return_value = 0;
            }

#if defined(_WIN32)
            foundation::process::WriteCurrentStackTrace();
#endif
            // Exit immediately so /RTC1 and CRT errors fail the test run instead of returning 0 in file mode.
            std::_Exit(3);
        }

        return 0;
    }

    int __cdecl HandleDebugCrtReportW(int report_type, wchar_t* message, int* return_value) noexcept
    {
        if (report_type == _CRT_ERROR || report_type == _CRT_ASSERT)
        {
            if (message != nullptr && message[0] != L'\0')
            {
                std::fwprintf(stderr, L"%ls\n", message);
                std::fflush(stderr);
            }

            if (return_value != nullptr)
            {
                *return_value = 0;
            }

#if defined(_WIN32)
            foundation::process::WriteCurrentStackTrace();
#endif
            std::_Exit(3);
        }

        return 0;
    }
#endif

#if defined(__MSVC_RUNTIME_CHECKS)
    int __cdecl HandleRtcError(int /*error_type*/,
                               const wchar_t* filename,
                               int linenumber,
                               const wchar_t* /*module_name*/,
                               const wchar_t* format,
                               ...) noexcept
    {
        if (filename != nullptr && filename[0] != L'\0')
        {
            std::fwprintf(stderr, L"%ls(%d): RTC error: ", filename, linenumber);
        }
        else
        {
            std::fputs("RTC error: ", stderr);
        }

        if (format != nullptr)
        {
            va_list args{};
            va_start(args, format);
            std::vfwprintf(stderr, format, args);
            va_end(args);
        }

        std::fputc('\n', stderr);
        std::fflush(stderr);
#if defined(_WIN32)
        foundation::process::WriteCurrentStackTrace();
#endif
        std::_Exit(3);
    }
#endif
} // namespace
#endif

int main(int argc, char** argv)
{
#if defined(_WIN32)
    foundation::process::InstallCrashReport();
    // Suppress Windows error and GP-fault popups so unattended test runs never block on modal UI.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif

#if defined(_MSC_VER)
    // Route Debug CRT warnings, errors, and asserts to stderr instead of opening Abort/Retry/Ignore dialogs.
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#if defined(_DEBUG)
    _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, &HandleDebugCrtReport);
    _CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL, &HandleDebugCrtReportW);
#endif
#if defined(__MSVC_RUNTIME_CHECKS)
    _RTC_SetErrorFuncW(&HandleRtcError);
#endif
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0u, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif

    ::testing::InitGoogleTest(&argc, argv);
    ::testing::InitGoogleMock(&argc, argv);
    return RUN_ALL_TESTS();
}
