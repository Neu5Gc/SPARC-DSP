// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#if JUCE_MAC
 #include <CoreFoundation/CFRunLoop.h>
 #include <dlfcn.h>
 #include <mach/mach_time.h>
 #include <unistd.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

#if JUCE_MAC
// Everything in this program that asks JUCE for the time ends here: the linker
// prefers this definition to the one of the system. The system's own libraries,
// std::chrono included, keep the real clock.
namespace { std::atomic<uint64_t> skippedTicks { 0 }; }
extern "C" uint64_t mach_absolute_time()
{
    static const auto system = reinterpret_cast<uint64_t (*)()> (dlsym (RTLD_NEXT, "mach_absolute_time"));
    return system() + skippedTicks.load();
}
#endif

namespace sparc::test
{
namespace
{
double realMilliseconds()
{
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Handles waiting messages and those that arrive within the given real time.
void runMessages (double milliseconds)
{
    const auto end = realMilliseconds() + milliseconds;
   #if JUCE_MAC
    for (int i = 0; i < 100 && CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0, true) == kCFRunLoopRunHandledSource; ++i) {}
    for (double left; (left = end - realMilliseconds()) > 0;) CFRunLoopRunInMode (kCFRunLoopDefaultMode, left * 0.001, true);
   #else
    do
    {
       #if JUCE_WINDOWS
        MSG message;
        while (PeekMessage (&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage (&message); DispatchMessage (&message); }
       #endif
        juce::Thread::sleep (1);
    }
    while (realMilliseconds() < end);
   #endif
}
}

// Lets time pass for the application: its timers fall due and its deadlines come
// nearer. On macOS the clock is moved, and only a tenth of the time is spent, for
// the threads in the background. Elsewhere the time really passes.
void passTime (double milliseconds)
{
   #if JUCE_MAC
    struct Probe final : juce::Timer
    {
        void timerCallback() override { stopTimer(); fired = true; }
        bool fired = false;
    } probe;
    mach_timebase_info_data_t base {};
    mach_timebase_info (&base);
    const auto started = realMilliseconds();
    skippedTicks += (uint64_t) (milliseconds * 1.0e6 * base.denom / base.numer);
    // A new timer wakes JUCE's timer thread. It then sends every timer that is due by now.
    probe.startTimer (1);
    while (! probe.fired && realMilliseconds() - started < 100) runMessages (0.05);
    runMessages (milliseconds * 0.1 - (realMilliseconds() - started));
   #else
    runMessages (milliseconds);
   #endif
}

// Waits for a condition. The limit is real time and only bounds a failure. The
// clock may gain three seconds at most: enough for every polling timer, too little
// for the 15-second limits of the application while a busy machine still computes.
bool passTimeUntil (const std::function<bool()>& done, double limitMs, const std::function<void()>& between)
{
    const auto end = realMilliseconds() + limitMs;
    for (double gained = 0; ! done();)
    {
        if (realMilliseconds() > end) return false;
        if (gained < 3000) { passTime (10); gained += 10; }
        else runMessages (2);
        if (between) between();
    }
    return true;
}
}

namespace
{
// Case i of a suite belongs to shard i % total, so the shards of a suite never
// overlap and together hold every case.
struct Shard { size_t index = 0, total = 1; };

bool parseShard (const char* text, Shard& shard)
{
    const auto* end = text + std::strlen (text);
    const auto index = std::from_chars (text, end, shard.index);
    if (index.ec != std::errc() || index.ptr == end || *index.ptr != '/') return false;
    const auto total = std::from_chars (index.ptr + 1, end, shard.total);
    return total.ec == std::errc() && total.ptr == end && shard.index < shard.total;
}

int usage()
{
    std::cerr << "Usage: --list | --suite <name> [case] | [--list] --suite <name> --shard <index>/<total>\n";
    return 2;
}
}

// desktop_app_test --list | --suite <name> [case] | [--list] --suite <name> --shard <index>/<total>
int main (int argc, char** argv)
{
#if JUCE_MAC
    // Settings and projects resolve below the home folder. Restart once with a
    // private one, so a direct run can never touch the user's own files.
    if (std::getenv ("CFFIXED_USER_HOME") == nullptr)
    {
        char folder[] = "/tmp/sparc-app-test-XXXXXX";
        const auto* base = std::getenv ("TMPDIR");
        std::string path = base != nullptr ? std::string (base) + "/sparc-app-test-XXXXXX" : std::string (folder);
        if (mkdtemp (path.data()) == nullptr || setenv ("CFFIXED_USER_HOME", path.c_str(), 1) != 0) return 2;
        execv (argv[0], argv);
        return 2;
    }
#endif
    juce::ScopedJuceInitialiser_GUI juceRuntime;
    const bool list = argc >= 2 && std::strcmp (argv[1], "--list") == 0;
    const int first = list ? 2 : 1;
    const int count = argc - first;
    const char* wantedSuite = count >= 2 && std::strcmp (argv[first], "--suite") == 0 ? argv[first + 1] : nullptr;
    if (count > 0 && wantedSuite == nullptr) return usage();

    Shard shard;
    const char* wantedCase = nullptr;
    if (count >= 3 && std::strcmp (argv[first + 2], "--shard") == 0)
    {
        if (count != 4 || ! parseShard (argv[first + 3], shard)) return usage();
    }
    else if (count > 3)
        return usage(); // An ignored argument would look like a run that honoured it.
    else if (count == 3)
        wantedCase = argv[first + 2];

    int matched = 0, run = 0, failed = 0;
    for (const auto* suite : sparc::test::Suite::all())
    {
        if (wantedSuite != nullptr && std::strcmp (suite->name, wantedSuite) != 0) continue;
        for (size_t i = 0; i < suite->cases.size(); ++i)
        {
            const auto& test = suite->cases[i];
            if (wantedCase != nullptr && std::strcmp (test.name, wantedCase) != 0) continue;
            ++matched;
            if (i % shard.total != shard.index) continue;
            if (list) { std::cout << suite->name << " " << test.name << "\n"; continue; }
            ++run;
            try { test.run(); std::cout << "PASS " << suite->name << " " << test.name << std::endl; }
            catch (const std::exception& error)
            {
                ++failed;
                std::cout << "FAIL " << suite->name << " " << test.name << ": " << error.what() << std::endl;
            }
        }
    }
    if (list) return wantedSuite != nullptr && matched == 0 ? 3 : 0;
    std::cout << run << " cases, " << failed << " failed" << std::endl;
    // A misspelled suite must not look like a pass. A shard past the last case may be empty.
    return matched == 0 ? 3 : failed == 0 ? 0 : 1;
}
