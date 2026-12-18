#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include <algorithm>
#include <cmath>
#include <functional>

namespace xtc::measurement_ui
{
// UI-only identity. Never serialised or used to qualify raw/verification data.
struct MeasurementHandoffIdentity
{
    const measurements::RoomCorrectionWorkspace* workspace=nullptr;
    std::uint64_t replacementGeneration=0,measurementRevision=0;
    juce::String position,input;
    bool operator==(const MeasurementHandoffIdentity&) const noexcept=default;
};
inline MeasurementHandoffIdentity rcHandoffIdentity(const measurements::RoomCorrectionWorkspace& workspace)
{
    return {&workspace,workspace.replacementGeneration(),workspace.measurementRevision(),
        workspace.measurementPositionId(),workspace.measurementInputIdentity()};
}
enum class MeasurementAppliedHistory { none, unknown, differentSource, matchingSource };
struct MeasurementResultHandoffState
{
    MeasurementHandoffIdentity identity;
    int measuredPaths=0,currentPreviews=0,stalePreviews=0,failedPreviews=0;
    MeasurementAppliedHistory appliedHistory=MeasurementAppliedHistory::none;
    juce::String appliedRecord;
    bool destinationAvailable=false,operationBlocked=false;
    bool canReviewDesign() const noexcept
    {return destinationAvailable&&!operationBlocked&&measuredPaths>0;}
};

inline bool rcHandoffPath(const measurements::MeasurementPath& path) noexcept
{
    return path.key.target.domain==measurements::MeasurementTargetDomain::hardwareOutput
        &&!path.impulseSamples.empty();
}

// Message-thread metadata only: no owning Snapshot, impulse/FIR scan or DSP.
// A preview is a candidate; an apply acknowledgement is historical evidence,
// including restored Projects. Neither proves current Engine installation.
inline MeasurementResultHandoffState observeRcHandoff(const measurements::RoomCorrectionWorkspace& workspace,
    bool destinationAvailable,bool operationBlocked)
{
    MeasurementResultHandoffState result;result.identity=rcHandoffIdentity(workspace);
    result.destinationAvailable=destinationAvailable;result.operationBlocked=operationBlocked;
    const auto& paths=workspace.measurementResults();
    for(const auto& path:paths.pathsInDisplayOrder())if(rcHandoffPath(path))++result.measuredPaths;
    for(const auto& entry:workspace.designEntriesForUi())
    {
        const auto* path=paths.findPath(entry.key);
        if(!path||!rcHandoffPath(*path)||!entry.included||!entry.preview)continue;
        if(path->analysisRevision==0||entry.preview->sourceRevision!=path->analysisRevision)
            ++result.stalePreviews;
        else if(entry.preview->design.valid)++result.currentPreviews;
        else ++result.failedPreviews;
    }
    const auto& applied=workspace.appliedSnapshot();
    if(!applied)return result;
    result.appliedRecord=workspace.appliedRevision();
    if(result.appliedRecord.isEmpty()||result.identity.position.isEmpty()||result.identity.input.isEmpty()
        ||applied->measurementPositionId.isEmpty()||applied->measurementInputIdentity.isEmpty()||result.measuredPaths==0)
    {result.appliedHistory=MeasurementAppliedHistory::unknown;return result;}
    if(applied->measurementPositionId!=result.identity.position||applied->measurementInputIdentity!=result.identity.input)
    {result.appliedHistory=MeasurementAppliedHistory::differentSource;return result;}
    bool known=true,matches=true;
    for(const auto& path:paths.pathsInDisplayOrder())if(rcHandoffPath(path))
    {
        const auto* previous=applied->measurements.findPath(path.key);
        if(!previous){matches=false;continue;}
        if(path.analysisRevision==0||previous->analysisRevision==0){known=false;continue;}
        if(path.measurementPositionId.isEmpty()||previous->measurementPositionId.isEmpty()
            ||path.capturedTopologyIdentifier.isEmpty()||previous->capturedTopologyIdentifier.isEmpty())
        {known=false;continue;}
        if(path.analysisRevision!=previous->analysisRevision
            ||path.measurementPositionId!=previous->measurementPositionId
            ||path.capturedTopologyIdentifier!=previous->capturedTopologyIdentifier
            ||path.captureCondition!=previous->captureCondition||path.headphoneIdentifier!=previous->headphoneIdentifier
            ||path.playbackOutputChannel!=previous->playbackOutputChannel||path.routingOutputIndex!=previous->routingOutputIndex
            ||path.physicalMicChannel!=previous->physicalMicChannel||path.outputRole!=previous->outputRole
            ||path.capturedOutputChannelCount!=previous->capturedOutputChannelCount
            ||path.capturedOutputRoles!=previous->capturedOutputRoles||path.sampleRate!=previous->sampleRate
            ||path.verificationAppliedRevision!=previous->verificationAppliedRevision)matches=false;
    }
    result.appliedHistory=!known?MeasurementAppliedHistory::unknown:
        matches?MeasurementAppliedHistory::matchingSource:MeasurementAppliedHistory::differentSource;
    return result;
}

inline bool rcHandoffRequestCurrent(const measurements::RoomCorrectionWorkspace& workspace,
    const MeasurementHandoffIdentity& expected,bool destinationAvailable,bool operationBlocked)
{
    if(!destinationAvailable||operationBlocked||rcHandoffIdentity(workspace)!=expected)return false;
    const auto& paths=workspace.measurementResults().pathsInDisplayOrder();
    return std::any_of(paths.begin(),paths.end(),rcHandoffPath);
}

inline juce::String rcHandoffSummary(const MeasurementResultHandoffState& s)
{
    juce::String text=s.measuredPaths>0?juce::String::fromUTF8("측정: ")+juce::String(s.measuredPaths)+juce::String::fromUTF8("개 출력 경로가 저장되어 있습니다."):
        juce::String::fromUTF8("측정: 저장된 출력 응답이 없습니다.");
    // Current MeasurementPath has no portable quality-approval stamp. Successful
    // capture/export and a valid design must not fabricate one for old Projects.
    text+=juce::String::fromUTF8("\n품질: 여기서는 확인되지 않았습니다. 설계 전에 응답 품질, 타이밍, 측정 목적을 검토하세요.");
    text+=juce::String::fromUTF8("\n설계: ")+juce::String(s.currentPreviews)+juce::String::fromUTF8("개 미리보기가 현재 측정 소스와 일치합니다");
    if(s.stalePreviews>0)text+="; "+juce::String(s.stalePreviews)+juce::String::fromUTF8("개는 이전 소스의 미리보기");
    if(s.failedPreviews>0)text+="; "+juce::String(s.failedPreviews)+juce::String::fromUTF8("개는 실패한 미리보기");
    text+=juce::String::fromUTF8(". 미리보기는 적용된 필터가 아닙니다.");
    switch(s.appliedHistory)
    {
        case MeasurementAppliedHistory::none:text+=juce::String::fromUTF8("\n적용 이력: 확인 가능한 완료 기록이 없습니다.");break;
        case MeasurementAppliedHistory::unknown:text+=juce::String::fromUTF8("\n적용 이력: 기록이 있으나 측정 소스를 확인할 수 없습니다.");break;
        case MeasurementAppliedHistory::differentSource:text+=juce::String::fromUTF8("\n적용 이력: 마지막 기록이 현재 측정 소스 전체와 일치하지 않습니다.");break;
        case MeasurementAppliedHistory::matchingSource:text+=juce::String::fromUTF8("\n적용 이력: 마지막 기록은 이 측정 소스를 참조합니다.");break;
    }
    text+=juce::String::fromUTF8(" 현재 출력에 설치되었는지는 재생 화면에서 별도로 확인합니다.");
    return text;
}

// Result-to-consumer action, deliberately separate from capture-stage headers.
// The owning producer supplies fresh read-only observations and the existing
// destination callback; this component never saves, generates or applies data.
class MeasurementResultHandoff final:public juce::Component
{
public:
    MeasurementResultHandoff()
    {
        setComponentID("measurement.resultHandoff");summary.setComponentID("measurement.resultHandoff.summary");
        summary.setFont(juce::FontOptions(16.f));summary.setMinimumHorizontalScale(1.f);
        summary.setJustificationType(juce::Justification::topLeft);summary.setColour(juce::Label::textColourId,ui::textColour());
        review.setComponentID("measurement.resultHandoff.review");review.setButtonText(juce::String::fromUTF8("보정 설계 검토..."));
        review.setTooltip(juce::String::fromUTF8("현재 공유 측정으로 보정 설계 화면을 엽니다. 필터를 생성·승인·적용하지 않습니다."));
        ui::styleSecondaryButton(review);addAndMakeVisible(summary);addAndMakeVisible(review);review.setEnabled(false);
        review.onClick=[this]
        {
            if(ui::usesCanonicalNavigation(*this)||!isEnabled()||!read||!onReviewDesign)return;
            const auto now=read();
            if(now.identity!=shown.identity)
            {setState(now,juce::String::fromUTF8("측정이 변경되었습니다. 현재 경로를 검토한 뒤 계속하세요."));return;}
            if(!now.canReviewDesign()){setState(now);return;}
            const auto callback=onReviewDesign;callback(now.identity);
        };
    }
    std::function<MeasurementResultHandoffState()> read;
    std::function<void(const MeasurementHandoffIdentity&)> onReviewDesign;
    std::function<void()> onPreferredHeightChanged;
    void setState(MeasurementResultHandoffState state,const juce::String& notice={})
    {
        const int previousHeight=preferredHeight(getWidth());
        shown=std::move(state);lastNotice=notice;auto text=rcHandoffSummary(shown);
        if(notice.isNotEmpty())text+="\n"+notice;
        else if(shown.operationBlocked)text+=juce::String::fromUTF8("\n진행 중인 프로젝트 또는 측정 작업을 마친 뒤 계속하세요.");
        else if(!shown.destinationAvailable)text+=juce::String::fromUTF8("\n보정 설계를 계속하려면 SPARC DSP에서 이 측정을 여세요.");
        if(ui::usesCanonicalNavigation(*this))text+=juce::String::fromUTF8("\n보정 설계는 측정 영역의 '출력 보정 설계'에서 계속하세요.");
        summary.setText(text,juce::dontSendNotification);
        review.setVisible(!ui::usesCanonicalNavigation(*this));
        review.setEnabled(shown.canReviewDesign()&&bool(read)&&bool(onReviewDesign));
        if(previousHeight!=preferredHeight(getWidth())&&onPreferredHeightChanged)
        {const auto changed=onPreferredHeightChanged;changed();}
    }
    int preferredHeight(int width) const
    {
        const auto border=summary.getBorderSize();
        return 16+border.getTopAndBottom()+(int)std::ceil(ui::calculateTextHeight(summary.getText(),
            (float)juce::jmax(100,width-16-border.getLeftAndRight()),summary.getFont(),ui::textColour()))+(ui::usesCanonicalNavigation(*this)?0:12+36);
    }
    void resized() override
    {
        auto a=getLocalBounds().reduced(8);review.setVisible(!ui::usesCanonicalNavigation(*this));if(review.isVisible()){review.setBounds(a.removeFromBottom(36));a.removeFromBottom(12);}else review.setBounds({});summary.setBounds(a);
    }
    void parentHierarchyChanged() override {setState(shown,lastNotice);resized();}
    void paint(juce::Graphics& g) override{g.fillAll(ui::cardColour());}
private:
    MeasurementResultHandoffState shown;juce::String lastNotice;juce::Label summary;juce::TextButton review;
};
}
