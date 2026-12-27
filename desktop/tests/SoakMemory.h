// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

inline bool soakMemory(int blocks)
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX m{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof(m)))
        return false;
    std::printf("blocks=%d working=%zu private=%zu\n", blocks, m.WorkingSetSize, m.PrivateUsage);
#else
    (void)blocks;
#endif
    return true;
}
