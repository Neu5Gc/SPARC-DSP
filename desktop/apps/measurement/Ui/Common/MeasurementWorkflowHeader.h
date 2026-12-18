#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include <array>
#include <cmath>

namespace xtc::measurement_ui
{
enum class WorkflowStep { setup, levelCheck, capture, analysis, review, save };
inline juce::String workflowStepName (WorkflowStep step)
{
    switch(step)
    {
        case WorkflowStep::setup:return juce::String::fromUTF8("준비");
        case WorkflowStep::levelCheck:return juce::String::fromUTF8("레벨 확인");
        case WorkflowStep::capture:return juce::String::fromUTF8("측정");
        case WorkflowStep::analysis:return juce::String::fromUTF8("분석");
        case WorkflowStep::review:return juce::String::fromUTF8("결과 검토");
        case WorkflowStep::save:return juce::String::fromUTF8("저장·전달");
    }
    return {};
}
inline int workflowStage (WorkflowStep step) noexcept
{return step==WorkflowStep::setup?1:step==WorkflowStep::levelCheck||step==WorkflowStep::capture||step==WorkflowStep::analysis?2:3;}
inline juce::String workflowSectionName (int stage)
{
    return stage==1?juce::String::fromUTF8("1. 대상·준비"):stage==2?juce::String::fromUTF8("2. 측정"):juce::String::fromUTF8("3. 결과 검토");
}
inline void styleWorkflowSection (juce::Label& label,int stage)
{
    label.setText(workflowSectionName(stage),juce::dontSendNotification);
    label.setFont(juce::FontOptions(22.f,juce::Font::bold));
    label.setMinimumHorizontalScale(1.f);label.setColour(juce::Label::textColourId,ui::textColour());
}
// Section links scroll within the current measurement page. Capture state alone
// determines which step is highlighted.
class MeasurementWorkflowHeader final : public juce::Component
{
public:
    MeasurementWorkflowHeader()
    {
        setComponentID("measurement.workflow");
        text.setComponentID("measurement.workflow.summary");
        text.setJustificationType(juce::Justification::centredLeft);
        text.setMinimumHorizontalScale(1.f);
        text.setFont(juce::FontOptions(16.f));
        text.setColour(juce::Label::textColourId, ui::textColour());
        addAndMakeVisible(text);
        for (size_t i = 0; i < stages.size(); ++i)
        {
            auto& button = stages[i];
            const auto title = workflowSectionName(static_cast<int>(i) + 1);
            button.setButtonText(title);
            button.setTitle(title + juce::String::fromUTF8(" 영역으로 이동"));
            button.setTooltip(button.getTitle());
            button.setComponentID("measurement.workflow.stage" + juce::String(static_cast<int>(i) + 1));
            button.onClick = [this, i] { revealSection(i); };
            ui::styleSecondaryButton(button);
            addAndMakeVisible(button);
        }
    }
    void setSummary(const juce::String& purpose, WorkflowStep step, const juce::String& context, const juce::String& nextAction)
    {
        selectedStep = step;
        actionText = workflowStepName(step) + juce::String::fromUTF8(" · ") + nextAction;
        const auto details = actionText + "\n" + context;
        fullSummary = purpose + "\n" + details;
        if (text.getText() != details)
            text.setText(details, juce::dontSendNotification);
        for (size_t i = 0; i < stages.size(); ++i)
        {
            const bool current = static_cast<int>(i) + 1 == activeStage();
            stages[i].setColour(juce::TextButton::buttonColourId, current ? ui::selectionColour() : ui::cardColour());
            stages[i].setDescription(current ? juce::String::fromUTF8("현재 진행 단계") : juce::String());
        }
    }
    int preferredHeight(int width) const
    {
        const auto lines = ui::calculateTextHeight(text.getText(), static_cast<float>(juce::jmax(60, width - 24)),
                                                    text.getFont(), ui::textColour());
        return 42 + juce::jmax(32, 12 + static_cast<int>(std::ceil(lines)));
    }
    juce::String summary() const { return fullSummary; }
    juce::String captureStateText() const { return actionText; }
    WorkflowStep currentStep() const noexcept { return selectedStep; }
    int activeStage() const noexcept { return workflowStage(selectedStep); }
    void resized() override
    {
        auto area = getLocalBounds().reduced(4, 2);
        auto row = area.removeFromTop(32);
        row = row.removeFromLeft(juce::jmin(row.getWidth(), 480));
        for (size_t i = 0; i < stages.size(); ++i)
        {
            const auto remaining = static_cast<int>(stages.size() - i);
            stages[i].setBounds(row.removeFromLeft((row.getWidth() - (remaining - 1) * 6) / remaining));
            row.removeFromLeft(6);
        }
        area.removeFromTop(4);
        text.setBounds(area);
    }
private:
    void revealSection(size_t index)
    {
        static constexpr std::array<const char*, 3> ids { "measurement.setup.title", "measurement.capture.title", "measurement.review.title" };
        auto* page = getParentComponent();
        auto* target = page != nullptr ? page->findChildWithID(ids[index]) : nullptr;
        if (target == nullptr || !target->isVisible())
            return;
        auto* viewport = target->findParentComponentOfClass<juce::Viewport>();
        if (viewport == nullptr || viewport->getViewedComponent() == nullptr)
            return;
        auto* content = viewport->getViewedComponent();
        const auto targetInContent = content->getLocalArea(target, target->getLocalBounds());
        viewport->setViewPosition(viewport->getViewPositionX(), juce::jmax(0, targetInContent.getY() - 8));
        if (target->isShowing() && target->isOnDesktop() == false && target->getPeer() != nullptr)
        {
            target->setWantsKeyboardFocus(true);
            target->grabKeyboardFocus();
        }
    }
    juce::Label text;
    std::array<juce::TextButton, 3> stages;
    WorkflowStep selectedStep = WorkflowStep::setup;
    juce::String actionText, fullSummary;
};
}
