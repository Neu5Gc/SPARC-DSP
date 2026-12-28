#pragma once
#include "JuceIncludes.h"
#include "InlineFeatureHost.h"
#include "Spatialization/SpatialPostEq.h"
#include "Ui/Routing/PeqEditorComponent.h"
#include "HeadphonePresetControls.h"
#include <functional>
#include <memory>

namespace xtc
{
namespace spatial::squig { struct Catalog; }
/** Draft editor. Apply hands an immutable settings copy to the owner; no audio
    device or live filter is changed here. Closing cancels preview without join. */
class SpatialPostEqComponent final : public juce::Component, public ui::InlineFeatureEditor, private juce::Timer
{
public:
    SpatialPostEqComponent (spatial::SpatialPostEqSettings initial, bool headphones,
                            std::function<void (const spatial::SpatialPostEqSettings&)> onCommit,
                            bool requireApply = false);
    ~SpatialPostEqComponent() override;
    const spatial::SpatialPostEqSettings& getSettings() const noexcept { return settings; }
    std::function<void()> onCancel;
    // Host notification after the commit/cancel callback returned. The host
    // defers deletion and matches this exact editor; standalone dialogs remain supported.
    std::function<void()> onDismiss;
    void requestClose() { cancel(); }
    void requestInlineClose() override { cancel(); }
    void setInlineDismissCallback(std::function<void()> callback) override {onDismiss=std::move(callback);}
    bool hasPendingLiveEdits() const noexcept override {return pendingLiveCommit&&!explicitApply&&!frontalApplyPending&&!accepted;}
    bool flushPendingLiveEdits(juce::String& error) override;
    std::function<bool(juce::String&)> validateCommit;
    void paint (juce::Graphics&) override;
    void resized() override;
private:
    friend struct SpatialPostEqUiTestAccess;
    friend struct SharedHeadphoneEqTestAccess;
    friend struct FrontalHeadphoneReferenceUiTestAccess;
    struct PreviewState;
    struct SquigState;
    void timerCallback() override;
    void edited();
    void refreshControls();
    void updatePreviewPlot();
    void chooseFile (int kind);
    void chooseFrontalMeasurement (bool frontal);
    void loadFrontalMeasurement (const juce::File&, bool frontal);
    void installFrontalMeasurement (spatial::FrontalReferenceMeasurement, bool frontal, std::uint64_t, const juce::String& error);
    void generateFrontalReference();
    void restoreFrontalDraft();
    void fetchSquigLink();
    void importSquigSelection (bool asTarget);
    void invalidateSquig();
    void updateSquigControls();
    void queueSquigWork (std::function<void (const std::function<bool()>&)>);
    void installSquigCatalog (std::shared_ptr<const spatial::squig::Catalog>, std::uint64_t);
    void installSquigFile (const juce::File&, bool asTarget, const juce::String& report, std::uint64_t, int responseKind = 0);
    int responseKind() const noexcept;
    void installResponseFile (const juce::File&, int kind);
    void accept();
    void cancel();
    int bankIndex() const noexcept;
    spatial::SpatialPostEqSettings settings;
    const bool headphones;
    const bool explicitApply;
    std::function<void (const spatial::SpatialPostEqSettings&)> commitCallback;
    bool updating = false, accepted = false;
    bool liveCommitReady = false, pendingLiveCommit = false;
    bool frontalApplyPending = false;
    std::optional<spatial::FrontalReferenceMeasurement> frontalDraft, frontalHeadphoneDraft;
    std::shared_ptr<PreviewState> previewState;
    std::shared_ptr<SquigState> squigState;
    std::shared_ptr<const spatial::squig::Catalog> squigCatalog;
    bool squigBusy = false, waveChannelsVisible = false, referenceDetailsExpanded = false;
    std::shared_ptr<const spatial::SpatialPostEqDesign> preview;
    std::unique_ptr<PeqEditorComponent> manualEditor;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Viewport viewport;
    juce::Component content;
    std::unique_ptr<HeadphonePresetControls> presets;
    juce::TextButton bridgeButton;
    juce::Label roleHelp, playbackFile, siteFile, personalFile;
    juce::TextButton playbackImport{juce::String::fromUTF8("재생 응답 편집")}, siteImport{juce::String::fromUTF8("측정 사이트 기준 편집")}, personalImport{juce::String::fromUTF8("내 기준 측정 가져오기...")};
    juce::Label title, explanation, bankLabel { {}, juce::String::fromUTF8("편집할 EQ 뱅크") };
    juce::Label advancedSummary;
    juce::ComboBox responseSource, responseRole;
    juce::Label sourceLabel { {}, juce::String::fromUTF8("응답 가져오기") }, roleLabel { {}, juce::String::fromUTF8("용도") };
    juce::Label policySummary, pairSummary, identityLabel { {}, juce::String::fromUTF8("동일 기준 헤드폰 / 세부 모델") }, siteLabel { {}, juce::String::fromUTF8("공통 사이트 / 측정 구성") };
    juce::TextEditor referenceIdentity, referenceSite;
    juce::ToggleButton referencePair { juce::String::fromUTF8("내 기준 헤드폰으로 개인 IEM 응답 추정") };
    juce::TextButton referenceDetails { juce::String::fromUTF8("개인 IEM 기준 설정...") };
    juce::TextButton frontalImport { juce::String::fromUTF8("정면 기준 측정...") }, frontalHeadphoneImport { juce::String::fromUTF8("헤드폰 기준 측정...") };
    juce::TextButton frontalGenerate { juce::String::fromUTF8("좌·우 개별 초안 생성") }, frontalDisable { juce::String::fromUTF8("이전 응답 방식 사용") }, frontalCancelImport { juce::String::fromUTF8("가져오기 취소") };
    juce::ToggleButton ordinaryStereoInput { juce::String::fromUTF8("입력이 양 귀 / HRTF 처리가 포함되지 않은 일반 스테레오입니다") };
    juce::Label frontalHelp, frontalStatus;
    juce::ToggleButton conservativeTreble { juce::String::fromUTF8("고역 평활화 강화") };
    juce::TextButton managedPolicy { juce::String::fromUTF8("관리형 보정 적용") };
    juce::ToggleButton advanced { juce::String::fromUTF8("저장된 목표 / 기존 전달 응답") };
    juce::Label impulseLabel, targetLabel, transferLabel, referenceNote, status;
    juce::Label squigLabel { {}, juce::String::fromUTF8("Squiglink 공유 URL") }, squigStatus;
    juce::TextEditor squigUrl;
    juce::ComboBox squigSelection;
    juce::TextButton squigFetch { juce::String::fromUTF8("목록 가져오기") }, squigResponse { juce::String::fromUTF8("응답으로 사용") }, squigTarget { juce::String::fromUTF8("상대 목표로 사용") }, squigCancel { juce::String::fromUTF8("다운로드 취소") };
    juce::Label leftLabel { {}, juce::String::fromUTF8("왼쪽 WAV 채널") }, rightLabel { {}, juce::String::fromUTF8("오른쪽 WAV 채널") };
    juce::Label lowLabel { {}, juce::String::fromUTF8("하한 Hz") }, highLabel { {}, juce::String::fromUTF8("상한 Hz") }, boostLabel { {}, juce::String::fromUTF8("부스트 한도") }, cutLabel { {}, juce::String::fromUTF8("감쇄 한도") };
    juce::Label smoothingLabel { {}, juce::String::fromUTF8("설계 평활화") }, maximumBandsLabel { {}, juce::String::fromUTF8("자동 밴드 수") };
    juce::ToggleButton enabled { juce::String::fromUTF8("후단 EQ 사용") }, inverseEnabled { juce::String::fromUTF8("자동 헤드폰 보정") };
    juce::ComboBox mode, bank, smoothing;
    juce::Slider leftChannel, rightChannel, low, high, boost, cut, maximumBands;
    juce::TextButton impulse { juce::String::fromUTF8("헤드폰 응답...") }, targetFile { juce::String::fromUTF8("목표 곡선...") }, transferFile { juce::String::fromUTF8("기준 전달 응답...") };
    juce::TextButton clearImpulse { juce::String::fromUTF8("연결 해제") }, clearTarget { juce::String::fromUTF8("연결 해제") }, clearTransfer { juce::String::fromUTF8("연결 해제") };
    juce::TextButton discardPending { juce::String::fromUTF8("대기 변경을 버리고 닫기") };
    juce::TextButton apply { juce::String::fromUTF8("적용") }, close { juce::String::fromUTF8("취소") };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatialPostEqComponent)
};
}
