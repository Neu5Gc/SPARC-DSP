// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "Audio/Engine/RuntimePeakMonitor.h"
#include "Audio/Loopback/WasapiLoopbackCapture.h"
#include "Audio/VirtualAvr/VirtualAvrInput.h"
#include <bit>
#include <cmath>
#include <vector>

namespace xtc
{
// Short-lived UI snapshot. The receiver reports the latest format, while the
// per-channel meters are tapped before gain, scene rendering and output gates.
struct PlaybackInputPresentation
{
    enum class Level { waiting, expired, quiet, active };
    struct Signal
    {
        int slot;
        juce::String label;
        Level level = Level::waiting;
        float db = -160.0f;
        bool operator== (const Signal&) const = default;
    };

    juce::String source, title, note, pending;
    std::vector<Signal> signals;
    bool blocked = false;
    std::uint32_t dynamicMask = 0;
    std::uint64_t sourceEpoch = 0;
    int active = 0, fresh = 0, expired = 0;
    float peak = -160.0f;

    bool operator== (const PlaybackInputPresentation&) const = default;

    // The lit range matches the meters. This is not a gate in the signal path.
    static constexpr float floorDb = -60.0f;
    static float fraction (float db) noexcept
    {
        return juce::jlimit (0.0f, 1.0f, (db - floorDb) / -floorDb);
    }

    template <class ReadPeak>
    void updateLevels (std::uint32_t now, ReadPeak readPeak)
    {
        active = fresh = expired = 0;
        peak = -160.0f;
        for (auto& signal : signals)
        {
            signal.level = Level::waiting;
            signal.db = -160.0f;
            if (pending.isNotEmpty()) continue;
            const auto sample = readPeak (signal.slot);
            if (! sample.hasData) continue;
            // The audio writer may publish just after the UI sampled its clock.
            // Signed subtraction also handles the 32-bit counter rolling over.
            const auto age = static_cast<std::int32_t> (now - sample.updatedMs);
            if (age < -20 || age >= 500 || ! std::isfinite (sample.peakDb))
            {
                signal.level = Level::expired;
                ++expired;
                continue;
            }
            signal.db = sample.peakDb;
            signal.level = signal.db >= floorDb ? Level::active : Level::quiet;
            active += signal.level == Level::active;
            ++fresh;
            peak = std::max (peak, signal.db);
        }
    }

    // Check both sides of the reads. A new receiver layout can arrive
    // during the UI tick, after diagnostics but before the last lane.
    template <class Matches, class ReadPeak>
    void updateReceiverLevels (std::uint32_t now, Matches matches, ReadPeak readPeak)
    {
        if (signals.empty() || pending.isNotEmpty()) return;
        if (matches (sourceEpoch))
        {
            updateLevels (now, readPeak);
            if (matches (sourceEpoch)) return;
        }
        pending = juce::String::fromUTF8 ("버퍼 준비 중");
        updateLevels (now, readPeak);
    }

    juce::String summary() const
    {
        if (pending.isNotEmpty()) return pending;
        if (! fresh) return juce::String::fromUTF8 (expired ? "갱신 중단" : "신호 대기");
        if (fresh < (int) signals.size()) return juce::String::fromUTF8 ("일부 대기");
        return juce::String::fromUTF8 ("신호 ") + juce::String (active) + "/" + juce::String (fresh);
    }

    juce::String slotNames() const
    {
        juce::StringArray slots;
        for (unsigned i = 0; i < avr::matDynamicChannels; ++i)
            if (dynamicMask & (1u << i)) slots.add (juce::String (i + 1));
        return slots.joinIntoString (", ");
    }

    juce::String description() const
    {
        juce::StringArray names;
        for (const auto& signal : signals)
            if (signal.level == Level::active) names.add (signal.label);
        auto text = title + juce::String::fromUTF8 ("  ·  ") + summary();
        if (blocked) text += juce::String::fromUTF8 ("  ·  출력 차단");
        if (! names.isEmpty()) text += "\n" + names.joinIntoString (", ");
        if (dynamicMask) text += juce::String::fromUTF8 ("\n최근 디코딩 구간의 동적 슬롯  ") + slotNames();
        return text + "\n" + note;
    }
};

inline PlaybackInputPresentation describeVirtualInput (const avr::Diagnostics& input)
{
    using juce::String;
    PlaybackInputPresentation result;
    result.source = "Virtual AVR";
    result.title = "SPARC Virtual AVR";
    result.note = String (input.message);
    if (! input.connected)
    {
        result.pending = String::fromUTF8 (input.connecting ? "연결 중" : "연결 안 됨");
        return result;
    }
    const bool mat = input.transport == SparcMat21;
    const bool ddp = input.transport == SparcDdp || input.transport == SparcDdpAtmos;
    const bool trueHd = input.transport == SparcMat10;
    if (mat) result.source = result.title = "MAT 2.1";
    if (ddp) result.source = result.title = "DD+";
    if (trueHd) result.source = result.title = "TrueHD";
    if (input.decodeRejected)
    {
        result.pending = String::fromUTF8 ("디코딩 거부 · 음소거");
        if (mat)
            result.note = input.mat21Test
                ? String::fromUTF8 ("지원하지 않는 신호이거나 수신이 끊겼습니다. 다채널 PCM으로 변경하고 재생을 다시 시작하세요. ") + result.note
                : String::fromUTF8 ("재생 환경·출력 배정에서 실험 재생을 켜거나 Windows에서 다채널 PCM을 선택하세요.");
        return result;
    }

    result.sourceEpoch = input.sourceEpoch;
    result.blocked = input.renderBlocked;
    if (mat && (input.channels == avr::matStaticChannels || input.channels == avr::sceneChannels))
    {
        result.title = String::fromUTF8 ("MAT 2.1 실험  ·  7.1.4  ·  48 kHz");
        result.note = String::fromUTF8 ("미터는 고정 채널 12개만 표시합니다. 동적 슬롯은 최근 디코딩 구간 기준이며 위치는 추정값입니다.");
        for (unsigned i = 0; i < avr::matStaticChannels; ++i)
            result.signals.push_back ({ (int) i, avr::matStaticIds[i] });
        if (input.receiving && input.channels == avr::sceneChannels)
            result.dynamicMask = input.dynamicMask & ((1u << avr::matDynamicChannels) - 1u);
        if (result.dynamicMask)
            result.title += String::fromUTF8 ("  ·  동적 슬롯 ") + String (std::popcount (result.dynamicMask)) + "/20";
    }
    else if ((trueHd || (ddp && input.channels == 16)) && !input.mask
             && input.channels >= 2 && input.channels <= 16)
    {
        result.source = trueHd ? "TrueHD Atmos" : "DD+ JOC";
        result.title = result.source + " / 48 kHz";
        result.note = "Experimental / LFE + " + String (input.channels-1)
                    + " object lanes. See the 3D room for active positions.";
        result.signals.push_back ({0, "LFE"});
        for (unsigned i=1; i<input.channels; ++i)
            result.signals.push_back ({int(i), "Obj " + String(i)});
    }
    else if ((input.transport == SparcPcm || ddp || input.transport == SparcAc3)
             && input.channels && input.channels <= (input.transport == SparcPcm ? 8u : 9u)
             && !(input.mask & ~avr::supportedBedMask) && (unsigned) std::popcount (input.mask) == input.channels)
    {
        result.source = String (ddp ? "DD+ " : input.transport == SparcAc3 ? "AC-3 " : "PCM ") + String (input.channels) + "ch";
        result.title = result.source;
        if (input.format.content_rate) result.title += String::fromUTF8 ("  ·  ") + String (input.format.content_rate / 1000.0, 1) + " kHz";
        result.note = String::fromUTF8 ("수신한 스피커 배치 기준입니다. BL·BR은 후방, SL·SR은 측면, BC는 후방 중앙입니다.");
        constexpr const char* labels[]{ "FL", "FR", "FC", "LFE", "BL", "BR", "SL", "SR", "BC" };
        static_assert (std::size (labels) == avr::bedSpeakerBits.size());
        for (size_t i = 0; i < avr::bedSpeakerBits.size(); ++i)
            if (input.mask & avr::bedSpeakerBits[i]) result.signals.push_back ({ (int) i, labels[i] });
    }
    else
    {
        result.pending = String::fromUTF8 (mat ? "동기화 대기" : "형식 대기");
        return result;
    }

    if (! input.receiving) result.pending = String::fromUTF8 ("재생 대기");
    if (result.blocked) result.note = String (input.renderBlockReason) + " " + result.note;
    return result;
}

inline void describeCapture (PlaybackInputPresentation& result, const LoopbackCaptureDiagnostics& capture)
{
    if (! capture.running)
    {
        result.pending = juce::String::fromUTF8 (capture.lastError.isNotEmpty() ? "캡처 오류" : "연결 대기");
        if (capture.lastError.isNotEmpty()) result.note = capture.lastError;
    }
    else if (capture.idle || capture.priming || ! capture.capturedFrames || capture.sourceChannels <= 0)
        result.pending = juce::String::fromUTF8 (capture.priming ? "버퍼 준비 중" : "재생 대기");
}
}
