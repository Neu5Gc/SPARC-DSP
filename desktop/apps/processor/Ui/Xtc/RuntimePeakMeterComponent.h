#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "UiTheme.h"

namespace xtc
{
class RuntimePeakMeterComponent final : public juce::Component, private juce::Timer
{
public:
    explicit RuntimePeakMeterComponent (AudioEngine& engineToUse) : engine (engineToUse)
    {
        setComponentID ("runtime-output-peak");
        addAndMakeVisible (resetButton);
        resetButton.setComponentID ("runtime-output-peak-reset");
        resetButton.onClick = [this] { engine.resetRuntimeOutputPeak(); if(onReset)onReset(); refresh(); };
        setTooltipText();
    }
    void resized() override { resetButton.setBounds (juce::jmax (0, getWidth() - 96), 0, 96, 32); }
    void updateReadout (RuntimePeakSnapshot value, std::uint32_t nowMs)
    {
        state = value;
        const auto ageMs = static_cast<std::int32_t> (nowMs - state.updatedMs);
        const auto fresh = state.hasData && ageMs >= -20 && ageMs < 500;
        shownDb = fresh ? state.peakDb : -90.0f;
        const auto formatDb = [] (float db) { return db <= -150.0f ? juce::String ("-inf") : juce::String (db, 1); };
        const auto clipped = clipLatched();
        readout = juce::String::fromUTF8("피크 ") + (fresh ? formatDb (state.peakDb) : juce::String::fromUTF8("— (신호 없음)"))
            + juce::String::fromUTF8(" · 최대 ") + formatDb (state.maximumDb) + " dBFS"
            + juce::String::fromUTF8(" · 클리핑 ") + juce::String ((juce::int64) state.clippedSamples)
            + juce::String::fromUTF8(" · 잘못된 값 ") + juce::String ((juce::int64) state.nonFiniteSamples)
            + juce::String::fromUTF8(" · 출력 보호 ") + juce::String ((juce::int64) state.protectedSamples);
        status = juce::String::fromUTF8 (clipped ? "과부하 기록 있음" : "클리핑 없음");
        history = status;
        if (clipped)
            history += juce::String::fromUTF8(" · ") + juce::String ((double) (std::uint32_t) (nowMs - state.lastClipMs) / 1000.0, 1) + juce::String::fromUTF8("초 전");
        resetButton.setTooltip (juce::String::fromUTF8 ("최대값과 클리핑·출력 보호·잘못된 값 기록을 지웁니다. 소리는 바뀌지 않습니다.\n"
                               "피크는 처리 후, 출력 보호 전의 모든 주·보조 출력에서 잽니다.\n") + readout + juce::String::fromUTF8 (" · ") + history);
        colour = clipped ? juce::Colour (0xffa83c35)
                         : state.protectedSamples != 0 ? juce::Colour (0xffad741e) : ui::accentColour();
        repaint();
        if(onReadout)onReadout(value,nowMs);
    }
    void paint (juce::Graphics& g) override
    {
        auto area = getLocalBounds();
        auto line = area.removeFromTop (32); line.removeFromRight (104);
        g.setFont (juce::FontOptions (16.0f));
        ui::drawText (g, readout, line, juce::Justification::centredLeft);
        area.removeFromTop (6);
        const auto meter = area.removeFromTop (12).toFloat();
        const auto xFor = [&] (float db)
        { return juce::jmap (juce::jlimit (-90.0f, 12.0f, db), -90.0f, 12.0f, meter.getX(), meter.getRight()); };
        g.setColour (ui::textColour().withAlpha (0.12f));
        g.fillRoundedRectangle (meter, 4.0f);
        g.setColour (clipLatched() ? juce::Colour (0xffa83c35)
                     : shownDb >= -6.0f ? juce::Colour (0xffad741e) : ui::accentColour());
        g.fillRoundedRectangle (meter.withRight (xFor (shownDb)), 4.0f);
        g.setColour (ui::textColour());
        g.drawVerticalLine ((int) xFor (state.maximumDb), meter.getY(), meter.getBottom());
        g.drawVerticalLine ((int) xFor (0.0f), meter.getY(), meter.getBottom());
    }
    void activatePage() { updateActivity(); }
    bool isMeterTimerRunning() const noexcept { return isTimerRunning(); }
    std::function<void()> onReset;
    std::function<void(RuntimePeakSnapshot,std::uint32_t)> onReadout;
private:
    friend struct RuntimePeakMeterTestAccess;
    // A Process page has several ancestors. Component::visibilityChanged alone
    // does not report an intermediate tab hiding/showing this child.
    class VisibilityWatcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit VisibilityWatcher (RuntimePeakMeterComponent& ownerToUse)
            : juce::ComponentMovementWatcher (&ownerToUse), owner (ownerToUse) {}
        void componentMovedOrResized (bool, bool) override {}
        void componentPeerChanged() override { owner.updateActivity(); }
        void componentVisibilityChanged() override { owner.updateActivity(); }
    private:
        RuntimePeakMeterComponent& owner;
    };
    bool clipLatched() const noexcept { return state.clippedSamples != 0 || state.nonFiniteSamples != 0; }
    void setTooltipText()
    {
        resetButton.setTooltip (juce::String::fromUTF8("최대값과 클리핑·출력 보호·잘못된 값 기록을 지웁니다. 소리는 바뀌지 않습니다."));
    }
    void updateActivity()
    {
        if (isShowing())
        {
            if (! isTimerRunning()) { refresh(); startTimerHz (30); }
        }
        else stopTimer();
    }
    void refresh()
    {
        // Sequence these reads: argument evaluation can otherwise sample time
        // first and falsely classify a newer callback timestamp as extremely old.
        const auto latest = engine.getRuntimeOutputPeak();
        updateReadout (latest, juce::Time::getMillisecondCounter());
    }
    void timerCallback() override { if (isShowing()) refresh(); else stopTimer(); }
    AudioEngine& engine;
    juce::TextButton resetButton { juce::String::fromUTF8("기록 지우기") };
    RuntimePeakSnapshot state;
    float shownDb = -90.0f;
    juce::String readout { juce::String::fromUTF8("피크 — (신호 없음) · 최대 -inf dBFS · 클리핑 0 · 잘못된 값 0 · 출력 보호 0") },
                 status { juce::String::fromUTF8("클리핑 없음") }, history;
    juce::Colour colour = ui::accentColour();
    VisibilityWatcher visibilityWatcher { *this };
};
}
