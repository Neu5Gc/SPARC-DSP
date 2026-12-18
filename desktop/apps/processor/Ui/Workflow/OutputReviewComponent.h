#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace xtc
{
struct OutputReviewPresentation
{
    // Selected routes, reported status and stored settings are different facts.
    // The full installation report remains opaque; never infer readiness from it.
    juce::String overview,storedCorrection,details;
};
// Read-only status. Actual output assignment Apply owns validation and release.
class OutputReviewComponent final : public juce::Component, private juce::AsyncUpdater
{
public:
    OutputReviewComponent()
    {
        setComponentID("playback.outputReview");
        heading.setText(juce::String::fromUTF8("현재 출력 상태"),juce::dontSendNotification);
        heading.setFont(juce::FontOptions(20.f,juce::Font::bold));
        for(auto* text:{&summary,&stored,&fullDetails})
        {text->setMultiLine(true);text->setReadOnly(true);text->setScrollbarsShown(text==&fullDetails);text->setFont(juce::FontOptions(ui::bodyFontSize));}
        summary.setComponentID("playback.review.summary");stored.setComponentID("playback.review.stored");
        fullDetails.setComponentID("playback.review.fullDetails");
        details.setComponentID("playback.review.details");details.setButtonText(juce::String::fromUTF8("장치 채널·처리 상태 보기"));
        details.setTooltip(juce::String::fromUTF8("하드웨어 채널 이름과 보고된 처리 상태를 모두 확인하세요. 저장된 설정만으로 실제 적용을 확인할 수는 없습니다."));
        details.onClick=[this]
        {
            detailsExpanded=!detailsExpanded;fullDetails.setVisible(detailsExpanded);
            details.setButtonText(detailsExpanded?juce::String::fromUTF8("장치 채널·처리 상태 접기"):juce::String::fromUTF8("장치 채널·처리 상태 보기"));
            resized();triggerAsyncUpdate();
        };
        ui::styleSecondaryButton(details);
        for(auto* child:std::initializer_list<juce::Component*>{&heading,&summary,&stored,&details})addAndMakeVisible(*child);
        addChildComponent(fullDetails);ui::applyThemeRecursively(*this);
    }
    ~OutputReviewComponent() override{cancelPendingUpdate();}
    void setSnapshot(juce::String identity,juce::String text,bool editable)
    {
        setSnapshot(std::move(identity),OutputReviewPresentation{
            juce::String::fromUTF8("출력 상태: 여기에 제공되지 않았습니다.\n처리 적용: 여기서는 확인되지 않았습니다. 전체 상세를 확인하세요."),
            juce::String::fromUTF8("저장된 보정: 여기에 제공되지 않았습니다. 보정 없이 사용하도록 선택할 수 있습니다."),std::move(text)},editable);
    }
    void setSnapshot(juce::String identity,OutputReviewPresentation text,bool editable)
    {
        const int oldHeight=getPreferredHeight();
        juce::ignoreUnused(identity,editable);
        if(summary.getText()!=text.overview)summary.setText(text.overview,false);
        if(stored.getText()!=text.storedCorrection)stored.setText(text.storedCorrection,false);
        if(fullDetails.getText()!=text.details)fullDetails.setText(text.details,false);
        if(oldHeight!=getPreferredHeight())triggerAsyncUpdate();
    }
    void setInlinePresentation(bool value){inlinePresentation=value;resized();}
    void setMatrixControls(juce::Component* enabled,juce::Component* remove,juce::Component* status)
    {matrixControls={enabled,remove,status};resized();}
    int getPreferredHeight(int width=0) const
    {const int inner=std::max(1,(width>0?width:getWidth()>0?getWidth():600)-20);return 20+30+textHeight(summary,inner)+8+textHeight(stored,inner)+(hasMatrixControls()?78:0)+8+36+(detailsExpanded?188:0);}
    void resized() override
    {
        auto a=getLocalBounds().reduced(10);heading.setBounds(a.removeFromTop(30));summary.setBounds(a.removeFromTop(textHeight(summary,a.getWidth())));
        a.removeFromTop(8);stored.setBounds(a.removeFromTop(textHeight(stored,a.getWidth())));
        if(hasMatrixControls())
        {a.removeFromTop(8);auto row=a.removeFromTop(36);matrixControls[1]->setBounds(row.removeFromRight(160));matrixControls[0]->setBounds(row);matrixControls[2]->setBounds(a.removeFromTop(34));}
        a.removeFromTop(8);details.setBounds(a.removeFromTop(36).withWidth(std::min(320,a.getWidth())));
        if(detailsExpanded){a.removeFromTop(8);fullDetails.setBounds(a.removeFromTop(180));}else fullDetails.setBounds({});
    }
    // Compatibility callbacks have no controls and are never invoked here.
    std::function<void()> onConfirm,onClose,onPreferredHeightChanged;
private:
    void handleAsyncUpdate() override{if(onPreferredHeightChanged)onPreferredHeightChanged();}
    static int textHeight(const juce::TextEditor& text,int width)
    {return std::max(30,(int)std::ceil(ui::calculateTextHeight(text.getText(),(float)std::max(1,width-16),text.getFont(),ui::textColour()))+12);}
    bool detailsExpanded=false,inlinePresentation=false;
    bool hasMatrixControls() const {return inlinePresentation&&matrixControls[0]&&matrixControls[1]&&matrixControls[2]&&matrixControls[0]->isVisible();}
    std::array<juce::Component::SafePointer<juce::Component>,3> matrixControls;
    juce::Label heading;juce::TextEditor summary,stored,fullDetails;juce::TextButton details;
};
}
