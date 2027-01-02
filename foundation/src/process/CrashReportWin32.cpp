#include "process/CrashReport.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DbgHelp.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <typeinfo>

namespace foundation::process
{
    namespace
    {
        constexpr int k_MaxFrames{ 32 };
        constexpr ULONG k_StackGuaranteeBytes{ 64u * 1024u };
        constexpr size_t k_LineChars{ 1024u };

        // The code that the MSVC runtime raises for a C++ throw
        constexpr DWORD k_CppExceptionCode{ 0xE06D7363u };

        // Only the first crash reports; a fault inside the report must not start a second one
        std::atomic<bool> g_Reporting{ false };

        // The runtime's own filter. It turns an uncaught C++ exception into std::terminate.
        LPTOP_LEVEL_EXCEPTION_FILTER g_PreviousFilter{ nullptr };

        void writeText(const char* text, int length) noexcept
        {
            const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);

            if (out == nullptr || out == INVALID_HANDLE_VALUE || length <= 0)
            {
                return;
            }

            DWORD written = 0u;
            WriteFile(out, text, static_cast<DWORD>(length), &written, nullptr);
        }

        void writeLine(const char* text) noexcept
        {
            writeText(text, static_cast<int>(std::strlen(text)));
        }

        template <typename... Args>
        void writeLine(const char* format, Args... args) noexcept
            requires(sizeof...(Args) > 0u)
        {
            char line[k_LineChars];
            const int length = std::snprintf(line, sizeof(line), format, args...);
            writeText(line, (length < static_cast<int>(sizeof(line))) ? length : static_cast<int>(sizeof(line)) - 1);
        }

        const char* exceptionName(DWORD code) noexcept
        {
            switch (code)
            {
            case EXCEPTION_ACCESS_VIOLATION:
                return "access violation";
            case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
                return "array bounds exceeded";
            case EXCEPTION_DATATYPE_MISALIGNMENT:
                return "datatype misalignment";
            case EXCEPTION_FLT_DIVIDE_BY_ZERO:
                return "float divide by zero";
            case EXCEPTION_ILLEGAL_INSTRUCTION:
                return "illegal instruction";
            case EXCEPTION_IN_PAGE_ERROR:
                return "in-page error";
            case EXCEPTION_INT_DIVIDE_BY_ZERO:
                return "integer divide by zero";
            case EXCEPTION_PRIV_INSTRUCTION:
                return "privileged instruction";
            case EXCEPTION_STACK_OVERFLOW:
                return "stack overflow";
            case STATUS_HEAP_CORRUPTION:
                return "heap corruption";
            case STATUS_STACK_BUFFER_OVERRUN:
                return "stack buffer overrun (fail fast)";
            default:
                return "unknown exception";
            }
        }

        // One frame: module + offset always; the function and line when the symbols load
        void writeFrame(HANDLE process, int index, DWORD64 address) noexcept
        {
            HMODULE module = nullptr;
            char modulePath[MAX_PATH] = "?";
            const DWORD moduleFlags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;

            if (GetModuleHandleExA(moduleFlags, reinterpret_cast<LPCSTR>(address), &module) != FALSE)
            {
                GetModuleFileNameA(module, modulePath, MAX_PATH);
            }

            const char* moduleName = modulePath;

            for (const char* c = modulePath; *c != '\0'; ++c)
            {
                if (*c == '\\' || *c == '/')
                {
                    moduleName = c + 1;
                }
            }

            const DWORD64 offset = (module != nullptr) ? address - reinterpret_cast<DWORD64>(module) : address;
            alignas(SYMBOL_INFO) char symbolBytes[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
            SYMBOL_INFO* symbol = reinterpret_cast<SYMBOL_INFO*>(symbolBytes);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = MAX_SYM_NAME;
            DWORD64 displacement = 0u;

            if (SymFromAddr(process, address, &displacement, symbol) == FALSE)
            {
                writeLine("  #%02d %s+0x%llx\n", index, moduleName, static_cast<unsigned long long>(offset));
                return;
            }

            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
            DWORD lineDisplacement = 0u;

            if (SymGetLineFromAddr64(process, address, &lineDisplacement, &line) != FALSE)
            {
                writeLine("  #%02d %s+0x%llx %s (%s:%lu)\n", index, moduleName, static_cast<unsigned long long>(offset),
                          symbol->Name, line.FileName, line.LineNumber);
                return;
            }

            writeLine("  #%02d %s+0x%llx %s+0x%llx\n", index, moduleName, static_cast<unsigned long long>(offset), symbol->Name,
                      static_cast<unsigned long long>(displacement));
        }

        void writeStack(CONTEXT context) noexcept
        {
            const HANDLE process = GetCurrentProcess();
            const HANDLE thread = GetCurrentThread();
            SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
            const bool symbols = SymInitialize(process, nullptr, TRUE) != FALSE;

            STACKFRAME64 frame{};
            frame.AddrPC.Offset = context.Rip;
            frame.AddrPC.Mode = AddrModeFlat;
            frame.AddrFrame.Offset = context.Rbp;
            frame.AddrFrame.Mode = AddrModeFlat;
            frame.AddrStack.Offset = context.Rsp;
            frame.AddrStack.Mode = AddrModeFlat;

            writeLine("stack:\n");

            for (int index = 0; index < k_MaxFrames; ++index)
            {
                const BOOL walked = StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr,
                                                SymFunctionTableAccess64, SymGetModuleBase64, nullptr);

                if (walked == FALSE || frame.AddrPC.Offset == 0u)
                {
                    break;
                }

                writeFrame(process, index, frame.AddrPC.Offset);
            }

            if (symbols)
            {
                SymCleanup(process);
            }
        }

        LONG WINAPI crashFilter(EXCEPTION_POINTERS* info)
        {
            // terminateReport prints a C++ exception, with its type and message
            if (info->ExceptionRecord->ExceptionCode == k_CppExceptionCode && g_PreviousFilter != nullptr)
            {
                return g_PreviousFilter(info);
            }

            if (g_Reporting.exchange(true))
            {
                return EXCEPTION_CONTINUE_SEARCH;
            }

            // Output that the process wrote before the crash; a pipe buffers it in full
            std::fflush(stdout);
            std::fflush(stderr);

            const EXCEPTION_RECORD& record = *info->ExceptionRecord;
            writeLine("\n=== crash: %s (0x%08lX) at 0x%p, thread %lu ===\n", exceptionName(record.ExceptionCode),
                      record.ExceptionCode, record.ExceptionAddress, GetCurrentThreadId());

            if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2u)
            {
                const ULONG_PTR kind = record.ExceptionInformation[0];
                const char* verb = (kind == 0u) ? "read" : (kind == 1u) ? "write" : "execute";
                writeLine("%s of address 0x%llx\n", verb, static_cast<unsigned long long>(record.ExceptionInformation[1]));
            }

            writeStack(*info->ContextRecord);
            writeLine("=== end of crash report ===\n");
            return EXCEPTION_CONTINUE_SEARCH;
        }

        [[noreturn]] void terminateReport() noexcept
        {
            std::fflush(stdout);
            std::fflush(stderr);
            const std::exception_ptr current = std::current_exception();

            if (current == nullptr)
            {
                writeLine("\n=== std::terminate with no active exception ===\n");
            }
            else
            {
                try
                {
                    std::rethrow_exception(current);
                }
                catch (const std::exception& error)
                {
                    writeLine("\n=== uncaught exception %s: %s ===\n", typeid(error).name(), error.what());
                }
                catch (...)
                {
                    writeLine("\n=== uncaught exception of a type not derived from std::exception ===\n");
                }
            }

            std::abort();
        }
    }

    void InstallCrashReport() noexcept
    {
        // Stack space that the filter can still use after a stack overflow
        ULONG guarantee = k_StackGuaranteeBytes;
        SetThreadStackGuarantee(&guarantee);
        const LPTOP_LEVEL_EXCEPTION_FILTER previous = SetUnhandledExceptionFilter(crashFilter);

        // A second call must not make the filter call itself
        if (previous != crashFilter)
        {
            g_PreviousFilter = previous;
        }

        std::set_terminate(terminateReport);

        // The report replaces the Debug runtime's abort() message box, which blocks an unattended run
        _set_abort_behavior(0u, _WRITE_ABORT_MSG);
    }

    void WriteCurrentStackTrace() noexcept
    {
        if (g_Reporting.exchange(true))
        {
            return;
        }

        std::fflush(stdout);
        std::fflush(stderr);
        CONTEXT context{};
        RtlCaptureContext(&context);
        writeStack(context);
        g_Reporting.store(false);
    }
}
