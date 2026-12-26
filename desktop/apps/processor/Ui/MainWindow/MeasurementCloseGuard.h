// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include <functional>
#include <utility>
#include <vector>

namespace xtc::ui
{
// Uses the stop controls of a measurement page. Only the component that holds the
// lease can end its measurement, and unlike Esc this also works on a hidden page.
inline void pressStopControls (juce::Component& page)
{
    std::vector<juce::Component::SafePointer<juce::Button>> stops;
    const auto collect = [&stops] (const auto& self, juce::Component& parent) -> void
    {
        for (auto* child : parent.getChildren())
        {
            if (auto* button = dynamic_cast<juce::Button*> (child))
                for (const auto* caption : { "중지", "측정 중지", "재생 중지" })
                    if (button->getButtonText() == juce::String::fromUTF8 (caption)) stops.emplace_back (button);
            self (self, *child);
        }
    };
    collect (collect, page);
    for (const auto& button : stops)
        if (button != nullptr && button->onClick) button->onClick();
}

// Closing the window ends a running measurement, and the project does not count its
// unfinished recordings as changes. Ask once before the ordinary close steps run.
class MeasurementCloseGuard final : private juce::Timer
{
public:
    std::function<bool()> isMeasuring;
    std::function<void()> stopMeasuring;
    // Answers true to stop the measurement and close. Replaceable for tests.
    std::function<void (std::function<void (bool)>)> ask = [this] (std::function<void (bool)> answer)
    {
        prompt = juce::AlertWindow::showScopedAsync (
            juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::WarningIcon)
                .withTitle (juce::String::fromUTF8 ("측정이 진행 중입니다"))
                .withMessage (juce::String::fromUTF8 ("지금 종료하면 끝나지 않은 측정은 남지 않습니다. 측정을 멈추고 종료할까요?"))
                .withButton (juce::String::fromUTF8 ("측정 중단 후 종료"))
                .withButton (juce::String::fromUTF8 ("계속 측정"))
                .withAssociatedComponent (owner),
            // The last button and Esc return 0.
            [answer = std::move (answer)] (int choice) { answer (choice == 1); });
    };
    // Tells that the measurement did not end in time, so the window stays open.
    std::function<void()> reportStillMeasuring = [this]
    {
        prompt = juce::AlertWindow::showScopedAsync (
            juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::WarningIcon)
                .withTitle (juce::String::fromUTF8 ("종료하지 않았습니다"))
                .withMessage (juce::String::fromUTF8 ("측정이나 측정 파일 저장이 아직 끝나지 않았습니다. 측정 화면에서 끝난 것을 확인한 뒤 다시 종료하세요."))
                .withButton (juce::String::fromUTF8 ("확인"))
                .withAssociatedComponent (owner),
            nullptr);
    };
    double waitLimitMs = 15000;

    explicit MeasurementCloseGuard (juce::Component& window) : owner (&window) {}

    void request (std::function<void()> close)
    {
        if (asking || pendingClose) return;
        if (! isMeasuring || ! isMeasuring()) { close(); return; }
        asking = true;
        ask ([this, close = std::move (close)] (bool stop) mutable
        {
            asking = false;
            if (! stop) return;
            // The measurement may have finished while the question was open.
            if (isMeasuring() && stopMeasuring) stopMeasuring();
            if (! isMeasuring()) { close(); return; }
            // A worker may need a moment to notice the stop, and a project cannot
            // be saved before the measurement has released the session.
            pendingClose = std::move (close);
            deadline = juce::Time::getMillisecondCounterHiRes() + waitLimitMs;
            startTimer (50);
        });
    }

private:
    void timerCallback() override
    {
        const bool measuring = isMeasuring();
        if (measuring && juce::Time::getMillisecondCounterHiRes() < deadline) return;
        stopTimer();
        const auto close = std::exchange (pendingClose, {});
        if (measuring) reportStillMeasuring(); else close();
    }

    juce::Component* owner;
    juce::ScopedMessageBox prompt;
    std::function<void()> pendingClose;
    double deadline = 0;
    bool asking = false;
};
}
