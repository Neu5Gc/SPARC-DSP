#include "PeqEditorComponent.h"

#include "DecibelText.h"
#include "PlatformText.h"

#include "Routing/RewEqImport.h"
#include "Routing/TrOutputProcessing.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace xtc
{
namespace
{
constexpr float plotMinDb = -24.0f;
constexpr float plotMaxDb = 24.0f;
constexpr double plotMinFrequencyHz = 10.0;
constexpr double plotMaxFrequencyHz = 20000.0;
constexpr int plotLeftAxisWidth = 52;
constexpr int plotBottomAxisHeight = 28;
constexpr int bandRowHeight = 30;
constexpr int bandRowSpacing = 6;
constexpr int bandToggleWidth = 78;

const auto accentColour = ui::accentColour();
const auto textColour = ui::textColour();

const std::array<juce::Colour, 8> bandPalette {
    juce::Colour (0xff5b8ff9),
    juce::Colour (0xff61dDAa),
    juce::Colour (0xff65789b),
    juce::Colour (0xfff6bd16),
    juce::Colour (0xff7262fd),
    juce::Colour (0xff78d3f8),
    juce::Colour (0xff9661bc),
    juce::Colour (0xfff6903d)
};

juce::dsp::IIR::Coefficients<float>::Ptr makeBandCoefficients (const PeqBandConfig& band)
{
    constexpr float sampleRate = 48000.0f;
    const auto frequencyHz = juce::jlimit (10.0f, sampleRate * 0.45f, (float) band.frequencyHz);
    const auto q = juce::jmax (0.1f, (float) band.q);
    const auto gainLinear = juce::Decibels::decibelsToGain ((float) band.gainDb);

    using Coefficients = juce::dsp::IIR::Coefficients<float>;

    switch (band.type)
    {
        case PeqBandType::bell:      return Coefficients::makePeakFilter (sampleRate, frequencyHz, q, gainLinear);
        case PeqBandType::lowShelf:  return Coefficients::makeLowShelf (sampleRate, frequencyHz, q, gainLinear);
        case PeqBandType::highShelf: return Coefficients::makeHighShelf (sampleRate, frequencyHz, q, gainLinear);
        case PeqBandType::notch:     return Coefficients::makeNotch (sampleRate, frequencyHz, q);
        case PeqBandType::highPass:  return Coefficients::makeHighPass (sampleRate, frequencyHz, q);
        case PeqBandType::lowPass:   return Coefficients::makeLowPass (sampleRate, frequencyHz, q);
    }

    return Coefficients::makePeakFilter (sampleRate, frequencyHz, q, 1.0f);
}

double responsePeakHz (const PeqBandConfig& band)
{
    // A low-pass or high-pass with resonance peaks beside its corner frequency.
    // The bilinear transform bends that offset near the top of the band.
    const auto q = juce::jmax (0.1, band.q);
    if ((band.type != PeqBandType::lowPass && band.type != PeqBandType::highPass) || q <= 0.7072)
        return band.frequencyHz;
    constexpr double sampleRate = 48000.0;
    const auto shift = std::sqrt (1.0 - 1.0 / (2.0 * q * q));
    const auto corner = std::tan (juce::MathConstants<double>::pi * juce::jlimit (10.0, sampleRate * 0.45, band.frequencyHz) / sampleRate);
    return sampleRate / juce::MathConstants<double>::pi * std::atan (band.type == PeqBandType::lowPass ? corner * shift : corner / shift);
}

float mapDbToY (juce::Rectangle<int> plotBounds, double db)
{
    return juce::jmap ((float) juce::jlimit ((double) plotMinDb, (double) plotMaxDb, db),
                       plotMinDb,
                       plotMaxDb,
                       (float) plotBounds.getBottom(),
                       (float) plotBounds.getY());
}

juce::String formatFrequencyLabel (double frequencyHz)
{
    if (frequencyHz >= 1000.0)
    {
        const auto khz = frequencyHz / 1000.0;
        const auto decimals = std::abs (khz - std::round (khz)) < 0.05 ? 0 : 1;
        return juce::String (khz, decimals) + "k";
    }

    return juce::String ((int) std::round (frequencyHz));
}


bool sameConfig (const ChannelDspConfig& a, const ChannelDspConfig& b)
{
    const auto scalars = [] (const ChannelDspConfig& c)
    {
        return std::tie(c.gainDb,c.delayMs,c.trSlope.enabled,c.trSlope.pivotFrequencyHz,c.trSlope.slopeDbPerOct,
            c.trSlope.maxBoostDb,c.trSlope.minCutDb,c.trCompressor.enabled,c.trCompressor.thresholdDb,c.trCompressor.ratio,c.trCompressor.kneeDb,
            c.trCompressor.makeupDb,c.trCompressor.attackMs,c.trCompressor.releaseMs,c.trDeviceGainDb);
    };
    if (scalars(a) != scalars(b) || a.peqBands.size() != b.peqBands.size()) return false;
    for (size_t i=0; i<a.peqBands.size(); ++i)
    {
        const auto& x=a.peqBands[i]; const auto& y=b.peqBands[i];
        if (std::tie(x.enabled,x.type,x.frequencyHz,x.gainDb,x.q) != std::tie(y.enabled,y.type,y.frequencyHz,y.gainDb,y.q)) return false;
    }
    return true;
}

} // namespace

class PeqEditorComponent::PeqPlotComponent final : public juce::Component, public juce::SettableTooltipClient
{
public:
    void setState (std::vector<PeqBandConfig> newBands,
                   double newGainDb,
                   TrSlopeShapingConfig newTrSlope,
                   bool shouldShowTrSlope)
    {
        bands = std::move (newBands);
        gainDb = newGainDb;
        trSlope = sanitiseTrSlopeShapingConfig (newTrSlope);
        showTrSlope = shouldShowTrSlope && isTrSlopeShapingActive (trSlope);
        rebuildResponsePaths();
        repaint();
    }

    void setFixedCorrection (std::vector<PeqBandConfig> next)
    {
        fixedBands = std::move (next);
        includeGainInResponse = true;
        setDescription(juce::String::fromUTF8("초안 보정의 근사 응답입니다. ")+getTooltip());
        rebuildResponsePaths();
        repaint();
    }

    void setPreviewNotice (const juce::String& next, bool showInline)
    {
        setTooltip(next);setDescription((includeGainInResponse?juce::String::fromUTF8("초안 보정의 근사 응답입니다. "):juce::String{})+next);
        previewNotice=showInline?next:juce::String{};
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().reduced (10);
        g.setColour (juce::Colours::white.withAlpha (0.82f));
        g.fillRoundedRectangle (bounds.toFloat(), 12.0f);
        g.setColour (textColour.withAlpha (0.18f));
        g.drawRoundedRectangle (bounds.toFloat(), 12.0f, 1.0f);

        auto plotBounds = bounds.reduced (18);
        plotBounds.removeFromLeft (plotLeftAxisWidth);
        plotBounds.removeFromBottom (plotBottomAxisHeight);
        const auto zeroY = mapDbToY (plotBounds, 0.0);

        g.setColour (textColour.withAlpha (0.10f));
        for (int row = -24; row <= 24; row += 6)
            g.drawHorizontalLine ((int) mapDbToY (plotBounds, row), (float) plotBounds.getX(), (float) plotBounds.getRight());

        const std::array<double, 9> frequencies { 10.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 5000.0, 10000.0 };
        for (const auto frequency : frequencies)
        {
            const auto x = juce::jmap ((float) (std::log10 (frequency) - std::log10 (plotMinFrequencyHz))
                                           / (float) (std::log10 (plotMaxFrequencyHz) - std::log10 (plotMinFrequencyHz)),
                                       (float) plotBounds.getX(),
                                       (float) plotBounds.getRight());
            g.drawVerticalLine ((int) x, (float) plotBounds.getY(), (float) plotBounds.getBottom());
        }

        g.setColour (textColour.withAlpha (0.22f));
        g.drawHorizontalLine ((int) zeroY, (float) plotBounds.getX(), (float) plotBounds.getRight());

        {
        ui::ScopedPlotClip plotClip (g, plotBounds);
        const auto transform = juce::AffineTransform::scale((float)plotBounds.getWidth(),(float)plotBounds.getHeight())
                                 .translated((float)plotBounds.getX(),(float)plotBounds.getY());
        for (size_t index=0; index<bandPaths.size(); ++index)
        {
            const auto colour = bandPalette[index % bandPalette.size()];
            g.setColour(colour.withAlpha(0.18f)); g.fillPath(bandPaths[index].first,transform);
            g.setColour(colour.withAlpha(0.85f)); g.strokePath(bandPaths[index].second,juce::PathStrokeType(1.2f),transform);
        }
        g.setColour(accentColour);
        g.strokePath(combinedPath,juce::PathStrokeType(2.2f),transform);
        g.setColour (juce::Colour (0xffb45f06));
        g.drawHorizontalLine ((int) mapDbToY (plotBounds, gainDb), (float) plotBounds.getX(), (float) plotBounds.getRight());
        g.setColour (juce::Colour (0xff1a9641));
        g.drawHorizontalLine ((int) mapDbToY (plotBounds, recommendedGainDb), (float) plotBounds.getX(), (float) plotBounds.getRight());
        }

        g.setColour (textColour.withAlpha (0.78f));
        g.setFont (juce::FontOptions (14.0f));
        for (int row = -24; row <= 24; row += 6)
        {
            const auto y = (int) std::round (mapDbToY (plotBounds, row));
            xtc::ui::drawText (g, juce::String (row),
                        bounds.getX() + 2,
                        y - 8,
                        plotLeftAxisWidth - 8,
                        16,
                        juce::Justification::centredRight,
                        false);
        }

        for (const auto frequency : frequencies)
        {
            const auto x = juce::jmap ((float) (std::log10 (frequency) - std::log10 (plotMinFrequencyHz))
                                           / (float) (std::log10 (plotMaxFrequencyHz) - std::log10 (plotMinFrequencyHz)),
                                       (float) plotBounds.getX(),
                                       (float) plotBounds.getRight());
            xtc::ui::drawText (g, formatFrequencyLabel (frequency),
                        (int) std::round (x) - 24,
                        plotBounds.getBottom() + 4,
                        48,
                        16,
                        juce::Justification::centred,
                        false);
        }

        g.setColour (textColour.withAlpha (0.78f));
        g.setFont (juce::FontOptions (14.0f));
        xtc::ui::drawText (g, juce::String::fromUTF8("게인 ") + ui::decibelText (gainDb) + " dB", plotBounds.getRight() - 160, plotBounds.getY() + 4, 150, 16, juce::Justification::right, false);
        xtc::ui::drawText (g, juce::String::fromUTF8("권장 ") + ui::decibelText (recommendedGainDb) + " dB", plotBounds.getRight() - 180, plotBounds.getY() + 22, 170, 16, juce::Justification::right, false);
        if(previewNotice.isNotEmpty())
            xtc::ui::drawText (g, previewNotice, plotBounds.getX()+6, plotBounds.getY()+44,
                juce::jmax(40,plotBounds.getWidth()-12),18,juce::Justification::left,false);
        if (showTrSlope)
            xtc::ui::drawText (g, juce::String::fromUTF8("TR 음색 기울기 포함"), plotBounds.getRight() - 180, plotBounds.getY() + 40, 170, 16, juce::Justification::right, false);
        xtc::ui::drawText (g, "dB", bounds.getX(), bounds.getY(), plotLeftAxisWidth, 16, juce::Justification::centred, false);
        xtc::ui::drawText (g, "Hz", plotBounds.getRight() - 26, plotBounds.getBottom() + 16, 26, 16, juce::Justification::right, false);
    }

    double getRecommendedGainDb() const noexcept { return recommendedGainDb; }

private:
    void rebuildResponsePaths()
    {
        // A narrow filter can fit between two grid points. Its own peak is added,
        // so the drawn curve and the headroom reach the real maximum.
        std::vector<double> frequency; frequency.reserve(1024);
        for(int i=0;i<512;++i) frequency.push_back(plotMinFrequencyHz*std::pow(plotMaxFrequencyHz/plotMinFrequencyHz,i/511.0));
        for(const auto* list:{&bands,&fixedBands})
            for(const auto& band:*list)
                if(band.enabled)
                    // Single-precision coefficients move a narrow low peak slightly.
                    for(int step=-8;step<=8;++step)
                        frequency.push_back(juce::jlimit(plotMinFrequencyHz,plotMaxFrequencyHz,responsePeakHz(band)*(1.0+step/(16.0*juce::jmax(1.0,band.q)))));
        std::sort(frequency.begin(),frequency.end());
        const int points=(int)frequency.size();
        std::vector<double> combined(frequency.size());
        const auto position=[&](int i){return (float)(std::log(frequency[(size_t)i]/plotMinFrequencyHz)/std::log(plotMaxFrequencyHz/plotMinFrequencyHz));};
        bandPaths.clear(); bandPaths.resize(bands.size()); combinedPath.clear();
        const auto normalizedY=[](double db) { return (float)((plotMaxDb-juce::jlimit((double)plotMinDb,(double)plotMaxDb,db))/(plotMaxDb-plotMinDb)); };
        for(size_t index=0;index<bands.size();++index)
        {
            if(!bands[index].enabled) continue;
            auto coefficients=makeBandCoefficients(bands[index]);
            auto& fill=bandPaths[index].first; auto& outline=bandPaths[index].second;
            fill.startNewSubPath(0.0f,normalizedY(0.0));
            for(int i=0;i<points;++i)
            {
                const auto magnitude=coefficients->getMagnitudeForFrequency(frequency[(size_t)i],48000.0);
                const auto db=juce::Decibels::gainToDecibels(magnitude,-120.0);
                combined[(size_t)i]+=db;
                const auto x=position(i); const auto y=normalizedY(db);
                if(i==0) outline.startNewSubPath(x,y); else outline.lineTo(x,y);
                fill.lineTo(x,y);
            }
            fill.lineTo(1.0f,normalizedY(0.0)); fill.closeSubPath();
        }
        // Automatic inverse remains read-only; sum only its displayed response.
        for (const auto& band : fixedBands)
        {
            if (! band.enabled) continue;
            const auto coefficients = makeBandCoefficients (band);
            for (int i = 0; i < points; ++i)
                combined[(size_t) i] += juce::Decibels::gainToDecibels (
                    coefficients->getMagnitudeForFrequency (frequency[(size_t) i], 48000.0), -120.0);
        }
        const auto slope=showTrSlope?makeTrSlopeResponse(trSlope,48000.0):TrSlopeResponse{};
        double maximumBoost=0.0;
        for(int i=0;i<points;++i)
        {
            if(showTrSlope) combined[(size_t)i]+=slope.gainDbAtFrequency(frequency[(size_t)i]);
            maximumBoost=std::max(maximumBoost,combined[(size_t)i]);
            const auto x=position(i); const auto y=normalizedY(combined[(size_t)i] + (includeGainInResponse ? gainDb : 0.0));
            if(i==0) combinedPath.startNewSubPath(x,y); else combinedPath.lineTo(x,y);
        }
        recommendedGainDb=-maximumBoost;
    }
    std::vector<std::pair<juce::Path,juce::Path>> bandPaths;
    juce::Path combinedPath;
    std::vector<PeqBandConfig> bands = makeDefaultPeqBands();
    std::vector<PeqBandConfig> fixedBands;
    bool includeGainInResponse = false;
    juce::String previewNotice;
    double gainDb = 0.0;
    double recommendedGainDb = 0.0;
    TrSlopeShapingConfig trSlope;
    bool showTrSlope = false;
};

PeqEditorComponent::PeqEditorComponent (ChannelDspConfig configToEdit,
                                        bool showTrControlsToUse,
                                        AppStateStore& stateStoreToUse,
                                        std::function<void(const ChannelDspConfig&)> onChangeToUse)
    : PeqEditorComponent (std::move (configToEdit), showTrControlsToUse,
          stateStoreToUse.getSharedSettingsDirectory(),
          std::move (onChangeToUse))
{
}

PeqEditorComponent::PeqEditorComponent (ChannelDspConfig configToEdit,
                                        bool showTrControlsToUse,
                                        juce::File importDirectoryToUse,
                                        std::function<void(const ChannelDspConfig&)> onChangeToUse)
    : importDirectory (std::move (importDirectoryToUse)),
      config (std::move (configToEdit)),
      showTrControls (showTrControlsToUse),
      onChange (std::move (onChangeToUse)),
      plot (std::make_unique<PeqPlotComponent>())
{
    sanitisePeqBandList (config.peqBands);
    config.trSlope = sanitiseTrSlopeShapingConfig (config.trSlope);
    config.trCompressor = sanitiseTrCompressorConfig (config.trCompressor);

    plot->setComponentID ("peqResponsePlot");
    addAndMakeVisible (*plot);
    addAndMakeVisible (gainLabel);
    addAndMakeVisible (gainSlider);
    addAndMakeVisible (addBandButton);
    addAndMakeVisible (importRewButton);
    addAndMakeVisible (copyEqButton);
    addAndMakeVisible (pasteEqButton);
    setWantsKeyboardFocus (true);
    addAndMakeVisible (headroomLabel);
    addAndMakeVisible (importStatusLabel);
    addChildComponent (trSlopeTitleLabel);
    addChildComponent (trSlopeEnableButton);
    addChildComponent (trSlopePivotLabel);
    addChildComponent (trSlopePivotSlider);
    addChildComponent (trSlopeAmountLabel);
    addChildComponent (trSlopeAmountSlider);
    addChildComponent (trSlopeBoostCapLabel);
    addChildComponent (trSlopeBoostCapSlider);
    addChildComponent (trSlopeCutFloorLabel);
    addChildComponent (trSlopeCutFloorSlider);
    addChildComponent (trCompressorTitleLabel);
    addChildComponent (trCompressorEnableButton);
    addChildComponent (trCompressorThresholdLabel);
    addChildComponent (trCompressorThresholdSlider);
    addChildComponent (trCompressorRatioLabel);
    addChildComponent (trCompressorRatioSlider);
    addChildComponent (trCompressorKneeLabel);
    addChildComponent (trCompressorKneeSlider);
    addChildComponent (trCompressorMakeupLabel);
    addChildComponent (trCompressorMakeupSlider);
    addChildComponent (trCompressorAttackLabel);
    addChildComponent (trCompressorAttackSlider);
    addChildComponent (trCompressorReleaseLabel);
    addChildComponent (trCompressorReleaseSlider);
    addAndMakeVisible (bandListViewport);
    bandListViewport.setViewedComponent (&bandListContent, false);
    bandListViewport.setScrollBarsShown (true, false);
    bandListViewport.setScrollOnDragMode (juce::Viewport::ScrollOnDragMode::nonHover);

    gainLabel.setText (juce::String::fromUTF8("EQ 게인"), juce::dontSendNotification);
    gainLabel.setColour (juce::Label::textColourId, textColour);
    gainSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    gainSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 84, 22);
    gainSlider.setRange (-120.0, 24.0, 0.0);
    gainSlider.setNumDecimalPlacesToDisplay (2);
    gainSlider.setTextValueSuffix (" dB");
    gainSlider.setValue (config.gainDb, juce::dontSendNotification);
    gainSlider.onValueChange = [this]
    {
        config.gainDb = gainSlider.getValue();
        commit();
    };
    ui::styleSliderTextBox (gainSlider);
    gainSlider.setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
    gainSlider.setColour (juce::Slider::trackColourId, accentColour);

    addBandButton.setButtonText (juce::String::fromUTF8("밴드 추가"));
    addBandButton.setComponentID ("peq.add");
    gainSlider.setComponentID ("peq.gain");
    addBandButton.onClick = [this]
    {
        if (config.peqBands.size() >= maximumPeqBandCount)
            return;

        config.peqBands.push_back ({});
        rebuildBandControls();
        commit();
        resized();
    };
    ui::styleSecondaryButton (addBandButton);

    importRewButton.setButtonText (juce::String::fromUTF8("PEQ 가져오기"));
    importRewButton.setComponentID ("peq.import");
    importRewButton.onClick = [this] { chooseRewEqImportFile(); };
    ui::styleSecondaryButton (importRewButton);
    ui::styleSecondaryButton (copyEqButton); ui::styleSecondaryButton (pasteEqButton);
    copyEqButton.setButtonText(juce::String::fromUTF8("복사"));pasteEqButton.setButtonText(juce::String::fromUTF8("붙여넣기"));
    copyEqButton.onClick = [this] { copyEqToClipboard(); };
    pasteEqButton.onClick = [this] { pasteEqFromClipboard(); };
    copyEqButton.setTooltip (ui::platformText ("이 EQ를 REW / Equalizer APO 텍스트로 복사합니다 (Ctrl+C).", "이 EQ를 REW / Equalizer APO 텍스트로 복사합니다 (⌘C)."));
    pasteEqButton.setTooltip (ui::platformText ("REW / Equalizer APO 텍스트로 이 EQ를 바꿉니다 (Ctrl+V).", "REW / Equalizer APO 텍스트로 이 EQ를 바꿉니다 (⌘V)."));

    headroomLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.75f));
    headroomLabel.setMinimumHorizontalScale(1.f);
    importStatusLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.72f));
    importStatusLabel.setMinimumHorizontalScale(1.f);
    const auto importHelp=juce::String::fromUTF8("REW / Equalizer APO: .txt 가져오기 또는 EQ 복사·붙여넣기. 숫자 입력의 복사·붙여넣기도 유지됩니다.");
    importRewButton.setTooltip(importHelp);importRewButton.setDescription(importHelp);
    copyEqButton.setDescription(copyEqButton.getTooltip()+" "+importHelp);
    pasteEqButton.setDescription(pasteEqButton.getTooltip()+" "+importHelp);
    importStatusLabel.setVisible(false);
    const juce::String headings[]={juce::String::fromUTF8("주파수"),juce::String::fromUTF8("밴드 게인"),"Q"};
    for(size_t i=0;i<bandHeadings.size();++i)
    {auto& label=bandHeadings[i];label.setText(headings[i],juce::dontSendNotification);label.setFont(juce::FontOptions(13.f,juce::Font::bold));label.setColour(juce::Label::textColourId,textColour);label.setMinimumHorizontalScale(1.f);addAndMakeVisible(label);}

    trSlopeTitleLabel.setText (juce::String::fromUTF8("TR 음색 기울기"), juce::dontSendNotification);
    trSlopeTitleLabel.setColour (juce::Label::textColourId, textColour);
    trSlopeTitleLabel.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    trSlopeEnableButton.setButtonText (juce::String::fromUTF8("사용"));
    trSlopeEnableButton.setToggleState (config.trSlope.enabled, juce::dontSendNotification);
    trSlopeEnableButton.onClick = [this]
    {
        config.trSlope.enabled = trSlopeEnableButton.getToggleState();
        commit();
    };

    trSlopePivotLabel.setText (juce::String::fromUTF8("기준 Hz"), juce::dontSendNotification);
    trSlopeAmountLabel.setText (juce::String::fromUTF8("기울기"), juce::dontSendNotification);
    trSlopePivotSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    trSlopePivotSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 84, 22);
    trSlopePivotSlider.setRange (10.0, 20000.0, 1.0);
    trSlopePivotSlider.setSkewFactorFromMidPoint (100.0);
    trSlopePivotSlider.setTextValueSuffix (" Hz");
    trSlopePivotSlider.setValue (config.trSlope.pivotFrequencyHz, juce::dontSendNotification);
    trSlopePivotSlider.onValueChange = [this]
    {
        config.trSlope.pivotFrequencyHz = trSlopePivotSlider.getValue();
        commit();
    };
    trSlopeAmountSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    trSlopeAmountSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 84, 22);
    trSlopeAmountSlider.setRange (-120.0, 12.0, 0.1);
    trSlopeAmountSlider.setTextValueSuffix (" dB/oct");
    trSlopeAmountSlider.setValue (config.trSlope.slopeDbPerOct, juce::dontSendNotification);
    trSlopeAmountSlider.onValueChange = [this]
    {
        config.trSlope.slopeDbPerOct = trSlopeAmountSlider.getValue();
        commit();
    };

    trCompressorTitleLabel.setText (juce::String::fromUTF8("TR 컴프레서"), juce::dontSendNotification);
    trCompressorTitleLabel.setColour (juce::Label::textColourId, textColour);
    trCompressorTitleLabel.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    trCompressorEnableButton.setButtonText (juce::String::fromUTF8("사용"));
    trCompressorEnableButton.setToggleState (config.trCompressor.enabled, juce::dontSendNotification);
    trCompressorEnableButton.onClick = [this]
    {
        config.trCompressor.enabled = trCompressorEnableButton.getToggleState();
        commit();
    };
    auto configureLabel = [] (juce::Label& label, const juce::String& text)
    {
        label.setText (text, juce::dontSendNotification);
        label.setColour (juce::Label::textColourId, textColour);
    };

    auto configureSlider = [] (juce::Slider& slider, double minValue, double maxValue, double interval, const juce::String& suffix)
    {
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 84, 22);
        slider.setRange (minValue, maxValue, interval);
        slider.setTextValueSuffix (suffix);
        slider.setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
        slider.setColour (juce::Slider::trackColourId, accentColour);
        ui::styleSliderTextBox (slider);
    };

    configureLabel (trSlopePivotLabel, juce::String::fromUTF8("기준 Hz"));
    configureLabel (trSlopeAmountLabel, juce::String::fromUTF8("기울기"));
    configureLabel (trSlopeBoostCapLabel, juce::String::fromUTF8("최대 증폭"));
    configureLabel (trSlopeCutFloorLabel, juce::String::fromUTF8("감쇠 한도"));
    configureLabel (trCompressorThresholdLabel, juce::String::fromUTF8("문턱값"));
    configureLabel (trCompressorRatioLabel, juce::String::fromUTF8("비율"));
    configureLabel (trCompressorKneeLabel, juce::String::fromUTF8("니(Knee)"));
    configureLabel (trCompressorMakeupLabel, juce::String::fromUTF8("보충 게인"));
    configureLabel (trCompressorAttackLabel, juce::String::fromUTF8("어택"));
    configureLabel (trCompressorReleaseLabel, juce::String::fromUTF8("릴리스"));

    configureSlider (trSlopePivotSlider, 10.0, 20000.0, 1.0, " Hz");
    trSlopePivotSlider.setSkewFactorFromMidPoint (100.0);
    configureSlider (trSlopeAmountSlider, -120.0, 12.0, 0.1, " dB/oct");
    configureSlider (trSlopeBoostCapSlider, 0.0, 12.0, 0.1, " dB");
    configureSlider (trSlopeCutFloorSlider, -120.0, 0.0, 0.1, " dB");
    configureSlider (trCompressorThresholdSlider, -80, 0, 0.1, " dB");
    configureSlider (trCompressorRatioSlider, 1, 20, 0.1, ":1");
    configureSlider (trCompressorKneeSlider, 0, 24, 0.1, " dB");
    configureSlider (trCompressorMakeupSlider, -24, 24, 0.1, " dB");
    configureSlider (trCompressorAttackSlider, 0.1, 200, 0.1, " ms");
    configureSlider (trCompressorReleaseSlider, 1, 2000, 1, " ms");

    trSlopePivotSlider.setValue (config.trSlope.pivotFrequencyHz, juce::dontSendNotification);
    trSlopeAmountSlider.setValue (config.trSlope.slopeDbPerOct, juce::dontSendNotification);
    trSlopeBoostCapSlider.setValue (config.trSlope.maxBoostDb, juce::dontSendNotification);
    trSlopeCutFloorSlider.setValue (config.trSlope.minCutDb, juce::dontSendNotification);
    trCompressorThresholdSlider.setValue (config.trCompressor.thresholdDb, juce::dontSendNotification);
    trCompressorRatioSlider.setValue (config.trCompressor.ratio, juce::dontSendNotification);
    trCompressorKneeSlider.setValue (config.trCompressor.kneeDb, juce::dontSendNotification);
    trCompressorMakeupSlider.setValue (config.trCompressor.makeupDb, juce::dontSendNotification);
    trCompressorAttackSlider.setValue (config.trCompressor.attackMs, juce::dontSendNotification);
    trCompressorReleaseSlider.setValue (config.trCompressor.releaseMs, juce::dontSendNotification);

    trCompressorThresholdSlider.onValueChange=[this]{config.trCompressor.thresholdDb=trCompressorThresholdSlider.getValue();commit();};
    trSlopeBoostCapSlider.onValueChange = [this]
    {
        config.trSlope.maxBoostDb = trSlopeBoostCapSlider.getValue();
        commit();
    };
    trSlopeCutFloorSlider.onValueChange = [this]
    {
        config.trSlope.minCutDb = trSlopeCutFloorSlider.getValue();
        commit();
    };
    trCompressorRatioSlider.onValueChange=[this]{config.trCompressor.ratio=trCompressorRatioSlider.getValue();commit();};
    trCompressorKneeSlider.onValueChange=[this]{config.trCompressor.kneeDb=trCompressorKneeSlider.getValue();commit();};
    trCompressorMakeupSlider.onValueChange=[this]{config.trCompressor.makeupDb=trCompressorMakeupSlider.getValue();commit();};
    trCompressorAttackSlider.onValueChange=[this]{config.trCompressor.attackMs=trCompressorAttackSlider.getValue();commit();};
    trCompressorReleaseSlider.onValueChange=[this]{config.trCompressor.releaseMs=trCompressorReleaseSlider.getValue();commit();};

    for (auto* component : { (juce::Component*) &trSlopeTitleLabel, (juce::Component*) &trSlopeEnableButton,
                             (juce::Component*) &trSlopePivotLabel, (juce::Component*) &trSlopePivotSlider,
                             (juce::Component*) &trSlopeAmountLabel, (juce::Component*) &trSlopeAmountSlider,
                             (juce::Component*) &trSlopeBoostCapLabel, (juce::Component*) &trSlopeBoostCapSlider,
                             (juce::Component*) &trSlopeCutFloorLabel, (juce::Component*) &trSlopeCutFloorSlider,
                             (juce::Component*) &trCompressorTitleLabel, (juce::Component*) &trCompressorEnableButton,
                             (juce::Component*) &trCompressorThresholdLabel, (juce::Component*) &trCompressorThresholdSlider,
                             (juce::Component*) &trCompressorRatioLabel, (juce::Component*) &trCompressorRatioSlider,
                             (juce::Component*) &trCompressorKneeLabel, (juce::Component*) &trCompressorKneeSlider,
                             (juce::Component*) &trCompressorMakeupLabel, (juce::Component*) &trCompressorMakeupSlider,
                             (juce::Component*) &trCompressorAttackLabel, (juce::Component*) &trCompressorAttackSlider,
                             (juce::Component*) &trCompressorReleaseLabel, (juce::Component*) &trCompressorReleaseSlider })
        component->setVisible (showTrControls);

    rebuildBandControls();
    commit (false);
    ui::applyThemeRecursively (*this);
}

PeqEditorComponent::~PeqEditorComponent() = default;

void PeqEditorComponent::resized()
{
    auto area = getLocalBounds().reduced (12);
    const auto placePlot = [&]
    {
        plot->setBounds (area.removeFromTop (plotHeightForWidth (getWidth())));
        area.removeFromTop (8);
    };

    if(compactPresentation&&!showTrControls)
    {
        auto gainRow=area.removeFromTop(28);addBandButton.setBounds(gainRow.removeFromRight(108));gainRow.removeFromRight(8);
        gainLabel.setBounds(gainRow.removeFromLeft(68));gainRow.removeFromLeft(8);gainSlider.setBounds(gainRow);
        area.removeFromTop(8);
        placePlot();
        layoutBandHeadings(area.removeFromTop(20));
        const int contentWidth=std::max(220,area.getWidth()-14);
        const int visibleRows=(int)juce::jlimit<size_t>(1,6,rows.size());
        bandListViewport.setBounds(area.removeFromTop(visibleRows*(bandHeightForWidth(contentWidth)+bandRowSpacing)));
        area.removeFromTop(8);headroomLabel.setBounds(area.removeFromTop(32));area.removeFromTop(8);
        auto tools=area.removeFromTop(30);const int toolWidth=(tools.getWidth()-12)/3;
        for(auto* button:{&importRewButton,&copyEqButton,&pasteEqButton}){button->setBounds(tools.removeFromLeft(toolWidth));tools.removeFromLeft(6);}
        if(importStatusLabel.isVisible()){area.removeFromTop(6);importStatusLabel.setBounds(area);}
        else importStatusLabel.setBounds({});
        layoutBandRows();return;
    }

    placePlot();
    auto gainRow = area.removeFromTop (28);
    gainLabel.setBounds (gainRow.removeFromLeft (100));
    gainRow.removeFromLeft (8);
    gainSlider.setBounds (gainRow.removeFromLeft (juce::jmin (440, gainRow.getWidth())));
    area.removeFromTop (6);

    auto infoRow = area.removeFromTop (getWidth() < 600 ? 44 : 22);
    headroomLabel.setBounds (infoRow);
    area.removeFromTop (8);

    if (showTrControls)
    {
        auto slopeHeader = area.removeFromTop (24);
        trSlopeTitleLabel.setBounds (slopeHeader.removeFromLeft (180));
        trSlopeEnableButton.setBounds (slopeHeader.removeFromLeft (100));
        area.removeFromTop (4);

        auto slopeRow = area.removeFromTop (28);
        trSlopePivotLabel.setBounds (slopeRow.removeFromLeft (80));
        trSlopePivotSlider.setBounds (slopeRow.removeFromLeft (juce::jmin (330, slopeRow.getWidth())));
        slopeRow.removeFromLeft (12);
        trSlopeAmountLabel.setBounds (slopeRow.removeFromLeft (80));
        trSlopeAmountSlider.setBounds (slopeRow.removeFromLeft (juce::jmin (330, slopeRow.getWidth())));
        area.removeFromTop (4);

        auto slopeLimitRow = area.removeFromTop (28);
        trSlopeBoostCapLabel.setBounds (slopeLimitRow.removeFromLeft (80));
        trSlopeBoostCapSlider.setBounds (slopeLimitRow.removeFromLeft (juce::jmin (330, slopeLimitRow.getWidth())));
        slopeLimitRow.removeFromLeft (12);
        trSlopeCutFloorLabel.setBounds (slopeLimitRow.removeFromLeft (80));
        trSlopeCutFloorSlider.setBounds (slopeLimitRow.removeFromLeft (juce::jmin (330, slopeLimitRow.getWidth())));
        area.removeFromTop (10);

        auto levelHeader = area.removeFromTop (24);
        trCompressorTitleLabel.setBounds (levelHeader.removeFromLeft (220));
        trCompressorEnableButton.setBounds (levelHeader.removeFromLeft (100));
        levelHeader.removeFromLeft (12);
        area.removeFromTop (4);

        auto layoutLevelRow = [&area] (juce::Label& firstLabel,
                                       juce::Slider& firstSlider,
                                       juce::Label& secondLabel,
                                       juce::Slider& secondSlider)
        {
            auto row = area.removeFromTop (28);
            firstLabel.setBounds (row.removeFromLeft (80));
            firstSlider.setBounds (row.removeFromLeft (juce::jmin (330, row.getWidth())));
            row.removeFromLeft (12);
            secondLabel.setBounds (row.removeFromLeft (80));
            secondSlider.setBounds (row.removeFromLeft (juce::jmin (330, row.getWidth())));
            area.removeFromTop (4);
        };

        auto l0Row = area.removeFromTop (28);
        trCompressorThresholdLabel.setBounds (l0Row.removeFromLeft (80));
        trCompressorThresholdSlider.setBounds (l0Row.removeFromLeft (juce::jmin (330, l0Row.getWidth())));
        l0Row.removeFromLeft (12);
        l0Row.removeFromLeft (12);
        trCompressorRatioLabel.setBounds (l0Row.removeFromLeft (70));
        trCompressorRatioSlider.setBounds (l0Row.removeFromLeft (juce::jmin (280, l0Row.getWidth())));
        area.removeFromTop (4);
        layoutLevelRow (trCompressorKneeLabel, trCompressorKneeSlider, trCompressorMakeupLabel, trCompressorMakeupSlider);
        layoutLevelRow (trCompressorAttackLabel, trCompressorAttackSlider, trCompressorReleaseLabel, trCompressorReleaseSlider);
        area.removeFromTop (6);
    }

    auto actionRow = area.removeFromTop (30);
    const auto buttonWidth = juce::jmax (50, (actionRow.getWidth() - 18) / 4);
    for (auto* button : { &addBandButton, &importRewButton, &copyEqButton, &pasteEqButton })
    {
        button->setBounds (actionRow.removeFromLeft (buttonWidth));
        actionRow.removeFromLeft (6);
    }
    if(importStatusLabel.isVisible())
    {
        area.removeFromTop (6);
        importStatusLabel.setBounds (area.removeFromTop (getWidth() < 600 ? 42 : 28));
    }
    else importStatusLabel.setBounds({});
    area.removeFromTop (6);
    layoutBandHeadings(area.removeFromTop(20));
    bandListViewport.setBounds (area);
    layoutBandRows();
}

void PeqEditorComponent::rebuildBandControls()
{
    for (auto& row : rows)
    {
        bandListContent.removeChildComponent (row.enabled.get());
        bandListContent.removeChildComponent (row.type.get());
        bandListContent.removeChildComponent (row.frequency.get());
        bandListContent.removeChildComponent (row.gain.get());
        bandListContent.removeChildComponent (row.q.get());
        bandListContent.removeChildComponent (row.remove.get());
    }
    rows.clear();

    rows.reserve (config.peqBands.size());
    for (size_t index = 0; index < config.peqBands.size(); ++index)
    {
        auto& band = config.peqBands[index];
        BandRow row;
        row.enabled = std::make_unique<juce::ToggleButton> ("B" + juce::String ((int) index + 1));
        row.type = std::make_unique<juce::ComboBox>();
        row.frequency = std::make_unique<juce::Slider>();
        row.gain = std::make_unique<juce::Slider>();
        row.q = std::make_unique<juce::Slider>();
        row.remove = std::make_unique<juce::TextButton> (juce::String::fromUTF8("삭제"));
        const auto identity=juce::String::fromUTF8("밴드 ")+juce::String((int)index+1)+" ";
        row.enabled->setTitle(identity+juce::String::fromUTF8("사용"));
        row.enabled->setTooltip(row.enabled->getTitle());
        row.frequency->setTitle(identity+juce::String::fromUTF8("주파수"));row.gain->setTitle(identity+juce::String::fromUTF8("게인"));row.q->setTitle(identity+"Q");

        for (auto* component : { (juce::Component*) row.enabled.get(), (juce::Component*) row.type.get(),
                                 (juce::Component*) row.frequency.get(), (juce::Component*) row.gain.get(),
                                 (juce::Component*) row.q.get(), (juce::Component*) row.remove.get() })
            bandListContent.addAndMakeVisible (*component);

        row.type->addItem (toDisplayString (PeqBandType::bell), (int) PeqBandType::bell + 1);
        row.type->addItem (toDisplayString (PeqBandType::lowShelf), (int) PeqBandType::lowShelf + 1);
        row.type->addItem (toDisplayString (PeqBandType::highShelf), (int) PeqBandType::highShelf + 1);
        row.type->addItem (toDisplayString (PeqBandType::notch), (int) PeqBandType::notch + 1);
        row.type->addItem (toDisplayString (PeqBandType::highPass), (int) PeqBandType::highPass + 1);
        row.type->addItem (toDisplayString (PeqBandType::lowPass), (int) PeqBandType::lowPass + 1);
        row.type->setSelectedId ((int) band.type + 1, juce::dontSendNotification);
        ui::styleComboBox (*row.type);

        row.enabled->setToggleState (band.enabled, juce::dontSendNotification);
        row.frequency->setSliderStyle (juce::Slider::LinearHorizontal);
        row.frequency->setTextBoxStyle (juce::Slider::TextBoxRight, false, 104, 22);
        row.frequency->setRange (10.0, 20000.0, 0.0);
        row.frequency->setNumDecimalPlacesToDisplay (2);
        row.frequency->setSkewFactorFromMidPoint (1000.0);
        row.frequency->setValue (band.frequencyHz, juce::dontSendNotification);
        row.frequency->setTextValueSuffix (" Hz");

        row.gain->setSliderStyle (juce::Slider::LinearHorizontal);
        row.gain->setTextBoxStyle (juce::Slider::TextBoxRight, false, 70, 22);
        row.gain->setRange (-120.0, 24.0, 0.0);
        row.gain->setNumDecimalPlacesToDisplay (2);
        row.gain->setValue (band.gainDb, juce::dontSendNotification);
        row.gain->setTextValueSuffix (" dB");

        row.q->setSliderStyle (juce::Slider::LinearHorizontal);
        row.q->setTextBoxStyle (juce::Slider::TextBoxRight, false, 70, 22);
        row.q->setRange (0.1, 100.0, 0.0);
        row.q->setNumDecimalPlacesToDisplay (3);
        row.q->setValue (band.q, juce::dontSendNotification);
        row.q->setTextValueSuffix (" Q");

        for (auto* slider : { row.frequency.get(), row.gain.get(), row.q.get() })
        {
            slider->setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
            slider->setColour (juce::Slider::trackColourId, accentColour);
            ui::styleSliderTextBox (*slider);
        }

        ui::styleDangerButton (*row.remove);

        row.enabled->onClick = [this, index]
        {
            config.peqBands[index].enabled = rows[index].enabled->getToggleState();
            commit();
        };
        row.type->onChange = [this, index]
        {
            config.peqBands[index].type = (PeqBandType) juce::jmax (0, rows[index].type->getSelectedId() - 1);
            updateBandRowState (index);
            commit();
        };
        row.frequency->onValueChange = [this, index]
        {
            config.peqBands[index].frequencyHz = rows[index].frequency->getValue();
            commit();
        };
        row.gain->onValueChange = [this, index]
        {
            config.peqBands[index].gainDb = rows[index].gain->getValue();
            commit();
        };
        row.q->onValueChange = [this, index]
        {
            config.peqBands[index].q = rows[index].q->getValue();
            commit();
        };
        row.remove->onClick = [this, index]
        {
            if (index < config.peqBands.size())
            {
                // The clicked button owns this function, so it has to outlive the rebuild.
                const auto clicked = std::exchange (rows, {});
                config.peqBands.erase (config.peqBands.begin() + (int) index);
                rebuildBandControls();
                commit();
                resized();
            }
        };

        rows.push_back (std::move (row));
    }

    for (size_t index = 0; index < rows.size(); ++index)
        updateBandRowState (index);

    addBandButton.setEnabled (config.peqBands.size() < maximumPeqBandCount);
    layoutBandRows();
}

void PeqEditorComponent::layoutBandRows()
{
    const int width = juce::jmax (220, bandListViewport.getWidth() - 14);
    const bool compact = width < 760;
    const bool narrow = width < 460;
    const int rowHeight = bandHeightForWidth(width);
    bandListContent.setSize (width, (int) rows.size() * (rowHeight + bandRowSpacing));
    auto area = bandListContent.getLocalBounds();
    for (auto& row : rows)
    {
        auto bounds = area.removeFromTop (rowHeight);
        auto first = compact ? bounds.removeFromTop (28) : bounds;
        row.enabled->setBounds (first.removeFromLeft (bandToggleWidth)); first.removeFromLeft (4);
        row.type->setBounds (first.removeFromLeft (compact ? juce::jmin(150,first.getWidth()-70) : 102));
        first.removeFromLeft (6);
        if (compact)
        {
            row.remove->setBounds (first.removeFromRight (64));
            bounds.removeFromTop (4);
            if (narrow)
            {
                row.frequency->setBounds (bounds.removeFromTop(26));
                row.gain->setBounds (bounds.removeFromTop(26));
                row.q->setBounds (bounds.removeFromTop(26));
            }
            else
            {
                row.frequency->setBounds (bounds.removeFromLeft (width * 42 / 100));
                row.gain->setBounds (bounds.removeFromLeft (width * 30 / 100));
                row.q->setBounds (bounds);
            }
        }
        else
        {
            row.remove->setBounds (first.removeFromRight(64)); first.removeFromRight(6);
            const auto available = first.getWidth();
            row.frequency->setBounds(first.removeFromLeft(available * 44 / 100));
            row.gain->setBounds(first.removeFromLeft(available * 29 / 100));
            row.q->setBounds(first);
        }
        area.removeFromTop (bandRowSpacing);
    }
}

void PeqEditorComponent::layoutBandHeadings(juce::Rectangle<int> bounds)
{
    const int width=std::max(220,bounds.getWidth()-14);
    const bool compact=width<760;
    auto row=bounds.withWidth(width);
    if(compact&&width<460){for(auto& label:bandHeadings)label.setBounds({});return;}
    if(!compact)
    {row.removeFromLeft(bandToggleWidth+4+102+6);row.removeFromRight(64+6);}
    const int available=row.getWidth();
    bandHeadings[0].setBounds(row.removeFromLeft(available*(compact?42:44)/100));
    bandHeadings[1].setBounds(row.removeFromLeft(available*(compact?30:29)/100));bandHeadings[2].setBounds(row);
}

int PeqEditorComponent::bandHeightForWidth(int width) const noexcept
{
    return width<460?112:width<760?64:bandRowHeight;
}

void PeqEditorComponent::setCompactPresentation(bool value)
{
    if(compactPresentation==value)return;
    compactPresentation=value;resized();
}

int PeqEditorComponent::plotHeightForWidth(int width) const noexcept
{return compactPresentation&&!showTrControls?180:getPreferredPlotHeight(width);}

void PeqEditorComponent::updateBandRowState (size_t index)
{
    if (index >= rows.size() || index >= config.peqBands.size())
        return;

    const auto type = config.peqBands[index].type;
    const auto usesGain = type == PeqBandType::bell
                       || type == PeqBandType::lowShelf
                       || type == PeqBandType::highShelf;
    rows[index].gain->setEnabled (usesGain);
    rows[index].gain->setAlpha (usesGain ? 1.0f : 0.45f);
}

void PeqEditorComponent::commit (bool notifyChange)
{
    sanitisePeqBandList (config.peqBands);
    config.trSlope = sanitiseTrSlopeShapingConfig (config.trSlope);
    config.trCompressor = sanitiseTrCompressorConfig (config.trCompressor);
    addBandButton.setEnabled (config.peqBands.size() < maximumPeqBandCount);
    plot->setState (config.peqBands, config.gainDb, config.trSlope, showTrControls);
    trSlopePivotSlider.setEnabled (showTrControls && config.trSlope.enabled);
    trSlopeAmountSlider.setEnabled (showTrControls && config.trSlope.enabled);
    trSlopeBoostCapSlider.setEnabled (showTrControls && config.trSlope.enabled);
    trSlopeCutFloorSlider.setEnabled (showTrControls && config.trSlope.enabled);
    trSlopeBoostCapSlider.setValue (config.trSlope.maxBoostDb, juce::dontSendNotification);
    trSlopeCutFloorSlider.setValue (config.trSlope.minCutDb, juce::dontSendNotification);
    trCompressorThresholdSlider.setEnabled(showTrControls&&config.trCompressor.enabled);
    trCompressorThresholdSlider.setValue(config.trCompressor.thresholdDb,juce::dontSendNotification);
    trCompressorRatioSlider.setEnabled(showTrControls&&config.trCompressor.enabled);
    trCompressorRatioSlider.setValue(config.trCompressor.ratio,juce::dontSendNotification);
    trCompressorKneeSlider.setEnabled(showTrControls&&config.trCompressor.enabled);
    trCompressorKneeSlider.setValue(config.trCompressor.kneeDb,juce::dontSendNotification);
    trCompressorMakeupSlider.setEnabled(showTrControls&&config.trCompressor.enabled);
    trCompressorMakeupSlider.setValue(config.trCompressor.makeupDb,juce::dontSendNotification);
    trCompressorAttackSlider.setEnabled(showTrControls&&config.trCompressor.enabled);
    trCompressorAttackSlider.setValue(config.trCompressor.attackMs,juce::dontSendNotification);
    trCompressorReleaseSlider.setEnabled(showTrControls&&config.trCompressor.enabled);
    trCompressorReleaseSlider.setValue(config.trCompressor.releaseMs,juce::dontSendNotification);
    const auto recommendedGainDb = plot->getRecommendedGainDb();
    headroomLabel.setText (juce::String::fromUTF8("현재 ") + ui::decibelText (config.gainDb)
                               + juce::String::fromUTF8(" dB    권장 헤드룸 게인 ") + ui::decibelText (recommendedGainDb)
                               + juce::String::fromUTF8(" dB    차이 ") + ui::decibelText (recommendedGainDb - config.gainDb) + " dB",
                           juce::dontSendNotification);
    headroomLabel.setTooltip(juce::String::fromUTF8("권장값은 참고용입니다. 현재 EQ 게인을 자동으로 바꾸지 않습니다. ")+headroomLabel.getText());

    if (notifyChange && onChange != nullptr)
        onChange (config);
}

void PeqEditorComponent::setFixedCorrection (std::vector<PeqBandConfig> bands)
{
    plot->setFixedCorrection (std::move (bands));
    commit (false);
}

void PeqEditorComponent::setPreviewNotice (const juce::String& notice, bool showInline)
{
    plot->setPreviewNotice (notice,showInline);
}

double PeqEditorComponent::getSuggestedHeadroomGainDb() const noexcept
{
    return plot->getRecommendedGainDb();
}

void PeqEditorComponent::setConfig (const ChannelDspConfig& next)
{
    if (sameConfig(config,next)) return;
    config = next;
    sanitisePeqBandList(config.peqBands);
    gainSlider.setValue(config.gainDb,juce::dontSendNotification);
    trSlopeEnableButton.setToggleState(config.trSlope.enabled,juce::dontSendNotification);
    trSlopePivotSlider.setValue(config.trSlope.pivotFrequencyHz,juce::dontSendNotification);
    trSlopeAmountSlider.setValue(config.trSlope.slopeDbPerOct,juce::dontSendNotification);
    trCompressorEnableButton.setToggleState(config.trCompressor.enabled,juce::dontSendNotification);
    if (importStatusLabel.isVisible()) setImportStatus ({});
    // Keep the controls when only values changed: one of them may be under the mouse.
    if (rows.size() == config.peqBands.size())
        showBandValues();
    else
        rebuildBandControls();
    commit(false);
    resized();
}

void PeqEditorComponent::showBandValues()
{
    for (size_t index = 0; index < rows.size(); ++index)
    {
        const auto& band = config.peqBands[index];
        const auto& row = rows[index];
        row.enabled->setToggleState (band.enabled, juce::dontSendNotification);
        row.type->setSelectedId ((int) band.type + 1, juce::dontSendNotification);
        row.frequency->setValue (band.frequencyHz, juce::dontSendNotification);
        row.gain->setValue (band.gainDb, juce::dontSendNotification);
        row.q->setValue (band.q, juce::dontSendNotification);
        updateBandRowState (index);
    }
}

int PeqEditorComponent::getPreferredPlotHeight (int width) noexcept
{
    return width < 600 ? 240 : 300;
}

int PeqEditorComponent::getPreferredContentHeight (int width) const
{
    const int contentWidth = width - 38;
    const int rowHeight = bandHeightForWidth(contentWidth);
    if(compactPresentation&&!showTrControls)
        return 24+plotHeightForWidth(width)+8+28+8+20+(int)juce::jlimit<size_t>(1,6,rows.size())*(rowHeight+bandRowSpacing)+8+32+8+30+(importStatusLabel.isVisible()?48:0);
    const int base = getPreferredPlotHeight (width) + (width < 600 ? 182 : 160)
        +(importStatusLabel.isVisible()?(width<600?48:34):0);
    return base + (showTrControls ? 290 : 0) + (int) juce::jlimit<size_t>(3,6,rows.size()) * (rowHeight + bandRowSpacing);
}

void PeqEditorComponent::setImportStatus (const juce::String& text,const juce::String& detail)
{
    const bool followsPreferredHeight=getHeight()==getPreferredContentHeight(getWidth());
    importStatusLabel.setText(text,juce::dontSendNotification);
    importStatusLabel.setTooltip(detail.isEmpty()?text:detail);
    importStatusLabel.setDescription(detail.isEmpty()?text:text+" "+detail);
    importStatusLabel.setVisible(text.isNotEmpty());
    if(followsPreferredHeight)setSize(getWidth(),getPreferredContentHeight(getWidth()));
    resized();
}

bool PeqEditorComponent::importEqText (const juce::String& text)
{
    const auto result = importRewEqText(text);
    if (!result.success)
    {
        setImportStatus(juce::String::fromUTF8("EQ 가져오기 실패: ") + result.error,result.error);
        return false;
    }
    auto next = config;
    next.peqBands = result.config.peqBands;
    if (result.importedPreamp) next.gainDb = result.config.gainDb;
    setConfig(next);
    if (onChange) onChange(config);
    setImportStatus(juce::String::fromUTF8("밴드 ") + juce::String(result.importedBandCount)
        + (result.importedPreamp ? juce::String::fromUTF8("개와 프리앰프를 가져왔습니다.") : juce::String::fromUTF8("개를 가져왔습니다. 기존 프리앰프는 유지합니다.")));
    return true;
}

void PeqEditorComponent::copyEqToClipboard()
{
    writeClipboard(exportPeqText(config));
    setImportStatus(juce::String::fromUTF8("EQ를 복사했습니다."),juce::String::fromUTF8("EQ를 REW / Equalizer APO 텍스트로 복사했습니다."));
}

bool PeqEditorComponent::pasteEqFromClipboard()
{
    return importEqText(readClipboard());
}

bool PeqEditorComponent::keyPressed (const juce::KeyPress& key)
{
    return handleClipboardKey(key,juce::Component::getCurrentlyFocusedComponent());
}

void PeqEditorComponent::focusOfChildComponentChanged(FocusChangeType)
{
    auto* focused=juce::Component::getCurrentlyFocusedComponent();
    if(!focused||!isParentOf(focused))return;
    // Reveal a numeric editor through both the band list and its owning page.
    // This changes only viewport positions, never the selected parameter/value.
    for(auto* parent=focused->getParentComponent();parent;parent=parent->getParentComponent())
        if(auto* viewport=dynamic_cast<juce::Viewport*>(parent))
            if(auto* viewed=viewport->getViewedComponent();viewed&&(viewed==focused||viewed->isParentOf(focused)))
            {
                const auto bounds=viewed->getLocalArea(focused,focused->getLocalBounds()).expanded(3);
                const auto visible=viewport->getViewArea();auto point=visible.getPosition();
                if(bounds.getY()<visible.getY())point.y=bounds.getY();else if(bounds.getBottom()>visible.getBottom())point.y+=bounds.getBottom()-visible.getBottom();
                if(bounds.getX()<visible.getX())point.x=bounds.getX();else if(bounds.getRight()>visible.getRight())point.x+=bounds.getRight()-visible.getRight();
                viewport->setViewPosition(point);
            }
}

bool PeqEditorComponent::handleClipboardKey (const juce::KeyPress& key, juce::Component* focused)
{
    if (focused && focused != this && !isParentOf(focused)) return false;
    if (focused && (dynamic_cast<juce::TextEditor*>(focused) || focused->findParentComponentOfClass<juce::TextEditor>())) return false;
    if (!key.getModifiers().isCommandDown() || key.getModifiers().isAltDown() || key.getModifiers().isShiftDown()) return false;
    if (key.getKeyCode() == 'C') { copyEqToClipboard(); return true; }
    if (key.getKeyCode() == 'V') { pasteEqFromClipboard(); return true; }
    return false;
}

void PeqEditorComponent::chooseRewEqImportFile()
{
    importChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("PEQ 텍스트 가져오기"),importDirectory,"*.txt;*.eq");
    const auto dialogFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    importChooser->launchAsync(dialogFlags,[safe=juce::Component::SafePointer<PeqEditorComponent>(this)] (const juce::FileChooser& chooser)
    {
        if (!safe) return;
        const auto file = chooser.getResult();
        if (!file.existsAsFile()) return;
        if (file.getSize() > 256 * 1024)
        {
            safe->setImportStatus(juce::String::fromUTF8("EQ 가져오기 실패: 텍스트가 256 KB를 초과합니다."));
            return;
        }
        safe->importEqText(file.loadFileAsString());
    });
}
} // namespace xtc
