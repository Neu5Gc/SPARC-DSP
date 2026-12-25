#include "IrExportComponent.h"
#include "UiTheme.h"
#include "Persistence/UxLabProfile.h"
#include <algorithm>
#include <cmath>

namespace xtc
{
namespace
{
juce::String koreanExportTitle(spatial::IrExportStage stage)
{
    using S=spatial::IrExportStage;
    switch(stage){case S::installedHeadphone:return juce::String::fromUTF8("설치 헤드폰 필터 · 중립 자세 000");case S::renderedBrir:return juce::String::fromUTF8("렌더링된 BRIR · 중립 자세 000");case S::rawAttachments:return juce::String::fromUTF8("연결된 BRIR / ORIR 측정 원본");case S::timePrepared:return juce::String::fromUTF8("BRIR / ORIR 공통 앞부분 단계");case S::sourceMimo:return juce::String::fromUTF8("전처리 원본 → MIMO 처리 BRIR + ORIR");case S::preparedSource:return juce::String::fromUTF8("보관된 MIMO 처리 후 BRIR / ORIR");case S::preparedBrir:return juce::String::fromUTF8("준비 BRIR 검토 세트 + 헤드폰 EQ IR");case S::roomMeasurements:return juce::String::fromUTF8("실제 방 보정용 측정 응답");case S::appliedRoomFilters:return juce::String::fromUTF8("마지막으로 적용한 실제 방 보정 FIR");}return {};
}
juce::String koreanExportDescription(spatial::IrExportStage stage)
{
    using S=spatial::IrExportStage;
    switch(stage){case S::installedHeadphone:return juce::String::fromUTF8("실제 승인된 BRIR·가상 반사·XTC·헤드폰 EQ 계수를 포함합니다. 하드웨어 보정과 엔진 공통 게인은 제외합니다.");case S::renderedBrir:return juce::String::fromUTF8("승인된 방향별 필터와 가상 초기 반사·잔향을 포함합니다. 헤드폰 EQ 전 단계이며 실시간 머리 자세를 읽지 않습니다.");case S::rawAttachments:return juce::String::fromUTF8("연결한 파일의 귀·마이크 채널을 선택하여 원래 시간 원점과 레벨을 유지합니다. 저장된 BRIR 해시가 있으면 검증합니다.");case S::timePrepared:return juce::String::fromUTF8("승인된 재생 길이와 BRIR 공통 앞부분 제거를 반영합니다. 소스 MIMO가 켜져 있으면 ORIR도 같은 앞부분을 제거합니다. 정렬·저음 대체·소스 감쇠·MIMO 전 단계입니다.");case S::sourceMimo:return juce::String::fromUTF8("공통 앞부분·정렬·저음 대체·소스 감쇠를 반영한 전처리 원본에 승인된 소스 MIMO를 합성합니다. 양쪽 귀와 ORIR의 실제 처리 결과이며 HRIR·방 응답·음장 재구성 전 단계입니다.");case S::preparedSource:return juce::String::fromUTF8("전처리 원본에 선택한 소스 MIMO를 적용한 실제 불변 캐시입니다. 모든 HRIR·직접음·방 응답의 기준이며 음장 재구성과 헤드폰 EQ 전 단계입니다.");case S::preparedBrir:return juce::String::fromUTF8("보관된 준비 결과·타이밍 보고서·별도 헤드폰 EQ입니다. 최종 합성 방향 필드와 구별하세요.");case S::roomMeasurements:return juce::String::fromUTF8("경로·수신 위치별 원시 측정 IR입니다. 측정 자료가 있다는 사실은 보정 적용을 의미하지 않습니다.");case S::appliedRoomFilters:return juce::String::fromUTF8("마지막 적용 기록의 실제 방 보정 FIR입니다. 비선형 보호·압축 처리는 IR에 포함할 수 없습니다.");}return {};
}
juce::String koreanExportMessage(const juce::String& value)
{
    if(value=="Apply a measured BRIR Renderer first. Draft controls are never exported as installed filters.")return juce::String::fromUTF8("측정 BRIR을 렌더러에 먼저 적용하세요. 편집 중인 설정은 적용된 필터로 내보내지 않습니다.");
    if(value=="Apply source ORIR MIMO to the Renderer first.")return juce::String::fromUTF8("원본 ORIR MIMO 보정을 렌더러에 먼저 적용하세요.");
    if(value=="The accepted graph has no source cache (for example, a restored archive). Reapply the Renderer to retain this stage.")return juce::String::fromUTF8("적용된 결과에 원본 캐시가 없습니다. 복원한 필터 묶음에는 캐시가 없을 수 있습니다. 렌더러를 다시 적용하면 이 단계를 보관할 수 있습니다.");
    if(value=="The accepted graph has no review snapshot. Reapply the Renderer to retain this stage.")return juce::String::fromUTF8("적용된 결과에 검토용 자료가 없습니다. 렌더러를 다시 적용하면 이 단계를 보관할 수 있습니다.");
    if(value=="No Room Correction measurements are loaded.")return juce::String::fromUTF8("불러온 실내 보정 측정 자료가 없습니다.");
    if(value=="No applied Room Correction record is available.")return juce::String::fromUTF8("적용된 실내 보정 기록이 없습니다.");
    if(value=="IR export cancelled. The partial folder remains INCOMPLETE.")return juce::String::fromUTF8("내보내기를 취소했습니다.");
    if(value=="Choose a new export folder. Existing files are never overwritten.")return juce::String::fromUTF8("새 내보내기 폴더를 선택하세요. 기존 파일은 덮어쓰지 않습니다.");
    if(value=="Choose a new export folder; existing files are never overwritten.")return juce::String::fromUTF8("새 내보내기 폴더를 선택하세요. 기존 파일은 덮어쓰지 않습니다.");
    if(value=="Cannot create export folder.")return juce::String::fromUTF8("내보내기 폴더를 만들 수 없습니다. 저장 위치와 쓰기 권한을 확인하세요.");
    if(value=="Cannot write export manifest.")return juce::String::fromUTF8("내보내기 설명 파일을 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Could not write export manifest.")return juce::String::fromUTF8("내보내기 설명 파일을 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="This snapshot contains no exportable IR coefficients for the selected stage.")return juce::String::fromUTF8("선택한 단계의 적용 결과에 내보낼 응답 계수가 없습니다.");
    if(value=="No responses are available in this stage.")return juce::String::fromUTF8("이 단계에 내보낼 응답이 없습니다.");
    if(value=="No attached measured BRIR directions.")return juce::String::fromUTF8("연결된 측정 BRIR 방향이 없습니다.");
    if(value=="Cannot write BRIR WAV.")return juce::String::fromUTF8("BRIR WAV를 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Cannot write ORIR WAV.")return juce::String::fromUTF8("ORIR WAV를 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Cannot write room measurement.")return juce::String::fromUTF8("실내 측정 응답을 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Cannot write applied room FIR.")return juce::String::fromUTF8("적용된 실내 보정 FIR을 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Installed headphone export cancelled.")return juce::String::fromUTF8("내보내기를 취소했습니다.");
    if(value=="BRIR export cancelled.")return juce::String::fromUTF8("내보내기를 취소했습니다.");
    if(value=="ETC export cancelled.")return juce::String::fromUTF8("내보내기를 취소했습니다.");
    if(value=="Post-EQ impulse export cancelled.")return juce::String::fromUTF8("내보내기를 취소했습니다.");
    if(value=="BRIR export cancelled; directory remains INCOMPLETE.")return juce::String::fromUTF8("내보내기를 취소했습니다.");
    if(value=="No installed Headphone BRIR filters to export.")return juce::String::fromUTF8("적용된 헤드폰 BRIR 필터가 없습니다. 공간 구성에서 적용한 뒤 다시 내보내세요.");
    if(value=="No installed direction filters found.")return juce::String::fromUTF8("적용된 방향별 필터가 없습니다. 공간 구성에서 적용한 뒤 다시 내보내세요.");
    if(value=="No installed transfer for this direction.")return juce::String::fromUTF8("일부 방향에 적용된 필터가 없습니다. 렌더러를 다시 적용하세요.");
    if(value=="Invalid installed Scene basis index.")return juce::String::fromUTF8("적용된 결과의 방향 정보가 맞지 않습니다. 렌더러를 다시 적용하세요.");
    if(value=="Disable tracking and apply a static Renderer before export. Neutral filters are never substituted for the live pose.")return juce::String::fromUTF8("머리 추적을 끄고 고정 렌더러를 적용한 뒤 내보내세요.");
    if(value=="Installed FIR support exceeds export capacity.")return juce::String::fromUTF8("적용된 필터가 너무 길어 내보낼 수 없습니다.");
    if(value=="Headphone EQ render became nonfinite.")return juce::String::fromUTF8("헤드폰 EQ 계산 결과가 올바르지 않습니다. EQ 설정을 확인하세요.");
    if(value=="Headphone IIR tail did not settle within 10 seconds; export rejected instead of silently truncating.")return juce::String::fromUTF8("헤드폰 EQ의 울림이 10초 안에 끝나지 않아 내보내지 않았습니다. Q가 매우 높은 EQ를 낮추세요.");
    if(value=="Cannot create export marker.")return juce::String::fromUTF8("내보내기 폴더에 쓸 수 없습니다. 저장 위치와 쓰기 권한을 확인하세요.");
    if(value=="Cannot create incomplete marker.")return juce::String::fromUTF8("내보내기 폴더에 쓸 수 없습니다. 저장 위치와 쓰기 권한을 확인하세요.");
    if(value=="Cannot create export status marker.")return juce::String::fromUTF8("내보내기 폴더에 쓸 수 없습니다. 저장 위치와 쓰기 권한을 확인하세요.");
    if(value=="Cannot create export directory.")return juce::String::fromUTF8("내보내기 폴더를 만들 수 없습니다. 저장 위치와 쓰기 권한을 확인하세요.");
    if(value=="Select a new directory; existing exports are never overwritten.")return juce::String::fromUTF8("새 내보내기 폴더를 선택하세요. 기존 파일은 덮어쓰지 않습니다.");
    if(value=="Could not write installed stereo WAV.")return juce::String::fromUTF8("필터 WAV를 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Could not write channel map.")return juce::String::fromUTF8("채널 표를 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Cannot write export metadata.")return juce::String::fromUTF8("내보내기 설명 파일을 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Could not complete export marker.")return juce::String::fromUTF8("완료 표시를 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Cannot write completion marker.")return juce::String::fromUTF8("완료 표시를 저장할 수 없습니다. 저장 위치와 남은 공간을 확인하세요.");
    if(value=="Cannot remove incomplete marker.")return juce::String::fromUTF8("미완료 표시를 지울 수 없습니다. 저장 위치의 쓰기 권한을 확인하세요.");
    if(value=="Attached response export exceeds 128 MiB worker budget.")return juce::String::fromUTF8("연결된 응답이 128 MiB를 넘어 한 번에 내보낼 수 없습니다.");
    if(value=="Export exceeds the standard RIFF WAV size limit.")return juce::String::fromUTF8("결과가 WAV 파일 크기 한도를 넘어 내보낼 수 없습니다.");
    if(value=="Invalid IR sample rate.")return juce::String::fromUTF8("응답의 샘플레이트가 올바르지 않습니다. 원본 파일을 확인하세요.");
    if(value=="Empty or oversized impulse response.")return juce::String::fromUTF8("응답이 비어 있거나 너무 깁니다. 원본 파일을 확인하세요.");
    if(value=="Nonfinite impulse response.")return juce::String::fromUTF8("응답에 올바르지 않은 값이 있습니다. 원본 파일을 확인하세요.");
    return value;
}
}

IrExportComponent::IrExportComponent(AudioEngine& source,std::shared_ptr<measurements::RoomCorrectionWorkspace> room)
    :engine(source),workspace(std::move(room))
{
    setComponentID("export.page");
    for(auto* label:{&help,&stageHeading,&description,&availability,&scope,&status,&folder})
    {
        addAndMakeVisible(*label);label->setColour(juce::Label::textColourId,ui::textColour());
        label->setFont(juce::FontOptions(17.0f));label->setJustificationType(juce::Justification::topLeft);label->setMinimumHorizontalScale(1.f);
    }
    help.setText(juce::String::fromUTF8("저장할 측정 결과나 필터 단계를 선택하세요."),juce::dontSendNotification);
    stageHeading.setText(juce::String::fromUTF8("응답 단계"),juce::dontSendNotification);stageHeading.setFont(juce::FontOptions(18.0f,juce::Font::bold));
    scope.setText(juce::String::fromUTF8("머리 추적은 제외합니다. 회전은 0 / 0 / 0, 이동은 0 / 0 / 0으로 내보내며 실시간 자세와 컨볼루션 이력은 읽지 않습니다.\n\nFloat32 WAV의 레벨·타이밍을 유지합니다. 자동 정규화나 샘플레이트 변환은 하지 않습니다.\n\n적용된 공간 필터는 소스 / Atmos 볼륨, 엔진 공통 보충 게인, 후단 하드웨어 보정과 장치 지연을 제외합니다. 비선형 압축·보호는 IR로 표현할 수 없습니다.\n\n복원한 필터 묶음에는 중간 준비 캐시가 없을 수 있습니다. 사용 불가 사유를 확인하고 필요한 경우 렌더러를 다시 적용하세요. 편집 중 설정으로 대체하지 않습니다."),juce::dontSendNotification);
    status.setText({},juce::dontSendNotification);
    addAndMakeVisible(stages);stages.setComponentID("export.stage");stages.setTitle(juce::String::fromUTF8("내보낼 응답 단계"));stages.setScrollWheelEnabled(false);
    for(auto* button:{&exportButton,&refreshButton,&cancelButton,&openButton,&copyButton})
    {addAndMakeVisible(*button);ui::styleSecondaryButton(*button);}
    ui::stylePrimaryButton(exportButton);exportButton.setComponentID("export.start");refreshButton.setComponentID("export.refresh");
    cancelButton.setComponentID("export.cancel");status.setComponentID("export.status");availability.setComponentID("export.availability");
    openButton.setComponentID("export.openFolder");copyButton.setComponentID("export.copy");
    exportButton.setButtonText(juce::String::fromUTF8("IR 내보내기..."));refreshButton.setButtonText(juce::String::fromUTF8("가능한 단계 새로 고침"));
    cancelButton.setButtonText(juce::String::fromUTF8("내보내기 취소"));openButton.setButtonText(juce::String::fromUTF8("최근 내보내기 폴더 열기"));copyButton.setButtonText(juce::String::fromUTF8("내보내기 상태 복사"));
    prepareButton.setComponentID("export.prepare");detailsButton.setComponentID("export.details");
    addChildComponent(prepareButton);addAndMakeVisible(detailsButton);ui::styleSecondaryButton(detailsButton);
    detailsButton.setButtonText(juce::String::fromUTF8("파일 형식·포함 범위 자세히"));scope.setComponentID("export.specifications");scope.setVisible(false);
    prepareButton.onClick=[this]
    {
        if(busy||ui::usesCanonicalNavigation(*this))return;
        if(const auto* entry=selectedMeasurement()){if(entry->prepare)entry->prepare();return;}
        const int index=stages.getSelectedId()-1;
        if(onPrepareRequested)onPrepareRequested(index>=0&&index<(int)choices.size()?choices[(size_t)index].stage:spatial::IrExportStage::rawAttachments);
    };
    detailsButton.onClick=[this]{specsExpanded=!specsExpanded;scope.setVisible(specsExpanded);detailsButton.setButtonText(specsExpanded?juce::String::fromUTF8("파일 형식·포함 범위 접기"):juce::String::fromUTF8("파일 형식·포함 범위 자세히"));refreshLayout();};
    stages.setTextWhenNothingSelected(juce::String::fromUTF8("내보낼 자료를 먼저 준비하세요"));
    stages.onChange=[this]{explicitStage=true;if(!busy)status.setText({},juce::dontSendNotification);updateSelection();};refreshButton.onClick=[this]{refreshAvailability();};
    exportButton.onClick=[this]{chooseDirectory();};cancelButton.onClick=[this]
    {if(job){job->cancelled=true;status.setText(juce::String::fromUTF8("내보내기를 취소하는 중입니다."),juce::dontSendNotification);cancelButton.setEnabled(false);refreshLayout();}};
    openButton.onClick=[this]
    {
        if(lastDirectory.isDirectory()){lastDirectory.startAsProcess();return;}
        lastDirectory=juce::File{};folder.setText({},juce::dontSendNotification);
        status.setText(juce::String::fromUTF8("내보낸 폴더가 그 자리에 없습니다. 옮기거나 지웠는지 확인하세요."),juce::dontSendNotification);updateSelection();
    };
    copyButton.onClick=[this]{juce::SystemClipboard::copyTextToClipboard(diagnosticText());};
    refreshAvailability();
}
IrExportComponent::~IrExportComponent()
{
    stopTimer();chooser.reset();if(job)job->cancelled=true;
    workers.removeAllJobs(true,-1);
}
spatial::IrExportSnapshot IrExportComponent::capture(bool measurements)
{
    spatial::IrExportSnapshot snapshot;const auto accepted=engine.getAcceptedSpatialState();
    snapshot.graph=accepted.graph;snapshot.spatialEnabled=accepted.spatialEnabled;
    if(workspace)
    {
        snapshot.roomMeasurementsAvailable=!workspace->measurementResults().pathsInDisplayOrder().empty();
        const auto& applied=workspace->appliedSnapshot();
        snapshot.appliedRoomAvailable=applied&&std::any_of(applied->designs.begin(),applied->designs.end(),[](const auto& entry)
        {return entry.included&&entry.preview&&!entry.preview->design.impulseResponse.empty();});
        if(measurements)
        {
            if(snapshot.roomMeasurementsAvailable)snapshot.room=workspace->snapshot();
            if(snapshot.appliedRoomAvailable){snapshot.appliedRoom=*applied;snapshot.appliedRoomRevision=workspace->appliedRevision();}
        }
    }
    return snapshot;
}
void IrExportComponent::refreshAvailability()
{
    if(busy)return;const auto previous=stages.getSelectedId();
    choices=spatial::irExportChoices(capture(false));stages.clear(juce::dontSendNotification);
    for(size_t i=0;i<choices.size();++i)stages.addItem(koreanExportTitle(choices[i].stage)+(choices[i].available()?juce::String{}:juce::String::fromUTF8(" (자료 없음)")),(int)i+1);
    if(!measurementExports.empty())stages.addSectionHeading(juce::String::fromUTF8("측정 결과"));
    for(size_t i=0;i<measurementExports.size();++i)
    {
        const auto& entry=measurementExports[i];
        stages.addItem(entry.title+(entry.available()?juce::String{}:juce::String::fromUTF8(" (준비 필요)")),firstMeasurementId+(int)i);
    }
    int selection=previous;
    if(!explicitStage)
    {
        if(selection<1||selection>(int)choices.size()||!choices[(size_t)selection-1].available())
        {
            const auto first=std::find_if(choices.begin(),choices.end(),[](const auto& choice){return choice.available();});
            selection=first==choices.end()?0:1+(int)std::distance(choices.begin(),first);
        }
    }
    if(!explicitStage&&selection==0)
        for(size_t i=0;i<measurementExports.size();++i)if(measurementExports[i].available()){selection=firstMeasurementId+(int)i;break;}
    stages.setSelectedId(selection,juce::dontSendNotification);updateSelection();
    shownAvailability=availabilityKey();
}
juce::String IrExportComponent::availabilityKey()
{
    juce::String key;
    for(const auto& choice:spatial::irExportChoices(capture(false)))key<<(int)choice.stage<<(choice.available()?"+":"-")<<choice.unavailable<<"|";
    for(const auto& entry:measurementExports)key<<(entry.available()?"+":"-");
    return key;
}
// Filters finish in the background. Rebuild the list only on a real change and never under an open menu.
void IrExportComponent::timerCallback()
{
    if(!isShowing()){stopTimer();return;}
    if(!busy&&!chooser&&!stages.isPopupActive()&&availabilityKey()!=shownAvailability)refreshAvailability();
}
void IrExportComponent::updatePolling(){if(isShowing())startTimer(1000);else stopTimer();}
void IrExportComponent::visibilityChanged(){updatePolling();}
void IrExportComponent::parentHierarchyChanged(){updatePolling();}
void IrExportComponent::selectInstalledBrir()
{explicitStage=true;refreshAvailability();stages.setSelectedId(1,juce::dontSendNotification);updateSelection();}
const IrExportComponent::MeasurementExport* IrExportComponent::selectedMeasurement() const
{
    const int index=stages.getSelectedId()-firstMeasurementId;
    return juce::isPositiveAndBelow(index,(int)measurementExports.size())?&measurementExports[(size_t)index]:nullptr;
}
void IrExportComponent::updateSelection()
{
    const int index=stages.getSelectedId()-1;
    const auto* choice=index>=0&&index<(int)choices.size()?&choices[(size_t)index]:nullptr;
    const auto* measurement=selectedMeasurement();
    const bool available=measurement?measurement->available():choice&&choice->available();
    description.setText(choice?koreanExportDescription(choice->stage):juce::String::fromUTF8("아직 내보낼 자료가 없습니다."),juce::dontSendNotification);
    availability.setText(!choice?juce::String::fromUTF8("내보낼 자료가 없습니다.")
        :available?juce::String::fromUTF8("내보낼 수 있습니다. 실제 적용된 자료를 새 폴더에 저장합니다."):koreanExportMessage(choice->unavailable),juce::dontSendNotification);
    if(measurement)
    {
        description.setText(measurement->description,juce::dontSendNotification);
        availability.setText(juce::String::fromUTF8(available?"측정 결과를 저장할 수 있습니다.":"측정 결과를 준비하거나 진행 중인 작업을 마치세요."),juce::dontSendNotification);
    }
    detailsButton.setVisible(!measurement);
    stages.setTooltip(description.getText());
    stageHeading.setTooltip(help.getText());
    help.setVisible(!ui::usesCanonicalNavigation(*this));
    description.setVisible(!ui::usesCanonicalNavigation(*this));
    availability.setTooltip({});
    scope.setVisible(!measurement&&specsExpanded);
    availability.setColour(juce::Label::textColourId,ui::textColour());
    using S=spatial::IrExportStage;
    const auto stage=choice?choice->stage:S::rawAttachments;
    if(!available)
    {
        const char* guidance=measurement?"측정 결과는 왼쪽의 해당 측정 항목에서 준비합니다.":
            stage==S::roomMeasurements?"왼쪽 측정 항목에서 측정 결과를 준비합니다.":
            stage==S::appliedRoomFilters?"왼쪽 ‘출력 보정 설계’에서 보정 필터를 준비합니다.":
            stage==S::sourceMimo?"왼쪽 ‘가상 소스 MIMO’에서 소스 필터를 준비합니다.":
            "왼쪽 ‘공간 구성’에서 BRIR 입력과 적용 상태를 확인할 수 있습니다.";
        availability.setTooltip(juce::String::fromUTF8(guidance));
    }
    prepareButton.setButtonText(juce::String::fromUTF8("자료 준비 화면 열기"));
    prepareButton.setVisible(!available&&!ui::usesCanonicalNavigation(*this));prepareButton.setEnabled(!busy&&!ui::usesCanonicalNavigation(*this));
    exportButton.setEnabled(!busy&&available);cancelButton.setEnabled(busy&&job&&!job->cancelled);
    cancelButton.setVisible(busy);openButton.setVisible(lastDirectory!=juce::File{});copyButton.setVisible(!measurement);
    openButton.setEnabled(!busy&&lastDirectory!=juce::File{});refreshButton.setEnabled(!busy);stages.setEnabled(!busy);
    refreshLayout();
}

void IrExportComponent::setBusy(bool value){busy=value;updateSelection();}
void IrExportComponent::chooseDirectory()
{
    if(busy||chooser)return;
    if(const auto* measurement=selectedMeasurement())
    {
        if(!measurement->available()){updateSelection();return;}
        if(measurement->writeAndReport)
        {
            const juce::Component::SafePointer<IrExportComponent> safe(this);
            measurement->writeAndReport([safe](bool ok,juce::String message,juce::File directory)
            {if(safe)safe->showMeasurementResult(ok,message,directory);});
        }
        else if(measurement->write)
        {
            status.setText(juce::String::fromUTF8("저장할 위치를 고르세요. 저장 결과는 이 자료를 만든 측정 화면에 표시됩니다."),juce::dontSendNotification);
            measurement->write();
        }
        updateSelection();return;
    }
    const auto index=stages.getSelectedId()-1;
    if(index<0||index>=(int)choices.size()||!choices[(size_t)index].available())return;
    const auto stage=choices[(size_t)index].stage;auto snapshot=capture(stage==spatial::IrExportStage::roomMeasurements||stage==spatial::IrExportStage::appliedRoomFilters);
    chooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("새 IR 내보내기 폴더의 상위 폴더 선택"),startDirectory(),juce::String{},true);
    setBusy(true);const juce::Component::SafePointer<IrExportComponent> safe(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectDirectories,
        [safe,snapshot=std::move(snapshot),stage](const juce::FileChooser& selected) mutable
        {
            if(!safe)return;const auto parent=selected.getResult();safe->chooser.reset();
            if(parent==juce::File{}){safe->setBusy(false);return;}
            safe->lastParent=parent;
            const auto name="SPARC-IR-"+juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S")+"-"+juce::Uuid().toString().substring(0,8);
            safe->start(std::move(snapshot),stage,parent.getChildFile(name));
        });
}
void IrExportComponent::start(spatial::IrExportSnapshot snapshot,spatial::IrExportStage stage,const juce::File& directory)
{
    job=std::make_shared<JobState>();const auto state=job;setBusy(true);
    status.setText(juce::String::fromUTF8("백그라운드에서 내보내는 중입니다. 재생과 실시간 추적은 계속됩니다."),juce::dontSendNotification);
    folder.setText(directory.getFullPathName(),juce::dontSendNotification);
    refreshLayout();
    const juce::Component::SafePointer<IrExportComponent> safe(this);
    workers.addJob([safe,state,snapshot=std::move(snapshot),stage,directory]
    {
        juce::String error;const bool ok=spatial::exportIrSnapshot(snapshot,stage,directory,error,[state]{return state->cancelled.load();});
        juce::MessageManager::callAsync([safe,state,directory,error,ok]
        {
            if(!safe||safe->job!=state)return;
            safe->finishExport(ok,state->cancelled.load(),error,directory);
        });
    });
}
void IrExportComponent::finishExport(bool ok,bool wasCancelled,const juce::String& error,const juce::File& directory)
{
    job.reset();keepExistingFolder(directory);setBusy(false);
    juce::String text;
    if(ok)text=juce::String::fromUTF8("내보내기 완료. 설명 파일(manifest)에서 타이밍·채널·포함 범위를 확인하세요.");
    else if(wasCancelled)
        text=juce::String::fromUTF8(directory.isDirectory()?"내보내기를 취소했습니다. 폴더에 남은 파일은 완성본이 아니며 INCOMPLETE 표시가 있습니다.":"내보내기를 취소했습니다.");
    else text=juce::String::fromUTF8("내보내기를 완료하지 못했습니다. ")+koreanExportMessage(error);
    status.setText(text,juce::dontSendNotification);
    refreshAvailability();
}
void IrExportComponent::showMeasurementResult(bool ok,const juce::String& message,const juce::File& directory)
{
    if(ok)keepExistingFolder(directory);
    status.setText(message.isNotEmpty()?message:ok?juce::String::fromUTF8("측정 결과를 저장했습니다."):juce::String{},juce::dontSendNotification);
    updateSelection();
}
// Never name or offer a folder that was not created; the last real one stays available.
void IrExportComponent::keepExistingFolder(const juce::File& directory)
{
    if(directory.isDirectory())lastDirectory=directory;
    folder.setText(lastDirectory==juce::File{}?juce::String{}:lastDirectory.getFullPathName(),juce::dontSendNotification);
}
juce::File IrExportComponent::startDirectory() const
{
    if(lastParent.isDirectory())return lastParent;
    return ux_lab::isReviewMode()?ux_lab::dataRoot().getChildFile("Exports"):juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
}
juce::String IrExportComponent::diagnosticText() const
{return juce::String::fromUTF8("SPARC DSP / IR 내보내기\n")+stages.getText()+"\n"+description.getText()+"\n"+availability.getText()+"\n"+status.getText()+"\n"+folder.getText();}
void IrExportComponent::paint(juce::Graphics& g)
{
    g.fillAll(ui::bodyColour());g.setColour(ui::cardColour());
    g.fillRoundedRectangle(layoutCache.leftCard.toFloat(),10);if(!layoutCache.rightCard.isEmpty())g.fillRoundedRectangle(layoutCache.rightCard.toFloat(),10);
}
IrExportComponent::Layout IrExportComponent::measureLayout(int width) const
{
    Layout layout;
    const int inner=std::max(200,std::min(832,width-32)),margin=16;
    const auto textHeight=[](const juce::Label& label,int available)
    {
        const auto border=label.getBorderSize();
        return std::max(24,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,available-border.getLeftAndRight()),label.getFont(),ui::textColour()))+border.getTopAndBottom()+6);
    };
    int y=16;
    if(!ui::usesCanonicalNavigation(*this)){layout.help={margin,y,inner,textHeight(help,inner)};y=layout.help.getBottom()+12;}
    const int top=y,x=margin+16,contentWidth=inner-32;
    layout.heading={x,y+16,contentWidth,28};y+=52;
    layout.stage={x,y,contentWidth,40};y+=52;
    if(!ui::usesCanonicalNavigation(*this)){layout.description={x,y,contentWidth,textHeight(description,contentWidth)};y=layout.description.getBottom()+8;}
    layout.availability={x,y,contentWidth,textHeight(availability,contentWidth)};y=layout.availability.getBottom()+12;
    const int actionWidth=std::min(195,(contentWidth-12)/2);
    layout.buttons[0]={x,y,actionWidth,44};
    if(prepareButton.isVisible())layout.prepare={x+actionWidth+12,y,actionWidth,44};
    y+=56;
    int buttonX=x;const int desired[]{180,195,145,220,180};
    const std::array<const juce::TextButton*,5> buttons{&exportButton,&refreshButton,&cancelButton,&openButton,&copyButton};
    for(size_t i=1;i<layout.buttons.size();++i)
    {
        if(!buttons[i]->isVisible())continue;
        const int buttonWidth=std::min(contentWidth,desired[i]);
        if(buttonX>x&&buttonX+buttonWidth>x+contentWidth){buttonX=x;y+=48;}
        layout.buttons[i]={buttonX,y,buttonWidth,40};buttonX+=buttonWidth+12;
    }
    y+=52;if(status.getText().isNotEmpty()){layout.status={x,y,contentWidth,textHeight(status,contentWidth)};y=layout.status.getBottom()+8;}
    if(folder.getText().isNotEmpty()){layout.folder={x,y,contentWidth,textHeight(folder,contentWidth)};y=layout.folder.getBottom()+8;}
    if(detailsButton.isVisible()){layout.details={x,y,std::min(300,contentWidth),40};y+=52;}
    if(scope.isVisible()){layout.scope={x,y,contentWidth,textHeight(scope,contentWidth)};y=layout.scope.getBottom()+8;}
    layout.leftCard={margin,top,inner,y-top+8};
    layout.height=layout.leftCard.getBottom()+16;
    return layout;
}
int IrExportComponent::getPreferredContentHeight(int width) const {return measureLayout(width).height;}
void IrExportComponent::refreshLayout()
{
    const int previous=lastPreferredHeight;resized();
    if(lastPreferredHeight!=previous&&sizeChanged)sizeChanged();
}
void IrExportComponent::resized()
{
    layoutCache=measureLayout(getWidth());const auto& layout=layoutCache;lastPreferredHeight=layout.height;
    status.setVisible(status.getText().isNotEmpty());folder.setVisible(folder.getText().isNotEmpty());
    help.setBounds(layout.help);stageHeading.setBounds(layout.heading);stages.setBounds(layout.stage);
    prepareButton.setBounds(layout.prepare);detailsButton.setBounds(layout.details);
    description.setBounds(layout.description);availability.setBounds(layout.availability);scope.setBounds(layout.scope);
    size_t index=0;for(auto* button:{&exportButton,&refreshButton,&cancelButton,&openButton,&copyButton})button->setBounds(layout.buttons[index++]);
    status.setBounds(layout.status);folder.setBounds(layout.folder);repaint();
}
}
