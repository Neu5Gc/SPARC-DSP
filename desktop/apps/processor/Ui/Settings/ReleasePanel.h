// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include "Persistence/UxLabProfile.h"
#include "ReleaseCheck.h"
#include "UiTheme.h"
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace xtc
{
// Version, update check and release link for every operating system. The check runs
// only when asked, reads release metadata and never downloads or starts anything.
class ReleasePanel final : public juce::Component, private juce::Timer
{
public:
    using Query = std::function<juce::var()>;
    explicit ReleasePanel (Query queryToUse = releases::query) : query (std::move (queryToUse))
    {
        setComponentID ("preferences.release");
        version.setComponentID ("release.version");
        status.setComponentID ("release.status");
        check.setComponentID ("release.check");
        open.setComponentID ("release.open");
        version.setText ("SPARC DSP " + juce::String (SPARC_DSP_VERSION_STRING) + juce::String::fromUTF8 ("  ·  AGPLv3"),
                         juce::dontSendNotification);
        version.setFont (juce::FontOptions (18.0f, juce::Font::bold));
        status.setText (juce::String::fromUTF8 ("업데이트를 확인하지 않았습니다."), juce::dontSendNotification);
        status.setJustificationType (juce::Justification::topLeft);
        check.onClick = [this] { begin(); };
        open.onClick = [this] { if (! ux_lab::isReviewMode()) page().launchInDefaultBrowser(); };
        check.setEnabled (! ux_lab::isReviewMode());
        open.setEnabled (! ux_lab::isReviewMode());
        for (auto* component : { static_cast<juce::Component*> (&version), static_cast<juce::Component*> (&status),
                                 static_cast<juce::Component*> (&check), static_cast<juce::Component*> (&open) })
            addAndMakeVisible (component);
        for (auto* button : { &check, &open }) ui::styleSecondaryButton (*button);
        ui::applyThemeRecursively (*this);
    }
    ~ReleasePanel() override { stopTimer(); }

    static constexpr int height = 158;
    // The release that was found, otherwise the list of all releases.
    juce::URL page() const
    {
        const juce::String base ("https://github.com/Neu5Gc/SPARC-DSP/releases");
        return juce::URL (tag.isNotEmpty() ? base + "/tag/" + tag : base);
    }
    void paint (juce::Graphics& g) override { ui::paintCard (g, getLocalBounds()); }
    void resized() override
    {
        auto area = getLocalBounds().reduced (18);
        version.setBounds (area.removeFromTop (28));
        area.removeFromTop (6);
        auto buttons = area.removeFromTop (32);
        check.setBounds (buttons.removeFromLeft ((buttons.getWidth() - 8) / 2));
        buttons.removeFromLeft (8);
        open.setBounds (buttons);
        area.removeFromTop (8);
        status.setBounds (area);
    }

private:
    // The request can outlive the panel, so it owns nothing of it.
    struct Request { std::mutex lock; bool complete = false; juce::var result; };

    void begin()
    {
        if (request != nullptr || ux_lab::isReviewMode()) return;
        check.setEnabled (false);
        status.setText (juce::String::fromUTF8 ("GitHub에서 출시 정보를 확인하는 중…"), juce::dontSendNotification);
        request = std::make_shared<Request>();
        std::thread ([state = request, run = query]
        {
            auto report = run();
            const std::lock_guard<std::mutex> guard (state->lock);
            state->result = report;
            state->complete = true;
        }).detach();
        startTimerHz (5);
    }
    void timerCallback() override
    {
        juce::var report;
        if (request != nullptr)
        {
            const std::lock_guard<std::mutex> guard (request->lock);
            if (! request->complete) return;
            report = request->result;
        }
        stopTimer();
        request.reset();
        tag = report["tag"].toString();
        status.setText (report["status"].toString(), juce::dontSendNotification);
        status.setTooltip (status.getText());
        check.setEnabled (true);
    }

    Query query;
    juce::Label version, status;
    juce::TextButton check { juce::String::fromUTF8 ("업데이트 확인") };
    juce::TextButton open { juce::String::fromUTF8 ("변경 내용·다운로드") };
    juce::String tag;
    std::shared_ptr<Request> request;
};
}
