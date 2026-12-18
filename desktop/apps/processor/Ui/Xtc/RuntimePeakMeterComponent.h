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
        readout = "Peak " + (fresh ? formatDb (state.peakDb) : juce::String ("-- (inactive)"))
            + " | Max " + formatDb (state.maximumDb) + " dBFS"
            + " | " + (state.clippedSamples != 0 ? "CLIP " : "Clip ") + juce::String ((juce::int64) state.clippedSamples)
            + " | " + (state.nonFiniteSamples != 0 ? "INVALID " : "Invalid ") + juce::String ((juce::int64) state.nonFiniteSamples)
            + " | Protected " + juce::String ((juce::int64) state.protectedSamples);
        status = clipped ? "Overload recorded" : "No clipping recorded";
        history = status;
        if (clipped)
            history += " | Last " + juce::String ((double) (std::uint32_t) (nowMs - state.lastClipMs) / 1000.0, 1) + " s ago";
        resetButton.setTooltip ("Clear the session maximum, clipping, protection and invalid-sample history. Audio continues unchanged. "
                               "Peak covers all main and auxiliary logical outputs after DSP, before protection. " + readout + " | " + history);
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
        resetButton.setTooltip ("Clear the session maximum, clipping, protection and invalid-sample history. Audio continues unchanged.");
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
    juce::TextButton resetButton { "Reset" };
    RuntimePeakSnapshot state;
    float shownDb = -90.0f;
    juce::String readout { "Peak -- (inactive) | Max -inf dBFS | Clip 0 | Invalid 0 | Protected 0" },
                 status { "No clipping recorded" }, history;
    juce::Colour colour = ui::accentColour();
    VisibilityWatcher visibilityWatcher { *this };
};
}
