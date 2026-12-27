// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

// Test processes only. Install before fixture construction so an unattended
// failure terminates the test instead of waiting for a debugger dialog.
#if defined(_WIN32) && defined(_MSC_VER)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdlib>
#include <process.h>

namespace
{
LONG WINAPI exitFailedTest(EXCEPTION_POINTERS*) noexcept
{
    _exit(3);
}

struct WindowsTestErrorMode
{
    WindowsTestErrorMode() noexcept
    {
        constexpr DWORD flags = SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX;
        SetErrorMode(flags);
        SetThreadErrorMode(flags, nullptr);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        SetUnhandledExceptionFilter(exitFailedTest);
    }
};
const WindowsTestErrorMode windowsTestErrorMode;
}
#endif
