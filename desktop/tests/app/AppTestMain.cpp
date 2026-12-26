// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include <cstdlib>
#include <cstring>
#if JUCE_MAC
 #include <unistd.h>
#endif

// desktop_app_test --list | --suite <name> [case]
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
    const bool list = argc == 2 && std::strcmp (argv[1], "--list") == 0;
    const char* wantedSuite = argc >= 3 && std::strcmp (argv[1], "--suite") == 0 ? argv[2] : nullptr;
    const char* wantedCase = argc >= 4 ? argv[3] : nullptr;
    if (! list && argc > 1 && wantedSuite == nullptr) { std::cerr << "Usage: --list | --suite <name> [case]\n"; return 2; }

    int run = 0, failed = 0;
    for (const auto* suite : sparc::test::Suite::all())
    {
        if (wantedSuite != nullptr && std::strcmp (suite->name, wantedSuite) != 0) continue;
        for (const auto& test : suite->cases)
        {
            if (wantedCase != nullptr && std::strcmp (test.name, wantedCase) != 0) continue;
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
    if (list) return 0;
    std::cout << run << " cases, " << failed << " failed" << std::endl;
    // A misspelled suite must not look like a pass.
    return run == 0 ? 3 : failed == 0 ? 0 : 1;
}
