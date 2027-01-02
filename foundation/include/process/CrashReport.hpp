#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_PROCESS_CRASH_REPORT_HPP
#define DIAMOND_DOGS_FOUNDATION_PROCESS_CRASH_REPORT_HPP

namespace foundation::process
{
    /** @brief Installs handlers that print a crash report to stderr before process exit: exception code,
     *  faulting address, and stack trace (module + offset, plus function and line when a PDB is available).
     *  Uncaught C++ exceptions print their type and message. Flushes stdout before writing to stderr and
     *  chains back to debuggers and Windows Error Reporting. Call once at the start of main().
     */
    void InstallCrashReport() noexcept;

    /** @brief Flushes stdout/stderr and writes a symbolized stack trace of the calling thread to stderr. */
    void WriteCurrentStackTrace() noexcept;
}

#endif // !DIAMOND_DOGS_FOUNDATION_PROCESS_CRASH_REPORT_HPP
