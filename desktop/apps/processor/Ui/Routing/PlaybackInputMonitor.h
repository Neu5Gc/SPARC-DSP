// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "InputMeterPanel.h"

namespace xtc
{
inline juce::String hardwareInputLabel(int slot,const std::vector<juce::String>& names,
    const std::vector<spatial::SceneSource>& sources)
{
    juce::StringArray destinations;
    for(const auto& source:sources)if(source.input==slot&&source.gain!=0)destinations.add(source.id);
    return (juce::isPositiveAndBelow(slot,(int)names.size())?names[(size_t)slot]:juce::String::fromUTF8("입력 슬롯 ")+juce::String(slot+1))
        +" -> "+(destinations.isEmpty()?juce::String(juce::String::fromUTF8("미연결")):destinations.joinIntoString(" + "));
}

// Called by visible UI owners only. The dock can reuse the diagnostics it
// already acquired for recovery hints. Never poll the device manager or treat
// the routing width (16 for AVR) as the number of incoming channels.
inline PlaybackInputPresentation readPlaybackInput (
    AudioEngine& engine, const avr::Diagnostics* receiver = nullptr,
    const std::vector<juce::String>* hardwareNames = nullptr)
{
    PlaybackInputPresentation presentation;
    const auto mode = engine.getInputSourceMode();
    const auto& measurement = engine.getMeasurementSession();
    if (measurement.isMeasurementCaptureActive())
    {
        presentation.title = presentation.source = juce::String::fromUTF8 ("측정 중");
        presentation.pending = juce::String::fromUTF8 ("입력 표시 보류");
        presentation.note = juce::String::fromUTF8 ("측정 신호를 재생 입력과 구분하기 위해 측정이 끝나면 표시를 재개합니다.");
        return presentation;
    }

    if (mode == ProcessorInputSourceMode::virtualAvr)
        presentation = receiver ? describeVirtualInput (*receiver)
                                : describeVirtualInput (engine.getVirtualAvrDiagnostics());
    else
    {
        int count = 0;
        if (mode == ProcessorInputSourceMode::filePlayer)
        {
            count=engine.fileInput().channels();
            presentation.title=presentation.source=juce::String::fromUTF8("파일 재생");
            presentation.note=count==12?"FL FR FC LFE SL SR BL BR TFL TFR TBL TBR"
                :count==6?"FL FR FC LFE SL SR":"";
        }
        else if (mode == ProcessorInputSourceMode::physicalInput)
        {
            presentation.title = presentation.source = juce::String::fromUTF8 ("장치 입력");
            // Hardware slots are packed in enabled-channel order.
            while (count < maximumProcessorInputChannels && engine.getRuntimeInputPeak (count).hasData)
                ++count;
        }
        else
        {
            if(mode==ProcessorInputSourceMode::wasapiSystemLoopback)
            {
                const auto input=engine.getLoopbackCaptureDiagnostics();count=input.sourceChannels;
                presentation.title="WASAPI loopback / "+juce::String(count)+juce::String::fromUTF8("채널");
                presentation.note=juce::String::fromUTF8("캡처한 채널 순서입니다. 이 입력은 모니터에 스피커 마스크를 제공하지 않습니다.");
                presentation.source = juce::String::fromUTF8 ("시스템 소리");
                describeCapture (presentation, input);
            }
            else
            {
                const auto input = engine.getLoopbackCaptureDiagnostics();
                count = input.sourceChannels;
                presentation.title = presentation.source = juce::String::fromUTF8 ("장치 입력");
                if (input.deviceName.isNotEmpty()) presentation.title += juce::String::fromUTF8 ("  ·  ") + input.deviceName;
                describeCapture (presentation, input);
            }
        }

        for (int i = 0; i < std::min (count, maximumProcessorInputChannels); ++i)
            presentation.signals.push_back ({ i, juce::String (i + 1) });
        if (presentation.signals.empty() && presentation.pending.isEmpty())
            presentation.pending = juce::String::fromUTF8 ("채널 대기");

        if (engine.isUsingPhysicalInput() && presentation.note.isEmpty())
        {
            presentation.note = juce::String::fromUTF8 (count == 0
                ? "활성 입력 채널을 기다리는 중입니다."
                : "숫자는 활성 입력 슬롯 순서입니다. 장면 연결은 공간 처리 준비 후 반영됩니다.");
            if (hardwareNames && ! presentation.signals.empty())
            {
                const auto accepted = engine.getAcceptedSpatialState();
                const std::vector<spatial::SceneSource> emptySources;
                const std::vector<juce::String> emptyNames;
                const auto& names = mode == ProcessorInputSourceMode::physicalInput ? *hardwareNames : emptyNames;
                for (auto& signal : presentation.signals)
                    signal.label = hardwareInputLabel (signal.slot, names,
                        accepted.graph ? accepted.graph->design().sceneSources : emptySources);
                if (! accepted.graph)
                    presentation.note = juce::String::fromUTF8 ("공간 처리 준비 전입니다. 입력 레벨은 확인할 수 있지만 장면 연결은 아직 활성화되지 않았습니다.");
                else if (! accepted.spatialEnabled)
                    presentation.note = juce::String::fromUTF8 ("공간 처리를 건너뛰고 있습니다. 이름은 저장된 장면 연결을 표시합니다.");
            }
        }
    }

    const auto now = juce::Time::getMillisecondCounter();
    const auto readPeak = [&engine] (int slot) { return engine.getRuntimeInputPeak (slot); };
    if (mode == ProcessorInputSourceMode::virtualAvr)
        presentation.updateReceiverLevels (now, [&engine] (auto epoch) { return engine.inputMetersMatch (epoch); }, readPeak);
    else
        presentation.updateLevels (now, readPeak);
    return presentation;
}

class LiveInputMonitorComponent final : public ui::InputMeterPanel, private juce::Timer
{
public:
    explicit LiveInputMonitorComponent (AudioEngine& source) : engine (source)
    {
        // Offscreen review has no peer, so isShowing() never starts a timer.
        refresh();
    }
    void setHardwareNames (std::vector<juce::String> names)
    {
        hardwareNames = std::move (names);
        if (isShowing()) refresh();
    }

    std::function<void (const juce::String&)> onInputPeak;

private:
    class Watcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit Watcher (LiveInputMonitorComponent& value) : ComponentMovementWatcher (&value), owner (value) {}
        void componentMovedOrResized (bool, bool) override {}
        void componentPeerChanged() override { owner.activity(); }
        void componentVisibilityChanged() override { owner.activity(); }
    private:
        LiveInputMonitorComponent& owner;
    };

    void activity()
    {
        if (! isShowing()) stopTimer();
        else if (! isTimerRunning()) { refresh(); startTimerHz (4); }
    }
    void timerCallback() override { if (isShowing()) refresh(); else stopTimer(); }

    void refresh()
    {
        auto input = readPlaybackInput (engine, nullptr, &hardwareNames);
        if (onInputPeak)
        {
            using juce::String;
            const auto value = ! input.fresh ? String::fromUTF8 ("—")
                             : input.peak <= -160.f ? String::fromUTF8 ("무음")
                             : String (input.peak, 1) + " dBFS";
            const auto caption = String::fromUTF8 (input.dynamicMask ? "고정 채널 피크  " : "입력 피크  ");
            onInputPeak (caption + value + String::fromUTF8 ("  ·  음량 조절 전"));
        }
        showInput (std::move (input));
    }

    AudioEngine& engine;
    std::vector<juce::String> hardwareNames;
    Watcher watcher { *this };
};
}
