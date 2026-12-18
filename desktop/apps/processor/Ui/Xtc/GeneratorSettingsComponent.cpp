#include "GeneratorSettingsComponent.h"
#include "UiTheme.h"
#include <algorithm>
#include <cmath>

namespace xtc
{
GeneratorSettingsComponent::GeneratorSettingsComponent()
{
    for (auto* label : { &kindLabel, &raceLabel, &penaltyLabel, &strengthLabel, &leftGainLabel,
                        &rightGainLabel, &leftDelayLabel, &rightDelayLabel, &rangeLabel, &statusLabel, &monoLabel, &monoQualityLabel, &monoLatencyLabel })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setFont (juce::FontOptions (16.0f));
    }
    statusLabel.setJustificationType (juce::Justification::topLeft);
    statusLabel.setMinimumHorizontalScale (1.0f);
    for (auto* combo : { &kindSelector, &raceSelector, &penaltySelector, &strengthSelector, &rangeSelector, &monoSelector, &monoQualitySelector, &monoLatencySelector })
    { addAndMakeVisible (*combo); ui::styleComboBox (*combo); }
    addAndMakeVisible (detailsButton); ui::styleSecondaryButton (detailsButton);
    addAndMakeVisible (shapingButton); addAndMakeVisible (positionButton);
    kindSelector.addItem ("FDRP", 1);
    kindSelector.addItem ("RACE", 3);
    kindSelector.addItem (juce::String::fromUTF8("정규화 역필터"), 4);
    kindSelector.addItem (juce::String::fromUTF8(generation::name(generation::GeneratorKind::researchCutOnly)), 5);
    kindSelector.addItem (juce::String::fromUTF8(generation::name(generation::GeneratorKind::researchRestore)), 6);
    raceSelector.addItem (juce::String::fromUTF8("기본 감쇠 / 지연"), 1);
    raceSelector.addItem (juce::String::fromUTF8("평활 주파수 모델"), 2);
    raceSelector.addItem (juce::String::fromUTF8("수동 감쇠 / 지연"), 3);
    penaltySelector.addItem (juce::String::fromUTF8("고정"), 1);
    penaltySelector.addItem (juce::String::fromUTF8("평활 주파수 의존"), 2);
    penaltySelector.addItem (juce::String::fromUTF8("위치 공분산"), 3);
    strengthSelector.addItem (juce::String::fromUTF8("약함 (0.001)"), 1);
    strengthSelector.addItem (juce::String::fromUTF8("보통 (0.01)"), 2);
    strengthSelector.addItem (juce::String::fromUTF8("강함 (0.1)"), 3);
    rangeSelector.addItem (juce::String::fromUTF8("한 지점"), 1); rangeSelector.addItem (juce::String::fromUTF8("좁게"), 2);
    rangeSelector.addItem (juce::String::fromUTF8("중간"), 3); rangeSelector.addItem (juce::String::fromUTF8("넓게"), 4);
    monoSelector.addItem(juce::String::fromUTF8("끔"),1);monoSelector.addItem(juce::String::fromUTF8("레벨"),2);monoSelector.addItem(juce::String::fromUTF8("음색·레벨"),3);
    for(int ms:{10,25,50,100,200})monoLatencySelector.addItem(juce::String(ms)+" ms",ms);
    monoSelector.onChange=[this]
    {
        if(updating||monoSelector.getSelectedId()<=0)return;
        const auto next=(generation::MonoCorrectionMode)(monoSelector.getSelectedId()-1);
        // Loading a saved active legacy profile never enters this explicit edit path.
        if(settings.monoCorrection==generation::MonoCorrectionMode::off
            &&next!=generation::MonoCorrectionMode::off
            &&settings.monoQuality==generation::MonoCorrectionQuality::legacy)
            settings.monoQuality=generation::MonoCorrectionQuality::normal;
        settings.monoCorrection=next;
        edited();
    };
    monoQualitySelector.onChange=[this]
    {
        const int id=monoQualitySelector.getSelectedId();
        if(updating||id<1||id>3)return;
        settings.monoQuality=(generation::MonoCorrectionQuality)id;
        edited();
    };
    monoLatencySelector.onChange=[this]
    {
        const int id=monoLatencySelector.getSelectedId();
        if(updating||id<=0||(id==1000&&!hasSavedMonoLatencyBudget))return;
        const double budget=id==1000?savedMonoLatencyBudgetMs:(double)id;
        if(settings.monoLatencyBudgetMs!=budget){settings.monoLatencyBudgetMs=budget;edited();}
    };
    monoSelector.setTooltip(juce::String::fromUTF8("원래 FDRP 앞에서 공통/Mid 성분을 분리해 보정합니다. 기존 방식에서 보정을 끈 뒤 다시 켜면 일반 품질을 선택합니다. 저장된 활성 기존 방식은 그대로 유지합니다. 다시 생성해야 적용됩니다."));
    monoQualitySelector.setTooltip(juce::String::fromUTF8("저지연 / 일반 / 품질: 48 kHz 전용 추가 처리 지연이 고정됩니다. 원래 XTC 필터와 오디오 장치의 지연은 별도입니다. 저장된 기존 방식은 품질을 직접 바꿀 때까지 유지합니다."));
    monoLatencySelector.setTooltip(juce::String::fromUTF8("저장된 기존 방식에만 적용되는 추가 처리 지연 한도입니다. 원래 XTC 필터와 오디오 장치의 지연은 별도이며, 검출기 안정화 시간과 다릅니다."));
    auto slider = [this] (juce::Slider& value, bool delay)
    {
        addAndMakeVisible (value);
        value.setSliderStyle (juce::Slider::LinearHorizontal);
        value.setTextBoxStyle (juce::Slider::TextBoxRight, false, 90, 26);
        value.setRange (delay ? 0.0 : -60.0, delay ? 900.0 : -0.45, delay ? 1.0 : 0.05);
        value.setTextValueSuffix (delay ? " us" : " dB");
        value.setScrollWheelEnabled (false); ui::styleSliderTextBox (value);
    };
    slider (leftGain, false); slider (rightGain, false); slider (leftDelay, true); slider (rightDelay, true);
    kindSelector.onChange = [this]
    {
        const auto id = kindSelector.getSelectedId();
        if (! updating && (id == 1 || (id >= 3 && id <= 6)))
        {
            settings.kind = (generation::GeneratorKind) (id - 1);
            if (generation::isResearchXtc(settings.kind))
            {
                // An explicit research selection requests its unmodified stereo FIR.
                settings.centreAmount = 0.0;
                settings.monoCorrection = generation::MonoCorrectionMode::off;
                monoSelector.setSelectedId(1, juce::dontSendNotification);
            }
            retiredImprovedSelection = false;
            edited();
        }
    };
    raceSelector.onChange = [this] { if (! updating) { settings.raceModel = (generation::RaceModel) (raceSelector.getSelectedId() - 1); edited(); } };
    penaltySelector.onChange = [this] { if (! updating) { settings.regularization = (generation::RegularizationPolicy) (penaltySelector.getSelectedId() - 1); edited(); } };
    strengthSelector.onChange = [this]
    { if (! updating && strengthSelector.getSelectedId() <= 3) { settings.relativeRegularization = strengthSelector.getSelectedId() == 1 ? 0.001 : strengthSelector.getSelectedId() == 3 ? 0.1 : 0.01; edited(); } };
    rangeSelector.onChange = [this] { if (! updating) { settings.positionRange = (generation::PositionRange) (rangeSelector.getSelectedId() - 1); edited(); } };
    leftGain.onValueChange = [this] { if (! updating) { settings.raceAttenuationDb[0] = leftGain.getValue(); edited(); } };
    rightGain.onValueChange = [this] { if (! updating) { settings.raceAttenuationDb[1] = rightGain.getValue(); edited(); } };
    leftDelay.onValueChange = [this] { if (! updating) { settings.raceDelayUs[0] = leftDelay.getValue(); edited(); } };
    rightDelay.onValueChange = [this] { if (! updating) { settings.raceDelayUs[1] = rightDelay.getValue(); edited(); } };
    shapingButton.onClick = [this] { if (! updating) { settings.weakShaping = shapingButton.getToggleState(); edited(); } };
    positionButton.onClick = [this] { if (! updating) { settings.positionPenalty = positionButton.getToggleState(); edited(); } };
    detailsButton.onClick = [this]
    {
        expanded = ! expanded; updateControls(); resized();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    };
    kindSelector.setTooltip (juce::String::fromUTF8("입력 모델과 필터 생성기는 독립적입니다. 생성기를 바꾸면 새 설계를 요청합니다."));
    shapingButton.setTooltip (juce::String::fromUTF8("약한 시간 응답 목표를 추가합니다. 후기 응답을 줄이는 대신 음색·누화 성능이 달라질 수 있습니다."));
    positionButton.setTooltip (juce::String::fromUTF8("설계 위치 간 실측·모델 변화에 페널티를 줍니다. 위치가 두 개 이상 필요합니다."));
    setSettings (settings);
}

void GeneratorSettingsComponent::setSettings (const generation::Settings& next)
{
    const auto oldHeight = getPreferredHeight();
    retiredImprovedSelection = next.kind == generation::GeneratorKind::fdrpImproved;
    settings = generation::forStereoPlayback (next);
    const juce::ScopedValueSetter<bool> guard (updating, true);
    kindSelector.setSelectedId ((int) settings.kind + 1, juce::dontSendNotification);
    kindSelector.setTooltip (retiredImprovedSelection
        ? juce::String::fromUTF8("저장된 FDRP Improved 선택은 새 설계에 FDRP (원본)를 사용합니다. 저장된 FIR 계수는 원래 출처를 유지합니다.")
        : juce::String::fromUTF8("FDRP는 원본 해법을 사용합니다. 입력 모델과 필터 생성기는 독립적이며 생성기를 바꾸면 새 설계를 요청합니다."));
    raceSelector.setSelectedId ((int) settings.raceModel + 1, juce::dontSendNotification);
    penaltySelector.setSelectedId ((int) settings.regularization + 1, juce::dontSendNotification);
    rangeSelector.setSelectedId ((int) settings.positionRange + 1, juce::dontSendNotification);
    monoSelector.setSelectedId((int)settings.monoCorrection+1,juce::dontSendNotification);
    monoLatencySelector.clear(juce::dontSendNotification);
    for(int ms:{10,25,50,100,200})monoLatencySelector.addItem(juce::String(ms)+" ms",ms);
    auto monoBudgetId=1000;
    for(int ms:{10,25,50,100,200})if(settings.monoLatencyBudgetMs==ms)monoBudgetId=ms;
    hasSavedMonoLatencyBudget=monoBudgetId==1000;
    if(hasSavedMonoLatencyBudget)
    {
        savedMonoLatencyBudgetMs=settings.monoLatencyBudgetMs;
        monoLatencySelector.addItem("Saved ("+juce::String(savedMonoLatencyBudgetMs,2)+" ms)",1000);
    }
    monoLatencySelector.setSelectedId(monoBudgetId,juce::dontSendNotification);
    strengthSelector.clear (juce::dontSendNotification);
    strengthSelector.addItem (juce::String::fromUTF8("약함 (0.001)"), 1); strengthSelector.addItem (juce::String::fromUTF8("보통 (0.01)"), 2); strengthSelector.addItem (juce::String::fromUTF8("강함 (0.1)"), 3);
    auto strengthId = 4;
    for (int i = 0; i < 3; ++i)
        if (std::abs (settings.relativeRegularization - (i == 0 ? 0.001 : i == 1 ? 0.01 : 0.1)) < 1.0e-12) strengthId = i + 1;
    if (strengthId == 4) strengthSelector.addItem ("Saved (" + juce::String (settings.relativeRegularization, 6) + ")", 4);
    strengthSelector.setSelectedId (strengthId, juce::dontSendNotification);
    leftGain.setValue (settings.raceAttenuationDb[0], juce::dontSendNotification);
    rightGain.setValue (settings.raceAttenuationDb[1], juce::dontSendNotification);
    leftDelay.setValue (settings.raceDelayUs[0], juce::dontSendNotification);
    rightDelay.setValue (settings.raceDelayUs[1], juce::dontSendNotification);
    updateControls(); resized();
    if (oldHeight != getPreferredHeight() && onPreferredHeightChanged) onPreferredHeightChanged();
}

void GeneratorSettingsComponent::setInputContext (bool shared, bool measuredBundle, double motionRange, bool yaw)
{
    const auto oldHeight = getPreferredHeight();
    sharedInput = shared; bundleInput = measuredBundle; yawAxis = yaw;
    inputMotionRange = std::isfinite (motionRange) ? std::max (0.0, motionRange) : 0.0;
    updateControls(); resized();
    if (oldHeight != getPreferredHeight() && onPreferredHeightChanged) onPreferredHeightChanged();
}

void GeneratorSettingsComponent::enablementChanged()
{
    // If a disabled parent deferred button restoration, reconcile when it enables us.
    if (isEnabled()) updateControls();
}

void GeneratorSettingsComponent::edited()
{
    updateControls(); resized();
    // The owner may relayout when the selected model changes row count.
    if (onPreferredHeightChanged) onPreferredHeightChanged();
    if (onChange) onChange();
}

int GeneratorSettingsComponent::getStatusHeight (int availableWidth) const
{
    const int width=std::max(1,availableWidth>0?availableWidth:(getWidth()>0?getWidth():720));
    if(cachedStatusWidth!=width)
    {
        const auto border=statusLabel.getBorderSize();
        const auto textHeight=ui::calculateTextHeight(statusLabel.getText(),
            (float)std::max(1,width-border.getLeftAndRight()-4),statusLabel.getFont(),ui::textColour());
        cachedStatusHeight=std::max(62,(int)std::ceil(textHeight)+border.getTopAndBottom()+4);
        cachedStatusWidth=width;
    }
    return cachedStatusHeight;
}

int GeneratorSettingsComponent::getPreferredHeight (int availableWidth) const
{
    if (! expanded) return 36;
    const auto race = settings.kind == generation::GeneratorKind::race;
    const auto regularized = settings.kind == generation::GeneratorKind::regularized;
    const auto research = generation::isResearchXtc(settings.kind);
    const auto manual = race && settings.raceModel == generation::RaceModel::manual;
    return 36 + (race ? 34 : 0) + (manual ? 136 : 0) + (regularized ? 68 : 0)
        + ((race || regularized) ? 34 : 0) + (regularized ? 34 : 0) + 34 + getStatusHeight(availableWidth)
        + (research ? 0 : 68 + (settings.monoQuality==generation::MonoCorrectionQuality::legacy?34:0));
}

void GeneratorSettingsComponent::updateControls()
{
    const auto race = settings.kind == generation::GeneratorKind::race;
    const auto regularized = settings.kind == generation::GeneratorKind::regularized;
    const auto legacy = settings.kind == generation::GeneratorKind::fdrpLegacy;
    const auto research = generation::isResearchXtc(settings.kind);
    const auto manual = race && settings.raceModel == generation::RaceModel::manual;
    const auto multiple = bundleInput || (sharedInput && settings.positionRange != generation::PositionRange::point && inputMotionRange > 0.0);
    // JUCE ignores setToggleState on a disabled button. Restore the saved state
    // before applying availability, including a retained manual-RACE shaping flag.
    const auto restoreToggle = [] (juce::ToggleButton& button, bool value)
    {
        if (button.getToggleState() != value)
        {
            button.setEnabled (true);
            button.setToggleState (value, juce::dontSendNotification);
        }
    };
    restoreToggle (shapingButton, settings.weakShaping);
    restoreToggle (positionButton, settings.positionPenalty);
    detailsButton.setButtonText (expanded ? juce::String::fromUTF8("상세 설정 접기") : juce::String::fromUTF8("상세 설정"));
    auto show = [this] (juce::Component& c, bool applicable) { c.setVisible (expanded && applicable); };
    show (raceLabel, race); show (raceSelector, race);
    show (leftGainLabel, manual); show (rightGainLabel, manual); show (leftDelayLabel, manual); show (rightDelayLabel, manual);
    show (leftGain, manual); show (rightGain, manual); show (leftDelay, manual); show (rightDelay, manual);
    show (penaltyLabel, regularized); show (penaltySelector, regularized); show (strengthLabel, regularized); show (strengthSelector, regularized);
    show (shapingButton, race || regularized); show (positionButton, regularized);
    shapingButton.setEnabled (! manual);
    show (rangeLabel, true); show (rangeSelector, true); show (statusLabel, true);
    const bool legacyMono=settings.monoQuality==generation::MonoCorrectionQuality::legacy;
    monoQualitySelector.clear(juce::dontSendNotification);
    monoQualitySelector.addItem(juce::String::fromUTF8("저지연"),1);
    monoQualitySelector.addItem(juce::String::fromUTF8("일반"),2);
    monoQualitySelector.addItem(juce::String::fromUTF8("품질"),3);
    if(legacyMono)monoQualitySelector.addItem(juce::String::fromUTF8("기존 방식 (호환 유지)"),1000);
    monoQualitySelector.setSelectedId(legacyMono?1000:(int)settings.monoQuality,juce::dontSendNotification);
    show(monoLabel,!research);show(monoSelector,!research);show(monoQualityLabel,!research);show(monoQualitySelector,!research);
    show(monoLatencyLabel,legacyMono&&!research);show(monoLatencySelector,legacyMono&&!research);
    // Retain a saved request when changing generator; make unsupported modes
    // explicit rather than silently switching audible correction off.
    monoSelector.setEnabled(generation::isFdrp(settings.kind)||settings.monoCorrection!=generation::MonoCorrectionMode::off);
    monoQualitySelector.setEnabled(generation::isFdrp(settings.kind));
    monoLatencySelector.setEnabled(legacyMono&&generation::isFdrp(settings.kind)&&settings.monoCorrection!=generation::MonoCorrectionMode::off);
    rangeSelector.setEnabled (! legacy);
    for (int id = 2; id <= 4; ++id) rangeSelector.setItemEnabled (id, ! legacy && (sharedInput || bundleInput));
    penaltySelector.setItemEnabled (3, multiple);
    // A retained checked setting can always be explicitly turned off.
    positionButton.setEnabled (multiple || settings.positionPenalty);
    juce::String status;
    if (legacy) status = retiredImprovedSelection
        ? juce::String::fromUTF8("저장된 Improved 선택은 이제 FDRP (원본)를 사용합니다. 필터당 한 위치이며 저장된 FIR의 출처는 유지됩니다.")
        : juce::String::fromUTF8("FDRP는 필터당 한 위치를 사용합니다. 모드 전환 시 다른 생성기 설정은 유지됩니다.");
    else if (sharedInput)
    {
        const auto extent = inputMotionRange * generation::rangeFraction (settings.positionRange);
        status = extent > 0.0 ? juce::String::fromUTF8("모델 위치 다섯 개: 중앙, ±") + juce::String (extent * 0.5, 1) + ", +/-" + juce::String (extent, 1) + (yawAxis ? " deg." : " cm.")
                             : juce::String::fromUTF8("모델 위치 한 개. 현재 공통 HRTF 모델·기하 배치를 사용합니다.");
    }
    else if (bundleInput) status = juce::String::fromUTF8("불러온 BRIR 세트의 실측 위치를 사용합니다. 합성 실내 위치는 만들지 않습니다.");
    else status = juce::String::fromUTF8("실측 BRIR 한 개. 위치 변화에는 BRIR 세트 또는 공통 HRTF 위치가 필요합니다.");
    if (research)
        status = juce::String::fromUTF8("현재 BRIR로 연구 필터를 다시 계산합니다. 48 kHz · 4096탭 · 설계 지연 1920샘플 (40 ms). 공통 성분·센터 보정은 사용하지 않습니다.")
            + (settings.kind == generation::GeneratorKind::researchCutOnly
                ? juce::String::fromUTF8(" 응답 보정은 감쇠만 허용합니다.")
                : juce::String::fromUTF8(" 응답 보정에 감쇠와 복원을 허용합니다."))
            + (multiple ? juce::String::fromUTF8(" 제공된 설계 위치를 함께 사용합니다.") : juce::String::fromUTF8(" 현재 한 위치를 사용합니다."));
    if (! research && ! legacy && ! multiple && (settings.positionPenalty || (regularized && settings.regularization == generation::RegularizationPolicy::positionCovariance)))
        status += juce::String::fromUTF8(" 저장된 위치 의존 설정을 사용할 수 없습니다. 생성 전에 다른 페널티를 선택하거나 위치를 제공하세요.");
    if (! legacy && ! sharedInput && ! bundleInput && settings.positionRange != generation::PositionRange::point)
        status += juce::String::fromUTF8(" 저장된 위치 범위는 유지됩니다. 이 입력을 사용하려면 ‘한 지점’을 선택하세요.");
    if (manual) status += juce::String::fromUTF8(" 수동 RACE는 입력값을 유지하며 시간 응답 조정을 사용할 수 없습니다. 저장된 설정은 자동 모델을 위해 유지됩니다.");
    if(settings.monoCorrection!=generation::MonoCorrectionMode::off)
    {
        if(!generation::isFdrp(settings.kind))
            status += juce::String::fromUTF8(" 공통 성분 보정에는 FDRP가 필요합니다. 보정을 끄거나 FDRP를 선택한 뒤 생성하세요.");
        else if(legacyMono)
            status += juce::String::fromUTF8(" 저장된 기존 방식을 유지합니다. 추가 처리 지연 한도: ")+juce::String(settings.monoLatencyBudgetMs,1)+juce::String::fromUTF8(" ms. 원래 XTC 필터와 오디오 장치의 지연은 별도입니다. 다시 생성해야 적용됩니다. W4 그래프는 선형 XTC만 표시합니다.");
        else
        {
            const bool tone=settings.monoCorrection==generation::MonoCorrectionMode::toneAndLevel;
            const int samples=settings.monoQuality==generation::MonoCorrectionQuality::lowLatency?(tone?96:64)
                :settings.monoQuality==generation::MonoCorrectionQuality::normal?(tone?1536:1024):(tone?5376:4096);
            const int detectorMs=settings.monoQuality==generation::MonoCorrectionQuality::lowLatency?500
                :settings.monoQuality==generation::MonoCorrectionQuality::normal?200:50;
            status += juce::String::fromUTF8(" 성분 판별은 신호 변화를 더 천천히 따라갈 수 있습니다 (평활 기준 ")+juce::String(detectorMs)+juce::String::fromUTF8(" ms; 출력 지연과 별도).");
            status += juce::String::fromUTF8(" 48 kHz에서 추가 처리 지연: ")+juce::String(samples)+juce::String::fromUTF8(" 샘플 (")+juce::String(samples/48.0,3)+juce::String::fromUTF8(" ms). 원래 XTC 필터와 오디오 장치의 지연은 별도이며 전체 지연은 설정에 따라 달라집니다. 보정으로 출력 여유가 더 필요할 수 있습니다. 다시 생성해야 적용됩니다. W4 그래프는 선형 XTC만 표시합니다.");
        }
    }
    if(statusLabel.getText()!=status)cachedStatusWidth=-1;
    statusLabel.setText (status, juce::dontSendNotification);
    statusLabel.setTooltip (status);
}

void GeneratorSettingsComponent::resized()
{
    auto area = getLocalBounds();
    auto first = area.removeFromTop (30);
    kindLabel.setBounds (first.removeFromLeft (juce::jmin (180, getWidth() / 3)));
    detailsButton.setBounds (first.removeFromRight (105)); first.removeFromRight (8); kindSelector.setBounds (first);
    area.removeFromTop (6);
    if (! expanded) return;
    auto row = [&] (juce::Label& label, juce::Component& control)
    {
        if (! control.isVisible()) return;
        auto r = area.removeFromTop (28); area.removeFromTop (6);
        label.setBounds (r.removeFromLeft (juce::jmin (180, getWidth() / 3))); control.setBounds (r);
    };
    row (raceLabel, raceSelector); row (leftGainLabel, leftGain); row (rightGainLabel, rightGain);
    row (leftDelayLabel, leftDelay); row (rightDelayLabel, rightDelay);
    row (penaltyLabel, penaltySelector); row (strengthLabel, strengthSelector);
    if (shapingButton.isVisible()) { shapingButton.setBounds (area.removeFromTop (28)); area.removeFromTop (6); }
    if (positionButton.isVisible()) { positionButton.setBounds (area.removeFromTop (28)); area.removeFromTop (6); }
    row (rangeLabel, rangeSelector);row(monoLabel,monoSelector);row(monoQualityLabel,monoQualitySelector);row(monoLatencyLabel,monoLatencySelector);statusLabel.setBounds (area);
}
} // namespace xtc
