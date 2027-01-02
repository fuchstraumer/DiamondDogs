#include "process/CrashReport.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <execinfo.h>
#include <typeinfo>
#include <unistd.h>

namespace
{
    constexpr int32_t k_MaxFrames = 32;
    constexpr size_t k_LineChars = 512u;

    std::atomic<bool> g_Reporting{ false };

    void WriteText(const char* text, size_t length) noexcept;
    void WriteLine(const char* text) noexcept;
    [[nodiscard]] const char* SignalName(int signal_number) noexcept;
    void SignalCrashHandler(int signal_number, siginfo_t* info, void* context) noexcept;
    [[noreturn]] void TerminateReport() noexcept;
} // namespace

namespace foundation::process
{
    void InstallCrashReport() noexcept
    {
        struct sigaction action{};
        action.sa_sigaction = SignalCrashHandler;
        action.sa_flags = SA_SIGINFO | SA_RESETHAND;
        sigemptyset(&action.sa_mask);

        constexpr int k_Signals[]
        {
            SIGSEGV,
            SIGABRT,
            SIGFPE,
            SIGILL,
            SIGBUS,
        };

        for (const int signalNumber : k_Signals)
        {
            ::sigaction(signalNumber, &action, nullptr);
        }

        std::set_terminate(TerminateReport);
    }
}

namespace
{
    void WriteText(const char* text, size_t length) noexcept
    {
        if (text == nullptr || length == 0u)
        {
            return;
        }

        [[maybe_unused]] const ssize_t ignored = ::write(STDERR_FILENO, text, length);
    }

    void WriteLine(const char* text) noexcept
    {
        WriteText(text, std::strlen(text));
    }

    const char* SignalName(int signal_number) noexcept
    {
        switch (signal_number)
        {
        case SIGSEGV:
            return "access violation";
        case SIGABRT:
            return "abort";
        case SIGFPE:
            return "arithmetic fault";
        case SIGILL:
            return "illegal instruction";
        case SIGBUS:
            return "bus error";
        default:
            return "unknown signal";
        }
    }

    void SignalCrashHandler(int signal_number, siginfo_t* info, void* context) noexcept
    {
        (void)context;

        if (!g_Reporting.exchange(true))
        {
            std::fflush(stdout);
            std::fflush(stderr);

            char line[k_LineChars];
            const void* faultAddress = (info != nullptr) ? info->si_addr : nullptr;
            const int length = std::snprintf(
                line,
                sizeof(line),
                "\n=== crash: %s (signal %d) at %p, pid %d ===\n",
                SignalName(signal_number),
                signal_number,
                faultAddress,
                static_cast<int>(::getpid()));

            if (length > 0)
            {
                const size_t clamped = (static_cast<size_t>(length) < sizeof(line))
                    ? static_cast<size_t>(length)
                    : sizeof(line) - 1u;
                WriteText(line, clamped);
            }

            WriteLine("stack:\n");
            void* frames[k_MaxFrames]{};
            const int frameCount = ::backtrace(frames, k_MaxFrames);
            ::backtrace_symbols_fd(frames, frameCount, STDERR_FILENO);
            WriteLine("=== end of crash report ===\n");
        }

        // SA_RESETHAND restored SIG_DFL; re-raise so the parent observes the real terminating signal.
        ::raise(signal_number);
    }

    [[noreturn]] void TerminateReport() noexcept
    {
        std::fflush(stdout);
        std::fflush(stderr);
        const std::exception_ptr current = std::current_exception();

        if (current == nullptr)
        {
            WriteLine("\n=== std::terminate with no active exception ===\n");
        }
        else
        {
            try
            {
                std::rethrow_exception(current);
            }
            catch (const std::exception& error)
            {
                char line[k_LineChars];
                const int length = std::snprintf(
                    line,
                    sizeof(line),
                    "\n=== uncaught exception %s: %s ===\n",
                    typeid(error).name(),
                    error.what());

                if (length > 0)
                {
                    const size_t clamped = (static_cast<size_t>(length) < sizeof(line))
                        ? static_cast<size_t>(length)
                        : sizeof(line) - 1u;
                    WriteText(line, clamped);
                }
            }
            catch (...)
            {
                WriteLine("\n=== uncaught exception of a type not derived from std::exception ===\n");
            }
        }

        std::abort();
    }
} // namespace
