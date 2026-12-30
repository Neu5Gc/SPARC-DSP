#include "LayoutSweepMeasurementComponent.h"
#include "Spatialization/LayoutSweepTake.h"
#include "Spatialization/LayoutCoverageMapper.h"
#include "Spatialization/SpatialBrir.h"
#include "Routing/PlaybackOutputState.h"
#include "Common/MeasurementPageLayout.h"
#include "Common/MeasurementCaptureQuality.h"

#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <utility>

namespace xtc
{
namespace
{
using namespace measurements;
namespace pose = spatial::measurement;

void labelStyle (juce::Label& label, const juce::String& text, bool heading = false)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (juce::FontOptions (heading ? 22.0f : ui::secondaryFontSize,
                                      heading ? juce::Font::bold : juce::Font::plain));
    label.setColour (juce::Label::textColourId, ui::textColour());
    label.setJustificationType (juce::Justification::centredLeft);
}

void numberStyle (juce::Slider& slider, double low, double high, double step, double value,
                  const juce::String& suffix = {})
{
    slider.setSliderStyle (juce::Slider::IncDecButtons);
    slider.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 108, 34);
    slider.setRange (low, high, step);
    slider.setValue (value, juce::dontSendNotification);
    slider.setTextValueSuffix (suffix);
    ui::styleSliderTextBox (slider);
}

// Keep a route's identity beside its two existing numeric controls. Long
// identities wrap at the normal font size and contribute to the card height.
int mappingLabelWidth (int width)
{
    return juce::jlimit (160, 260, width - 115 - 118 - 12);
}

int mappingRowHeight (const juce::Label& label, int width, int minimumHeight)
{
    const auto border = label.getBorderSize();
    return juce::jmax (minimumHeight, 6 + border.getTopAndBottom()
        + (int) std::ceil (ui::calculateTextHeight (label.getText(),
            (float) juce::jmax (1, mappingLabelWidth (width) - border.getLeftAndRight()),
            label.getFont(), ui::textColour())));
}

void layoutMappingRow (juce::Rectangle<int> row, juce::Label& label,
                       juce::Slider& output, juce::Slider& trim)
{
    label.setMinimumHorizontalScale (1.0f);
    label.setBounds (row.removeFromLeft (mappingLabelWidth (row.getWidth())));
    row.removeFromLeft (12);
    output.setBounds (row.removeFromLeft (115).withSizeKeepingCentre (115, 34));
    auto trimBounds = row.removeFromLeft (118).reduced (3, 0);
    trim.setBounds (trimBounds.withSizeKeepingCentre (trimBounds.getWidth(), 34));
}

void layoutMappingHeadings (juce::Rectangle<int> row, juce::Label& identity,
                            juce::Label& output, juce::Label& trim)
{
    identity.setBounds (row.removeFromLeft (mappingLabelWidth (row.getWidth())));
    row.removeFromLeft (12);output.setBounds (row.removeFromLeft (115));
    trim.setBounds (row.removeFromLeft (118).reduced (3, 0));
}

bool exportResponses (const LayoutSweepSequence& sequence, const LayoutSweepRecovery& recovered,
                      const juce::File& parent, std::array<int, 2> inputs,
                      const juce::String& transport, juce::String& message,
                      const LayoutSweepCancel& cancelled, bool headphone = false, juce::File* exportedFile = nullptr,
                      juce::var measuredPose = {}, pose::LayoutSessionManifest* session = nullptr)
{
    const auto fail = [&message] (const juce::String& error) { message = error; return false; };
    if (! sequence || ! recovered || ! spatial::validateLayout (sequence.layout).empty()
        || sequence.mapping.empty() || sequence.mapping.size() > 32
        || sequence.mapping.size() != sequence.layout.channels.size()
        || recovered.responses.size() != sequence.mapping.size()
        || sequence.settings.sampleRate != 48000.0
        || sequence.settings.responseSamples < 256 || sequence.settings.responseSamples > 48000 * 4
        || sequence.settings.responsePreSamples < 0
        || sequence.settings.responsePreSamples >= sequence.settings.responseSamples
        || recovered.referenceOriginSample != sequence.settings.responsePreSamples
        || ! std::isfinite (recovered.clock.offsetSamples)
        || ! std::isfinite (recovered.clock.rateRatio) || recovered.clock.rateRatio <= 0.0)
        return fail (juce::String::fromUTF8 ("응답이 완전한 48 kHz 스윕 순서 및 허용 범위와 일치하지 않습니다."));
    if (! parent.isDirectory()) return fail (juce::String::fromUTF8 ("응답을 내보낼 기존 상위 폴더를 선택하세요."));
    const auto receiverCount = recovered.responses.front().ears.size();
    if (receiverCount < 1 || receiverCount > 2)
        return fail (juce::String::fromUTF8 ("응답 내보내기에는 스피커마다 무지향 채널 1개 또는 양 귀 채널 2개가 필요합니다."));
    for (size_t ear = 0; ear < receiverCount; ++ear)
        if (inputs[ear] < -1 || inputs[ear] >= 256)
            return fail (juce::String::fromUTF8 ("복원된 응답의 물리 마이크 번호가 유효하지 않습니다."));
    if (receiverCount == 2 && inputs[0] >= 0 && inputs[0] == inputs[1])
        return fail (juce::String::fromUTF8 ("양 귀 마이크에 같은 물리 입력을 사용할 수 없습니다."));
    std::set<std::string> identities;
    std::set<int> outputs;
    std::vector<const std::vector<float>*> paths;
    paths.reserve (sequence.mapping.size() * receiverCount);
    for (size_t i = 0; i < recovered.responses.size(); ++i)
    {
        if (cancelled()) return false;
        const auto& response = recovered.responses[i];
        const auto& route = sequence.mapping[i];
        const auto index = spatial::findChannel (sequence.layout, route.channelId);
        if (index < 0 || ! identities.insert (route.channelId).second
            || route.outputChannel < 0 || route.outputChannel >= 128
            || ! outputs.insert (route.outputChannel).second
            || response.channelId != route.channelId || response.outputChannel != route.outputChannel
            || response.isLfe != sequence.layout.channels[(size_t) index].isLfe
            || response.ears.size() != receiverCount)
            return fail (juce::String::fromUTF8 ("복원한 스피커 정보나 연결이 스윕 패키지와 다릅니다."));
        for (const auto& ear : response.ears)
        {
            if (ear.size() != (size_t) sequence.settings.responseSamples
                || ! std::all_of (ear.begin(), ear.end(), [] (float sample) { return std::isfinite (sample); }))
                return fail (juce::String::fromUTF8 ("응답 채널의 길이가 같고 허용 범위 안이어야 하며 모든 샘플이 유효해야 합니다."));
            paths.push_back (&ear);
        }
    }
    const auto suffix = measuredPose.isObject() ? "-" + measuredPose["position"].toString()
        + "_yaw" + juce::String(double(measuredPose["yawDegrees"]),1) : juce::String();
    const auto directory = parent.getChildFile ("SPARC-responses-" + juce::Time::getCurrentTime()
        .formatted ("%Y%m%d-%H%M%S") + suffix).getNonexistentSibling();
    if (cancelled()) return false;
    if (! directory.createDirectory()) { message = juce::String::fromUTF8 ("응답 폴더를 만들지 못했습니다."); return false; }
    const auto incomplete = [&fail, &directory] (const juce::String& error)
    { return fail (error + juce::String::fromUTF8 (" 일부 파일을 보관한 위치: ") + directory.getFullPathName()); };
    const auto binaural = receiverCount == 2;
    const auto wavFile = directory.getChildFile (juce::File::createLegalFileName (
        (headphone ? "HpIR_" : binaural ? "BRIR_" : "ORIR_") + juce::String (sequence.layout.id) + ".wav"));
    const auto channelCount = (int) paths.size();
    const auto sampleCount = sequence.settings.responseSamples;
    auto fileStream = wavFile.createOutputStream();
    auto* streamStatus = fileStream.get();
    if (! fileStream || fileStream->failedToOpen()) return incomplete (juce::String::fromUTF8 ("응답 WAV를 만들지 못했습니다."));
    std::unique_ptr<juce::OutputStream> stream (std::move (fileStream));
    juce::WavAudioFormat wavFormat;
    auto writer = wavFormat.createWriterFor (stream, juce::AudioFormatWriterOptions{}
        .withSampleRate (sequence.settings.sampleRate)
        .withChannelLayout (juce::AudioChannelSet::discreteChannels (channelCount))
        .withBitsPerSample (32)
        .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)
        .withMetadata (juce::WavAudioFormat::riffInfoComment,
            "SPARC DSP layout responses; channel order is in layout-response.json; no export gain or trim."));
    if (! writer || ! writer->isFloatingPoint()) return incomplete (juce::String::fromUTF8 ("float32 응답 파일 쓰기를 준비하지 못했습니다."));
    constexpr int blockSize = 4096;
    std::vector<const float*> pointers ((size_t) channelCount + 1, nullptr);
    for (int offset = 0; offset < sampleCount; offset += blockSize)
    {
        if (cancelled()) return incomplete (juce::String::fromUTF8 ("완료 전에 응답 내보내기를 취소했습니다."));
        const auto count = std::min (blockSize, sampleCount - offset);
        for (int channel = 0; channel < channelCount; ++channel)
            pointers[(size_t) channel] = paths[(size_t) channel]->data() + offset;
        if (! writer->writeFromFloatArrays (pointers.data(), channelCount, count))
            return incomplete (juce::String::fromUTF8 ("응답 WAV 쓰기에 실패했습니다."));
    }
    if (! writer->flush()) return incomplete (juce::String::fromUTF8 ("응답 WAV 마무리에 실패했습니다."));
    streamStatus->flush();
    if (streamStatus->getStatus().failed()) return incomplete (juce::String::fromUTF8 ("응답 WAV 저장 완료에 실패했습니다."));
    writer.reset();
    auto inputStream = wavFile.createInputStream();
    std::unique_ptr<juce::AudioFormatReader> reader;
    if (inputStream) reader.reset (wavFormat.createReaderFor (inputStream.release(), true));
    if (! reader || reader->numChannels != (unsigned int) channelCount
        || reader->sampleRate != sequence.settings.sampleRate || reader->bitsPerSample != 32
        || ! reader->usesFloatingPointData || reader->lengthInSamples != sampleCount)
        return incomplete (juce::String::fromUTF8 ("응답 WAV 형식을 검증하지 못했습니다."));
    juce::AudioBuffer<float> block (channelCount, std::min (blockSize, sampleCount));
    for (int offset = 0; offset < sampleCount; offset += blockSize)
    {
        if (cancelled()) return incomplete (juce::String::fromUTF8 ("검증 완료 전에 응답 내보내기를 취소했습니다."));
        const auto count = std::min (blockSize, sampleCount - offset);
        if (! reader->read (block.getArrayOfWritePointers(), channelCount, offset, count))
            return incomplete (juce::String::fromUTF8 ("완료된 응답 WAV 읽기에 실패했습니다."));
        for (int channel = 0; channel < channelCount; ++channel)
            if (std::memcmp (block.getReadPointer (channel), paths[(size_t) channel]->data() + offset,
                             (size_t) count * sizeof (float)) != 0)
                return incomplete (juce::String::fromUTF8 ("응답 WAV가 원래 부동소수점 샘플을 보존하지 못했습니다."));
    }
    reader.reset();
    juce::Array<juce::var> channels;
    int wavChannel = 1;
    for (size_t i = 0; i < recovered.responses.size(); ++i)
    {
        if (cancelled()) return false;
        const auto& response = recovered.responses[i];
        auto sweepPose=measuredPose;
        if (session && measuredPose.isObject())
        {
            const auto& stats=session->takes.back().sweeps.at(i).stats;
            sweepPose=measurement_ui::legacySweepPose(measuredPose,stats);
        }
        for (size_t ear = 0; ear < response.ears.size(); ++ear)
        {
            auto channel = new juce::DynamicObject();
            channel->setProperty ("wavChannel", wavChannel++);
            if (session && measuredPose.isObject() && session->takes.back().sweeps.at(i).stats.remeasure())
                channel->setProperty("poseRemeasure",true);
            channel->setProperty ("directionId", juce::String (response.channelId));
            channel->setProperty ("sourceRoleId",juce::String(response.channelId));
            channel->setProperty ("receiver", headphone ? (i == 0 ? "leftEar" : "rightEar") : response.ears.size() == 1 ? "omni" : ear == 0 ? "leftEar" : "rightEar");
            channel->setProperty ("physicalOutput", response.outputChannel + 1);
            const auto input = inputs[headphone ? i : ear];
            channel->setProperty ("physicalMicrophoneInput", input >= 0 ? input + 1 : -1);
            channel->setProperty ("physicalMicChannel", input);
            channel->setProperty ("measurementTrimDb", sequence.mapping[i].measurementTrimDb);
            channel->setProperty ("isLfe", response.isLfe);
            const auto directionIndex = spatial::findChannel (sequence.layout, response.channelId);
            if (directionIndex >= 0)
            {
                const auto& direction = sequence.layout.channels[(size_t) directionIndex];
                channel->setProperty ("directionLabel", juce::String (direction.label));
                channel->setProperty ("azimuthDegrees", direction.azimuthDegrees);
                channel->setProperty ("elevationDegrees", direction.elevationDegrees);
                channel->setProperty ("distanceMetres", direction.distanceMetres);
            }
            if (measuredPose.isObject() && !response.isLfe
                && !measurement_ui::applyMeasuredPose(*channel,sweepPose))
            {
                delete channel;
                return incomplete(juce::String::fromUTF8("측정 자세와 스피커 거리를 확인하세요."));
            }
            channels.add (juce::var (channel));
        }
    }
    auto metadata = new juce::DynamicObject();
    const juce::var manifest (metadata);
    metadata->setProperty ("format", "SPARC-layout-response-v1");
    metadata->setProperty("subwooferCount",(int)std::count_if(sequence.layout.channels.begin(),sequence.layout.channels.end(),[](const auto& d){return d.isLfe;}));
    metadata->setProperty ("purpose", headphone ? "headphone-diagonal-response" : "room-response");
    metadata->setProperty ("layoutId", juce::String (sequence.layout.id));
    metadata->setProperty ("layoutLabel", juce::String (sequence.layout.label));
    metadata->setProperty("coordinateFrame","Listener relative: front 0 degrees, left positive azimuth, up positive elevation. sourceRoleId/directionId retain original channel/AVR roles; angles describe physical measured positions.");
    metadata->setProperty ("channels", channels);
    if (measuredPose.isObject()) metadata->setProperty("measurementPose",measuredPose);
    metadata->setProperty ("wavFile", wavFile.getFileName());
    metadata->setProperty ("wavChannels", channelCount);
    metadata->setProperty ("wavSamples", sampleCount);
    metadata->setProperty ("sampleFormat", "float32");
    metadata->setProperty ("exportedUtc", juce::Time::getCurrentTime().toISO8601 (true));
    metadata->setProperty ("sampleRate", sequence.settings.sampleRate);
    metadata->setProperty ("clockOffsetSamples", recovered.clock.offsetSamples);
    metadata->setProperty ("clockRateRatio", recovered.clock.rateRatio);
    metadata->setProperty ("usedKnownClock", recovered.usedKnownClock);
    metadata->setProperty ("commonReferenceOriginSample", recovered.referenceOriginSample);
    metadata->setProperty ("timingReferenceDirection", juce::String (sequence.settings.referenceChannelId));
    metadata->setProperty ("sweepDurationSeconds", sequence.settings.durationSeconds);
    metadata->setProperty ("sweepLevelDb", sequence.settings.levelDb);
    metadata->setProperty ("sweepStartHz", sequence.settings.startHz);
    metadata->setProperty ("sweepEndHz", sequence.settings.endHz);
    metadata->setProperty ("lfeSweepStartHz", sequence.settings.lfeStartHz);
    metadata->setProperty ("lfeSweepEndHz", sequence.settings.lfeEndHz);
    metadata->setProperty ("initialSilenceSeconds", sequence.settings.initialSilenceSeconds);
    metadata->setProperty ("tailSeconds", sequence.settings.tailSeconds);
    metadata->setProperty ("responseSamples", sequence.settings.responseSamples);
    metadata->setProperty ("responsePreSamples", sequence.settings.responsePreSamples);
    metadata->setProperty ("sequenceTotalSamples", sequence.totalSamples);
    metadata->setProperty ("transport", transport);
    metadata->setProperty ("processing", "Sweep deconvolution and shared clock/origin recovery; no additional alignment, EQ, normalization or window. See recoveryReport for interpolation and inversion policy.");
    metadata->setProperty ("timingNote", "Relative to the reference speaker at the first recorded microphone channel. Absolute DAC/ADC and acoustic delay are not separated. Physical microphone indices are -1 when unknown; physicalMicrophoneInput is otherwise 1-based, physicalMicChannel is 0-based. WAV channels and physical outputs are 1-based.");
    if(headphone) metadata->setProperty("timingNote",transport);
    metadata->setProperty ("recoveryReport", recovered.report);
    if (cancelled()) return incomplete (juce::String::fromUTF8 ("완료 목록 저장 전에 응답 내보내기를 취소했습니다."));
    if (! directory.getChildFile ("layout-response.json").replaceWithText (juce::JSON::toString (manifest, true)))
    { message = juce::String::fromUTF8 ("WAV를 내보냈지만 배치 메타데이터를 저장하지 못했습니다: ") + directory.getFullPathName(); return false; }
    if (session && !session->writeBeside(wavFile))
        return incomplete(juce::String::fromUTF8("스윕별 자세 기록을 저장하지 못했습니다."));
    if (exportedFile) *exportedFile = wavFile;
    message = juce::String::fromUTF8 ("원본 ") + juce::String (headphone ? juce::String::fromUTF8 ("헤드폰 L/R") : binaural ? "BRIR" : "ORIR") + juce::String::fromUTF8 (" 응답과 채널/시간 메타데이터 저장 위치: ") + directory.getFullPathName();
    return true;
}
}

class LayoutSweepMeasurementComponent::Page final : public juce::Component
{
public:
    Page()
    {
        labelStyle (outputHeading, {});labelStyle (trimHeading, juce::String::fromUTF8 ("측정 트림 (dB)"));
        outputHeading.setMinimumHorizontalScale (1.0f);trimHeading.setMinimumHorizontalScale (1.0f);
        outputHeading.setComponentID ("measurement.mapping.outputHeading");
        trimHeading.setComponentID ("measurement.mapping.trimHeading");
        addAndMakeVisible (outputHeading);addAndMakeVisible (trimHeading);
    }
    std::array<juce::Rectangle<int>, 3> cards;
    int studioStep=0, setupHeight=346;
    juce::Label outputHeading, trimHeading;
    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::bodyColour());
        for (const auto& card : cards) ui::paintCard (g, card);
        if(studioStep)
        {
            const int half=(getWidth()-16)/2;
            studio::steps(g,{0,0,getWidth(),56},studioStep,{"준비","측정","결과"});
            studio::card(g,{0,72,half,setupHeight},studio::tr("측정 마이크 입력"));
            studio::card(g,{half+16,72,half,setupHeight},studio::tr("실시간 입력 레벨"));
        }
    }
};

struct LayoutSweepMeasurementComponent::JobResult
{
    Action action = Action::recover;
    std::shared_ptr<const Sequence> sequence;
    std::shared_ptr<const Recovery> recovery;
    MeasurementCapturePlan plan;
    juce::String message, error;
    bool cancelled = false;
    int inputCount = 2;
    juce::File headphoneFile, exportFolder;
    pose::LayoutSessionManifest exportedSession;
    pose::Take take;
};

class LayoutSweepMeasurementComponent::Job final : public juce::ThreadPoolJob
{
public:
    using Work = std::function<void (JobResult&, const measurements::LayoutSweepCancel&)>;
    Job (juce::Component::SafePointer<LayoutSweepMeasurementComponent> target, int revision,
         std::shared_ptr<std::atomic<bool>> token, Work work)
        : juce::ThreadPoolJob ("layout-sweep-measurement"), owner (target), generation (revision),
          cancellation (std::move (token)), operation (std::move (work)) {}
    JobStatus runJob() override
    {
        auto result = std::make_shared<JobResult>();
        const auto cancelled = [this] { return shouldExit() || cancellation->load(); };
        try { operation (*result, cancelled); }
        catch (const std::exception& error) { result->error = juce::String::fromUTF8 ("측정 작업 실패: ") + juce::String (error.what()); }
        catch (...) { result->error = juce::String::fromUTF8 ("예기치 않은 측정 작업 실패가 발생했습니다."); }
        result->cancelled = cancelled();
        juce::MessageManager::callAsync ([target = owner, revision = generation, result]
        { if (target != nullptr) target->install (result, revision); });
        return jobHasFinished;
    }
private:
    juce::Component::SafePointer<LayoutSweepMeasurementComponent> owner;
    int generation;
    std::shared_ptr<std::atomic<bool>> cancellation;
    Work operation;
};

LayoutSweepMeasurementComponent::LayoutSweepMeasurementComponent (
    MeasurementAudioEngine& audio, std::function<spatial::SpatialLayout()> provider, bool headphoneMeasurement)
    : engine (audio), currentLayoutProvider (std::move (provider)), headphones (headphoneMeasurement), studioMic(audio), page (std::make_unique<Page>())
{
    setComponentID ("measurement.layoutSweep");
    addAndMakeVisible (viewport);
    viewport.setViewedComponent (page.get(), false);
    viewport.setScrollBarsShown (true, false);
    for (auto* component : std::initializer_list<juce::Component*> {
        &title, &note, &mappingTitle, &captureTitle, &resultTitle, &layoutLabel, &mappingHeader,
        &modeLabel, &leftLabel, &rightLabel, &durationLabel, &levelLabel, &packageStatus, &status,
        &resultStatus, &mappingNote, &captureNote, &preset, &mode, &leftInput, &rightInput,
        &duration, &level, &useCurrent, &exportPackage, &loadPackage, &recordExternal, &importWav,
        &measureDirect, &stop, &exportResponse, &choosePlayer, &chooseMedia, &refreshHdmi, &preparePlayer,
        &playOnly, &playAndRecord, &stopPlayer, &atmosDevice, &atmosTrack, &atmosTrackLabel,
        &atmosStatus, &atmosNote, &useHeadphone, &receiverTools, &subwoofers, &subwooferLabel,
        &workflowHeader, &swapInputs, &earSetup, &checkConnectionsButton, &connectionStatus }) page->addAndMakeVisible (component);
    if (!headphones)
    {
        for (auto* control : std::initializer_list<juce::Component*>{&guideEnabled,&guideVoice,&goalYaw,&goalX,&goalZ,
                                                                    &goalYawLabel,&goalXLabel,&goalZLabel,&guideStatus})
            page->addChildComponent(control);
        for (auto* box : {&turnMode,&torsoSource,&cameraSource}) page->addChildComponent(box);
        turnMode.addItemList({"의자째 몸 전체 회전","몸통 고정 · 고개만 회전","혼합 회전"},1);
        torsoSource.addItemList({"몸통 · 외부 실측","몸통 · 직접 지정","몸통 · 추정","몸통 · 미확인"},1);
        cameraSource.addItemList({"웹캠 · 기준 마커 보정","웹캠 · 직접 실측","웹캠 · 정면 기준 가정"},1);
        turnMode.setSelectedId(1,juce::dontSendNotification);
        torsoSource.setSelectedId(4,juce::dontSendNotification);
        cameraSource.setSelectedId(3,juce::dontSendNotification);
        const char* names[]{"몸통 각도 (+왼쪽)","축→머리 앞","축→머리 왼쪽",
                            "웹캠 앞","웹캠 왼쪽","웹캠 위","웹캠 좌우각","웹캠 상하각","웹캠 기울기"};
        for (size_t i=0;i<poseValues.size();++i)
        {
            const bool angle=i==0 || i>=6;
            const double limit=angle ? 180 : 1000;
            page->addChildComponent(poseLabels[i]);
            page->addChildComponent(poseValues[i]);
            labelStyle(poseLabels[i],juce::String::fromUTF8(names[i]));
            numberStyle(poseValues[i],-limit,limit,.1,0,angle ? juce::String::fromUTF8("°") : " cm");
        }
        guideEnabled.setButtonText(juce::String::fromUTF8("머리 추적으로 자세 맞추기"));
        guideEnabled.setComponentID("measurement.pose.guide");
        guideVoice.setButtonText(juce::String::fromUTF8("한국어 음성 안내"));
        guideVoice.setTooltip(juce::String::fromUTF8("Windows 기본 음성 출력 사용 · 녹음 전 안내 종료 후 1.5초 대기"));
        guideEnabled.onClick=[this]{updateGuideControls(); updateCameraControls(); layoutContent();};
        cameraSource.onChange=[this]{updateCameraControls();};
        labelStyle(goalYawLabel,juce::String::fromUTF8("회전 (+왼쪽)"));
        labelStyle(goalXLabel,juce::String::fromUTF8("좌우 (+오른쪽)"));
        labelStyle(goalZLabel,juce::String::fromUTF8("앞뒤 (+앞)"));
        numberStyle(goalYaw,-180,180,1,0,juce::String::fromUTF8("°"));
        numberStyle(goalX,-15,15,1,0," cm"); numberStyle(goalZ,-15,15,1,0," cm");
        labelStyle(guideStatus,juce::String::fromUTF8("정면에서 기준점을 설정하세요. 측정 시작을 누르면 자세를 안내하고 1.5초간 안정된 뒤 직접 측정합니다."));
    }
    swapInputs.setComponentID ("measurement.microphones.swap");
    earSetup.setVisible (headphones);
    checkConnectionsButton.setVisible (headphones);
    connectionStatus.setVisible (headphones);
    checkConnectionsButton.setComponentID ("measurement.connections.check");
    checkConnectionsButton.setButtonText (juce::String::fromUTF8 ("입출력 연결 확인"));
    ui::styleSecondaryButton (checkConnectionsButton);
    checkConnectionsButton.onClick = [this] { checkConnections(); };
    labelStyle (connectionStatus, juce::String::fromUTF8 ("연결 확인 전 · 측정 시작에서도 현재 입출력을 확인합니다."));
    connectionStatus.setJustificationType (juce::Justification::topLeft);
    connectionStatus.setMinimumHorizontalScale (1.0f);
    // Korean display captions; stable control IDs and saved values are unchanged.
    choosePlayer.setButtonText (juce::String::fromUTF8 ("mpv.exe 선택..."));
    chooseMedia.setButtonText (juce::String::fromUTF8 ("Atmos 파일 선택..."));
    refreshHdmi.setButtonText (juce::String::fromUTF8 ("HDMI 출력 새로 고침"));
    preparePlayer.setButtonText (juce::String::fromUTF8 ("비트스트림 확인"));
    playOnly.setButtonText (juce::String::fromUTF8 ("파일 재생"));
    playAndRecord.setButtonText (juce::String::fromUTF8 ("재생하며 녹음"));
    stopPlayer.setButtonText (juce::String::fromUTF8 ("재생 중지"));
    receiverTools.setButtonText (juce::String::fromUTF8 ("외부 리시버 / 인코딩 파일 측정"));
    useCurrent.setButtonText (juce::String::fromUTF8 ("공간 처리 배치 사용"));
    exportPackage.setButtonText (juce::String::fromUTF8 ("PCM 패키지 내보내기..."));
    loadPackage.setButtonText (juce::String::fromUTF8 ("스윕 패키지 불러오기..."));
    recordExternal.setButtonText (juce::String::fromUTF8 ("외부 재생 녹음"));
    importWav.setButtonText (juce::String::fromUTF8 ("녹음 WAV 가져오기..."));
    measureDirect.setButtonText (juce::String::fromUTF8 ("측정 시작 · 인터페이스 출력"));
    swapInputs.setButtonText (juce::String::fromUTF8 ("좌우 바꾸기"));
    stop.setButtonText (juce::String::fromUTF8 ("측정 중지"));
    measureDirect.setComponentID("measurement.capture.start");stop.setComponentID("measurement.capture.stop");status.setComponentID("measurement.capture.state");
    exportResponse.setButtonText (juce::String::fromUTF8 ("원본 응답 내보내기..."));
    useHeadphone.setButtonText (juce::String::fromUTF8 ("저장 후 보정 초안 열기..."));
    subwooferLabel.setText (juce::String::fromUTF8 ("서브우퍼 (마지막 측정)"), juce::dontSendNotification);

    ui::styleSecondaryButton (swapInputs);
    swapInputs.onClick = [this]
    {
        if (! swapInputs.isEnabled()) return;
        const auto previousLeft = leftInput.getSelectedId();
        leftInput.setSelectedId (rightInput.getSelectedId(), juce::dontSendNotification);
        rightInput.setSelectedId (previousLeft, juce::dontSendNotification);
        pendingHeadphoneLeft = {};
        updateControls();
    };
    useHeadphone.setVisible(headphones);
    ui::stylePrimaryButton(useHeadphone);
    labelStyle (title, juce::String::fromUTF8("공간용 다방향 측정"), true);
    labelStyle (note, juce::String::fromUTF8("모든 스피커의 원시 BRIR·ORIR을 공통 타이밍과 명확한 채널 식별자로 측정합니다."));
    measurement_ui::styleWorkflowSection(mappingTitle,1);measurement_ui::styleWorkflowSection(captureTitle,2);measurement_ui::styleWorkflowSection(resultTitle,3);
    mappingTitle.setComponentID("measurement.setup.title");captureTitle.setComponentID("measurement.capture.title");resultTitle.setComponentID("measurement.review.title");
    labelStyle (layoutLabel, juce::String::fromUTF8("스피커 배치 · 재생 구성 또는 수동 선택"));
    labelStyle (mappingHeader, juce::String::fromUTF8 ("원래 채널 역할 / 실제 설치 각도"));
    page->outputHeading.setText (engine.isProcessorIntegrated() ? juce::String::fromUTF8 ("SPARC 출력\n/ 편집 채널")
                                                              : juce::String::fromUTF8 ("장치 출력\n/ 편집 채널"), juce::dontSendNotification);
    labelStyle (modeLabel, juce::String::fromUTF8("마이크"));
    labelStyle (leftLabel, juce::String::fromUTF8("왼쪽 귀 마이크 입력"));
    labelStyle (rightLabel, juce::String::fromUTF8("오른쪽 귀 마이크 입력"));
    labelStyle (durationLabel, juce::String::fromUTF8("스피커별 스윕 시간"));
    labelStyle (levelLabel, juce::String::fromUTF8("스윕 레벨"));
    labelStyle (mappingNote, juce::String::fromUTF8 ("Dolby 배치는 측정 시작값입니다. 실제 설치 각도: 정면 0°, 왼쪽 + / 오른쪽 −, 위쪽 +. 원래 채널 역할과 출력 번호는 유지됩니다. SUB1..N은 마지막에 저역 스윕으로 측정합니다. HDMI LFE는 한 트랙이며 측정 트림은 복원 시 제거됩니다."));
    labelStyle (captureNote, juce::String::fromUTF8("마이크 입력과 스윕 레벨을 선택한 뒤 위에 배정한 인터페이스 출력을 측정하세요. 아래의 외부 리시버 도구는 선택 사항입니다."));
    labelStyle (atmosTrackLabel, juce::String::fromUTF8("오디오 트랙 ID"));
    labelStyle (atmosNote, juce::String::fromUTF8 ("리시버 재생: mpv.exe와 인코딩된 DD+ / TrueHD Atmos 파일, HDMI 출력을 선택하고 비트스트림을 확인하세요. 측정 응답에는 AVR 디코딩과 저음 관리가 포함됩니다."));
    labelStyle (atmosStatus, juce::String::fromUTF8("플레이어 미선택. 리시버 재생에 사용할 PCM stem은 Atmos 인코딩이 필요합니다."));
    atmosDevice.setTextWhenNothingSelected (juce::String::fromUTF8("수신기 HDMI 출력 선택"));
    ui::styleComboBox (atmosDevice);
    numberStyle (atmosTrack, 1, 999, 1, 1);
    atmosTrack.setTooltip (juce::String::fromUTF8 ("mpv 오디오 트랙 ID입니다. 비트스트림 사전 검사는 기본 트랙 대신 이 트랙을 확인합니다."));
    labelStyle (packageStatus, juce::String::fromUTF8("외부 스윕 패키지 없음."));
    labelStyle (status, juce::String::fromUTF8("측정 대기. 장치·환경에서 실제 오디오 입출력을 먼저 설정하세요."));
    labelStyle (resultStatus, juce::String::fromUTF8("응답 없음. 내보내기는 공통 클록 복원을 포함하며 추가 정렬·EQ·정규화를 하지 않습니다."));
    for (auto* text : { &note, &mappingNote, &captureNote, &packageStatus, &status, &resultStatus, &atmosNote, &atmosStatus })
        text->setJustificationType (juce::Justification::topLeft);
    for (auto* button : { &useCurrent, &exportPackage, &loadPackage, &recordExternal, &importWav, &measureDirect, &exportResponse,
        &choosePlayer, &chooseMedia, &refreshHdmi, &preparePlayer, &playOnly, &playAndRecord, &stopPlayer })
    { ui::styleSecondaryButton (*button); button->setWantsKeyboardFocus (true); }
    ui::stylePrimaryButton (exportPackage); ui::stylePrimaryButton (measureDirect); ui::styleDangerButton (stop);
    ui::stylePrimaryButton (playAndRecord);
    choosePlayer.onClick = [this] { chooseAtmosFile (true); };
    chooseMedia.onClick = [this] { chooseAtmosFile (false); };
    refreshHdmi.onClick = [this] { if (atmosPlayer.discover (atmosExecutable)) startTimerHz (8); };
    preparePlayer.onClick = [this] { prepareAtmos(); };
    atmosDevice.onChange = [this] { atmosPlayer.stop(); updateControls(); };
    atmosTrack.onValueChange = [this] { atmosPlayer.stop(); updateControls(); };
    playOnly.onClick = [this] { playAtmos(); };
    receiverTools.setComponentID("measurement.receiverTools");
    receiverTools.onClick = [this] { layoutContent(); };
    playAndRecord.onClick = [this] { atmosCapture = true; atmosFailure.clear(); startCapture (true); };
    stopPlayer.onClick = [this] { if (atmosCapture && busy) cancel(); else atmosPlayer.stop(); };
    stop.setWantsKeyboardFocus (true);
    ui::styleComboBox (leftInput); ui::styleComboBox (rightInput);
    leftInput.addItem (juce::String::fromUTF8("입력 1 · 연결 확인 전"),1);
    rightInput.addItem (juce::String::fromUTF8("입력 2 · 연결 확인 전"),2);
    leftInput.setSelectedId (1,juce::dontSendNotification);rightInput.setSelectedId (2,juce::dontSendNotification);
    leftInput.setComponentID ("measurement.microphone.left");
    rightInput.setComponentID ("measurement.microphone.right");
    leftInput.setTooltip (juce::String::fromUTF8("물리 마이크 입력 번호는 1부터 셉니다. 왼쪽 귀의 마이크를 확인하세요."));
    rightInput.setTooltip (juce::String::fromUTF8("물리 마이크 입력 번호는 1부터 셉니다. 오른쪽 귀의 마이크를 확인하세요."));
    leftInput.onChange = rightInput.onChange = [this] { pendingHeadphoneLeft = {}; updateControls(); };
    numberStyle (duration, 0.1, 10, 0.1, 5, " s");
    numberStyle (level, -60, -3, 0.5, -18, " dBFS");
    if(!headphones&&engine.isProcessorIntegrated())
    {
        studioSettings.bind(duration,level);
        for(auto* c:std::initializer_list<juce::Component*>{&studioMic,&studioSettings,&studioMeters,&reviewMapping})
            page->addChildComponent(c);
        studioMic.isBlocked=[this]{return busy||workflowHeld;};
        studioMic.onHeightChanged=[this]{layoutContent();};
        studioMic.onChanged=[this]{refreshMicrophoneChoices();updateControls();};
        reviewMapping.onClick=[this]{viewport.setViewPosition(0,page->cards[0].getY());};
    }
    duration.onValueChange = [this] { invalidateSequence(); };
    level.onValueChange = [this] { invalidateSequence(); };
    mode.addItem (juce::String::fromUTF8("BRIR · 양 귀 마이크 2개"), 1); mode.addItem (juce::String::fromUTF8("ORIR · 무지향 마이크 1개"), 2);
    mode.setSelectedId (1, juce::dontSendNotification);
    preset.setComponentID("measurement.layout.preset");
    presetKinds = spatial::selectableLayouts();
    subwoofers.setComponentID("measurement.layout.subwoofers");ui::styleComboBox(subwoofers);
    for(int i=0;i<=4;++i)subwoofers.addItem(juce::String(i),i+1);
    subwoofers.setSelectedId(1,juce::dontSendNotification);
    subwoofers.onChange=[this]
    {
        if(busy||headphones)return;
        subwooferCountExplicit=true;
        std::vector<measurements::LayoutSweepMapping> retained;
        for(size_t i=0;i<layout.channels.size();++i)retained.push_back({layout.channels[i].id,(int)outputChannels[i]->getValue()-1,outputTrims[i]->getValue()});
        // A legacy single LFE becomes the first independently measured subwoofer.
        if(std::none_of(retained.begin(),retained.end(),[](const auto& m){return m.channelId=="SUB1";}))
            for(auto& item:retained)if(item.channelId=="LFE"){item.channelId="SUB1";break;}
        setLayout(measurements::layoutWithMeasuredSubwoofers(layout,subwoofers.getSelectedId()-1),&retained);
    };
    for (size_t i = 0; i < presetKinds.size(); ++i)
        preset.addItem (juce::String (spatial::makeLayout (presetKinds[i]).label), (int) i + 1);
    // Stereo and Quad start without a sub. Follow the new template's LFE
    // count until the user chooses a physical count or loads a package.
    const auto useLayout = [this](const spatial::SpatialLayout& next)
    {
        followPlayback=false;
        const int count = subwooferCountExplicit ? subwoofers.getSelectedId()-1
            : (int) std::count_if(next.channels.begin(),next.channels.end(),[](const auto& d){return d.isLfe;});
        setLayout(measurements::layoutWithMeasuredSubwoofers(next,count));
    };
    preset.onChange = [this,useLayout]
    {
        const int id=preset.getSelectedId();
        if(!busy && id>0 && id<=(int)presetKinds.size())
            useLayout(spatial::makeLayout(presetKinds[(size_t)id-1]));
    };
    mode.onChange = [this] { updateControls(); layoutContent(); };
    useCurrent.onClick = [this,useLayout]
    {
        if(busy||!currentLayoutProvider)return;
        const auto current=currentLayoutProvider();std::set<std::string> roles;
        for(const auto& d:current.channels)if(!d.isLfe)roles.insert(d.id);
        bool supported=false;
        for(auto kind:presetKinds)
        {std::set<std::string> candidate;for(const auto& d:spatial::makeLayout(kind).channels)if(!d.isLfe)candidate.insert(d.id);supported=supported||candidate==roles;}
        if(!supported){status.setText(juce::String::fromUTF8("새 측정은 Dolby 배치 템플릿을 선택하세요. 이전에 저장한 다른 배치는 스윕 패키지 불러오기로 유지할 수 있습니다."),juce::dontSendNotification);return;}
        useLayout(current);
    };
    exportPackage.onClick = [this] { chooseDirectory (Action::exportPackage); };
    loadPackage.onClick = [this] { chooseDirectory (Action::loadPackage); };
    exportResponse.onClick = [this] { chooseDirectory (Action::exportResponse); };
    useHeadphone.onClick = [this] { chooseDirectory (Action::useHeadphone); };
    recordExternal.onClick = [this] { atmosCapture = false; startCapture (true); };
    measureDirect.onClick = [this] { atmosCapture = false; startCapture (false); };
    importWav.onClick = [this] { importRecording(); };
    stop.onClick = [this] { cancel(); };
    // A first speaker sweep must address only FL and FR. Subs are explicit.
    auto initial = spatial::makeLayout (spatial::LayoutKind::stereo);
    setLayout (headphones?std::move(initial):measurements::layoutWithMeasuredSubwoofers(initial,0));
    if (headphones)
    {
        setComponentID("measurement.headphone");
        labelStyle(title,juce::String::fromUTF8("헤드폰 보정용 측정"),true);
        labelStyle(note,juce::String::fromUTF8("귀 마이크·커플러로 헤드폰 좌·우를 측정하고 보정 초안을 만듭니다."));
        measurement_ui::styleWorkflowSection(mappingTitle,1);
        labelStyle(mappingHeader,juce::String::fromUTF8 ("이어피스"));
        page->outputHeading.setText (juce::String::fromUTF8 ("출력 번호"), juce::dontSendNotification);
        labelStyle(mappingNote,juce::String::fromUTF8 ("출력 번호는 1부터 시작합니다. 헤드폰 앰프 출력을 사용하세요. 재생 DSP는 우회하며 복원된 응답에서 스윕 레벨과 출력별 트림을 제거합니다."));
        labelStyle(captureNote,juce::String::fromUTF8 ("측정 중 마이크 게인·착용 상태를 유지하세요. 새 왼쪽 측정이 완료되면 오른쪽을 새로 측정해 쌍을 완성하세요."));
        measurement_ui::styleWorkflowSection(resultTitle,3);
        labelStyle(resultStatus,juce::String::fromUTF8 ("아직 완성된 쌍이 없습니다. 레벨을 자동 정규화하지 않습니다. 마이크/커플러 또는 귀 안 측정 방식에 맞는 타깃이 필요합니다."));
        labelStyle(leftLabel,juce::String::fromUTF8("왼쪽 / 단일 마이크 입력"));
        labelStyle(durationLabel,juce::String::fromUTF8("좌·우별 스윕 시간"));
        mode.clear(juce::dontSendNotification);
        mode.addItem(juce::String::fromUTF8("마이크 두 개: 왼쪽·오른쪽"),1);
        mode.addItem(juce::String::fromUTF8("마이크 한 개: 왼쪽 측정"),2);
        mode.addItem(juce::String::fromUTF8("마이크 한 개: 오른쪽 측정"),3);
        mode.setSelectedId(1,juce::dontSendNotification);
        measureDirect.setButtonText(juce::String::fromUTF8("측정 시작 · 헤드폰"));
        exportResponse.setButtonText(juce::String::fromUTF8("헤드폰 좌·우 내보내기..."));
        for (auto* control : std::initializer_list<juce::Component*> {&layoutLabel,&preset,&useCurrent,&exportPackage,
            &loadPackage,&recordExternal,&importWav,&packageStatus,&choosePlayer,&chooseMedia,&refreshHdmi,&preparePlayer,
            &playOnly,&playAndRecord,&stopPlayer,&atmosDevice,&atmosTrack,&atmosTrackLabel,&atmosStatus,&atmosNote,&receiverTools,&subwoofers,&subwooferLabel})
            control->setVisible(false);
        directionLabels[0]->setText(juce::String::fromUTF8("왼쪽 이어피스"),juce::dontSendNotification);
        directionLabels[1]->setText(juce::String::fromUTF8("오른쪽 이어피스"),juce::dontSendNotification);
    }
    title.setTooltip(note.getText());
    mappingTitle.setTooltip(mappingNote.getText());
    measureDirect.setDescription(captureNote.getText());
    measureDirect.setTooltip(captureNote.getText());
    for(auto* guide : { &note, &mappingNote, &captureNote })guide->setVisible(false);
    updateControls();
    activatePage();
}

LayoutSweepMeasurementComponent::~LayoutSweepMeasurementComponent()
{
    stopTimer(); cancelPendingUpdate();
    atmosPlayer.stop();
    if (cancelToken) cancelToken->store (true);
    ++generation;
    if (capturing) engine.cancelMeasurementCapture (this);
    worker.removeAllJobs (true, -1); // Only teardown joins; ordinary Cancel never waits.
    if (postProcessingHeld) engine.endMeasurementPostProcessing (this);
    engine.endMeasurementWorkflow (this);
    viewport.setViewedComponent (nullptr, false);
}

namespace
{
struct PlaybackSweep
{
    spatial::SpatialLayout layout{"playback", "Playback", {}};
    std::vector<measurements::LayoutSweepMapping> mapping;
};

// Follow installed speaker outputs only. Output indices are device lanes,
// never the channel order of a virtual renderer or of a saved BRIR.
PlaybackSweep playbackSweep(const PlaybackOutputState* state,const juce::String& topology,juce::String* error=nullptr)
{
    if (!state || state->selected!=PlaybackOutputType::speakers
        || !state->active().configured || state->active().topology!=topology) return {};
    const auto& bank=state->active();
    const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state->layout.outputChannels;
    const auto catalogue=spatial::channelCatalogue();
    PlaybackSweep result;
    if(outputs.size()>32)return {};
    const auto append=[&](size_t i,spatial::SpeakerDirection direction)
    {
        const auto& endpoint=outputs[i].endpoint;
        if(endpoint.positioned)
        {
            direction.azimuthDegrees=endpoint.azimuth;
            direction.elevationDegrees=endpoint.elevation;
            direction.distanceMetres=endpoint.distance;
        }
        result.mapping.push_back({direction.id,(int)i,0.0});
        result.layout.channels.push_back(std::move(direction));
    };
    for(size_t i=0;i<outputs.size();++i)
    {
        const auto& output=outputs[i];
        if(output.role!=OutputRole::speaker)continue;
        const auto id=output.speakerPosition.toStdString();
        const int index=spatial::findChannel(catalogue,id);
        if(index<0||catalogue.channels[(size_t)index].isLfe)return {};
        append(i,catalogue.channels[(size_t)index]);
    }
    if(result.mapping.empty())return {};
    const auto speakers=result.mapping.size();
    const int count=playbackOptionalCount(*state,OutputRole::lfe);
    const auto unsupportedSub=[error]
    {
        if(error)*error=juce::String::fromUTF8("자동 측정은 SUB1~SUB4만 지원합니다. 활성 서브우퍼 번호와 개수를 확인하세요.");
        return PlaybackSweep{};
    };
    if(count<0)return {};
    if(count>4)return unsupportedSub();
    for(size_t i=0;i<outputs.size();++i)
    {
        if(!playbackOptionalIncluded(*state,(int)i,OutputRole::lfe))continue;
        auto id=outputs[i].speakerPosition.toStdString();
        if(id.empty()||id=="LFE")id="SUB"+std::to_string(result.mapping.size()-speakers+1);
        if(id.size()!=4||id.compare(0,3,"SUB")!=0||id[3]<'1'||id[3]>'4')return unsupportedSub();
        append(i,{id,"Subwoofer",0,0,1,true});
    }
    if(result.mapping.size()!=speakers+(size_t)count||!spatial::validateLayout(result.layout).empty())return {};
    result.layout.label=std::to_string(speakers)+" speakers / "+std::to_string(count)+" SUB";
    return result;
}

bool samePlaybackSweep(const PlaybackSweep& next,const spatial::SpatialLayout& layout,
                       const std::vector<std::unique_ptr<juce::Slider>>& outputs)
{
    if(next.mapping.empty()||next.mapping.size()!=outputs.size()||layout.channels.size()!=outputs.size())return false;
    for(size_t i=0;i<outputs.size();++i)
    {
        const auto& a=next.layout.channels[i];
        const auto& b=layout.channels[i];
        if(a.id!=b.id||a.azimuthDegrees!=b.azimuthDegrees||a.elevationDegrees!=b.elevationDegrees
            ||a.distanceMetres!=b.distanceMetres||(int)outputs[i]->getValue()!=next.mapping[i].outputChannel+1)return false;
    }
    return true;
}
}

void LayoutSweepMeasurementComponent::setPlaybackSource(std::function<const PlaybackOutputState*()> provider)
{
    if(headphones||playbackSource||!provider)return;
    playbackSource=std::move(provider);
    followPlayback=true;
    preset.addSeparator();
    preset.addItem(juce::String::fromUTF8("공간 처리 배치 사용"),1001);
    const auto virtualLayout=useCurrent.onClick;
    const auto manualLayout=preset.onChange;
    preset.onChange=[this,virtualLayout,manualLayout]
    {
        if(busy)return;
        if(preset.getSelectedId()!=1001){manualLayout();return;}
        // This item is an import command. Keep the applied selection if import fails.
        const auto label=juce::String(layout.label);
        preset.setText(!followPlayback ? label
            : playbackValid ? juce::String::fromUTF8("재생 구성 · ")+label
                            : juce::String::fromUTF8("재생 구성 확인 필요"),juce::dontSendNotification);
        virtualLayout();
    };
    preset.setText(juce::String::fromUTF8("재생 구성 확인 필요"),juce::dontSendNotification);
    useCurrent.setButtonText(juce::String::fromUTF8("재생 구성 가져오기"));
    useCurrent.onClick=[this]
    {
        if(busy||!useCurrent.isEnabled())return;
        if(!followPlayback)playbackValid=false;
        followPlayback=true;
        refreshPlaybackLayout();
    };
    updateControls();
}

bool LayoutSweepMeasurementComponent::playbackLayoutMatches() const
{
    return !followPlayback||(playbackValid&&playbackSource
        &&playbackTopology==engine.getProcessorOutputTopologyIdentifier()
        &&samePlaybackSweep(playbackSweep(playbackSource(),playbackTopology),layout,outputChannels));
}

void LayoutSweepMeasurementComponent::refreshPlaybackLayout()
{
    if(!followPlayback||!playbackSource||busy||!useCurrent.isEnabled())return;
    const auto topology=engine.getProcessorOutputTopologyIdentifier();
    juce::String reason;
    auto next=playbackSweep(playbackSource(),topology,&reason);
    if(playbackValid&&topology==playbackTopology&&samePlaybackSweep(next,layout,outputChannels))return;
    playbackValid=!next.mapping.empty();
    if(!playbackValid)
    {
        if(reason.isEmpty())reason=juce::String::fromUTF8("현재 장치에 스피커 위치와 SUB를 배정하고 적용하세요. SPK 번호만 있는 출력은 방향을 알 수 없어 수동 배치가 필요합니다.");
        preset.setText(juce::String::fromUTF8("재생 구성 확인 필요"),juce::dontSendNotification);
        status.setText(reason,juce::dontSendNotification);
        invalidateSequence();
        return;
    }
    playbackTopology=topology;
    subwooferCountExplicit=false;
    setLayout(std::move(next.layout),&next.mapping);
    preset.setText(juce::String::fromUTF8("재생 구성 · ")+juce::String(layout.label),juce::dontSendNotification);
    status.setText(juce::String::fromUTF8("재생 구성의 물리 출력 번호를 확인하세요. 직접 측정에서는 재생 보정을 우회합니다."),juce::dontSendNotification);
}

void LayoutSweepMeasurementComponent::activatePage()
{
    playbackEntryPending=followPlayback;
    triggerAsyncUpdate();
}
bool LayoutSweepMeasurementComponent::canExportImpulseResponses() const
{
    const auto playback=atmosPlayer.snapshot().state;
    if(chooser||busy||playback==AtmosFilePlayer::State::preparing||playback==AtmosFilePlayer::State::playing
        ||(engine.isMeasurementWorkflowBusy()&&!engine.isMeasurementWorkflowOwnedBy(this)))return false;
    if(!headphones)return capturedSequence&&bool(*capturedSequence)&&recovery&&bool(*recovery);
    return std::all_of(headphonePair.begin(),headphonePair.end(),[](const auto& ear)
        {return ear.sequence&&bool(*ear.sequence)&&ear.recovery&&bool(*ear.recovery);});
}
bool LayoutSweepMeasurementComponent::exportImpulseResponses()
{
    updateControls();
    if(!canExportImpulseResponses())return false;
    chooseDirectory(Action::exportResponse);return true;
}
bool LayoutSweepMeasurementComponent::setMicrophoneFamily (bool binaural)
{
    if (headphones) return false;
    const int selected=binaural?1:2;
    const auto playback=atmosPlayer.snapshot().state;
    if (mode.getSelectedId()!=selected && (busy || playback==AtmosFilePlayer::State::playing
        || playback==AtmosFilePlayer::State::preparing || (engine.isMeasurementWorkflowBusy()&&!engine.isMeasurementWorkflowOwnedBy(this)))) return false;
    if(!fixedMicrophoneFamily||mode.getSelectedId()!=selected)viewport.setViewPosition(0,0);
    fixedMicrophoneFamily=true;
    mode.setSelectedId(selected,juce::dontSendNotification);mode.setVisible(false);modeLabel.setVisible(false);
    title.setText(binaural?juce::String::fromUTF8("양이 측정 · 스피커별 응답"):juce::String::fromUTF8("무지향 측정 · 배치 스윕"),juce::dontSendNotification);
    updateControls();layoutContent();return true;
}

void LayoutSweepMeasurementComponent::refreshMicrophoneChoices()
{
    const auto revision=engine.getAudioDeviceLifecycleGeneration();
    const auto active = engine.measurementInputMask();
    const auto deviceId = engine.measurementMicrophoneId();
    if (revision == microphoneChoiceGeneration && active == displayedMicrophoneInputs
        && deviceId == displayedMicrophoneDevice) return;
    microphoneChoiceGeneration=revision;
    displayedMicrophoneInputs = active;
    displayedMicrophoneDevice = deviceId;
    const auto names = engine.measurementInputNames();
    auto channelCount=names.size();
    for(auto physical=active.findNextSetBit(0);physical>=0;physical=active.findNextSetBit(physical+1))
        channelCount=juce::jmax(channelCount,physical+1);
    for(auto* box:{&leftInput,&rightInput})
    {
        const int selected=juce::jmax(1,box->getSelectedId());
        box->clear(juce::dontSendNotification);
        bool retained=false;
        for(int i=0;i<channelCount&&i<256;++i)if(active[i])
        {
            auto label=juce::String::fromUTF8("물리 입력 ")+juce::String(i+1);
            if(juce::isPositiveAndBelow(i,names.size())&&names[i].isNotEmpty())label+=juce::String::fromUTF8 (" · ")+names[i];
            box->addItem(label,i+1);retained=retained||selected==i+1;
        }
        if(!retained)box->addItem(juce::String(selected)+juce::String::fromUTF8(" · 현재 사용할 수 없음"),selected);
        box->setSelectedId(selected,juce::dontSendNotification);
    }
}
void LayoutSweepMeasurementComponent::visibilityChanged() { triggerAsyncUpdate(); }
void LayoutSweepMeasurementComponent::handleAsyncUpdate()
{
    refreshMicrophoneChoices();
    updateControls();
    if(playbackEntryPending||isShowing())refreshPlaybackLayout();
    playbackEntryPending=false;
    const auto state = atmosPlayer.snapshot().state;
    if (isShowing() || busy || workflowHeld || state == AtmosFilePlayer::State::preparing || state == AtmosFilePlayer::State::playing)
        startTimerHz (8); else stopTimer();
}
void LayoutSweepMeasurementComponent::resized()
{
    viewport.setBounds (getLocalBounds());
    layoutContent();
}

void LayoutSweepMeasurementComponent::setLayout (spatial::SpatialLayout requested,
    const std::vector<measurements::LayoutSweepMapping>* mapping)
{
    const auto error = spatial::validateLayout (requested);
    if (! error.empty()) { status.setText (juce::String (error), juce::dontSendNotification); return; }
    layout = std::move (requested);
    subwoofers.setSelectedId(1+(int)std::count_if(layout.channels.begin(),layout.channels.end(),[](const auto& d){return d.isLfe;}),juce::dontSendNotification);
    directionLabels.clear(); angleLabels.clear();outputChannels.clear(); outputTrims.clear();azimuths.clear();elevations.clear();
    preset.setSelectedId (0, juce::dontSendNotification);
    preset.setText (juce::String (layout.label), juce::dontSendNotification);
    std::set<int> reservedOutputs;
    if(mapping)for(const auto& item:*mapping)
        if(std::any_of(layout.channels.begin(),layout.channels.end(),[&](const auto& c){return c.id==item.channelId;}))
            reservedOutputs.insert(item.outputChannel+1);
    for (size_t i = 0; i < layout.channels.size(); ++i)
    {
        auto name = std::make_unique<juce::Label>();
        labelStyle (*name, juce::String (layout.channels[i].id) + " - " + juce::String (layout.channels[i].label));
        auto output = std::make_unique<juce::Slider>();
        int selected = (int) i + 1; double trimDb=0;
        bool retained=false;
        if (mapping != nullptr)
            for (const auto& item : *mapping) if (item.channelId == layout.channels[i].id) { selected = item.outputChannel + 1; trimDb=item.measurementTrimDb; retained=true; }
        if(!retained){while(reservedOutputs.count(selected)&&selected<=128)++selected;reservedOutputs.insert(selected);}
        numberStyle (*output, 1, 128, 1, selected);
        output->onValueChange = [this] { invalidateSequence(); };
        output->setComponentID ("measurement.layout.route." + juce::String (layout.channels[i].id));
        page->addAndMakeVisible (*name); page->addAndMakeVisible (*output);
        auto trim=std::make_unique<juce::Slider>(); numberStyle(*trim,-36,12,.5,trimDb," dB");
        trim->setTooltip(juce::String::fromUTF8("측정 전용 채널 게인입니다. 복원된 IR에서 한 번 제거하며 원본 녹음은 유지됩니다."));
        trim->setComponentID("measurement.layout.trim."+juce::String(layout.channels[i].id));
        trim->onValueChange=[this]{invalidateSequence();}; page->addAndMakeVisible(*trim); outputTrims.push_back(std::move(trim));
        auto angleLabel=std::make_unique<juce::Label>();labelStyle(*angleLabel,juce::String::fromUTF8("방위각 / 고도 (°)"));
        auto azimuth=std::make_unique<juce::Slider>(),elevation=std::make_unique<juce::Slider>();
        numberStyle(*azimuth,-180,180,.1,layout.channels[i].azimuthDegrees,juce::String::charToString (0x00b0));
        numberStyle(*elevation,-90,90,.1,layout.channels[i].elevationDegrees,juce::String::charToString (0x00b0));
        const auto role=juce::String(layout.channels[i].id);
        azimuth->setComponentID("measurement.layout.azimuth."+role);elevation->setComponentID("measurement.layout.elevation."+role);
        azimuth->setName(role+juce::String::fromUTF8(" 실제 방위각"));elevation->setName(role+juce::String::fromUTF8(" 실제 고도"));
        azimuth->setTooltip(juce::String::fromUTF8("청취자 기준: 정면 0°, 왼쪽 +, 오른쪽 −. 원래 채널 역할과 AVR 슬롯은 유지합니다."));
        elevation->setTooltip(juce::String::fromUTF8("수평 0°, 위쪽 +90°, 아래쪽 −90°. 측정 응답과 함께 저장하고 렌더러의 실제 방향으로 사용합니다."));
        auto* az=azimuth.get();auto* el=elevation.get();
        azimuth->onValueChange=elevation->onValueChange=[this,i,az,el]{layout.channels[i].azimuthDegrees=az->getValue();layout.channels[i].elevationDegrees=el->getValue();invalidateSequence();};
        page->addChildComponent(*angleLabel);page->addChildComponent(*azimuth);page->addChildComponent(*elevation);
        angleLabel->setVisible(!headphones);azimuth->setVisible(!headphones);elevation->setVisible(!headphones);
        angleLabels.push_back(std::move(angleLabel));azimuths.push_back(std::move(azimuth));elevations.push_back(std::move(elevation));
        directionLabels.push_back (std::move (name)); outputChannels.push_back (std::move (output));
    }
    // Publish the rebuilt route controls before any invalidation refresh reads them.
    invalidateSequence();
    layoutContent(); updateControls();
}

void LayoutSweepMeasurementComponent::chooseDirectory (Action action)
{
    if (busy || chooser) return;
    chooser = std::make_unique<juce::FileChooser> (action == Action::loadPackage
        ? juce::String::fromUTF8 ("내보낸 스윕 패키지 선택") : juce::String::fromUTF8 ("새 내보내기 폴더의 상위 폴더 선택"));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safe = juce::Component::SafePointer<LayoutSweepMeasurementComponent> (this), action] (const juce::FileChooser& dialog)
        {
            if (safe == nullptr) return;
            const auto file = dialog.getResult(); safe->chooser.reset();
            if(action==Action::exportResponse&&!safe->canExportImpulseResponses())return;
            if (file.isDirectory() && ! safe->busy) safe->launch (action, file);
        });
}

void LayoutSweepMeasurementComponent::importRecording()
{
    if (busy || chooser || ! sequence) return;
    chooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("녹음한 모노 / 스테레오 WAV 가져오기 (48 kHz)"), juce::File(), "*.wav");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<LayoutSweepMeasurementComponent> (this)] (const juce::FileChooser& dialog)
        {
            if (safe == nullptr) return;
            const auto file = dialog.getResult(); safe->chooser.reset();
            if (file.existsAsFile() && ! safe->busy)
            { safe->pendingTransport = "Imported recording; external playback / codec channel verification pending";
              safe->captureInputs = { -1, -1 }; // Imported WAV channels have no known physical microphone mapping.
              safe->launch (Action::recover, file); }
        });
}

void LayoutSweepMeasurementComponent::chooseAtmosFile (bool executable)
{
    if (busy || chooser) return;
    chooser = std::make_unique<juce::FileChooser> (executable ? juce::String::fromUTF8 ("mpv.exe 선택") : juce::String::fromUTF8 ("인코딩된 Atmos 파일 선택"),
        juce::File(), executable ? "*.exe" : "*.mp4;*.mkv;*.m2ts;*.ts;*.eac3;*.thd;*.truehd");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<LayoutSweepMeasurementComponent> (this), executable] (const juce::FileChooser& dialog)
        {
            if (safe == nullptr) return;
            const auto file = dialog.getResult(); safe->chooser.reset();
            if (! file.existsAsFile() || safe->busy) return;
            safe->atmosPlayer.stop();
            if (executable)
            {
                safe->atmosExecutable = file; safe->choosePlayer.setButtonText (file.getFileName());
                safe->atmosDevices.clear(); safe->atmosDevice.clear (juce::dontSendNotification);
                safe->atmosPlayer.discover (file);
            }
            else { safe->atmosMedia = file; safe->chooseMedia.setButtonText (file.getFileName()); }
            safe->startTimerHz (8); safe->updateControls();
        });
}

void LayoutSweepMeasurementComponent::prepareAtmos()
{
    const int device = atmosDevice.getSelectedId() - 1;
    if (busy || device < 0 || device >= (int) atmosDevices.size()) return;
    if(!engine.beginMeasurementWorkflow(this))
    {status.setText(juce::String::fromUTF8("다른 측정이 진행 중입니다. 완료하거나 취소한 뒤 시작하세요."),juce::dontSendNotification);return;}
    workflowHeld=true;
    AtmosFilePlayer::Configuration config;
    config.executable = atmosExecutable; config.media = atmosMedia;
    config.deviceId = atmosDevices[(size_t) device].id; config.audioTrack = (int) atmosTrack.getValue();
    if (! atmosPlayer.prepare (std::move (config)))
        atmosStatus.setText (juce::String::fromUTF8 ("이전 재생기가 종료 중입니다. 잠시 후 비트스트림을 다시 확인하세요."), juce::dontSendNotification);
    startTimerHz (8); updateControls();
}

void LayoutSweepMeasurementComponent::playAtmos()
{
    const auto state=atmosPlayer.snapshot();
    if(busy||state.state!=AtmosFilePlayer::State::ready||!state.bitstreamVerified)return;
    if(!engine.beginMeasurementWorkflow(this))
    {status.setText(juce::String::fromUTF8("다른 측정이 진행 중입니다. 완료하거나 취소한 뒤 시작하세요."),juce::dontSendNotification);return;}
    workflowHeld=true;
    atmosPlayer.play();startTimerHz(8);updateControls();
}

void LayoutSweepMeasurementComponent::pollAtmos()
{
    const auto snapshot = atmosPlayer.snapshot();
    if (! snapshot.devices.empty())
    {
        bool changed = snapshot.devices.size() != atmosDevices.size();
        for (size_t i = 0; ! changed && i < atmosDevices.size(); ++i)
            changed = snapshot.devices[i].id != atmosDevices[i].id || snapshot.devices[i].name != atmosDevices[i].name;
        if (changed)
        {
            const auto selected = atmosDevice.getSelectedId() > 0 && atmosDevice.getSelectedId() <= (int) atmosDevices.size()
                ? atmosDevices[(size_t) atmosDevice.getSelectedId()-1].id : juce::String();
            atmosDevices = snapshot.devices; atmosDevice.clear (juce::dontSendNotification);
            for (size_t i = 0; i < atmosDevices.size(); ++i)
            {
                atmosDevice.addItem (atmosDevices[i].name, (int) i + 1);
                if (atmosDevices[i].id == selected) atmosDevice.setSelectedId ((int) i + 1, juce::dontSendNotification);
            }
        }
    }
    auto message = snapshot.message;
    if (snapshot.bitstreamVerified)
        message += " | " + snapshot.outputFormat + (snapshot.atmosSignalled ? " | Atmos profile detected" : " | Atmos profile not confirmed");
    if (snapshot.state == AtmosFilePlayer::State::playing)
        message += " | " + juce::String (snapshot.positionSeconds, 1) + " / " + juce::String (snapshot.durationSeconds, 1) + " s";
    if (message.isNotEmpty() && message != displayedPlayerMessage)
    { displayedPlayerMessage = message; atmosStatus.setText (message, juce::dontSendNotification); }
    if (atmosCapture && busy && (snapshot.state == AtmosFilePlayer::State::failed
        || snapshot.state == AtmosFilePlayer::State::stopped))
    {
        atmosFailure = "Receiver playback failed: " + snapshot.message;
        if (cancelToken) cancelToken->store (true);
        if (capturing && engine.cancelMeasurementCapture (this)) finish (atmosFailure + juce::String::fromUTF8 (" 이전 응답은 유지됩니다."));
    }
    updateControls();
}

void LayoutSweepMeasurementComponent::startCapture (bool external)
{
    if (busy || (external && ! sequence)) return;
    if (external && mode.getSelectedId()==1 && guideEnabled.getToggleState())
    {
        atmosCapture=false;
        status.setText(juce::String::fromUTF8("자세 안내는 인터페이스 직접 출력에서만 지원합니다. 외부 녹음은 안내를 끈 뒤 시작하세요."),juce::dontSendNotification);
        return;
    }
    refreshMicrophoneChoices();
    if (headphones)
    {
        if (external) return;
        headphoneCaptureMode=mode.getSelectedId();
        if (headphoneCaptureMode==3 && (!pendingHeadphoneLeft.recovery
            ||pendingHeadphoneLeft.deviceGeneration!=engine.getAudioDeviceLifecycleGeneration()
            ||pendingHeadphoneLeft.outputTopology!=engine.getProcessorOutputTopologyIdentifier()))
        { status.setText(juce::String::fromUTF8("새 단일 마이크 쌍은 왼쪽부터 측정하세요."),juce::dontSendNotification);return; }
        // Replace a staged ear only after a successful recovery. A refused
        // connection check or cancelled retake must keep the existing ear.
    }
    if (atmosCapture)
    {
        const auto playback = atmosPlayer.snapshot();
        if (! external || playback.state != AtmosFilePlayer::State::ready || ! playback.bitstreamVerified)
        { status.setText (juce::String::fromUTF8("녹음 전에 인코딩 파일과 HDMI 비트스트림을 확인하세요."), juce::dontSendNotification); return; }
        const auto expected = sequence->totalSamples / sequence->settings.sampleRate;
        if (! std::isfinite(playback.durationSeconds) || std::abs (playback.durationSeconds - expected) > 2.0)
        { status.setText (juce::String::fromUTF8("파일 길이가 스윕 패키지와 다릅니다. 이 파일 인코딩에 사용한 패키지를 불러오세요."), juce::dontSendNotification); return; }
    }
    const auto readiness = connectionReadiness (external);
    if (readiness.isNotEmpty())
    {
        status.setText (readiness, juce::dontSendNotification);
        if (headphones) connectionStatus.setText (readiness, juce::dontSendNotification);
        layoutContent(); return;
    }
    captureInputs = { (int) leftInput.getSelectedId() - 1, mode.getSelectedId() == 1 ? (int) rightInput.getSelectedId() - 1 : -1 };
    if (captureInputs[0] == captureInputs[1])
    { status.setText (juce::String::fromUTF8("서로 다른 좌·우 마이크 입력을 선택하세요."), juce::dontSendNotification); return; }
    pendingPose = juce::var();
    if (!external && !headphones && mode.getSelectedId()==1 && guideEnabled.getToggleState())
    {
        pose::CameraExtrinsics requested;
        requested.source=static_cast<pose::Calibration>(cameraSource.getSelectedItemIndex());
        requested.T_room_cam={{poseValues[3].getValue(),poseValues[4].getValue(),poseValues[5].getValue()},
            spatial::ListenerRotation::fromDegrees(poseValues[6].getValue(),poseValues[7].getValue(),poseValues[8].getValue())};
        originPose = poseProvider ? poseProvider() : std::nullopt;
        pendingTake.selectCamera(originPose && originPose->cameraHead.has_value(),requested);
        if (originPose) originPose->applyCamera(pendingTake.camera);
        if (!originPose)
        {
            guideStatus.setText(juce::String::fromUTF8("머리 추적에서 정면 기준과 위치 추정을 확인하세요. 웹캠은 얼굴 폭 보정이 필요합니다."),juce::dontSendNotification);
            return;
        }
        if (!engine.beginMeasurementWorkflow(this))
        { status.setText(juce::String::fromUTF8("다른 측정을 먼저 끝내세요."),juce::dontSendNotification); return; }
        workflowHeld=true;
        cancelToken=std::make_shared<std::atomic<bool>>(false);
        poseFailed=false; announced=false; guiding=true; busy=true;
        activeAction=Action::prepareDirect; externalCapture=false;
        captureDeviceGeneration=engine.getAudioDeviceLifecycleGeneration();
        guideConnection=connectionSignature();
        goal={goalX.getValue(),goalZ.getValue(),goalYaw.getValue()};
        armedAt=juce::Time::getMillisecondCounterHiRes();
        latestPose.reset(); stablePose.reset(); lastPoseAt=0; silentAfter=0; nextSpeech=0;
        status.setText(juce::String::fromUTF8("자세 안내 중 · 목표에 맞으면 측정이 시작됩니다. 취소하려면 중지를 누르세요."),juce::dontSendNotification);
        updateControls(); startTimerHz(16);
        return;
    }
    externalCapture = external;
    captureDeviceGeneration = engine.getAudioDeviceLifecycleGeneration();
    if(headphones)captureOutputTopology=engine.getProcessorOutputTopologyIdentifier();
    launch (external ? Action::prepareExternal : Action::prepareDirect);
}

void LayoutSweepMeasurementComponent::launch (Action action, const juce::File& file, MeasurementCaptureResult capture)
{
    if (busy && action != Action::recover) return;
    if(action==Action::exportPackage&&!playbackLayoutMatches())
    {
        status.setText(juce::String::fromUTF8("배치가 변경됐습니다. 재생 구성을 다시 가져오세요."),juce::dontSendNotification);
        return;
    }
    if (! workflowHeld)
    {
        if (! engine.beginMeasurementWorkflow (this))
        { status.setText (juce::String::fromUTF8("다른 측정이 진행 중입니다. 완료하거나 취소한 뒤 시작하세요."), juce::dontSendNotification); return; }
        workflowHeld = true;
    }
    if (! engine.beginMeasurementPostProcessing (this))
    { finish (juce::String::fromUTF8 ("녹음 중에는 측정을 준비할 수 없습니다.")); return; }
    postProcessingHeld = true; busy = true; capturing = false; activeAction = action;
    cancelToken = std::make_shared<std::atomic<bool>> (false);
    const int revision = ++generation;
    auto selectedLayout = layout;
    std::vector<measurements::LayoutSweepMapping> mapping;
    for (size_t i = 0; i < layout.channels.size(); ++i)
        mapping.push_back ({ layout.channels[i].id, (int) outputChannels[i]->getValue() - 1, outputTrims[i]->getValue() });
    if (headphones && headphoneCaptureMode!=1 && action==Action::prepareDirect)
    {
        const auto index=headphoneCaptureMode==2?0u:1u;
        selectedLayout.channels={layout.channels[index]}; mapping={mapping[index]};
        selectedLayout.id="headphone-single"; selectedLayout.label="Headphone earpiece";
    }
    measurements::LayoutSweepSettings settings;
    settings.durationSeconds = duration.getValue(); settings.levelDb = level.getValue();
    for (const auto& channel : selectedLayout.channels) if (! channel.isLfe) { settings.referenceChannelId = channel.id; break; }
    auto oldSequence = action == Action::exportResponse ? capturedSequence : sequence;
    auto oldRecovery = recovery;
    auto inputs = action == Action::exportResponse ? resultInputs : captureInputs;
    const auto transport = resultTransport;
    const auto exportPose = resultPose;
    pose::LayoutSessionManifest exportSession;
    if (action==Action::exportResponse && !headphones)
    {
        if (file==sessionFolder) exportSession=session;
        exportSession.appendExport(resultTake);
    }
    const bool recoverRoom=action==Action::recover && !headphones;
    auto samples=recoverRoom ? std::move(observations) : std::vector<pose::Observation>{};
    const auto pair=headphonePair;
    const bool headphoneExport=headphones&&(action==Action::exportResponse||action==Action::useHeadphone);
    const auto captureRoute = engine.isProcessorIntegrated() ? MeasurementSignalRoute::processorOutput
                                                            : MeasurementSignalRoute::deviceOutput;
    status.setText (headphoneExport ? juce::String::fromUTF8 ("헤드폰 L/R 응답을 저장하고 검증하는 중...") : action == Action::recover ? juce::String::fromUTF8 ("공통 클록과 원본 응답을 복원하는 중...")
        : action == Action::loadPackage ? juce::String::fromUTF8 ("스윕 패키지를 검증하는 중...")
        : action == Action::exportResponse ? juce::String::fromUTF8 ("원본 응답을 내보내는 중...") : juce::String::fromUTF8 ("스윕 순서를 준비하는 중..."), juce::dontSendNotification);
    updateControls(); startTimerHz (8);
    worker.addJob (new Job (juce::Component::SafePointer<LayoutSweepMeasurementComponent> (this), revision, cancelToken,
        [action, file, selectedLayout, mapping, settings, oldSequence, oldRecovery, inputs, transport, captureRoute, pair, headphoneExport, exportPose,
         recoverRoom, take=pendingTake, samples=std::move(samples),
         exportSession=std::move(exportSession), capture = std::move (capture)] (JobResult& result, const measurements::LayoutSweepCancel& cancelled) mutable
        {
            result.action = action;
            if (cancelled()) return;
            if (headphoneExport)
            {
                if (!pair[0].sequence||!pair[1].sequence||!pair[0].recovery||!pair[1].recovery)
                {result.error=juce::String::fromUTF8 ("먼저 왼쪽과 오른쪽을 모두 측정하세요.");return;}
                auto exported=*pair[0].sequence;
                exported.layout=spatial::makeLayout(spatial::LayoutKind::stereo); exported.mapping.clear();
                Recovery diagonal=*pair[0].recovery; diagonal.responses.clear();
                juce::String provenance="Headphone diagonal L->L / R->R; exact sweep-level/trim inverse; ";
                provenance += pair[0].recovery==pair[1].recovery ? "shared capture clock/origin. "
                    : "separate single-microphone captures; independent time origins, not an ITD measurement. ";
                std::array<int,2> microphones{};
                for (size_t ear=0;ear<2;++ear)
                {
                    const auto& part=pair[ear];
                    if (cancelled())return;
                    if (part.sequence->settings.sampleRate!=exported.settings.sampleRate
                        ||part.sequence->settings.responseSamples!=exported.settings.responseSamples
                        ||part.sequence->settings.responsePreSamples!=exported.settings.responsePreSamples
                        ||part.response<0||part.response>=(int)part.recovery->responses.size())
                    {result.error=juce::String::fromUTF8 ("헤드폰 쌍의 설정이 다릅니다. 양쪽 이어피스를 다시 측정하세요.");return;}
                    auto response=part.recovery->responses[(size_t)part.response];
                    if(part.receiver<0||part.receiver>=(int)response.ears.size())
                    {result.error=juce::String::fromUTF8 ("헤드폰 수신 채널이 없습니다.");return;}
                    const auto identity=ear==0?"FL":"FR";
                    if(response.channelId!=identity){result.error=juce::String::fromUTF8 ("헤드폰 이어피스 정보가 일치하지 않습니다.");return;}
                    response.ears={response.ears[(size_t)part.receiver]};
                    diagonal.responses.push_back(std::move(response)); microphones[ear]=part.input;
                    auto found=std::find_if(part.sequence->mapping.begin(),part.sequence->mapping.end(),
                        [identity](const auto& route){return route.channelId==identity;});
                    if(found==part.sequence->mapping.end()){result.error=juce::String::fromUTF8 ("헤드폰 출력 연결이 없습니다.");return;}
                    exported.mapping.push_back(*found);
                    provenance+=juce::String(identity)+": level "+juce::String(part.sequence->settings.levelDb)
                        +" dBFS; trim "+juce::String(found->measurementTrimDb)+" dB; " +part.recovery->report+" ";
                }
                if (!exportResponses(exported,diagonal,file,microphones,provenance,result.message,cancelled,true,&result.headphoneFile))
                    result.error=result.message.isNotEmpty()?result.message:juce::String::fromUTF8 ("헤드폰 내보내기를 취소했습니다.");
                return;
            }
            if (action == Action::loadPackage)
            {
                auto prepared = std::make_shared<Sequence> (measurements::loadLayoutSweepPackage (file, result.error, cancelled));
                if (*prepared) { result.sequence = prepared; result.message = juce::String::fromUTF8 ("스윕 패키지를 불러왔습니다: ") + file.getFullPathName(); }
                else if (result.error.isEmpty()) result.error = prepared->error;
                return;
            }
            if (action == Action::recover)
            {
                if (! oldSequence) { result.error = juce::String::fromUTF8 ("먼저 일치하는 스윕 패키지를 불러오세요."); return; }
                std::vector<std::vector<float>> recording;
                if (file != juce::File())
                {
                    if (! measurements::readLayoutSweepRecording (file, recording, result.error, cancelled)) return;
                }
                else
                {
                    for (int ear = 0; ear < capture.inputChannelCount; ++ear)
                        recording.push_back (std::move (capture.recordedInputs[(size_t) ear]));
                }
                result.inputCount = (int) recording.size();
                auto recovered = std::make_shared<Recovery> (measurements::recoverLayoutSweepRecording (*oldSequence, recording, {}, cancelled));
                if (*recovered && recoverRoom)
                {
                    result.take=std::move(take);
                    populateSweeps(result.take,*oldSequence,samples,result.inputCount==2);
                    for (size_t i=0;i<result.take.sweeps.size();++i)
                    {
                        auto& sweep=result.take.sweeps[i];
                        if (!sweep.stats.sampleCount || sweep.speaker.isLfe || result.inputCount!=2) continue;
                        const auto& ears=recovered->responses.at(i).ears;
                        const auto left=spatial::detectBrirDirectArrival(ears.at(0),12,cancelled);
                        const auto right=spatial::detectBrirDirectArrival(ears.at(1),12,cancelled);
                        if (!left || !right) continue;
                        sweep.itdSec=(right.onsetSample-left.onsetSample)/oldSequence->settings.sampleRate;
                        // The acoustic marker is not an electrical loopback.
                        sweep.itdMismatch=pose::crossCheck(sweep,sweep,{},sweep.itdSec).itdMismatch;
                    }
                }
                if (*recovered) { result.recovery = recovered; result.sequence = oldSequence; result.message = recovered->report; }
                else result.error = recovered->error;
                return;
            }
            if (action == Action::exportResponse)
            {
                if (! oldSequence || ! oldRecovery) { result.error = juce::String::fromUTF8 ("복원된 응답이 없습니다."); return; }
                if (! exportResponses (*oldSequence, *oldRecovery, file, inputs, transport, result.message, cancelled,false,nullptr,exportPose,&exportSession))
                    result.error = result.message.isNotEmpty() ? result.message : juce::String::fromUTF8 ("응답 내보내기를 취소했습니다.");
                else
                {
                    result.exportFolder=file;
                    result.exportedSession=std::move(exportSession);
                }
                return;
            }
            std::shared_ptr<const Sequence> prepared = oldSequence;
            if (action != Action::prepareExternal)
            {
                auto generated = std::make_shared<Sequence> (measurements::prepareLayoutSweepSequence (selectedLayout, mapping, settings));
                if (! *generated) { result.error = generated->error; return; }
                prepared = std::move (generated);
            }
            if (cancelled()) return;
            if (! prepared) { result.error = juce::String::fromUTF8 ("일치하는 외부 스윕 패키지를 먼저 불러오거나 내보내세요."); return; }
            result.sequence = prepared;
            if (action == Action::exportPackage)
            {
                const auto directory = file.getChildFile ("SPARC-sweep-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S"))
                    .getNonexistentSibling();
                if (! measurements::exportLayoutSweepPackage (*prepared, directory, result.error, cancelled)) return;
                result.message = juce::String::fromUTF8 ("PCM 스윕 패키지를 내보냈습니다: ") + directory.getFullPathName();
                return;
            }
            result.plan.route = captureRoute;
            result.plan.inputChannels = inputs;
            result.plan.gainLinear = 1.0f;
            result.plan.applyChannelMeasurementTrims = false; // Already baked into exact event references.
            result.plan.totalCaptureSamples = prepared->totalSamples;
            if (action == Action::prepareExternal)
            {
                result.plan.recordOnly = true;
                result.plan.totalCaptureSamples += (int) std::lround (10.0 * prepared->settings.sampleRate);
            }
            else
                for (const auto& event : prepared->events)
                {
                    if (cancelled()) return;
                    MeasurementCaptureSegment segment;
                    segment.outputChannel = event.outputChannel; segment.startSample = event.startSample;
                    segment.signal = measurements::layoutSweepEventSignal (*prepared, event);
                    segment.gainLinear = 1.0f;
                    result.plan.segments.push_back (std::move (segment));
                }
        }), true);
}

void LayoutSweepMeasurementComponent::install (std::shared_ptr<JobResult> result, int revision)
{
    if (revision != generation) return;
    if (postProcessingHeld) { engine.endMeasurementPostProcessing (this); postProcessingHeld = false; }
    const bool measuring = result->action==Action::prepareDirect || result->action==Action::prepareExternal || result->action==Action::recover;
    if (result->cancelled || (measuring && cancelToken && cancelToken->load()))
    { finish (juce::String::fromUTF8 ("취소했습니다. 이전 응답은 유지됩니다.")); return; }
    if (result->error.isNotEmpty()) { finish (result->error + juce::String::fromUTF8 (" 이전 응답은 유지됩니다.")); return; }
    if (result->action == Action::prepareDirect || result->action == Action::prepareExternal)
    {
        if (guidedSweep && (poseFailed || !isShowing() || !takePoseSample(true)))
        { finish(juce::String::fromUTF8("준비 중 자세가 바뀌어 시작하지 않았습니다.")); return; }
        if (guidedSweep && latestPose->sequence==preparedSequence)
        {
            waitingForFrame = std::move(result);
            return;
        }
        if (atmosCapture && (atmosPlayer.snapshot().state != AtmosFilePlayer::State::ready || atmosFailure.isNotEmpty()))
        { finish (juce::String::fromUTF8 ("리시버 재생 준비가 풀렸습니다. 비트스트림을 다시 확인하세요.")); return; }
        if (engine.getAudioDeviceLifecycleGeneration() != captureDeviceGeneration
            ||(headphones&&captureOutputTopology!=engine.getProcessorOutputTopologyIdentifier())
            ||(result->action==Action::prepareDirect&&!playbackLayoutMatches()))
        { finish (juce::String::fromUTF8 ("준비 중 오디오 장치가 바뀌었습니다. 측정을 다시 시작하세요.")); return; }
        if (guidedSweep)
        {
            stablePose = latestPose;
            pendingPose = goal.describe(*stablePose);
            pendingTake.trackingEnabled=true;
            pendingTake.turnMode=static_cast<pose::TurnMode>(turnMode.getSelectedItemIndex());
            pendingTake.torso={poseValues[0].getValue(),static_cast<pose::TorsoProvenance>(torsoSource.getSelectedItemIndex()),
                               {poseValues[1].getValue(),poseValues[2].getValue(),0}};
        }
        sequence = result->sequence;
        packageStatus.setText (juce::String (sequence->layout.label) + " | "
            + juce::String (sequence->totalSamples / sequence->settings.sampleRate, 1)
            + juce::String::fromUTF8 (" s | 일치하는 스윕 준비됨"), juce::dontSendNotification);
        juce::String error;
        const auto safe = juce::Component::SafePointer<LayoutSweepMeasurementComponent> (this);
        capturing = engine.startSegmentedMeasurementCapture (std::move (result->plan),
            [safe, revision] (MeasurementCaptureResult captured)
            { if (safe != nullptr) safe->captureFinished (std::move (captured), revision); }, error, this);
        if (! capturing) { finish (juce::String::fromUTF8 ("측정 시작 실패: ") + error); return; }
        if (guidedSweep) startTimerHz(30);
        if (atmosCapture) atmosPlayer.play();
        status.setText (atmosCapture ? juce::String::fromUTF8 ("마이크를 녹음하고 리시버에 인코딩 파일을 재생하는 중...")
                         : externalCapture ? juce::String::fromUTF8 ("녹음 중입니다. 10초 안에 일치하는 외부 재생을 시작하세요.")
                                       : juce::String::fromUTF8 ("지정한 인터페이스 출력을 측정하는 중..."), juce::dontSendNotification);
        updateControls(); return;
    }
    if (result->action == Action::loadPackage || result->action == Action::exportPackage)
    {
        if (result->action == Action::loadPackage)
        {
            followPlayback=false;
            subwooferCountExplicit=true;
            setLayout (result->sequence->layout, &result->sequence->mapping);
            duration.setValue (result->sequence->settings.durationSeconds, juce::dontSendNotification);
            level.setValue (result->sequence->settings.levelDb, juce::dontSendNotification);
        }
        sequence = result->sequence;
        packageStatus.setText (juce::String (sequence->layout.label) + " | " + juce::String (sequence->totalSamples / sequence->settings.sampleRate, 1)
            + juce::String::fromUTF8 (" s | 정확한 기준 패키지 준비됨"), juce::dontSendNotification);
    }
    if (result->action == Action::recover)
    {
        recovery = result->recovery; capturedSequence = result->sequence;
        resultTransport = pendingTransport;
        resultPose = pendingPose;
        if (!headphones)
        {
            if (!pendingTake.trackingEnabled || !originPose || sessionReference!=originPose->reference
                || sessionSource!=originPose->source || !resultTake.trackingEnabled)
                session={};
            if (pendingTake.trackingEnabled && originPose)
            {
                sessionReference=originPose->reference;
                sessionSource=originPose->source;
            }
            resultTake=std::move(result->take);
        }
        resultInputs = captureInputs; resultInputCount = result->inputCount;
        if (headphones)
        {
            if(!acceptHeadphoneResult()){finish(juce::String::fromUTF8 ("헤드폰 측정이 불완전합니다. 이전 완료 쌍을 유지합니다."));return;}
            finish(headphoneCaptureMode==2?juce::String::fromUTF8 ("왼쪽을 측정했습니다. 마이크/커플러를 옮긴 뒤 오른쪽 측정을 선택해 측정하세요.")
                :juce::String::fromUTF8 ("헤드폰 좌·우 측정 완료"));return;
        }
        resultStatus.setText (juce::String ((int) recovery->responses.size()) + juce::String::fromUTF8 ("개 스피커 | ")
            + juce::String (resultInputCount == 2 ? juce::String::fromUTF8 ("BRIR: 왼쪽 / 오른쪽 귀") : juce::String::fromUTF8 ("ORIR: 무지향 마이크"))
            + (resultPose.isObject() ? " | " + measurement_ui::BrirPose::angle(resultPose["yawDegrees"])
                + " " + resultPose["position"].toString() : juce::String())
            + juce::String::fromUTF8 ("\n원본 응답을 복원했습니다. 설계 전에 모든 경로를 확인하세요. 여기서는 보정을 적용하지 않습니다.\n")
            + (resultTake.trackingEnabled && std::any_of(resultTake.sweeps.begin(),resultTake.sweeps.end(),
                [](const auto& e){return e.stats.remeasure() || e.itdMismatch;}) ? juce::String::fromUTF8("자세 이탈, 추적 누락 또는 좌우 도달 시간 불일치 · 재측정 권장\n") : juce::String())
            + recovery->report, juce::dontSendNotification);
        layoutContent();
    }
    if (!result->exportedSession.takes.empty())
    {
        session=std::move(result->exportedSession);
        sessionFolder=result->exportFolder;
    }
    finish (result->message.isNotEmpty() ? result->message : juce::String::fromUTF8 ("완료했습니다."));
    if(result->action==Action::useHeadphone && result->headphoneFile!=juce::File{})
    {
        const juce::Component::SafePointer<LayoutSweepMeasurementComponent> safe(this);
        const auto callback=onHeadphoneCorrection;
        const bool opened=callback && callback(result->headphoneFile);
        // Navigation may hide/delete this page, or synchronously replace its
        // source. An older handoff must not overwrite the new producer state.
        if(!safe || safe->generation!=revision)return;
        const auto message=opened
            ? juce::String(juce::String::fromUTF8 ("측정을 저장하고 보정 초안을 열었습니다. 타깃과 L/R 응답을 확인한 뒤 직접 적용하세요."))
            : juce::String(juce::String::fromUTF8 ("측정을 저장했지만 보정 초안을 열지 못했습니다. 현재 렌더러 편집기를 닫거나 작업을 완료한 뒤 저장된 파일로 다시 시도하세요."));
        safe->status.setText(message,juce::dontSendNotification);
        safe->resultStatus.setText((safe->pendingHeadphoneLeft.recovery
            ? juce::String::fromUTF8 ("새 왼쪽 측정의 오른쪽을 기다리는 중입니다. 이 파일은 이전 완료 쌍을 사용합니다.\n") : "")
            +juce::String(juce::String::fromUTF8 ("저장한 쌍: WAV 채널 1 = 왼쪽, 채널 2 = 오른쪽.\n"))
            +result->headphoneFile.getFullPathName()+"\n"+message
            +juce::String::fromUTF8 ("\n저장하거나 초안을 열어도 측정 품질을 승인하거나 필터를 적용하지 않습니다."),juce::dontSendNotification);
        safe->layoutContent();
    }
}

void LayoutSweepMeasurementComponent::captureFinished (MeasurementCaptureResult captured, int revision)
{
    if (revision != generation) return;
    capturing = false;
    if (guidedSweep)
    {
        if (poseFailed || !isShowing() || !takePoseSample(true))
        { finish(juce::String::fromUTF8("자세 또는 추적이 불안정해 이번 측정을 제외했습니다. 이전 응답은 유지됩니다.")); return; }
        guidedSweep=false;
    }
    if (atmosCapture)
    {
        const auto playback = atmosPlayer.snapshot();
        if (atmosFailure.isNotEmpty() || playback.state != AtmosFilePlayer::State::finished || ! playback.bitstreamVerified)
        { finish (juce::String::fromUTF8 ("리시버 재생이 검증된 비트스트림으로 완료되지 않았습니다. 이전 응답은 유지됩니다.")); return; }
    }
    if (cancelToken && cancelToken->load()) { finish (juce::String::fromUTF8 ("취소했습니다. 이전 응답은 유지됩니다.")); return; }
    if (! captured.succeeded()) { finish (juce::String::fromUTF8 ("측정 실패: ") + captured.error + juce::String::fromUTF8 (" 이전 응답은 유지됩니다.")); return; }
    if (! sequence || std::abs (captured.sampleRate - sequence->settings.sampleRate) > 0.01)
    { finish (juce::String::fromUTF8 ("녹음 속도가 48 kHz 스윕 패키지와 다릅니다. 이전 응답은 유지됩니다.")); return; }
    if (engine.getAudioDeviceLifecycleGeneration() != captureDeviceGeneration
        ||(headphones&&captureOutputTopology!=engine.getProcessorOutputTopologyIdentifier()))
    { finish (juce::String::fromUTF8 ("녹음 중 오디오 장치가 바뀌었습니다. 이전 응답은 유지됩니다.")); return; }
    const auto qualityProblem = measurement_ui::captureQualityProblem (captured);
    if (qualityProblem.isNotEmpty())
    { finish (qualityProblem + juce::String::fromUTF8 (" 이전 응답은 유지됩니다.")); return; }
    if (atmosCapture)
    {
        const auto playback = atmosPlayer.snapshot();
        pendingTransport = "Receiver playback chain (including encoder gain / AVR processing); "
            + playback.playerVersion + "; " + playback.codec + " / " + playback.codecProfile
            + "; verified output " + playback.outputFormat + "; file " + atmosMedia.getFullPathName()
            + "; SHA256 " + playback.mediaSha256 + "; track " + juce::String ((int) atmosTrack.getValue())
            + "; endpoint " + atmosDevices[(size_t) atmosDevice.getSelectedId()-1].id
            + "; AVR Atmos recognition and speaker routing not independently verified";
    }
    else pendingTransport = externalCapture ? "Recorded external playback; PCM / codec channel verification pending"
                                             : "Direct mapped interface PCM playback";
    launch (Action::recover, {}, std::move (captured));
}

void LayoutSweepMeasurementComponent::cancel()
{
    if (! busy) return;
    if (guiding) { stopGuide(juce::String::fromUTF8("자세 안내를 취소했습니다.")); return; }
    if (atmosCapture) atmosPlayer.stop();
    if (cancelToken) cancelToken->store (true);
    status.setText (juce::String::fromUTF8("취소 중..."), juce::dontSendNotification);
    if (capturing && engine.cancelMeasurementCapture (this))
    { finish (juce::String::fromUTF8 ("취소했습니다. 이전 응답은 유지됩니다.")); return; }
    stop.setEnabled (false);
}

void LayoutSweepMeasurementComponent::invalidateSequence()
{
    sequence.reset();
    pendingHeadphoneLeft={};
    packageStatus.setText (juce::String::fromUTF8("외부 녹음·가져오기 전에 대응하는 패키지를 내보내거나 불러오세요."), juce::dontSendNotification);
    updateControls();
}

void LayoutSweepMeasurementComponent::finish (const juce::String& message)
{
    guiding=false; guidedSweep=false; speechState.reset(); pendingPose=juce::var();
    pendingTake={};
    observations.clear();
    waitingForFrame.reset();
    if (guideEnabled.getToggleState())
        guideStatus.setText(juce::String::fromUTF8("측정마다 내보낸 뒤 다음 위치나 각도를 선택하세요. 정면 기준을 유지하세요."),juce::dontSendNotification);
    if (postProcessingHeld) { engine.endMeasurementPostProcessing (this); postProcessingHeld = false; }
    busy = false; capturing = false;
    if (atmosCapture) atmosPlayer.stop();
    atmosCapture = false;
    const auto playerState=atmosPlayer.snapshot().state;
    const bool ownsPlayer=playerState==AtmosFilePlayer::State::playing||playerState==AtmosFilePlayer::State::preparing||playerState==AtmosFilePlayer::State::ready;
    if (workflowHeld && !ownsPlayer && engine.endMeasurementWorkflow (this)) workflowHeld = false;
    status.setText (message, juce::dontSendNotification);
    updateControls();
    if (! isShowing() && !workflowHeld && !ownsPlayer) stopTimer();
}

juce::String LayoutSweepMeasurementComponent::connectionReadiness (bool external) const
{
    // Explicit user action only. Engine validates again when the prepared plan starts.
    if(!external&&!playbackLayoutMatches())
        return juce::String::fromUTF8("출력 배정이 변경됐습니다. 재생 구성을 다시 가져온 뒤 출력 번호를 확인하세요.");
    auto* device = engine.getDeviceManager().getCurrentAudioDevice();
    if (device == nullptr || std::abs (device->getCurrentSampleRate() - 48000.0) > 0.01)
        return juce::String::fromUTF8 ("장치·환경에서 활성 48 kHz 오디오 장치를 선택하세요.");
    const int left = (int) leftInput.getSelectedId() - 1, right = (int) rightInput.getSelectedId() - 1;
    const bool two = mode.getSelectedId() == 1;
    if (two && left == right)
        return juce::String::fromUTF8 ("좌우 귀 마이크에 서로 다른 입력을 선택하세요.");
    const auto activeInputs = engine.measurementInputMask();
    for (int input : { left, two ? right : -1 })
        if (input >= 0 && ! activeInputs[input])
            return juce::String::fromUTF8 ("선택한 마이크 입력 ") + juce::String (input + 1)
                + juce::String::fromUTF8 ("이 활성화되지 않았습니다. 장치·환경에서 입력을 활성화하세요.");
    if (! external)
    {
        std::set<int> used;
        for (size_t i = 0; i < outputChannels.size(); ++i)
        {
            if (headphones && mode.getSelectedId() != 1 && i != (mode.getSelectedId() == 2 ? 0u : 1u)) continue;
            const int output = (int) outputChannels[i]->getValue() - 1;
            if (! used.insert (output).second)
                return juce::String::fromUTF8 ("각 측정 대상에 서로 다른 출력 번호를 선택하세요.");
            const bool available = engine.isProcessorIntegrated() ? juce::isPositiveAndBelow (output, engine.getProcessorOutputChannelCount())
                : output >= 0 && device->getActiveOutputChannels()[output];
            if (! available)
                return juce::String::fromUTF8 ("선택한 출력 ") + juce::String (output + 1)
                    + juce::String::fromUTF8 ("을 사용할 수 없습니다. 출력 배정과 장치·환경을 확인하세요.");
        }
    }
    return {};
}

juce::String LayoutSweepMeasurementComponent::connectionSignature() const
{
    auto signature = juce::String (mode.getSelectedId()) + ":" + juce::String (leftInput.getSelectedId()) + ":" + juce::String (rightInput.getSelectedId())
        + ":" + juce::String ((juce::int64) engine.getAudioDeviceLifecycleGeneration()) + ":" + juce::String (engine.getProcessorOutputChannelCount());
    signature += ":" + engine.measurementMicrophoneId() + ":" + engine.measurementInputMask().toString (16);
    for (const auto& output : outputChannels) signature += ":" + juce::String (output->getValue());
    return signature;
}

void LayoutSweepMeasurementComponent::checkConnections()
{
    if (! checkConnectionsButton.isEnabled()) return;
    refreshMicrophoneChoices();
    const auto error = connectionReadiness (false);
    checkedConnectionSignature = connectionSignature();
    connectionStatus.setText (error.isNotEmpty() ? error : engine.isProcessorIntegrated()
        ? juce::String::fromUTF8 ("확인 시점: 48 kHz · 마이크 입력과 SPARC 논리 출력 범위 확인. 실제 커넥터·소리·레벨은 별도 확인하세요.")
        : juce::String::fromUTF8 ("확인 시점: 48 kHz · 활성 장치 입출력 확인. 실제 배선·소리·레벨은 별도 확인하세요."), juce::dontSendNotification);
    layoutContent();
}

void LayoutSweepMeasurementComponent::updateControls()
{
    const auto playback = atmosPlayer.snapshot();
    const bool activePlayer = playback.state == AtmosFilePlayer::State::preparing
        || playback.state == AtmosFilePlayer::State::playing;
    const bool otherWorkflow=engine.isMeasurementWorkflowBusy()&&!engine.isMeasurementWorkflowOwnedBy(this);
    const bool editable = ! busy && ! activePlayer && !otherWorkflow;
    updateGuideControls();
    for (auto* box : {&turnMode,&torsoSource}) box->setEnabled(editable);
    for (size_t i=0;i<3;++i) poseValues[i].setEnabled(editable);
    updateCameraControls();
    for (auto* item : std::initializer_list<juce::Component*>{&guideEnabled,&guideVoice,&goalYaw,&goalX,&goalZ})
        item->setEnabled(editable);
    for (auto* component : std::initializer_list<juce::Component*> { &preset, &useCurrent, &mode, &leftInput, &duration, &level,
        &exportPackage, &loadPackage, &measureDirect, &choosePlayer, &chooseMedia, &atmosDevice, &atmosTrack, &subwoofers }) component->setEnabled (editable);
    checkConnectionsButton.setEnabled (editable);
    rightInput.setEnabled (editable && mode.getSelectedId() == 1);
    const bool twoMicrophones = mode.getSelectedId() == 1;
    const bool duplicateInputs = twoMicrophones && leftInput.getSelectedId() == rightInput.getSelectedId();
    const bool waitingForLeft = headphones && mode.getSelectedId() == 3 && ! pendingHeadphoneLeft.recovery;
    const bool missingPlayback=followPlayback&&!playbackValid;
    measureDirect.setEnabled (editable && ! duplicateInputs && ! waitingForLeft && !missingPlayback);
    exportPackage.setEnabled(editable&&!missingPlayback);
    subwoofers.setEnabled(editable&&!followPlayback);
    swapInputs.setEnabled (editable && twoMicrophones);
    leftLabel.setText (twoMicrophones ? juce::String::fromUTF8("왼쪽 귀 마이크 입력")
        : headphones ? juce::String::fromUTF8 ("단일 마이크 입력") : juce::String::fromUTF8 ("무지향 마이크 입력"), juce::dontSendNotification);
    for (auto& output : outputChannels) output->setEnabled (editable&&!followPlayback);
    for (auto& trim : outputTrims) trim->setEnabled(editable);
    for(auto& angle:azimuths)angle->setEnabled(editable&&!followPlayback);
    for(auto& angle:elevations)angle->setEnabled(editable&&!followPlayback);
    if(!headphones)
    {rightInput.setVisible(twoMicrophones);rightLabel.setVisible(twoMicrophones);swapInputs.setVisible(twoMicrophones);}
    recordExternal.setEnabled (editable && sequence != nullptr);
    importWav.setEnabled (editable && sequence != nullptr);
    const bool pairReady=headphonePair[0].recovery&&headphonePair[1].recovery;
    exportResponse.setEnabled (canExportImpulseResponses());
    useHeadphone.setVisible(headphones && bool(onHeadphoneCorrection) && !ui::usesCanonicalNavigation(*this));
    useHeadphone.setEnabled(editable && useHeadphone.isVisible() && pairReady);
    refreshHdmi.setEnabled (editable && atmosExecutable != juce::File());
    preparePlayer.setEnabled (editable && atmosExecutable != juce::File() && atmosMedia != juce::File() && atmosDevice.getSelectedId() > 0);
    const bool ready = ! busy && !otherWorkflow && playback.state == AtmosFilePlayer::State::ready && playback.bitstreamVerified;
    playOnly.setEnabled (ready); playAndRecord.setEnabled (ready && sequence != nullptr);
    stopPlayer.setEnabled (activePlayer || playback.state == AtmosFilePlayer::State::ready);
    stop.setEnabled (busy && (! cancelToken || ! cancelToken->load()));

    const auto blocked = otherWorkflow ? juce::String (juce::String::fromUTF8 ("다른 측정이 진행 중입니다. 해당 측정 페이지에서 완료하거나 취소하세요."))
        : busy ? juce::String (juce::String::fromUTF8 ("이 측정을 기다리거나 취소하세요. 이전 완료 결과는 유지됩니다."))
        : activePlayer ? juce::String (juce::String::fromUTF8 ("측정 설정을 바꾸기 전에 리시버 재생을 중지하세요.")) : juce::String();
    measureDirect.setTooltip (blocked.isNotEmpty() ? blocked : missingPlayback
        ? juce::String::fromUTF8("재생 구성의 스피커 배정을 확인하거나 수동 배치를 선택하세요.") : duplicateInputs
        ? juce::String::fromUTF8 ("좌우 귀 마이크에 서로 다른 입력을 선택하세요.")
        : waitingForLeft ? juce::String::fromUTF8 ("먼저 왼쪽을 측정한 뒤 설정을 유지한 채 오른쪽 측정을 선택하세요.")
        : juce::String::fromUTF8 ("지정한 물리 출력을 측정합니다. 기존 재생 DSP는 우회합니다. 마이크 게인과 착용 상태를 유지하세요."));
    swapInputs.setTooltip (blocked.isNotEmpty() ? blocked : !twoMicrophones
        ? juce::String::fromUTF8 ("마이크 2개를 사용할 때 좌우를 바꿀 수 있습니다.")
        : juce::String::fromUTF8 ("다음 측정의 마이크 입력 역할을 바꿉니다. 저장된 결과는 원래 마이크 연결 정보를 유지합니다."));
    const auto packageReason = blocked.isNotEmpty() ? blocked : sequence == nullptr
        ? juce::String (juce::String::fromUTF8 ("이 녹음에 사용한 정확한 스윕 패키지를 먼저 내보내거나 불러오세요."))
        : juce::String (juce::String::fromUTF8 ("현재 스윕 패키지의 정확한 스피커 순서와 기준 샘플을 사용합니다."));
    recordExternal.setTooltip (packageReason); importWav.setTooltip (packageReason);
    exportResponse.setTooltip (blocked.isNotEmpty() ? blocked : !(headphones ? pairReady : recovery != nullptr)
        ? juce::String::fromUTF8 ("응답을 저장하려면 측정을 완료하거나 일치하는 녹음을 복원하세요.")
        : juce::String::fromUTF8 ("마지막 완료 응답과 측정 당시 연결 정보를 저장합니다. 저장은 보정 적용이나 XTC 적합성 확인을 뜻하지 않습니다."));
    useHeadphone.setTooltip (blocked.isNotEmpty() ? blocked : !pairReady
        ? juce::String::fromUTF8 ("왼쪽과 오른쪽을 모두 측정하세요. 새 측정이 일부만 완료된 동안 이전 완료 쌍은 유지됩니다.")
        : !onHeadphoneCorrection ? juce::String::fromUTF8 ("공간 처리 안에서 이 측정을 열면 헤드폰 보정으로 이어갈 수 있습니다.")
        : juce::String::fromUTF8 ("L/R 쌍을 저장하고 검증한 뒤 새 헤드폰 보정 초안을 요청합니다. 기존 편집기는 유지됩니다. 적용 전에 품질, L/R 응답, 알맞은 타깃을 확인하세요."));
    preparePlayer.setTooltip (blocked.isNotEmpty() ? blocked
        : juce::String::fromUTF8 ("mpv.exe, 인코딩 파일과 HDMI 출력을 선택한 뒤 비트스트림을 확인하세요. AVR 채널 연결은 검증하지 않습니다."));
    playAndRecord.setTooltip (blocked.isNotEmpty() ? blocked : sequence == nullptr
        ? juce::String::fromUTF8 ("리시버 재생을 녹음하기 전에 일치하는 스윕 패키지를 불러오세요.")
        : !ready ? juce::String::fromUTF8 ("인코딩 파일과 HDMI 비트스트림을 먼저 확인하세요.") : juce::String::fromUTF8 ("검증된 인코딩 파일을 재생하면서 마이크를 녹음합니다."));
    if (headphones)
    {
        if (checkedConnectionSignature != connectionSignature())
            connectionStatus.setText (juce::String::fromUTF8 ("연결 확인 전 · 측정 시작에서도 현재 입출력을 확인합니다."), juce::dontSendNotification);
        earSetup.setSetup ({ (int) leftInput.getSelectedId() - 1, (int) rightInput.getSelectedId() - 1 }, true, mode.getSelectedId());
        measureDirect.setButtonText (mode.getSelectedId() == 2 ? juce::String::fromUTF8 ("측정 시작 · 왼쪽 이어피스")
            : mode.getSelectedId() == 3 ? juce::String::fromUTF8 ("측정 시작 · 오른쪽 이어피스") : juce::String::fromUTF8 ("측정 시작 · 헤드폰 좌·우"));
    }
    updateWorkflowSummary();
    if(fixedMicrophoneFamily&&engine.isProcessorIntegrated())
    {
        studioMic.setEnabled(editable);studioMic.refresh();studioSettings.sync();
        page->studioStep=busy?2:recovery&&resultInputCount==(twoMicrophones?2:1)?3:1;
        page->repaint();
    }
    if (headphones) layoutContent();
}

void LayoutSweepMeasurementComponent::updateWorkflowSummary()
{
    using measurement_ui::WorkflowStep;
    const auto previousHeight = workflowHeader.preferredHeight (workflowHeader.getWidth());
    const bool other = engine.isMeasurementWorkflowBusy() && ! engine.isMeasurementWorkflowOwnedBy (this);
    const bool pairReady = headphonePair[0].recovery && headphonePair[1].recovery;
    const bool resultReady = headphones ? pairReady : recovery != nullptr;
    auto step = resultReady ? WorkflowStep::review : WorkflowStep::setup;
    juce::String next;
    if (other)
        next = juce::String::fromUTF8 ("진행 중인 측정 페이지에서 완료하거나 취소한 뒤 돌아오세요.");
    else if (busy)
    {
        step = capturing ? WorkflowStep::capture
            : activeAction == Action::exportResponse || activeAction == Action::useHeadphone || activeAction == Action::exportPackage
                ? WorkflowStep::save : activeAction == Action::prepareDirect || activeAction == Action::prepareExternal
                    ? WorkflowStep::setup : WorkflowStep::analysis;
        next = juce::String::fromUTF8 ("설정을 유지하세요. 취소해도 이전 완료 결과는 유지됩니다.");
    }
    else if (headphones && pendingHeadphoneLeft.recovery)
    {
        step = WorkflowStep::setup;
        next = juce::String::fromUTF8 ("마이크 1개: 오른쪽 측정을 선택하고 게인과 착용 상태를 유지한 채 다시 측정하세요. 이전 완료 쌍은 결과에서 보관됩니다.");
    }
    else if (resultReady)
        next = headphones ? juce::String::fromUTF8 ("헤드폰 보정에서 알맞은 타깃을 선택하고 확인한 뒤 적용하세요.")
            : juce::String::fromUTF8 ("각 스피커 경로를 확인한 뒤 설계나 분석에 사용할 원본 응답을 저장하세요. 여기서는 보정을 적용하지 않습니다.");
    else
        next = headphones ? juce::String::fromUTF8 ("좌·우 출력과 마이크를 배정한 뒤 측정하세요.")
                          : juce::String::fromUTF8 ("물리 출력과 마이크 역할을 확인하고 안전한 레벨로 맞춘 뒤 측정하세요.");
    const bool two = mode.getSelectedId() == 1;
    const auto microphones = two
        ? juce::String::fromUTF8 ("왼쪽 귀: 입력 ") + juce::String ((int) leftInput.getSelectedId()) + juce::String::fromUTF8 ("; 오른쪽 귀: 입력 ") + juce::String ((int) rightInput.getSelectedId())
        : juce::String (headphones ? juce::String::fromUTF8 ("단일 마이크: 입력 ") : juce::String::fromUTF8 ("무지향 마이크: 입력 ")) + juce::String ((int) leftInput.getSelectedId());
    const auto source = headphones ? outputChannels.size() < 2
        ? juce::String::fromUTF8 ("헤드폰 출력 배정 중")
        : juce::String::fromUTF8 ("헤드폰 L 출력 ") + juce::String ((int) outputChannels[0]->getValue())
            + juce::String::fromUTF8 (" / R 출력 ") + juce::String ((int) outputChannels[1]->getValue())
        : followPlayback&&!playbackValid ? juce::String::fromUTF8("재생 구성 확인 필요 · 스피커 배정을 적용하거나 수동 배치를 선택하세요.")
        : juce::String::fromUTF8 (followPlayback?"재생 구성: ":"스피커 배치: ") + juce::String (layout.label);
    const auto context = headphones ? juce::String::fromUTF8 ("다음 측정: ") + source + " | " + microphones + " | 48 kHz"
        : source + " | " + microphones + juce::String::fromUTF8 (" | 필요: 48 kHz. ")
            + (resultReady ? juce::String::fromUTF8 ("마지막 완료 측정과 저장된 연결 정보를 사용합니다.") : juce::String::fromUTF8 ("입력과 출력 번호는 1부터 시작합니다."));
    workflowHeader.setSummary (headphones ? juce::String::fromUTF8 ("헤드폰 응답 측정") : juce::String::fromUTF8 ("공간 / 스피커 원본 측정"), step, context, next);
    if (viewport.getWidth() > 0 && workflowHeader.preferredHeight (workflowHeader.getWidth()) != previousHeight)
        layoutContent();
}

void LayoutSweepMeasurementComponent::updateGuideControls()
{
    const bool available = !headphones && mode.getSelectedId()==1 && bool(poseProvider);
    guideEnabled.setVisible(available);
    const bool show = available && guideEnabled.getToggleState();
    for (auto* box : {&turnMode,&torsoSource,&cameraSource}) box->setVisible(show);
    for (auto& input : poseValues) input.setVisible(show);
    for (auto& caption : poseLabels) caption.setVisible(show);
    for (auto* item : std::initializer_list<juce::Component*>{&guideVoice,&goalYaw,&goalX,&goalZ,
                                                              &goalYawLabel,&goalXLabel,&goalZLabel,&guideStatus})
        item->setVisible(show);
}

void LayoutSweepMeasurementComponent::updateCameraControls()
{
    const bool editable=cameraSource.isVisible() && turnMode.isEnabled() && !busy && poseProvider;
    const auto current=editable ? poseProvider() : std::nullopt;
    const bool available=current && current->cameraHead.has_value();
    if (editable && current && !available) cameraSource.setSelectedId(3,juce::dontSendNotification);
    cameraSource.setEnabled(available);
    for (size_t i=3;i<poseValues.size();++i)
        poseValues[i].setEnabled(available && cameraSource.getSelectedId()!=3);
}

std::optional<measurement_ui::BrirPose> LayoutSweepMeasurementComponent::readGuidePose() const
{
    auto p=poseProvider ? poseProvider() : std::nullopt;
    if (p && p->cameraHead.has_value()!=pendingTake.managedWebcam) return {};
    if (p) p->applyCamera(pendingTake.camera);
    return p;
}

void LayoutSweepMeasurementComponent::sampleCapturePose()
{
    MeasurementAudioEngine::InputDiagnostics clock;
    if (!engine.getInputDiagnostics(clock) || clock.captureSamples<=0) return;
    const auto p=readGuidePose();
    if (p && (!originPose || p->source!=originPose->source || p->reference!=originPose->reference))
    {
        poseFailed=true; // never mix two reference frames
        return;
    }
    const int audioSample=clock.captureSamples;
    const auto now=juce::Time::getMillisecondCounterHiRes();
    if (!observations.empty() && audioSample<=observations.back().sample) return;
    if (!p || (latestPose && latestPose->sequence==p->sequence))
    {
        if (!p || now-lastPoseAt>300) observations.push_back({audioSample,{},{}});
        return;
    }
    observations.push_back({audioSample,p->world(),p->landmarkScore});
    latestPose=p;
    lastPoseAt=now;
}

bool LayoutSweepMeasurementComponent::takePoseSample(bool recording)
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto p = readGuidePose();
    auto reject = [this](const juce::String& why)
    {
        guideReason = why;
        stablePose.reset();
        return false;
    };
    if (!p || !originPose || p->source != originPose->source || p->reference != originPose->reference)
        return reject(juce::String::fromUTF8("추적 신호나 기준점이 바뀌었습니다. 정면에서 기준점을 확인하세요."));
    if (lastPoseAt>0 && now-lastPoseAt>400)
    {
        stablePose.reset();
        if (recording) return reject(juce::String::fromUTF8("측정 중 추적 신호가 끊겼습니다."));
    }
    if (latestPose && latestPose->sequence==p->sequence)
    {
        if (now-lastPoseAt>300) return reject(juce::String::fromUTF8("새 추적값을 기다립니다."));
        return stablePose.has_value();
    }
    lastPoseAt = now;
    latestPose = p;
    const auto hint = goal.correction(*p);
    const auto prefix = juce::String::fromUTF8("현재 ") + measurement_ui::BrirPose::angle(p->yaw) + ". ";
    if (hint.isNotEmpty()) return reject(prefix + hint);
    if (stablePose)
    {
        const auto& q = *stablePose;
        if (std::abs(std::remainder(p->yaw-q.yaw,360.))>2 || std::abs(p->pitch-q.pitch)>2
            || std::abs(p->roll-q.roll)>2 || std::abs(p->x-q.x)>1.5
            || std::abs(p->y-q.y)>1.5 || std::abs(p->z-q.z)>1.5)
        {
            if (recording) return reject(prefix+juce::String::fromUTF8("측정 중 자세가 바뀌었습니다."));
            stablePose.reset();
        }
    }
    if (!stablePose) { stablePose = p; stableSince = now; }
    guideReason = prefix + juce::String::fromUTF8("그대로 유지하세요.");
    return true;
}

void LayoutSweepMeasurementComponent::stopGuide(const juce::String& why)
{
    if (cancelToken) cancelToken->store(true);
    guideReason = why;
    poseFailed = true;
    if (speechState)
    {
        if (speechState->load()==0) return;
        speechState.reset();
        silentAfter=juce::Time::getMillisecondCounterHiRes()+1500;
    }
    if (juce::Time::getMillisecondCounterHiRes()<silentAfter) return;
    finish(why);
}

void LayoutSweepMeasurementComponent::guideTick()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (poseFailed || !isShowing() || now-armedAt>90000 || (cancelToken && cancelToken->load()))
    {
        stopGuide(poseFailed ? guideReason : juce::String::fromUTF8("자세 안내를 중단했습니다. 측정은 시작하지 않았습니다."));
        return;
    }
    if (speechState && speechState->load()!=0)
    {
        if (speechState->load()<0)
        {
            stopGuide(juce::String::fromUTF8("한국어 음성을 사용할 수 없습니다. 음성 안내를 끄고 다시 시작하세요."));
            return;
        }
        speechState.reset();
        silentAfter = now + 1500;
        nextSpeech = now + 2200;
    }
    const bool atTarget = takePoseSample(false);
    if (!latestPose || !stablePose) announced = false;
    guideStatus.setText(guideReason,juce::dontSendNotification);
    if (speechState) return;
    if (!atTarget)
    {
        if (!latestPose || lastPoseAt+1500<now)
        {
            stopGuide(guideReason);
            return;
        }
        if (guideVoice.getToggleState() && now>=nextSpeech) speakGuide(guideReason);
        return;
    }
    if (guideVoice.getToggleState() && !announced)
    {
        if (now<nextSpeech) return;
        announced = true;
        speakGuide(guideReason + juce::String::fromUTF8(" 잠시 후 측정합니다."));
        return;
    }
    if (now-stableSince<1500 || now<silentAfter) return;
    if (guideConnection!=connectionSignature() || !playbackLayoutMatches()
        || connectionReadiness(false).isNotEmpty())
    {
        stopGuide(juce::String::fromUTF8("장치나 배치가 바뀌었습니다. 다시 확인하세요."));
        return;
    }
    guiding = false;
    guidedSweep = true;
    preparedSequence=latestPose->sequence;
    busy = false;
    guideStatus.setText(juce::String::fromUTF8("녹음과 잔향 수집 중에는 안내가 멈춥니다. 자세를 유지하세요."),juce::dontSendNotification);
    launch(Action::prepareDirect);
}

void LayoutSweepMeasurementComponent::timerCallback()
{
    if(fixedMicrophoneFamily&&engine.isProcessorIntegrated()&&isShowing())
    {
        const std::array<int,2> inputs{leftInput.getSelectedId()-1,usesBinauralMicrophones()?rightInput.getSelectedId()-1:-1};
        MeasurementAudioEngine::InputDiagnostics data;
        if(engine.getInputDiagnostics(data))
        {
            if(!busy&&!engine.isMeasurementWorkflowBusy()&&data.selectedChannels!=inputs)
                engine.setLiveMonitorInputChannels(inputs);
            auto db=[&](int n){
                return data.callbackCount!=lastInputBlock&&data.deviceRunning&&data.available[n]&&inputs[n]==data.selectedChannels[n]
                    ?juce::Decibels::gainToDecibels(data.peakAbs[n],-160.f):-160.f;
            };
            studioMeters.update(db(0),db(1));lastInputBlock=data.callbackCount;
        }
        studioSettings.sync();
    }
    if (!busy && isShowing() && cameraSource.isVisible()) updateCameraControls();
    if (guiding) { guideTick(); return; }
    if (guidedSweep && capturing && !poseFailed && isShowing()) sampleCapturePose();
    if (guidedSweep && (poseFailed || !isShowing() || (!capturing && !takePoseSample(true))))
    {
        poseFailed=true;
        if (capturing && engine.cancelMeasurementCapture(this))
        { finish(juce::String::fromUTF8("자세가 바뀌어 중단했습니다. 이전 응답은 유지됩니다.")); return; }
    }
    if (waitingForFrame)
    {
        if (poseFailed || (cancelToken && cancelToken->load()) || latestPose->sequence!=preparedSequence)
            install(std::move(waitingForFrame),generation);
        return;
    }
    pollAtmos();
    if (capturing) engine.dispatchPendingMeasurementCompletion();
    const auto state = atmosPlayer.snapshot().state;
    const bool ownsPlayer=state==AtmosFilePlayer::State::playing||state==AtmosFilePlayer::State::preparing||state==AtmosFilePlayer::State::ready;
    if (workflowHeld && ! busy && !ownsPlayer && engine.endMeasurementWorkflow (this)) workflowHeld = false;
    if (! isShowing() && ! busy && !workflowHeld && !ownsPlayer) stopTimer();
}

void LayoutSweepMeasurementComponent::layoutContent()
{
    if(headphones){layoutHeadphoneContent();return;}
    const int width = juce::jmax (540, viewport.getWidth() - viewport.getScrollBarThickness());
    const int contentWidth = juce::jmin (1760, width - 32), x = (width - contentWidth) / 2;
    constexpr int minCardWidth = 572;
    const bool twoColumns = contentWidth >= 2 * minCardWidth + 16;
    const int cardWidth = twoColumns ? (contentWidth - 16) / 2 : contentWidth;
    int mappingHeight = 300;
    for (const auto& label : directionLabels) mappingHeight += mappingRowHeight (*label, cardWidth - 40, 40)+36;
    const bool external=receiverTools.getToggleState();
    const bool hasGuide = bool(poseProvider) && mode.getSelectedId()==1;
    const bool expanded = hasGuide && guideEnabled.getToggleState();
    const int captureHeight = (external?1080:500)-(fixedMicrophoneFamily&&engine.isProcessorIntegrated()?230:0) + (expanded?486:hasGuide?44:0);
    const int resultHeight = juce::jmax (258, 128 + (int) std::ceil (ui::calculateTextHeight (
        resultStatus.getText(), (float) juce::jmax (100, contentWidth - 48), resultStatus.getFont(), ui::textColour())));
    const int workflowHeight = workflowHeader.preferredHeight (contentWidth);
    const bool compact=fixedMicrophoneFamily&&engine.isProcessorIntegrated();
    const studio::SetupCards setupCards((width-16)/2,studioMic.contentHeight());
    page->setupHeight=setupCards.height;
    const int top = compact?setupCards.bottom()+(viewport.getHeight()>760?56:68):56+workflowHeight+12;
    page->cards[0] = { x, top, cardWidth, mappingHeight };
    page->cards[1] = { twoColumns ? x + cardWidth + 16 : x, twoColumns ? top : top + mappingHeight + 16, cardWidth, captureHeight };
    page->cards[2] = { x, juce::jmax(page->cards[0].getBottom(),page->cards[1].getBottom()) + 16, contentWidth, resultHeight };
    const int bottom = juce::jmax (page->cards[0].getBottom(), page->cards[2].getBottom()) + 20;
    page->setSize (width, juce::jmax (viewport.getHeight(), bottom));
    for(auto* c:std::initializer_list<juce::Component*>{&studioMic,&studioMeters,&studioSettings,&reviewMapping})
        c->setVisible(compact);
    title.setVisible(!compact);workflowHeader.setVisible(!compact);
    title.setBounds (x + 4, 16, contentWidth, 32);
    workflowHeader.setBounds (x, 56, contentWidth, workflowHeight);
    auto a = page->cards[0].reduced (20);
    mappingTitle.setBounds (a.removeFromTop (32)); a.removeFromTop (30);
    layoutLabel.setBounds (a.removeFromTop (24));
    auto row = a.removeFromTop (40); useCurrent.setBounds (row.removeFromRight (224)); row.removeFromRight (10); preset.setBounds (row);
    row=a.removeFromTop(44);subwooferLabel.setBounds(row.removeFromLeft(260));subwoofers.setBounds(row.removeFromLeft(120).reduced(2));
    a.removeFromTop (12);layoutMappingHeadings (a.removeFromTop (40), mappingHeader, page->outputHeading, page->trimHeading);
    a.removeFromTop(16);
    for (size_t i = 0; i < directionLabels.size(); ++i)
    {
        layoutMappingRow (a.removeFromTop (mappingRowHeight (*directionLabels[i], a.getWidth(), 40)),
                          *directionLabels[i], *outputChannels[i], *outputTrims[i]);
        auto angles=a.removeFromTop(36).reduced(0,2);
        layoutMappingRow(angles,*angleLabels[i],*azimuths[i],*elevations[i]);
    }
    auto b = page->cards[1].reduced (20);
    captureTitle.setBounds (b.removeFromTop (32)); b.removeFromTop (10);
    if(!fixedMicrophoneFamily){row = b.removeFromTop (36); modeLabel.setBounds (row.removeFromLeft (126)); mode.setBounds (row);}
    if(!compact)b.removeFromTop (8);
    const int inputTop=124+studioMic.contentHeight()+16;
    row = compact?juce::Rectangle<int>(20,inputTop,(width-16)/2-40,62):b.removeFromTop(62);
    auto left = row.removeFromLeft (mode.getSelectedId()==1?(row.getWidth()-16)/2:row.getWidth()); row.removeFromLeft (16);
    leftLabel.setBounds (left.removeFromTop (24)); leftInput.setBounds (left); rightLabel.setBounds (row.removeFromTop (24)); rightInput.setBounds (row);
    if(compact)
    {
        const int half=(width-16)/2;
        studioMic.setBounds(16,124,half-32,studioMic.contentHeight());
        swapInputs.setBounds(20,inputTop+77,half-40,40);
        reviewMapping.setBounds(20,inputTop+(usesBinauralMicrophones()?125:77),half-40,40);
        studioMeters.mono=!usesBinauralMicrophones();
        studioMeters.setBounds(half+36,118,half-40,90);
        studioSettings.setBounds(half+36,setupCards.settingsY(),half-40,82);
    }
    else {b.removeFromTop (8); swapInputs.setBounds (b.removeFromTop (32));}
    if (hasGuide)
    {
        b.removeFromTop(8); row=b.removeFromTop(36);
        guideEnabled.setBounds(row.removeFromLeft(row.getWidth()*3/5)); guideVoice.setBounds(row);
        if(expanded)
        {
            b.removeFromTop(6); row=b.removeFromTop(62);
            const int w=(row.getWidth()-16)/3;
            auto target=[&](juce::Label& caption,juce::Slider& input)
            {auto cell=row.removeFromLeft(w);caption.setBounds(cell.removeFromTop(25));input.setBounds(cell);row.removeFromLeft(8);};
            target(goalYawLabel,goalYaw);target(goalXLabel,goalX);target(goalZLabel,goalZ);
            row=b.removeFromTop(44).reduced(0,4);
            turnMode.setBounds(row.removeFromLeft(row.getWidth()/2-4));
            row.removeFromLeft(8);
            torsoSource.setBounds(row);
            for (size_t i=0;i<poseValues.size();++i)
            {
                if (i==3) cameraSource.setBounds(b.removeFromTop(44).reduced(0,4));
                if (i%3==0) row=b.removeFromTop(64).reduced(0,2);
                target(poseLabels[i],poseValues[i]);
            }
            guideStatus.setBounds(b.removeFromTop(90));
        }
    }
    for(auto* c:std::initializer_list<juce::Component*>{&durationLabel,&levelLabel,&duration,&level})c->setVisible(!compact);
    if(!compact)b.removeFromTop (8);
    row=b.removeFromTop(compact?0:62); left = row.removeFromLeft ((row.getWidth() - 16) / 2); row.removeFromLeft (16);
    durationLabel.setBounds (left.removeFromTop (24)); duration.setBounds (left); levelLabel.setBounds (row.removeFromTop (24)); level.setBounds (row);
    b.removeFromTop (14);
    if(compact)
    {
        const int half=(width-16)/2;
        measureDirect.setBounds(half+36,setupCards.actionY()-6,half-146,44);stop.setBounds(width-116,setupCards.actionY()-6,96,44);
        status.setBounds(setupCards.statusBounds(half+36,half-40));
    }
    else
    {
    {const auto action=measurement_ui::MeasurementActionPairLayout::calculate(b.removeFromTop(measurement_ui::MeasurementActionPairLayout::preferredHeight(b.getWidth())));measureDirect.setBounds(action.primary);stop.setBounds(action.secondary);}
    b.removeFromTop(12);status.setBounds(b.removeFromTop(80));b.removeFromTop(10);
    }
    receiverTools.setBounds(b.removeFromTop(30));b.removeFromTop(10);
    for(auto* control:std::initializer_list<juce::Component*>{&exportPackage,&loadPackage,&recordExternal,&importWav,
        &packageStatus,&atmosNote,&choosePlayer,&chooseMedia,&refreshHdmi,&atmosDevice,&atmosTrackLabel,&atmosTrack,
        &preparePlayer,&playOnly,&playAndRecord,&stopPlayer,&atmosStatus})control->setVisible(external);
    auto buttonPair = [&b] (juce::Component& first, juce::Component& second)
    { auto line = b.removeFromTop (36); first.setBounds (line.removeFromLeft ((line.getWidth() - 10) / 2)); line.removeFromLeft (10); second.setBounds (line); b.removeFromTop (10); };
    buttonPair (exportPackage, loadPackage); buttonPair (recordExternal, importWav);
    packageStatus.setBounds (b.removeFromTop (50)); b.removeFromTop (6);
    atmosNote.setBounds (b.removeFromTop (78)); b.removeFromTop (8);
    buttonPair (choosePlayer, chooseMedia);
    row = b.removeFromTop (36); refreshHdmi.setBounds (row.removeFromRight (190)); row.removeFromRight (10); atmosDevice.setBounds (row);
    b.removeFromTop (10); row = b.removeFromTop (36);
    atmosTrackLabel.setBounds (row.removeFromLeft (116)); atmosTrack.setBounds (row.removeFromLeft (164)); row.removeFromLeft (10); preparePlayer.setBounds (row);
    b.removeFromTop (10); buttonPair (playOnly, playAndRecord);
    row = b.removeFromTop (68); stopPlayer.setBounds (row.removeFromRight (136).withHeight (36)); row.removeFromRight (10); atmosStatus.setBounds (row);
    auto c = page->cards[2].reduced (20); resultTitle.setBounds (c.removeFromTop (32)); c.removeFromTop (10);
    exportResponse.setBounds (c.removeFromBottom (36)); c.removeFromBottom (10); resultStatus.setBounds (c);
    page->repaint();
}

bool LayoutSweepMeasurementComponent::acceptHeadphoneResult()
{
    if(!capturedSequence||!recovery)return false;
    const auto ear=[this](const char* identity,int receiver) -> HeadphoneEar
    {
        for(size_t i=0;i<recovery->responses.size();++i)
        {
            const auto& response=recovery->responses[i];
            if(response.channelId==identity && receiver<(int)response.ears.size()
                &&response.ears[(size_t)receiver].size()==(size_t)capturedSequence->settings.responseSamples)
                return {capturedSequence,recovery,captureInputs[(size_t)receiver],(int)i,receiver,captureDeviceGeneration,captureOutputTopology};
        }
        return {};
    };
    if(headphoneCaptureMode==1)
    {
        auto left=ear("FL",0),right=ear("FR",1);
        if(!left.recovery||!right.recovery)return false;
        headphonePair={std::move(left),std::move(right)};pendingHeadphoneLeft={};
    }
    else if(headphoneCaptureMode==2)
    {
        auto left=ear("FL",0);if(!left.recovery)return false;
        pendingHeadphoneLeft=std::move(left);
    }
    else
    {
        auto right=ear("FR",0);
        if(!right.recovery||!pendingHeadphoneLeft.recovery
            ||right.deviceGeneration!=pendingHeadphoneLeft.deviceGeneration
            ||right.outputTopology!=pendingHeadphoneLeft.outputTopology)return false;
        headphonePair={pendingHeadphoneLeft,std::move(right)};pendingHeadphoneLeft={};
    }
    resultStatus.setText(headphoneCaptureMode==2
        ? juce::String::fromUTF8 ("새 왼쪽 측정 후 오른쪽을 기다리는 중입니다. 내보내기 / 보정은 이전 완료 쌍이 있으면 해당 쌍을 사용합니다.")
        : juce::String::fromUTF8 ("헤드폰 L/R 쌍이 완성됐습니다. WAV 채널 1 = 왼쪽, 채널 2 = 오른쪽입니다. 측정 게인은 제거하고 좌우 균형은 유지합니다. 헤드폰 보정에서 알맞은 측정 타깃을 선택하세요."),juce::dontSendNotification);
    layoutContent();
    return true;
}

void LayoutSweepMeasurementComponent::layoutHeadphoneContent()
{
    const int width=juce::jmax(540,viewport.getWidth()-viewport.getScrollBarThickness());
    const int contentWidth=juce::jmin(1100,width-32),x=(width-contentWidth)/2;
    const auto textHeight=[](const juce::Label& label,int availableWidth)
    {
        const auto border=label.getBorderSize();
        return border.getTopAndBottom()+(int)std::ceil(ui::calculateTextHeight(label.getText(),
            (float)juce::jmax(100,availableWidth-border.getLeftAndRight()),label.getFont(),ui::textColour()));
    };
    const int titleHeight=juce::jmax(28,textHeight(title,contentWidth-8));
    const int workflowY=12+titleHeight+8;
    const int workflowHeight=workflowHeader.preferredHeight(contentWidth),top=workflowY+workflowHeight+8;
    const int statusHeight=(int)std::ceil(ui::calculateTextHeight(status.getText(),
        (float)juce::jmax(100,contentWidth-40-status.getBorderSize().getLeftAndRight()),status.getFont(),ui::textColour()))
        +status.getBorderSize().getTopAndBottom();
    const int connectionHeight=connectionStatus.getBorderSize().getTopAndBottom()+(int)std::ceil(ui::calculateTextHeight(
        connectionStatus.getText(),(float)juce::jmax(100,contentWidth-40-connectionStatus.getBorderSize().getLeftAndRight()),connectionStatus.getFont(),ui::textColour()));
    const int guideHeight=earSetup.preferredHeight(contentWidth-40);
    const int captureHeight=212+juce::jmax(42,statusHeight);
    const int resultHeight=juce::jmax(250,128+resultStatus.getBorderSize().getTopAndBottom()+(int)std::ceil(ui::calculateTextHeight(
        resultStatus.getText(),(float)juce::jmax(100,contentWidth-40-resultStatus.getBorderSize().getLeftAndRight()),resultStatus.getFont(),ui::textColour())));
    int mappingHeight=326+guideHeight+connectionHeight;
    for(const auto& label:directionLabels)mappingHeight+=mappingRowHeight(*label,contentWidth-40,36);
    page->cards={juce::Rectangle<int>{x,top,contentWidth,mappingHeight},{x,top+mappingHeight+16,contentWidth,captureHeight},
        {x,top+mappingHeight+16+captureHeight+16,contentWidth,resultHeight}};
    page->setSize(width,juce::jmax(viewport.getHeight(),page->cards[2].getBottom()+20));
    title.setBounds(x+4,12,contentWidth-8,titleHeight);
    workflowHeader.setBounds(x,workflowY,contentWidth,workflowHeight);
    auto a=page->cards[0].reduced(20);mappingTitle.setBounds(a.removeFromTop(32));
    layoutMappingHeadings(a.removeFromTop(40),mappingHeader,page->outputHeading,page->trimHeading);
    for(size_t i=0;i<directionLabels.size();++i)
    {
        layoutMappingRow(a.removeFromTop(mappingRowHeight(*directionLabels[i],a.getWidth(),36)),
                         *directionLabels[i],*outputChannels[i],*outputTrims[i]);
    }
    a.removeFromTop(8);
    auto row=a.removeFromTop(36);modeLabel.setBounds(row.removeFromLeft(90));mode.setBounds(row);
    a.removeFromTop(10);row=a.removeFromTop(62);auto left=row.removeFromLeft((row.getWidth()-16)/2);row.removeFromLeft(16);
    leftLabel.setBounds(left.removeFromTop(24));leftInput.setBounds(left);rightLabel.setBounds(row.removeFromTop(24));rightInput.setBounds(row);
    a.removeFromTop(8);swapInputs.setBounds(a.removeFromTop(32));a.removeFromTop(8);
    earSetup.setBounds(a.removeFromTop(guideHeight));a.removeFromTop(8);
    checkConnectionsButton.setBounds(a.removeFromTop(34));a.removeFromTop(8);connectionStatus.setBounds(a);
    auto b=page->cards[1].reduced(20);captureTitle.setBounds(b.removeFromTop(32));b.removeFromTop(8);
    row=b.removeFromTop(62);left=row.removeFromLeft((row.getWidth()-16)/2);row.removeFromLeft(16);
    durationLabel.setBounds(left.removeFromTop(24));duration.setBounds(left);levelLabel.setBounds(row.removeFromTop(24));level.setBounds(row);
    b.removeFromTop(12);
    {const auto action=measurement_ui::MeasurementActionPairLayout::calculate(b.removeFromTop(measurement_ui::MeasurementActionPairLayout::preferredHeight(b.getWidth())));measureDirect.setBounds(action.primary);stop.setBounds(action.secondary);}
    b.removeFromTop(12);status.setBounds(b);
    auto c=page->cards[2].reduced(20);resultTitle.setBounds(c.removeFromTop(32));c.removeFromTop(10);
    row=c.removeFromBottom(36);
    if(useHeadphone.isVisible())
    {
        useHeadphone.setBounds(row.removeFromRight((row.getWidth()-12)/2));
        row.removeFromRight(12);
    }
    exportResponse.setBounds(row);
    c.removeFromBottom(10);resultStatus.setBounds(c);page->repaint();
}
}

// The measurement worker owns COM and speech. No synthesis or waits on the UI/audio thread.
#if JUCE_WINDOWS
#include <windows.h>
#include <sapi.h>
#pragma comment(lib,"sapi.lib")
#endif

void xtc::LayoutSweepMeasurementComponent::speakGuide(const juce::String& phrase)
{
    speechState = std::make_shared<std::atomic<int>>(0);
    worker.addJob([done=speechState, cancelFlag=cancelToken, phrase]
    {
        bool ok = false;
       #if JUCE_WINDOWS
        const auto init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(init))
        {
            ISpVoice* voice = nullptr;
            ISpObjectTokenCategory* category = nullptr;
            IEnumSpObjectTokens* tokens = nullptr;
            ISpObjectToken* korean = nullptr;
            ULONG fetched = 0;
            if (SUCCEEDED(CoCreateInstance(CLSID_SpVoice,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&voice)))
                && SUCCEEDED(CoCreateInstance(CLSID_SpObjectTokenCategory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&category)))
                && SUCCEEDED(category->SetId(SPCAT_VOICES,FALSE))
                && SUCCEEDED(category->EnumTokens(L"Language=412",nullptr,&tokens))
                && tokens->Next(1,&korean,&fetched)==S_OK && fetched==1 && korean
                && SUCCEEDED(voice->SetVoice(korean)) && !cancelFlag->load()
                && SUCCEEDED(voice->Speak(phrase.toWideCharPointer(),SPF_ASYNC|SPF_IS_NOT_XML,nullptr)))
            {
                for (int i=0;i<240 && !cancelFlag->load();++i)
                {
                    const auto result = voice->WaitUntilDone(50);
                    if (result==S_OK) { ok=true; break; }
                    if (FAILED(result)) break;
                }
                if (!ok) voice->Speak(nullptr,SPF_PURGEBEFORESPEAK,nullptr);
            }
            if (korean) korean->Release();
            if (tokens) tokens->Release();
            if (category) category->Release();
            if (voice) voice->Release();
            CoUninitialize();
        }
       #endif
        done->store(ok ? 1 : -1);
    });
}
