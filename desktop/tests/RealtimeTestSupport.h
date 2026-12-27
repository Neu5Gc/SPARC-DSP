#pragma once
// Include in exactly one translation unit per standalone test executable.
#include "WindowsTestErrorMode.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <new>
#include <random>
#include <string>
#include <thread>
#ifdef _MSC_VER
#include <malloc.h>
#endif

namespace
{
thread_local bool watching = false;
std::atomic<unsigned> allocations {0};
}

void* operator new(std::size_t n)
{
    if (watching) ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t n, std::align_val_t a)
{
    if (watching) ++allocations;
    const auto alignment = std::size_t(a);
#ifdef _MSC_VER
    void* p = _aligned_malloc(n ? n : 1, alignment);
#else
    void* p = std::aligned_alloc(alignment, ((n ? n : 1) + alignment - 1) / alignment * alignment);
#endif
    if (p) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t a) { return ::operator new(n, a); }
void operator delete(void* p, std::align_val_t) noexcept
{
#ifdef _MSC_VER
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t a) noexcept { ::operator delete(p, a); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d failed: %s\n", __LINE__, #expr); std::exit(1); } } while (false)

using Clock = std::chrono::steady_clock;
inline void dumpAudio(const char* path, const float* x, std::size_t count)
{
    std::ofstream file(path, std::ios::binary);
    CHECK(file.write(reinterpret_cast<const char*>(x), count * sizeof(float)).flush());
}
