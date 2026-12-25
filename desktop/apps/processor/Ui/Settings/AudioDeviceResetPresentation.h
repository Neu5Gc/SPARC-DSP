#pragma once

#include "JuceIncludes.h"
#include "PlatformText.h"

namespace xtc::audio_device
{
// A capture that cannot leave out this app hears its own output: on Windows when it
// records the output in use, on a Mac always, because the tap covers every device.
inline bool captureHearsOwnOutput (bool ownSoundExcluded, const juce::String& source, const juce::String& output)
{
    if (ownSoundExcluded) return false;
   #if JUCE_MAC
    juce::ignoreUnused (source, output);
    return true;
   #else
    return source.isNotEmpty() && output.equalsIgnoreCase (source);
   #endif
}
}

namespace xtc::audio_device_reset
{
inline juce::String confirmationMessage()
{
    return juce::String::fromUTF8 ("SPARC 재생을 멈추고 이 앱의 오디오 장치 선택을 초기화할까요?\n\n"
        "기본·추가 출력 연결과 독립 입력·루프백 장치 선택을 지우고 오디오 타이밍 설정을 초기화합니다. "
        "재생하려면 장치를 다시 선택하세요.\n\n"
        "현재 프로젝트, IR 자료, 채널 연결과 보정 필터는 유지합니다. 마이크 보정과 머리 추적도 유지합니다. ")
        + ui::platformText ("Windows 기본 장치, 드라이버 설치, 시작 및 보안 설정은 바뀌지 않습니다.",
                            "Mac의 기본 장치와 시스템 설정은 바뀌지 않습니다.");
}

inline juce::String resultMessage (const juce::String& error)
{
    return error.isEmpty()
        ? juce::String::fromUTF8 ("오디오 설정을 초기화했습니다. 출력·입력 장치를 다시 선택하면 재생할 수 있습니다. 프로젝트와 필터는 유지합니다.")
        : juce::String::fromUTF8 ("오디오 설정을 초기화하지 못했습니다: ") + error;
}
} // namespace xtc::audio_device_reset
