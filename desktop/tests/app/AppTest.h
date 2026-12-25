// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Harness for regression tests that need the real application classes. Suites run
// without a window, an audio device, a camera or the user's own profile. Never call
// a function here that opens hardware. Add a suite by adding tests/app/<Name>Test.cpp
// with one static Suite named after the file, in lower case and without "Test".
namespace sparc::test
{
struct Failure final : std::runtime_error { using std::runtime_error::runtime_error; };

inline void check (bool passed, const std::string& what)
{
    if (! passed) throw Failure (what);
}

inline void checkNear (double actual, double expected, double tolerance, const std::string& what)
{
    if (! std::isfinite (actual) || std::abs (actual - expected) > tolerance)
        throw Failure (what + ": got " + std::to_string (actual) + ", expected "
                       + std::to_string (expected) + " +/- " + std::to_string (tolerance));
}

inline void checkText (const juce::String& actual, const juce::String& expected, const std::string& what)
{
    if (actual != expected)
        throw Failure (what + ": got \"" + actual.toStdString() + "\", expected \"" + expected.toStdString() + "\"");
}

// A private folder that disappears with the test, with a non-ASCII name because
// user projects and measurements usually have one.
struct ScopedFolder
{
    juce::File path = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile (juce::String::fromUTF8 ("sparc 시험 ") + juce::Uuid().toString());
    ScopedFolder() { check (path.createDirectory().wasOk(), "Could not create a test folder"); }
    ~ScopedFolder() { path.deleteRecursively(); }
    ScopedFolder (const ScopedFolder&) = delete;
    ScopedFolder& operator= (const ScopedFolder&) = delete;
};

struct Case { const char* name; void (*run)(); };

struct Suite
{
    Suite (const char* suiteName, std::initializer_list<Case> suiteCases) : name (suiteName), cases (suiteCases)
    { all().push_back (this); }
    static std::vector<const Suite*>& all() { static std::vector<const Suite*> suites; return suites; }
    const char* name;
    std::vector<Case> cases;
};
}
