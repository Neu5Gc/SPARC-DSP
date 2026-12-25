// SPDX-License-Identifier: AGPL-3.0-only
#include "HeadTracking/PackagedTrackingRuntime.h"
#include "Ui/Settings/ReleaseCheck.h"
#include <stdexcept>

void checkTrackerInstall (const juce::File& fixtures)
{
    using namespace xtc::head_tracking;
    auto require = [] (bool ok, const char* msg) { if (!ok) throw std::runtime_error (msg); };
    const auto feed = juce::JSON::parse (R"json([
        {"tag_name":"test-2","draft":false,"prerelease":true,"published_at":"2026-12-20T00:00:00Z","assets":[{"name":"SPARC-DSP-Setup-x64.exe"}]},
        {"tag_name":"test-1","draft":false,"prerelease":true,"published_at":"2026-12-19T00:00:00Z","assets":[{"name":"SPARC-DSP-Windows-x64.zip"}]},
        {"tag_name":"../unknown","draft":false,"prerelease":true,"published_at":"2026-12-21T00:00:00Z","assets":[{"name":"SPARC-DSP-Setup-x64.exe"}]}
    ])json");
    // The fixture lists Windows files only; the Mac choice is checked in ShellTest.
    constexpr auto windows = xtc::releases::Platform::windows;
    auto release = xtc::releases::selectRelease (feed, "test-1", windows);
    require (release["tag"].toString() == "test-2" && release["status"].toString().contains (juce::String::fromUTF8 ("업데이트 가능")), "release detection");
    require (xtc::releases::selectRelease (feed, "", windows)["status"].toString().contains (juce::String::fromUTF8 ("비교 불가")), "unversioned build");
    const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("sparc-test-" + juce::Uuid().toString());
    require (!folder.exists() && folder.createDirectory().wasOk(), "test folder");
    struct Clean { juce::File dir; ~Clean() {dir.deleteRecursively();} } clean {folder};
    const auto dst = folder.getChildFile ("tracker");
    const auto stop = [] {return false;};
    const auto progress = [] (int) {};
    int count = 0;
    const auto bad = [&] (const auto&, const auto& path, auto, const auto&, const auto&) {
        ++count;
        return path.replaceWithText ("truncated");
    };
    require (installer::install (dst, [] {return true;}, progress, bad).failed() && !count, "cancelled");
    require (installer::install (dst, stop, progress, bad).failed() && count == 1 && !dst.exists(), "short archive");
    require (!folder.getNumberOfChildFiles (juce::File::findFilesAndDirectories), "failed staging leaked");
    if (fixtures == juce::File{}) return;
    int requests = 0;
    const auto local = [&] (const juce::String& name, const auto& path, auto, const auto&, const auto&) {
        ++requests;
        return fixtures.getChildFile (name).copyFileTo (path);
    };
    auto result = installer::install (dst, stop, progress, local);
    if (result.failed()) throw std::runtime_error (result.getErrorMessage().toStdString());
    juce::String error;
    require (requests == 3 && verifyPackagedTrackingRuntime (dst, error), "install all three assets");
    require (installer::install (dst, stop, progress, bad).wasOk() && count == 1, "unnecessary download");
    const auto extra = dst.getChildFile ("Binary/unknown.dll");
    require (extra.replaceWithText ("unexpected") && !verifyPackagedTrackingRuntime (dst, error)
             && extra.deleteFile(), "unexpected library");
    const auto dll = dst.getChildFile ("Binary/dshowcapture_x64.dll");
    require (dll.replaceWithText ("changed") && !verifyPackagedTrackingRuntime (dst, error), "tampering");
    require (installer::install (dst, stop, progress, bad).failed() && dll.loadFileAsString() == "changed",
             "failed repair changed previous files");
    require (installer::install (dst, stop, progress, local).wasOk()
             && verifyPackagedTrackingRuntime (dst, error), "repair");
}
