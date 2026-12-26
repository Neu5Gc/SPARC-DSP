// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"

namespace xtc::releases
{
inline bool validTag (const juce::String& tag)
{
    return tag.isNotEmpty() && tag.length() <= 120 && tag != "." && tag != ".."
        && tag.containsOnly ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-");
}

enum class Platform { windows, macos };
constexpr Platform thisPlatform() noexcept
{
   #if JUCE_MAC
    return Platform::macos;
   #else
    return Platform::windows;
   #endif
}

inline bool isDownloadFor (Platform platform, const juce::String& name)
{
    if (platform == Platform::macos) return name == "SPARC-DSP-macOS-arm64.zip";
    return name == "SPARC-DSP-Windows-x64.zip" || name == "SPARC-DSP-Setup-x64.exe"
        || name == "SPARC-DSP-Setup-x64-AVR-Test.exe";
}

inline juce::var selectRelease (const juce::var& releases, const juce::String& installed,
                                Platform platform = thisPlatform())
{
    juce::var result (new juce::DynamicObject());
    auto* info = result.getDynamicObject();
    info->setProperty ("status", juce::String::fromUTF8 ("출시 정보 확인 실패 · 잠시 후 다시 시도하세요."));
    const auto* items = releases.getArray();
    if (!items) return result;
    juce::String latest;
    juce::int64 newest = 0, current = 0;
    bool preview = false;
    for (const auto& item : *items)
    {
        const auto tag = item["tag_name"].toString();
        if (!validTag (tag) || !item["draft"].isBool() || (bool) item["draft"]
            || !item["prerelease"].isBool()) continue;
        const auto stamp = juce::Time::fromISO8601 (item["published_at"].toString()).toMilliseconds();
        if (tag == installed) current = stamp;
        const auto* assets = item["assets"].getArray();
        if (!assets || stamp <= newest) continue;
        for (const auto& asset : *assets)
        {
            if (! isDownloadFor (platform, asset["name"].toString())) continue;
            latest = tag;
            newest = stamp;
            preview = (bool) item["prerelease"];
            break;
        }
    }
    if (latest.isEmpty())
    {
        info->setProperty ("status", juce::String::fromUTF8 (platform == Platform::macos
            ? "최근 출시에 Mac용 파일이 없습니다. 출시 페이지에서 새 소식을 확인하세요."
            : "최근 출시에 Windows용 파일이 없습니다. 출시 페이지에서 새 소식을 확인하세요."));
        return result;
    }
    auto text = juce::String::fromUTF8 (preview ? "사전 출시 " : "정식 출시 ") + latest;
    if (current > 0)
        text += juce::String::fromUTF8 (newest > current ? " · 업데이트 가능" : " · 새 버전 없음");
    else
        text += juce::String::fromUTF8 (" · 현재 빌드와 비교 불가");
    info->setProperty ("status", text);
    info->setProperty ("tag", latest);
    return result;
}

// The packager stores the tag beside the Windows program and in the resources of
// the Mac app, where the signature covers it.
inline juce::File tagFileFor (const juce::File& executable, const juce::File& application)
{
    const auto resources = application.getChildFile ("Contents").getChildFile ("Resources");
    return resources.isDirectory() ? resources.getChildFile ("RELEASE-TAG.txt")
                                   : executable.getSiblingFile ("RELEASE-TAG.txt");
}

// Read release metadata only. Never launch a remote asset, trust a returned
// download URL, or replace the currently running audio application.
inline juce::var query()
{
    try
    {
        const auto tagFile = tagFileFor (juce::File::getSpecialLocation (juce::File::currentExecutableFile),
                                         juce::File::getSpecialLocation (juce::File::currentApplicationFile));
        const auto tag = tagFile.getSize() <= 128 ? tagFile.loadFileAsString().trim() : juce::String{};
        const juce::URL url ("https://api.github.com/repos/Neu5Gc/SPARC-DSP/releases?per_page=20");
        int status = 0;
        auto stream = url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
            .withExtraHeaders ("Accept: application/vnd.github+json\r\nUser-Agent: SPARC-DSP\r\n")
            .withNumRedirectsToFollow (0).withConnectionTimeoutMs (6500).withStatusCode (&status));
        juce::MemoryBlock bytes;
        constexpr int cap = 2 * 1024 * 1024;
        if (stream && status == 200 && stream->readIntoMemoryBlock (bytes, cap + 1) <= cap)
            return selectRelease (juce::JSON::parse (bytes.toString()), tag);
    }
    catch (...) {}
    return selectRelease ({}, {});
}
}
