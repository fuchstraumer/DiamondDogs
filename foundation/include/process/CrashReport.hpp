#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_PROCESS_CRASH_REPORT_HPP
#define DIAMOND_DOGS_FOUNDATION_PROCESS_CRASH_REPORT_HPP

namespace foundation::process
{
    /** @brief Makes a crash print a report before the process ends: the exception code, the faulting address, and the
     *  stack (module + offset, and the function and line when a PDB is found). An uncaught C++ exception prints its
     *  type and message. The report goes to stderr, after a flush of stdout. Call it once, at the start of main. The
     *  debugger and Windows Error Reporting still see the crash. process/README.md, "Crash report", has the details.
     */
    void InstallCrashReport() noexcept;
}

#endif // !DIAMOND_DOGS_FOUNDATION_PROCESS_CRASH_REPORT_HPP
