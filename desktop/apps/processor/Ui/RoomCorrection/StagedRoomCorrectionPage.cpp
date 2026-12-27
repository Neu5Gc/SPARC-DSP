#include "StagedRoomCorrectionComponent.h"
#include "Audio/Engine/AudioEngine.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Common/MeasurementResultPlotModel.h"
#include "UiTheme.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
using namespace measurements;
using namespace measurement_ui;
juce::String pageTitle (RoomCorrectionStage stage)
{
    return stage == RoomCorrectionStage::subIntegration ? juce::String::fromUTF8("SUB 통합")
         : stage == RoomCorrectionStage::crossover ? juce::String::fromUTF8("크로스오버") : juce::String::fromUTF8("타깃 응답 설계");
}
juce::String displayStageStatus (const juce::String& raw)
{
    // Translate owned session messages at the display boundary; retain raw diagnostics.
    if (raw == "Output gain, EQ, layout or transport timing changed. Preview reflects current gain; generate the stage again before continuing.") return juce::String::fromUTF8 ("출력 게인, EQ, 배치 또는 전송 타이밍이 바뀌었습니다. 미리보기는 현재 게인을 반영합니다. 계속하려면 이 단계를 다시 생성하세요.");
    if (raw == "Output delay changed during calculation. Generate again.") return juce::String::fromUTF8 ("계산 중 출력 지연이 바뀌었습니다. 다시 생성하세요.");
    if (raw == "Updating full Channel + LFE prediction for current Output delays...") return juce::String::fromUTF8 ("현재 출력 지연으로 채널 + LFE 전체 예측을 갱신하는 중...");
    if (raw == "Output settings changed during prediction. Generate again.") return juce::String::fromUTF8 ("예측 중 출력 설정이 바뀌었습니다. 다시 생성하세요.");
    if (raw == "Full prediction updated for current Output delays.") return juce::String::fromUTF8 ("현재 출력 지연으로 전체 예측을 갱신했습니다.");
    if (raw == "Prediction failed. Generate again before exporting.") return juce::String::fromUTF8 ("예측에 실패했습니다. 내보내기 전에 다시 생성하세요.");
    if (raw == "Generate a current correction and prediction before exporting.") return juce::String::fromUTF8 ("내보내기 전에 현재 설정으로 보정과 예측을 생성하세요.");
    if (raw == "Output settings changed. Generate the prediction again before exporting.") return juce::String::fromUTF8 ("출력 설정이 바뀌었습니다. 내보내기 전에 예측을 다시 생성하세요.");
    if (raw == "Exporting predicted measurement WAV...") return juce::String::fromUTF8 ("예측 측정 WAV를 내보내는 중...");
    if (raw == "Settings changed. Generate filter calculates every output and shows predicted responses.") return juce::String::fromUTF8 ("설정이 바뀌었습니다. 필터 생성을 누르면 모든 출력을 계산하고 예측 응답을 표시합니다.");
    if (raw == "Calculation cancelled. Settings and measurements are preserved.") return juce::String::fromUTF8 ("계산을 취소했습니다. 설정과 측정값은 유지됩니다.");
    if (raw == "A single SUB needs no integration. Continue to Crossover.") return juce::String::fromUTF8 ("SUB가 1개이면 통합이 필요하지 않습니다. 크로스오버로 계속하세요.");
    if (raw == "Integrate the SUB outputs first, then return to Crossover.") return juce::String::fromUTF8 ("먼저 SUB 출력을 통합한 다음 크로스오버로 돌아오세요.");
    if (raw == "Generate the acoustic crossover first, then continue to Correction.") return juce::String::fromUTF8 ("먼저 음향 크로스오버를 생성한 다음 보정으로 계속하세요.");
    if (raw == "Output timing changed. Re-measure Speaker/SUB responses before generating correction; old alignment delays are preserved.") return juce::String::fromUTF8 ("출력 타이밍이 바뀌었습니다. 보정을 생성하기 전에 스피커/SUB 응답을 다시 측정하세요. 기존 정렬 지연은 유지됩니다.");
    if (raw == "The measurement or output settings changed during calculation. Generate again.") return juce::String::fromUTF8 ("계산 중 측정값이나 출력 설정이 바뀌었습니다. 다시 생성하세요.");
    if (raw == "Could not generate this stage.") return juce::String::fromUTF8 ("이 단계를 생성하지 못했습니다.");
    if (raw == "Generate a current stage before setting Output delays.") return juce::String::fromUTF8 ("출력 지연을 설정하기 전에 현재 설정으로 이 단계를 생성하세요.");
    if (raw == "Calculated delays are now the Output Delay values. Gain is unchanged.") return juce::String::fromUTF8 ("계산한 지연을 출력 지연에 반영했습니다. 게인은 유지됩니다.");
    if (raw == "Generate the full Correction stage before applying the combined filters.") return juce::String::fromUTF8 ("합성 필터를 적용하기 전에 전체 보정 단계를 생성하세요.");
    if (raw == "Output topology is unavailable.") return juce::String::fromUTF8 ("출력 구성을 사용할 수 없습니다.");
    if (raw == "Could not create the filter directory.") return juce::String::fromUTF8 ("필터 폴더를 만들지 못했습니다.");
    if (raw == "Wait for the pending output installation to finish.") return juce::String::fromUTF8 ("대기 중인 출력 필터 설치가 끝날 때까지 기다리세요.");
    if (raw == "Combined Crossover x Correction filters pending. Output Gain stays user-owned; alignment uses Output Delay.") return juce::String::fromUTF8 ("크로스오버 x 보정 합성 필터가 적용 대기 중입니다. 출력 게인은 사용자 설정을 유지하며, 정렬에는 출력 지연을 사용합니다.");
    if (raw.startsWith ("Prediction export failed: ")) return juce::String::fromUTF8 ("예측 내보내기 실패: ") + raw.substring (26);
    if (raw.startsWith ("Filters calculated, but Output delays could not be set: ")) return juce::String::fromUTF8 ("필터는 계산했지만 출력 지연을 설정하지 못했습니다: ") + raw.substring (56);
    const auto exportPrefix = juce::String ("Exported full predicted responses: ");
    const auto exportSuffix = juce::String (". WAV retains acquisition scale; use the same sweep level for comparison.");
    if (raw.startsWith (exportPrefix) && raw.endsWith (exportSuffix))
        return juce::String::fromUTF8 ("전체 예측 응답을 내보냈습니다: ")
            + raw.substring (exportPrefix.length(), raw.length() - exportSuffix.length())
            + juce::String::fromUTF8 (". WAV는 측정 스케일을 유지합니다. 비교할 때 같은 스윕 레벨을 사용하세요.");
    const auto missingPrefix = juce::String ("Measure every Speaker/SUB at this microphone position first (missing Output ");
    if (raw.startsWith (missingPrefix) && raw.endsWith (")."))
        return juce::String::fromUTF8 ("먼저 이 마이크 위치에서 모든 스피커/SUB를 측정하세요 (누락된 출력 ")
            + raw.substring (missingPrefix.length(), raw.length() - 2) + ").";
    const std::array<juce::String, 3> stages { "SUB integration", "Crossover", "Correction" };
    const std::array<juce::String, 3> titles { juce::String::fromUTF8 ("SUB 통합"), juce::String::fromUTF8 ("크로스오버"), juce::String::fromUTF8 ("보정") };
    const auto readySuffix = juce::String (" ready. Alignment is stored in Output Delay. ");
    for (size_t i = 0; i < stages.size(); ++i)
    {
        if (raw == "Generating " + stages[i] + " for all outputs...")
            return titles[i] + juce::String::fromUTF8 (" 단계의 모든 출력을 생성하는 중...");
        const auto readyPrefix = stages[i] + readySuffix;
        if (raw.startsWith (readyPrefix))
        {
            auto warning = raw.substring (readyPrefix.length());
            const auto guidance = i == 1 ? juce::String (" Continue to Correction for full-band correction.")
                : i == 0 ? juce::String (" Continue to Crossover. User gains are unchanged.") : juce::String();
            if (guidance.isNotEmpty() && warning.endsWith (guidance))
                warning = warning.dropLastCharacters (guidance.length())
                    + (i == 1 ? juce::String::fromUTF8 (" 전 대역 보정을 하려면 보정으로 계속하세요.")
                              : juce::String::fromUTF8 (" 크로스오버로 계속하세요. 사용자 게인은 유지됩니다."));
            return titles[i] + juce::String::fromUTF8 (" 준비 완료. 정렬 값은 출력 지연에 저장되었습니다. ") + warning;
        }
    }
    return raw;
}
void logarithmicRange (juce::Slider& slider, double minimum, double maximum)
{
    slider.setNormalisableRange (juce::NormalisableRange<double> (minimum, maximum,
        [] (double a, double b, double p) { return a * std::pow (b / a, p); },
        [] (double a, double b, double v) { return std::log (v / a) / std::log (b / a); }));
}
MagnitudePreviewSeries magnitudeSeries (const std::vector<double>& frequencies,
                                      const std::vector<std::complex<double>>& values, double gainDb = 0)
{
    MagnitudePreviewSeries result;
    const auto count = std::min (frequencies.size(), values.size());
    // Display sampling follows the logarithmic axis, so a long FFT does not
    // reduce the entire bass/crossover region to a handful of linear-Hz points.
    if(count<2)return result;
    const auto end=frequencies.begin()+(ptrdiff_t)count;
    const auto lastHz=std::min(22000.0,frequencies[count-1]);
    size_t previous=count;
    for(int point=0;point<=2048 && lastHz>10;++point)
    {
        const auto hz=10*std::pow(lastHz/10,point/2048.0);
        const auto at=std::lower_bound(frequencies.begin(),end,hz);
        const auto index=std::min(count-1,(size_t)(at-frequencies.begin()));
        if(index==previous)continue;
        previous=index;
        result.frequenciesHz.push_back(frequencies[index]);
        result.rawValuesDb.push_back(20*std::log10(std::max(1.e-12,std::abs(values[index])))+gainDb);
    }
    return result;
}
std::complex<double> sampleResponse (const RoomCorrectionSystemResponse& response, double frequency)
{
    const auto count = std::min (response.frequenciesHz.size(), response.correctedComplex.size());
    if (count == 0) return {};
    const auto end = response.frequenciesHz.begin() + (ptrdiff_t) count;
    const auto at = std::lower_bound (response.frequenciesHz.begin(), end, frequency);
    if (at == response.frequenciesHz.begin()) return response.correctedComplex.front();
    if (at == end) return response.correctedComplex[count - 1];
    const auto i = (size_t) (at - response.frequenciesHz.begin());
    const auto span = response.frequenciesHz[i] - response.frequenciesHz[i - 1];
    const auto fraction = span > 0 ? (frequency - response.frequenciesHz[i - 1]) / span : 0;
    return response.correctedComplex[i - 1] * (1 - fraction) + response.correctedComplex[i] * fraction;
}
juce::String outputSeriesId (int output, bool predicted)
{
    return "stage-output-" + juce::String (output) + (predicted ? "-predicted" : "-measured");
}
}

StagedRoomCorrectionComponent::StagedRoomCorrectionComponent (
    std::shared_ptr<RoomCorrectionStageSession> sessionToUse, RoomCorrectionStage stageToUse)
    : session (std::move (sessionToUse)), stage (stageToUse), hardware (session->routing, session->engine)
{
    addAndMakeVisible (hardware); addAndMakeVisible (plot);
    if(stage==RoomCorrectionStage::correction)
    {
        support.onBoundary=[this](double hz){plot.setSupportBoundary(hz);};
        addAndMakeVisible(support);
    }
    hardware.setComponentID ("stageHardwareOutputs"); plot.setComponentID ("stageResponsePlot");
    hardware.onPreferredHeightChanged = [this] { resized(); if (sizeChanged) sizeChanged(); };
    hardware.onOutputSelected = [this] (int output)
    {
        selectedOutput = output;
        hardware.setHighlightedOutputIndex (output);
        plot.setSelectedSeriesId (outputSeriesId (output, false));
        plot.setHighlightedSeriesId (outputSeriesId (output, true));
    };
    plot.setMode (MeasurementResultPlotComponent::Mode::magnitude);
    plot.setMagnitudeHandleCommitOnRelease (true);
    plot.setMagnitudeSmoothing (session->displaySmoothing());
    plot.setMagnitudeSmoothingSelectorVisible (true);
    plot.onMagnitudeSmoothingChanged = [this] (auto mode) { session->setDisplaySmoothing (mode); };
    plot.setMagnitudeHandlePreviewCallback ([this] (const auto& id, double hz, std::optional<double> db)
    { handleTargetEdit (id, hz, db, false); });
    // A fixed display envelope does not chase the target while it is dragged.
    plot.setMagnitudeAutomaticRangeLimits ({ -120.0, 30.0 });
    for (auto* label : { &lowLabel, &boostLabel, &delayLabel, &crossoverLabel, &orderLabel, &targetLabel, &statusLabel })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setFont (juce::FontOptions (label == &statusLabel ? ui::secondaryFontSize : 18.0f));
    }
    statusLabel.setJustificationType (juce::Justification::topLeft);
    statusLabel.setMinimumHorizontalScale (1.0f);
    for (auto* slider : { &low, &high, &boost, &delay, &frequency, &target })
    {
        addAndMakeVisible (*slider);
        slider->setSliderStyle (juce::Slider::LinearHorizontal);
        slider->setTextBoxStyle (juce::Slider::TextBoxRight, false, 82, 24);
        slider->setNumDecimalPlacesToDisplay (1);
        slider->onDragEnd = [this] { commit(); };
        slider->onValueChange = [this, slider]
        {
            if (syncing) return;
            previewTargets();
            if (! slider->isMouseButtonDown()) commit();
        };
    }
    low.setComponentID ("stageLowFrequency"); high.setComponentID ("stageHighFrequency");
    boost.setComponentID ("stageMaximumBoost"); delay.setComponentID ("stageDelaySearch");
    frequency.setComponentID ("stageCrossoverFrequency"); target.setComponentID ("stageTargetLevel");
    logarithmicRange (low, 10, 20000); logarithmicRange (high, 20, 21600);
    logarithmicRange (frequency, 20, 1000);
    for (auto* limit : { &low, &high })
    {
        limit->textFromValueFunction = [] (double hz)
        {
            const juce::String digits (juce::roundToInt (hz));
            const int split = digits.length() - 3;
            return split > 0 ? digits.substring (0, split) + "," + digits.substring (split) : digits;
        };
        limit->valueFromTextFunction = [] (const juce::String& text) { return text.removeCharacters (",").getDoubleValue(); };
        limit->setTextValueSuffix (" Hz");
    }
    frequency.setTextValueSuffix (" Hz");
    boost.setRange (0, 12, 0.1); boost.setTextValueSuffix (" dB");
    delay.setRange (5, 250, 1); delay.setTextValueSuffix (" ms");
    target.setRange (-120, 30, 0.1); target.setTextValueSuffix (" dB");
    addAndMakeVisible (order); order.setComponentID ("stageCrossoverOrder");
    for (const auto value : { 2, 4, 6, 8 }) order.addItem ("LR" + juce::String (value), value);
    order.onChange = [this] { if (! syncing) commit(); };
    for (auto* button : { &generate, &apply, &next, &cancel, &useDelay, &exportPrediction })
    {
        addAndMakeVisible (*button);
    }
    ui::stylePrimaryButton (generate);
    for (auto* button : { &next, &cancel, &exportPrediction })
        ui::styleSecondaryButton (*button);
    generate.setTooltip (stage == RoomCorrectionStage::correction
        ? juce::String::fromUTF8("보정 필터와 예측 응답을 계산합니다. 합성 필터를 설치하려면 출력에 적용을 선택하세요.")
        : juce::String::fromUTF8("이 단계를 계산하고 정렬 값을 출력 지연에 저장합니다. 합성 출력 필터를 준비하려면 보정으로 계속하세요."));
    apply.setTooltip (juce::String::fromUTF8("생성한 크로스오버와 보정의 합성 필터를 하드웨어 출력에 설치합니다."));
    useDelay.setTooltip (juce::String::fromUTF8("출력 지연을 이 단계에서 계산한 값으로 바꿉니다. 출력 게인은 유지됩니다."));
    cancel.setTooltip (juce::String::fromUTF8("현재 계산을 취소합니다. 설정과 측정값은 유지됩니다."));
    generate.setComponentID ("stageGenerate"); apply.setComponentID ("stageApply");
    next.setComponentID ("stageNext"); cancel.setComponentID ("stageCancel"); useDelay.setComponentID ("stageUseDelays");
    exportPrediction.setComponentID ("stageExportPrediction");
    exportPrediction.onClick = [this] { session->choosePredictionExport(); };
    generate.onClick = [this] { commit(); session->generate (stage); };
    apply.onClick = [this] { session->apply(); };
    cancel.onClick = [this] { session->cancel(); };
    useDelay.onClick = [this] { session->useDelays (stage); };
    next.onClick = [this]
    {
        if (ui::usesCanonicalNavigation(*this) || ! onNavigate) return;
        if (stage != RoomCorrectionStage::crossover) onNavigate (RoomCorrectionStage::crossover);
        else if (session->subCount() > 1 && ! session->isCurrent (RoomCorrectionStage::subIntegration) && ! session->subRecipeReady)
            onNavigate (RoomCorrectionStage::subIntegration);
        else if (session->isCurrent (RoomCorrectionStage::crossover) || session->crossoverRecipeReady)
            onNavigate (RoomCorrectionStage::correction);
    };
    session->addChangeListener (this);
    ui::applyThemeRecursively (*this);
    // The first paint can precede visibilityChanged, including during offscreen review.
    refresh();
}
StagedRoomCorrectionComponent::~StagedRoomCorrectionComponent()
{
    cancelPendingUpdate(); session->removeChangeListener (this);
}
void StagedRoomCorrectionComponent::activatePage() { triggerAsyncUpdate(); }
void StagedRoomCorrectionComponent::visibilityChanged() { if (isShowing()) activatePage(); }
void StagedRoomCorrectionComponent::changeListenerCallback (juce::ChangeBroadcaster*) { triggerAsyncUpdate(); }
void StagedRoomCorrectionComponent::handleAsyncUpdate() { if (isShowing()) refresh(); }

int StagedRoomCorrectionComponent::getPreferredContentHeight (int width) const noexcept
{
    const bool wide=width>=740;
    const int graph=width<1030?344:width<1200?400:500;
    const int console=hardware.getPreferredContentHeight(wide?218:width-8);
    const int response=graph+(stage==RoomCorrectionStage::correction?110:0);
    return 76+(wide?std::max(response,console):response+18+console)+32
          +(stage==RoomCorrectionStage::crossover?860:700);
}
void StagedRoomCorrectionComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour()); g.setColour (ui::textColour());
    g.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    xtc::ui::drawText (g, pageTitle (stage), 4, 4, getWidth() - 8, 26, juce::Justification::left, false);
    g.setFont (juce::FontOptions (ui::bodyFontSize));
    const auto description = stage == RoomCorrectionStage::subIntegration
        ? juce::String::fromUTF8("설정한 출력 게인으로 SUB 출력을 정렬한 다음 크로스오버로 계속하세요.")
        : stage == RoomCorrectionStage::crossover
        ? juce::String::fromUTF8("L/R 벡터 평균과 통합 LFE 응답을 비교합니다. 먼저 음향 크로스오버를 생성하세요.")
        : juce::String::fromUTF8("각 크로스오버 응답에서 시작합니다. 고역은 분리한 직접음 응답으로 공통 필터를 설계하며, 최종 예측에는 실내 반사가 포함됩니다.");
    xtc::ui::drawFittedText (g, description, 4, 30, getWidth() - 8, 36, juce::Justification::centredLeft, 2);
}
void StagedRoomCorrectionComponent::resized()
{
    const bool canonical=ui::usesCanonicalNavigation(*this);next.setVisible(!canonical);
    const auto base=statusLabel.getProperties().getWithDefault("sparc.stageStatus",juce::String{}).toString();
    const bool needsSubs=next.getButtonText().contains("SUB");
    const auto destination=stage!=RoomCorrectionStage::crossover?juce::String::fromUTF8("크로스오버"):needsSubs?juce::String::fromUTF8("저역 보정"):juce::String::fromUTF8("타깃 응답");
    statusLabel.setText(base+(canonical?juce::String::fromUTF8("\n다음 작업은 상단 탭의 ")+destination+juce::String::fromUTF8("에서 계속하세요."):juce::String{}),juce::dontSendNotification);
    const auto width = std::max (0, getWidth() - 8);
    const bool wide=getWidth()>=740;
    const int graphHeight=getWidth()<1030?344:getWidth()<1200?400:500;
    const int consoleWidth=wide?218:width;
    const int consoleHeight=hardware.getPreferredContentHeight(consoleWidth);
    plot.setBounds(4,76,wide?width-consoleWidth-14:width,graphHeight);
    int bottom=plot.getBottom();
    if(stage==RoomCorrectionStage::correction)
    {
        support.setBounds(4,bottom+12,plot.getWidth(),98);
        bottom=support.getBottom();
        juce::StringArray names;
        for(int i=0;i<session->routing.getHardwareOutputCount();++i)
        {
            const auto role=session->routing.getHardwareOutputRole(i);
            const auto name=session->routing.activeSpeakerPosition(i);
            if((role==OutputRole::speaker || role==OutputRole::lfe) && name.isNotEmpty())
                names.addIfNotAlreadyThere(name);
        }
        support.update(names);
    }
    hardware.setBounds(wide?getWidth()-consoleWidth-4:4,wide?76:bottom+18,consoleWidth,consoleHeight);
    const int editorHeight=stage==RoomCorrectionStage::crossover?860:700;
    const int controlWidth=wide?324:width;
    juce::Rectangle<int> controls(getWidth()-controlWidth-4,std::max(bottom,hardware.getBottom())+32,controlWidth,editorHeight);
    const auto row = [&controls] (juce::Label& label, juce::Component& control)
    {
        label.setBounds (controls.removeFromTop (24)); control.setBounds (controls.removeFromTop (40)); controls.removeFromTop (8);
    };
    lowLabel.setBounds (controls.removeFromTop (24));
    low.setBounds (controls.removeFromTop (40)); high.setBounds (controls.removeFromTop (40)); controls.removeFromTop (8);
    if (stage != RoomCorrectionStage::subIntegration) row (boostLabel, boost);
    if (stage != RoomCorrectionStage::correction)
    {
        row (delayLabel, delay);
        if(stage==RoomCorrectionStage::crossover){row (crossoverLabel, frequency); row (orderLabel, order);}
    }
    if(stage!=RoomCorrectionStage::subIntegration)row (targetLabel, target);
    for (auto* button : { &generate, &useDelay, &apply, &exportPrediction, &next, &cancel })
        if (button->isVisible()) { button->setBounds (controls.removeFromTop (40)); controls.removeFromTop (6); }
    // Use the space below the graph so the guidance stays above the fold.
    if (stage == RoomCorrectionStage::correction && getWidth() >= 900)
    {
        const int height = ui::calculateEditorHeight (statusLabel.getText(), controls.getX()-20,
                                                      statusLabel.getFont(), 64, 12, editorHeight - 36);
        statusLabel.setBounds (plot.getX(), bottom+32, controls.getX()-20, height);
    }
    else
        statusLabel.setBounds (controls);
}
void StagedRoomCorrectionComponent::commit()
{
    if (syncing) return;
    auto& settings = stage == RoomCorrectionStage::correction ? session->settings.correction : session->settings.crossover;
    auto& targetDb = stage == RoomCorrectionStage::correction ? session->settings.fullRangeTarget.targetLevelDb : session->settings.targetLevelDb;
    const auto lo = std::min (low.getValue(), high.getValue() - 1.0);
    const auto hi = std::max (high.getValue(), lo + 1.0);
    const auto orderValue = order.getSelectedId();
    const auto commonChanged = settings.correctionLowHz != lo || settings.correctionHighHz != hi
        || settings.maximumBoostDb != boost.getValue() || targetDb != target.getValue();
    const auto crossoverChanged = stage != RoomCorrectionStage::correction
        && (session->settings.alignment.searchRangeMs != delay.getValue()
            || settings.crossoverFrequencyHz != frequency.getValue() || settings.linkwitzRileyOrder != orderValue);
    if (! commonChanged && ! crossoverChanged) return;
    settings.correctionLowHz = lo; settings.correctionHighHz = hi;
    settings.maximumBoostDb = boost.getValue(); targetDb = target.getValue();
    if (stage != RoomCorrectionStage::correction)
    {
        session->settings.alignment.searchRangeMs = delay.getValue();
        settings.crossoverFrequencyHz = frequency.getValue(); settings.linkwitzRileyOrder = orderValue;
    }
    plot.requestPreserveViewForNextDataChange();
    session->settingsChanged (stage);
}
void StagedRoomCorrectionComponent::refresh()
{
    next.setVisible(!ui::usesCanonicalNavigation(*this));
    plot.setMagnitudeSmoothing (session->displaySmoothing());
    if (shownRevision == session->displayRevision) return;
    const juce::ScopedValueSetter<bool> guard (syncing, true);
    const auto& settings = stage == RoomCorrectionStage::correction ? session->settings.correction : session->settings.crossover;
    low.setValue (settings.correctionLowHz, juce::dontSendNotification); high.setValue (settings.correctionHighHz, juce::dontSendNotification);
    boost.setValue (settings.maximumBoostDb, juce::dontSendNotification);
    delay.setValue (session->settings.alignment.searchRangeMs, juce::dontSendNotification);
    frequency.setValue (session->settings.crossover.crossoverFrequencyHz, juce::dontSendNotification);
    order.setSelectedId (session->settings.crossover.linkwitzRileyOrder, juce::dontSendNotification);
    target.setValue (stage == RoomCorrectionStage::correction ? session->settings.fullRangeTarget.targetLevelDb : session->settings.targetLevelDb,
                     juce::dontSendNotification);
    const auto full = stage == RoomCorrectionStage::correction;
    for (auto* component : std::array<juce::Component*, 6> { &delayLabel, &delay, &crossoverLabel, &frequency, &orderLabel, &order })
        component->setVisible (! full);
    if(stage==RoomCorrectionStage::subIntegration){
        for(auto* control:std::array<juce::Component*,8>{&boostLabel,&boost,&targetLabel,&target,&crossoverLabel,&frequency,&orderLabel,&order})control->setVisible(false);
        lowLabel.setText(juce::String::fromUTF8("통합 대역 (Hz)"),juce::dontSendNotification);
    }
    const auto current = session->isCurrent (stage);
    // Calculation and installation are distinct steps. Emphasise the next
    // eligible step; restoring a computed delay is a secondary action.
    const auto role=[](juce::TextButton& button,ui::ButtonRole value)
    {
        if((int)button.getProperties()["sparc.buttonRole"]!=(int)value)ui::styleButton(button,value);
    };
    const bool installationNext=stage==RoomCorrectionStage::correction&&current;
    role(generate,installationNext?ui::ButtonRole::secondary:ui::ButtonRole::primary);
    role(apply,installationNext?ui::ButtonRole::primary:ui::ButtonRole::secondary);
    role(useDelay,ui::ButtonRole::secondary);
    const auto needsSubs = session->subCount() > 1 && ! session->isCurrent (RoomCorrectionStage::subIntegration) && ! session->subRecipeReady;
    generate.setEnabled (! session->busy && (stage != RoomCorrectionStage::subIntegration || session->subCount() > 1)
        && (stage != RoomCorrectionStage::crossover || ! needsSubs)
        && (! full || session->isCurrent (RoomCorrectionStage::crossover) || session->crossoverRecipeReady));
    apply.setVisible (full); apply.setEnabled (! session->busy && current);
    exportPrediction.setVisible (full);
    const auto correctionResult = session->result (RoomCorrectionStage::correction);
    exportPrediction.setEnabled (! session->busy && current && correctionResult
        && correctionResult->prediction && correctionResult->prediction->valid && session->isPredictionCurrent());
    exportPrediction.setTooltip (juce::String::fromUTF8("실내 반사를 포함한 전체 최종 예측 임펄스 응답을 내보냅니다. 레벨 정규화는 하지 않습니다."));
    useDelay.setEnabled (! session->busy && current);
    cancel.setVisible (session->busy);
    next.setButtonText (stage == RoomCorrectionStage::subIntegration ? (session->subCount() <= 1 ? juce::String::fromUTF8("크로스오버로 건너뛰기") : juce::String::fromUTF8("크로스오버로 계속"))
        : full ? juce::String::fromUTF8("크로스오버로 돌아가기") : needsSubs ? juce::String::fromUTF8("SUB 출력 통합") : juce::String::fromUTF8("보정으로 계속"));
    next.setEnabled (! session->busy && (stage != RoomCorrectionStage::crossover || needsSubs || current || session->crossoverRecipeReady));
    statusLabel.setText (stage == RoomCorrectionStage::subIntegration && session->subCount() <= 1
        ? juce::String::fromUTF8("SUB가 0개 또는 1개이면 통합이 필요하지 않습니다. 크로스오버로 건너뛰세요.")
        : session->status.isNotEmpty() ? displayStageStatus (session->status)
        : full && (! session->crossover || ! session->crossover->valid)
            ? juce::String::fromUTF8("보정 기준 응답을 보려면 먼저 크로스오버를 생성하세요. 원본 측정값은 측정과 크로스오버 화면에 유지됩니다.")
            : juce::String::fromUTF8("공통 설정을 조정한 다음 필터를 생성해 모든 예측 응답을 비교하세요."),
                         juce::dontSendNotification);
    statusLabel.getProperties().set("sparc.stageStatus",statusLabel.getText());
    hardware.refreshFromRouting(); refreshPlot();resized();
    shownRevision = session->displayRevision; resized();
}

std::vector<MeasurementPlotSeries> StagedRoomCorrectionComponent::buildPlotSeries (double& sampleRate) const
{
    const auto snapshot = session->workspace->snapshot();
    const auto routing = session->engine.getRoutingState();
    const auto generated = session->result (stage);
    const auto& settings = stage == RoomCorrectionStage::correction ? session->settings.correction : session->settings.crossover;
    const auto targetDb = stage == RoomCorrectionStage::correction ? session->settings.fullRangeTarget.targetLevelDb : session->settings.targetLevelDb;
    std::vector<MeasurementPlotSeries> series;
    std::vector<double> gains;
    for (const auto& output : routing.outputChannels) gains.push_back (output.dsp.gainDb);
    auto calibration = std::make_shared<const measurements::MicrophoneCalibrationState> (snapshot.microphoneCalibration);
    constexpr std::array<juce::uint32, 7> colours { 0xff398aa0, 0xffcd784c, 0xff8b70b3, 0xff4c9c79, 0xffb28d40, 0xffb15f80, 0xff648ccc };
    sampleRate = 48000;
    if (stage != RoomCorrectionStage::correction)
    for (const auto& path : snapshot.measurements.pathsInDisplayOrder())
    {
        if (path.key.target.domain != MeasurementTargetDomain::hardwareOutput
            || path.key.receiver != MeasurementReceiverRole::omnidirectionalMicrophone
            || ! juce::isPositiveAndBelow (path.routingOutputIndex, (int) routing.outputChannels.size())) continue;
        const auto outputIndex = path.routingOutputIndex;
        const auto& config = routing.outputChannels[(size_t) outputIndex];
        const auto isSub = config.role == OutputRole::lfe;
        if (config.role != OutputRole::speaker && ! isSub) continue;
        // Keep each SUB measurement visible before generation, including a single SUB
        // that skips integration. The generated LFE sum is an additional comparison.
        if (stage == RoomCorrectionStage::subIntegration && ! isSub) continue;
        const auto name = config.speakerPosition.isNotEmpty() ? config.speakerPosition : juce::String::fromUTF8("출력 ") + juce::String (outputIndex + 1);
        auto item = buildMeasurementPathPlotSeries (path, { name + juce::String::fromUTF8(" 측정값"), juce::Colour (colours[(size_t) outputIndex % colours.size()]), outputIndex == selectedOutput, false }).series;
        item.stableId = outputSeriesId (outputIndex, false); item.visible = true;
        item.analysisContextRevision = snapshot.measurementContextRevision;
        item.followOutputGain = true; item.outputGainDb = config.dsp.gainDb;
        item.microphoneCalibration = calibration;
        item.applyMicrophoneFrequencyResponse = snapshot.microphoneCalibration.applyFrequencyResponse;
        series.push_back (std::move (item)); sampleRate = path.sampleRate;
    }
    const auto add = [&] (juce::String id, juce::String name, juce::Colour colour, MagnitudePreviewSeries values, bool analyticTarget = false)
    {
        MeasurementPlotSeries item;
        item.stableId = std::move (id); item.name = std::move (name); item.colour = colour;
        item.precomputedMagnitude = std::move (values); item.analysisRevision = session->displayRevision;
        item.analysisContextRevision = snapshot.measurementContextRevision; item.highlighted = true;
        item.bypassMagnitudeSmoothing = analyticTarget; series.push_back (std::move (item));
    };
    if (stage == RoomCorrectionStage::correction && session->crossover && session->crossover->valid)
    {
        for (const auto& output : session->crossover->outputs)
        {
            const auto gain = juce::isPositiveAndBelow (output.outputIndex, (int) gains.size())
                ? gains[(size_t) output.outputIndex] : output.userGainDb;
            add (outputSeriesId (output.outputIndex, false), output.speakerPosition + juce::String::fromUTF8(" 크로스오버 기준 응답"),
                 juce::Colour (colours[(size_t) std::max (0, output.outputIndex) % colours.size()]),
                 magnitudeSeries (output.predicted.frequenciesHz, output.predicted.correctedComplex, gain - output.userGainDb));
            if (output.measurement.sampleRate > 0) sampleRate = output.measurement.sampleRate;
        }
    }
    if (generated && generated->valid)
    {
        bool gainChanged = false;
        for (const auto& output : generated->outputs)
        {
            const auto gain = juce::isPositiveAndBelow (output.outputIndex, (int) gains.size()) ? gains[(size_t) output.outputIndex] : output.userGainDb;
            gainChanged = gainChanged || gain != output.userGainDb
                || (juce::isPositiveAndBelow(output.outputIndex,(int)routing.outputChannels.size()) && routing.outputChannels[(size_t)output.outputIndex].dsp.delayMs != output.mixDelayMs);

            if (stage == RoomCorrectionStage::subIntegration && output.measurement.outputRole != OutputRole::lfe) continue;
            add (outputSeriesId (output.outputIndex, true), output.speakerPosition + (stage == RoomCorrectionStage::correction ? juce::String::fromUTF8(" 최종 전체 응답") : juce::String::fromUTF8(" 예측값")),
                 juce::Colour (colours[(size_t) std::max (0, output.outputIndex) % colours.size()]).brighter (0.2f),
                 magnitudeSeries (output.predicted.frequenciesHz, output.predicted.correctedComplex, gain - output.userGainDb));
            if (stage == RoomCorrectionStage::correction && ! output.directSoundFrequenciesHz.empty()
                && output.directSoundFrequenciesHz.size() == output.directSoundMagnitudeDb.size())
                add ("stage-output-" + juce::String (output.outputIndex) + "-direct-design",
                     output.speakerPosition + juce::String::fromUTF8(" 직접음 고역 (설계용)"),
                     juce::Colour (colours[(size_t) std::max (0, output.outputIndex) % colours.size()]).withAlpha (0.65f),
                     { output.directSoundFrequenciesHz, output.directSoundMagnitudeDb });
        }
        if (stage == RoomCorrectionStage::correction && generated->prediction && generated->prediction->valid && session->isPredictionCurrent())
        {
            const auto& prediction = *generated->prediction;
            for (const auto& channel : prediction.channels)
            {
                auto values=magnitudeSeries (prediction.frequenciesHz, channel.complexResponse);
                for(size_t i=0;i<values.frequenciesHz.size();++i)
                    values.rawValuesDb[i]+=snapshot.microphoneCalibration.effectiveFrequencyCorrectionDbAt(values.frequenciesHz[i]);
                add ("stage-channel-" + juce::String (channel.programBusIndex) + "-final",
                     channel.label + juce::String::fromUTF8(" (전체 예측)"),
                     juce::Colour (colours[(size_t) std::max (0, channel.programBusIndex) % colours.size()]).brighter (0.4f), std::move(values));
            }
            if (prediction.sampleRate > 0) sampleRate = prediction.sampleRate;
        }
        if (stage != RoomCorrectionStage::correction)
        {
            auto lfe = generated->integratedLfe, main = generated->mainAverage, sum = generated->combined;
            if (gainChanged)
            {
                const auto count = generated->frequenciesHz.size();
                lfe.assign (count, {}); main.assign (count, {}); sum.assign (count, {});
                for (const auto& output : generated->outputs)
                {
                    const auto gain = juce::isPositiveAndBelow (output.outputIndex, (int) gains.size()) ? gains[(size_t) output.outputIndex] : output.userGainDb;
                    const auto scale = std::pow (10.0, (gain - output.userGainDb) / 20.0);
                    const auto mask = outputSourceInputMask (output.predicted.source);
                    const auto lfeWeight = 0.5 * ((mask & 1U ? 1 : 0) + (mask & 2U ? 1 : 0));
                    for (size_t i = 0; i < count; ++i)
                    {
                        const auto extraDelay = juce::isPositiveAndBelow(output.outputIndex,(int)routing.outputChannels.size())
                            ? routing.outputChannels[(size_t)output.outputIndex].dsp.delayMs-output.mixDelayMs : 0.0;
                        const auto value = sampleResponse (output.predicted, generated->frequenciesHz[i]) * scale
                            * std::polar(1.0,-juce::MathConstants<double>::twoPi*generated->frequenciesHz[i]*extraDelay*.001);
                        if (output.measurement.outputRole == OutputRole::lfe) lfe[i] += value * lfeWeight;
                        else if (output.speakerPosition == "FL" || output.speakerPosition == "FR") main[i] += 0.5 * value;
                    }
                }
                for (size_t i = 0; i < count; ++i) sum[i] = main[i] + lfe[i];
            }
            if (session->subCount() > 0)
                add ("stage-integrated-lfe", juce::String::fromUTF8("통합 LFE"), juce::Colour (0xff9872c0), magnitudeSeries (generated->frequenciesHz, lfe));
            if (stage != RoomCorrectionStage::subIntegration)
            {
                add ("stage-main-average", juce::String::fromUTF8("L/R 벡터 평균"), juce::Colour (0xff319cbb), magnitudeSeries (generated->frequenciesHz, main));
                add ("stage-combined", juce::String::fromUTF8("L/R 평균 + LFE"), juce::Colour (0xffb08d25), magnitudeSeries (generated->frequenciesHz, sum));
            }
        }
    }
    // An analytic target by itself is not a measured response.
    if(series.empty())return series;
    const auto addTarget = [&] (CrossoverType type, const char* id, juce::String name, juce::Colour colour)
    {
        MagnitudePreviewSeries curve;
        for (int bin = 0; bin < 256; ++bin)
        {
            const auto hz = 10 * std::pow (std::min (22000.0, sampleRate * 0.45) / 10, bin / 255.0);
            curve.frequenciesHz.push_back (hz);
            curve.rawValuesDb.push_back (stage == RoomCorrectionStage::correction
                ? session->settings.fullRangeTarget.evaluateDb (hz, sampleRate, settings.correctionLowHz, settings.correctionHighHz)
                : technicalCorrectionTargetDb (hz, targetDb, type, settings.crossoverFrequencyHz, settings.linkwitzRileyOrder, sampleRate));
        }
        add (id, name, colour, std::move (curve), true);
    };
    if (stage == RoomCorrectionStage::correction)
        addTarget (CrossoverType::off, "stage-target", juce::String::fromUTF8("보정 목표"), juce::Colour (0xff53994f));
    else if(stage==RoomCorrectionStage::crossover)
    {
        if(session->subCount()>0)addTarget (CrossoverType::lowPass, "stage-lp-target", juce::String::fromUTF8("LFE 목표"), juce::Colour (0xff53994f));
        if (stage == RoomCorrectionStage::crossover)
            addTarget (session->subCount()>0 ? CrossoverType::highPass : CrossoverType::off, "stage-hp-target", juce::String::fromUTF8("스피커 목표"), juce::Colour (0xff419baa));
    }
    return series;
}

void StagedRoomCorrectionComponent::refreshPlot()
{
    double sampleRate = 48000;
    auto series = buildPlotSeries (sampleRate);
    if (shownRevision != 0) plot.requestPreserveViewForNextDataChange();
    plot.setPlotInput (std::move (series), sampleRate);
    plotSampleRate = sampleRate;
    plotHasSubs = session->subCount() > 0;
    previewTargets();
}

void StagedRoomCorrectionComponent::previewTargets()
{
    // Only a few 256-point analytic targets change during a drag. Measured
    // spectra, smoothed responses and their cached paths remain untouched.
    const auto sampleRate = plotSampleRate;
    const auto targetDb = target.getValue();
    const auto fc = frequency.getValue();
    const auto lrOrder = order.getSelectedId();
    const auto lowHz = std::min (low.getValue(), high.getValue() - 1);
    const auto highHz = std::max (high.getValue(), lowHz + 1);
    auto fullRangeTarget = session->settings.fullRangeTarget;
    fullRangeTarget.targetLevelDb = targetDb;
    const auto update = [&] (const char* id, CrossoverType type)
    {
        MagnitudePreviewSeries curve;
        curve.frequenciesHz.reserve (256); curve.rawValuesDb.reserve (256);
        for (int bin = 0; bin < 256; ++bin)
        {
            const auto hz = 10 * std::pow (std::min (22000.0, sampleRate * 0.45) / 10, bin / 255.0);
            curve.frequenciesHz.push_back (hz);
            curve.rawValuesDb.push_back (stage == RoomCorrectionStage::correction
                ? fullRangeTarget.evaluateDb (hz, sampleRate, lowHz, highHz)
                : technicalCorrectionTargetDb (hz, targetDb, type, fc, lrOrder, sampleRate));
        }
        plot.updateMagnitudeTarget (id, std::move (curve));
    };
    if (stage == RoomCorrectionStage::correction) update ("stage-target", CrossoverType::off);
    else if (stage == RoomCorrectionStage::crossover)
    {
        if (plotHasSubs) update ("stage-lp-target", CrossoverType::lowPass);
        update ("stage-hp-target", plotHasSubs ? CrossoverType::highPass : CrossoverType::off);
    }
    plot.setMagnitudeCorrectionRange ({ lowHz, highHz });
    std::vector<MagnitudePlotEditHandle> handles {
        { "stage-low", juce::String::fromUTF8("하한"), lowHz, std::nullopt, juce::Colour (0xffd59b45) },
        { "stage-high", juce::String::fromUTF8("상한"), highHz, std::nullopt, juce::Colour (0xffd59b45) },
        { "stage-level", juce::String::fromUTF8("레벨"), 1000, targetDb, juce::Colour (0xff53994f), true }
    };
    if (stage == RoomCorrectionStage::subIntegration) handles.pop_back();
    if (stage == RoomCorrectionStage::crossover)
    {
        handles.push_back ({ "stage-frequency", juce::String::fromUTF8("크로스오버"), fc, std::nullopt, juce::Colour (0xff419baa) });
        const auto hz = fc * 2;
        handles.push_back ({ "stage-order", juce::String::fromUTF8("기울기"), hz, technicalCorrectionTargetDb (hz, targetDb, CrossoverType::lowPass,
                            fc, lrOrder, sampleRate), juce::Colour (0xff9872c0) });
    }
    plot.setMagnitudeEditHandles (std::move (handles), [this] (const auto& id, double hz, std::optional<double> db)
    { handleTargetEdit (id, hz, db, true); });
}

void StagedRoomCorrectionComponent::handleTargetEdit (const juce::String& id, double hz,
                                                      std::optional<double> db, bool commitEdit)
{
    {
        const juce::ScopedValueSetter<bool> guard (syncing, true);
        if (id == "stage-low") low.setValue (std::min (hz, high.getValue() - 1), juce::dontSendNotification);
        else if (id == "stage-high") high.setValue (std::max (hz, low.getValue() + 1), juce::dontSendNotification);
        else if (id == "stage-level" && db) target.setValue (*db, juce::dontSendNotification);
        else if (id == "stage-frequency") frequency.setValue (hz, juce::dontSendNotification);
        else if (id == "stage-order" && db)
        {
            auto best = order.getSelectedId(); auto error = std::numeric_limits<double>::max();
            for (const auto candidate : { 2, 4, 6, 8 })
            {
                const auto distance = std::abs (*db - technicalCorrectionTargetDb (hz, target.getValue(), CrossoverType::lowPass,
                                                       frequency.getValue(), candidate, plotSampleRate));
                if (distance < error) { error = distance; best = candidate; }
            }
            order.setSelectedId (best, juce::dontSendNotification);
        }
    }
    previewTargets();
    if (commitEdit) commit();
}
} // namespace xtc
