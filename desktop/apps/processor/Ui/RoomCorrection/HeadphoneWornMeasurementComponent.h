#pragma once
#include "Ui/Routing/PlaybackOutputController.h"
#include "Audio/Engine/AudioEngine.h"
#include "Measurements/AcousticTimingAnalysis.h"
#include "Ui/Common/MeasurementResultPlotComponent.h"
#include "Ui/Common/MeasurementWorkflowHeader.h"
#include "Ui/Common/MeasurementPageLayout.h"
#include "UiTheme.h"

namespace xtc
{
// Integrated measurement session only: no second device manager or executable.
class HeadphoneWornMeasurementComponent final:public juce::Component,private juce::Timer
{
    class Job final:public juce::ThreadPoolJob
    {public:explicit Job(std::function<void()> f):ThreadPoolJob("Worn headphone SUB measurement"),work(std::move(f)){}JobStatus runJob() override{work();return jobHasFinished;}std::function<void()> work;};
    struct Prepared
    {BrirMeasurementProcessor::PreparedSweep sweep;measurements::AcousticTimingSequence timing;};
public:
    HeadphoneWornMeasurementComponent(PlaybackOutputController& c,AudioEngine& e,std::shared_ptr<measurements::RoomCorrectionWorkspace> w)
        :controller(c),engine(e),workspace(std::move(w))
    {
        title.setText(juce::String::fromUTF8("헤드폰 착용 상태 SUB 측정"),juce::dontSendNotification);title.setFont(juce::FontOptions(26.f,juce::Font::bold));
        note.setText(juce::String::fromUTF8("양쪽 귀 마이크 위에 헤드폰을 착용하세요. 헤드폰은 원본 타이밍 표식을, 선택한 SUB만 저역 스윕을 재생합니다. 양쪽 귀 응답을 보존합니다. 보정 기준 귀 하나를 선택하세요. 귀 평균은 자동 적용되지 않습니다. 보정 적용 뒤 최종 헤드폰·필터 지연을 검증하세요."),juce::dontSendNotification);note.setJustificationType(juce::Justification::topLeft);
        identity.setTextToShowWhenEmpty(juce::String::fromUTF8("헤드폰 모델 / 착용 상태"),ui::textColour().withAlpha(.6f));identity.setComponentID("worn.headphoneIdentity");
        identity.setInputRestrictions(1024);
        confirm.setButtonText(juce::String::fromUTF8("양쪽 귀 마이크 위에 헤드폰을 착용했습니다"));
        const std::array<juce::String,4> fieldNames {juce::String::fromUTF8("헤드폰 모델과 착용 상태"), juce::String::fromUTF8("스윕을 재생할 SUB 출력"), juce::String::fromUTF8("왼쪽 귀 마이크 입력"), juce::String::fromUTF8("오른쪽 귀 마이크 입력")};
        for(size_t i=0;i<fieldNames.size();++i)
        {
            fieldLabels[i].setText(fieldNames[i],juce::dontSendNotification);
            fieldLabels[i].setMinimumHorizontalScale(1.f);
            addAndMakeVisible(fieldLabels[i]);
        }
        identity.setTitle(fieldNames[0]);
        int field=1;
        for(auto* combo:{&output,&left,&right})
        {
            ui::styleComboBox(*combo);
            combo->setTitle(fieldNames[static_cast<size_t>(field++)]);
            combo->setTextWhenNothingSelected(juce::String::fromUTF8("사용할 채널을 선택하세요"));
        }
        refresh.setButtonText(juce::String::fromUTF8("채널 새로 고침"));refresh.onClick=[this]{refreshChannels();};
        measure.setButtonText(juce::String::fromUTF8("양쪽 귀에서 SUB 측정"));measure.onClick=[this]{start();};
        cancel.setButtonText(juce::String::fromUTF8("측정 중지"));cancel.onClick=[this]{cancelCapture();};
        reference.addItem(juce::String::fromUTF8("왼쪽 귀를 보정 기준으로 사용"),1);reference.addItem(juce::String::fromUTF8("오른쪽 귀를 보정 기준으로 사용"),2);reference.setSelectedId(1,juce::dontSendNotification);ui::styleComboBox(reference);
        reference.onChange=[this]{selectReference();};
        output.setTextWhenNothingSelected(juce::String::fromUTF8("실제 SUB 출력 선택"));
        level.setRange(-60,-12,.1);level.setValue(-30);level.setSliderStyle(juce::Slider::LinearHorizontal);level.setTextBoxStyle(juce::Slider::TextBoxRight,false,148,32);level.setTextValueSuffix(juce::String::fromUTF8(" dB 스윕"));ui::styleSliderTextBox(level);
        for(auto* b:{&refresh,&measure,&cancel})ui::styleSecondaryButton(*b);
        status.setJustificationType(juce::Justification::topLeft);
        for(auto* child:std::initializer_list<juce::Component*>{&workflowHeader,&setupHeading,&captureHeading,&reviewHeading,&title,&note,&identity,&confirm,&output,&left,&right,&refresh,&measure,&cancel,&reference,&level,&status,&plot})addAndMakeVisible(*child);
        identity.onTextChange=[this]{updateSetupActions();};
        confirm.onClick=[this]{updateSetupActions();};
        output.onChange=left.onChange=right.onChange=[this]{updateSetupActions();};
        refreshChannels();setStatusText(juce::String::fromUTF8("재생에서 헤드폰을 선택하고 채널을 설정한 뒤 공통 배치에서 SUB를 선택하세요."));
        measurement_ui::styleWorkflowSection(setupHeading,1);measurement_ui::styleWorkflowSection(captureHeading,2);measurement_ui::styleWorkflowSection(reviewHeading,3);
        setupHeading.setComponentID("measurement.setup.title");captureHeading.setComponentID("measurement.capture.title");reviewHeading.setComponentID("measurement.review.title");
        measure.setComponentID("measurement.capture.start");cancel.setComponentID("measurement.capture.stop");status.setComponentID("measurement.capture.state");
        for(auto* label:{&title,&note,&status})label->setMinimumHorizontalScale(1.f);
        ui::stylePrimaryButton(measure);ui::styleDangerButton(cancel);
        ui::applyThemeRecursively(*this);setBusy(false);
    }
    ~HeadphoneWornMeasurementComponent() override
    {stopTimer();++generation;engine.getMeasurementSession().cancelMeasurementCapture(this);worker.removeAllJobs(true,-1);engine.getMeasurementSession().endMeasurementPostProcessing(this);engine.getMeasurementSession().endMeasurementWorkflow(this);}
    int getPreferredContentHeight(int width) const
    {const int inner=juce::jmax(100,width-84);return 48+38+8+workflowHeader.preferredHeight(width-48)+16+setupCardHeight(inner)+16+captureCardHeight(inner)+16+360;}
    void setPreferredContentSizeChangedCallback(std::function<void()> callback){preferredSizeChanged=std::move(callback);}
    static MeasurementCapturePlan createRawPlan(const BrirMeasurementProcessor::PreparedSweep& sweep,const measurements::AcousticTimingSequence& timing,
        int sub,std::array<int,2> phones,std::array<int,2> microphones,double gain)
    {
        // The existing segmented capture contract supports grouped outputs on
        // the corrected-output route. Mark every segment raw so neither ear
        // markers nor the SUB sweep traverses the currently installed filters.
        MeasurementCapturePlan plan;plan.route=MeasurementSignalRoute::processorCorrectedOutput;plan.gainLinear=(float)gain;plan.inputChannels=microphones;
        plan.totalCaptureSamples=timing.schedule.totalCaptureSamples;plan.armSilenceSamples=4800;plan.applyChannelMeasurementTrims=false;
        const auto marker=[&](int start){MeasurementCaptureSegment segment;segment.outputChannel=phones[0];segment.outputChannels={phones[0],phones[1]};segment.startSample=start;segment.signal=timing.markerSweep.playbackSignal;segment.bypassOutputProcessing=true;plan.segments.push_back(std::move(segment));};
        marker(timing.schedule.preMarkerStartSample);
        MeasurementCaptureSegment target;target.outputChannel=sub;target.startSample=timing.schedule.targetStartSample;target.signal=sweep.playbackSignal;target.bypassOutputProcessing=true;plan.segments.push_back(std::move(target));
        marker(timing.schedule.postMarkerStartSample);return plan;
    }
    void paint(juce::Graphics& g) override
    {g.fillAll(ui::bodyColour());for(const auto& card:cards)ui::paintCard(g,card);}
    void resized() override
    {
        auto a=getLocalBounds().reduced(24);title.setBounds(a.removeFromTop(38));a.removeFromTop(8);
        workflowHeader.setBounds(a.removeFromTop(workflowHeader.preferredHeight(a.getWidth())));a.removeFromTop(16);
        const int inner=juce::jmax(100,a.getWidth()-36);
        cards[0]=a.removeFromTop(setupCardHeight(inner));a.removeFromTop(16);
        cards[1]=a.removeFromTop(captureCardHeight(inner));a.removeFromTop(16);cards[2]=a;
        auto setup=cards[0].reduced(18);setupHeading.setBounds(setup.removeFromTop(28));setup.removeFromTop(8);
        note.setBounds(setup.removeFromTop(labelHeight(note,inner,32)));setup.removeFromTop(8);
        fieldLabels[0].setBounds(setup.removeFromTop(20));identity.setBounds(setup.removeFromTop(34));setup.removeFromTop(8);confirm.setBounds(setup.removeFromTop(52));setup.removeFromTop(8);
        size_t field=1;
        for(auto* channel:{&output,&left,&right}){fieldLabels[field++].setBounds(setup.removeFromTop(20));channel->setBounds(setup.removeFromTop(34));setup.removeFromTop(8);}refresh.setBounds(setup.removeFromTop(36));
        auto capture=cards[1].reduced(18);captureHeading.setBounds(capture.removeFromTop(28));capture.removeFromTop(8);
        level.setBounds(capture.removeFromTop(36));capture.removeFromTop(8);
        const auto action=measurement_ui::MeasurementActionPairLayout::calculate(capture.removeFromTop(measurement_ui::MeasurementActionPairLayout::preferredHeight(inner)));
        measure.setBounds(action.primary);cancel.setBounds(action.secondary);capture.removeFromTop(10);status.setBounds(capture);
        auto review=cards[2].reduced(18);reviewHeading.setBounds(review.removeFromTop(28));review.removeFromTop(8);
        reference.setBounds(review.removeFromTop(38));review.removeFromTop(8);plot.setBounds(review);
    }
    static std::vector<measurements::MeasurementPath> recover(const MeasurementCaptureResult& capture,const BrirMeasurementProcessor::PreparedSweep& sweep,
        const measurements::AcousticTimingSequence& timing,const RoutingState& route,int sub,std::array<int,2> phones,
        const juce::String& topology,const juce::String& position,const juce::String& identity,double gain,juce::String& error)
    {
        if(!capture.succeeded()||capture.inputChannelCount!=2||capture.outputProtectionTriggered||capture.clipLatched[0]||capture.clipLatched[1]
            ||capture.nonFiniteInputSamples[0]||capture.nonFiniteInputSamples[1]||capture.armedNonFiniteInputSamples[0]||capture.armedNonFiniteInputSamples[1]){error=juce::String::fromUTF8("입력과 클리핑을 확인하고 다시 측정하세요. 기존 응답은 유지됩니다.");return {};}
        std::vector<measurements::MeasurementPath> paths;
        for(int ear=0;ear<2;++ear)
        {
            measurements::AcousticTimingSettings settings;settings.allowReferenceAlignedTarget=true;
            const auto analysis=measurements::analyseAcousticTiming(capture.recordedInputs[(size_t)ear],timing.markerSweep,sweep,timing.schedule,settings);
            if(analysis.status!=measurements::AcousticTimingStatus::valid&&analysis.status!=measurements::AcousticTimingStatus::referenceAligned)
            {error=juce::String::fromUTF8("귀 마이크 타이밍을 확인하고 다시 측정하세요. ")+analysis.failureReason;return {};}
            const auto target=measurements::extractAcousticTimingTargetRecording(capture.recordedInputs[(size_t)ear],timing.schedule);
            BrirMeasurementProcessor::ProcessingOptions options;options.excitationGainLinear=gain;options.outputLength=48000;options.preRollSamples=4800;
            if(analysis.status==measurements::AcousticTimingStatus::referenceAligned)options.cropStartHintSample=analysis.targetCropStartSample;
            else options.directPeakHintSample=analysis.targetDirectPeakSample;
            const auto pass=BrirMeasurementProcessor::processCapturedMonoPass(target,capture.sampleRate,sweep,options);
            if(!pass.available||pass.anyFinalNearZero){error=juce::String::fromUTF8("SUB 응답을 복원하지 못했습니다. 다시 측정하세요. ")+pass.error;return {};}
            measurements::MeasurementPath path;path.key={{measurements::MeasurementTargetDomain::hardwareOutput,sub},ear==0?measurements::MeasurementReceiverRole::leftEar:measurements::MeasurementReceiverRole::rightEar};
            path.stableLabel="Headphones worn / SUB Out "+juce::String(sub+1)+(ear==0?" / left ear":" / right ear");
            path.sampleRate=capture.sampleRate;path.playbackOutputChannel=path.routingOutputIndex=sub;path.physicalMicChannel=capture.inputChannels[(size_t)ear];path.outputRole=OutputRole::lfe;
            path.capturedOutputChannelCount=(int)route.outputChannels.size();for(const auto& o:route.outputChannels)path.capturedOutputRoles.push_back(o.role);
            path.capturedTopologyIdentifier=topology;path.measurementPositionId=position;path.capturedUtc=juce::Time::getCurrentTime().toISO8601(true);
            path.sweepRangeHz=pass.sweepRangeHz;path.captureCondition="headphones-worn";path.headphoneIdentifier=identity;path.impulseSamples=pass.finalResponses[0];path.validatedDirectPeakSample=analysis.status==measurements::AcousticTimingStatus::valid?juce::jlimit(0,(int)path.impulseSamples.size()-1,pass.directPeakSample-pass.cropStartSample):-1;
            path.acousticTiming.status=analysis.status;path.acousticTiming.referenceOutputIndex=phones[(size_t)ear];path.acousticTiming.relativeDelayMs=analysis.relativeDelayMs;path.acousticTiming.relativeDelaySamples=analysis.relativeDelaySamples;
            path.acousticTiming.confidence=analysis.confidence;path.acousticTiming.snrDb=analysis.snrDb;path.acousticTiming.clockDriftAvailable=analysis.clockDriftAvailable;path.acousticTiming.clockDriftPpm=analysis.clockDriftPpm;
            path.acousticTiming.referenceOriginSample=analysis.referenceOriginSample-pass.cropStartSample;path.acousticTiming.message="Timing relative to the worn headphone ear output. "+analysis.warning;
            paths.push_back(std::move(path));
        }
        return paths;
    }
private:
    static int labelHeight(const juce::Label& label,int width,int minimum)
    {return juce::jmax(minimum,12+(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)juce::jmax(100,width-12),label.getFont(),ui::textColour())));}
    int setupCardHeight(int width)const{return 36+28+8+labelHeight(note,width,32)+8+20+34+8+52+8+3*62+36;}
    int captureCardHeight(int width)const{return 36+28+8+36+8+measurement_ui::MeasurementActionPairLayout::preferredHeight(width)+10+labelHeight(status,width,80);}
    void setStatusText(const juce::String& text){status.setText(text,juce::dontSendNotification);updateWorkflowHeader();}
    void updateWorkflowHeader()
    {
        workflowHeader.setSummary(juce::String::fromUTF8("헤드폰 착용 상태 SUB 측정"),busy?measurement_ui::WorkflowStep::capture:lastSub>=0?measurement_ui::WorkflowStep::review:measurement_ui::WorkflowStep::setup,
            juce::String::fromUTF8("SUB 출력 + 왼쪽·오른쪽 귀 마이크. 헤드폰은 타이밍 표식만 재생합니다."),
            busy?juce::String::fromUTF8("헤드폰과 귀 마이크 위치를 유지하세요. 중지하면 이전 완료 응답을 유지합니다."):
            lastSub>=0?juce::String::fromUTF8("양쪽 귀 응답을 검토하고 보정 기준 귀를 직접 선택하세요. 최종 필터 지연은 별도로 검증하세요."):
            juce::String::fromUTF8("헤드폰 착용 상태와 측정 채널을 확인한 뒤 측정을 시작하세요."));
        resized();if(preferredSizeChanged)preferredSizeChanged();
    }
    void setBusy(bool value)
    {busy=value;updateWorkflowHeader();for(auto* item:std::initializer_list<juce::Component*>{&identity,&confirm,&output,&left,&right,&refresh,&measure,&reference,&level})item->setEnabled(!value);cancel.setEnabled(value);updateSetupActions();}
    void updateSetupActions()
    {
        juce::String reason;
        if(output.getSelectedId()==0) reason=juce::String::fromUTF8("측정할 SUB 출력을 배정하세요.");
        else if(left.getSelectedId()==0 || right.getSelectedId()==0 || left.getSelectedId()==right.getSelectedId())
            reason=juce::String::fromUTF8("왼쪽·오른쪽 귀에 서로 다른 마이크 입력을 선택하세요.");
        else if(identity.getText().trim().isEmpty() || !confirm.getToggleState())
            reason=juce::String::fromUTF8("헤드폰 모델과 착용 상태를 기록하고 착용을 확인하세요.");
        measure.setEnabled(!busy && reason.isEmpty());
        measure.setTooltip(reason);
        reference.setEnabled(!busy && lastSub>=0 && output.getSelectedId()==lastSub+1 && measuredEpoch==workspace->replacementGeneration());
    }
    void refreshChannels()
    {
        if(busy)return;const int old=output.getSelectedId();
        output.clear(juce::dontSendNotification);
        const auto& layout=controller.state().layout;for(int i=0;i<(int)layout.outputChannels.size();++i)if(layout.outputChannels[(size_t)i].role==OutputRole::lfe)output.addItem(juce::String::fromUTF8("SUB / 출력 ")+juce::String(i+1),i+1);
        const bool hasOutputs=output.getNumItems()>0;
        const int selected=initialSubSelection && hasOutputs ? output.getItemId(0) : (old>0 && output.indexOfItemId(old)>=0 ? old : 0);
        output.setSelectedId(selected,juce::dontSendNotification);
        if(hasOutputs) initialSubSelection=false;
        auto* device=engine.getMeasurementSession().getDeviceManager().getCurrentAudioDevice();
        if(device) updateEarChannels(device->getInputChannelNames(),device->getActiveInputChannels());
        else updateEarChannels({},{});
    }
    friend struct WornMeasurementChannelTestAccess;
    void updateEarChannels(const juce::StringArray& names,const juce::BigInteger& active)
    {
        const int previousLeft=left.getSelectedId(),previousRight=right.getSelectedId();
        left.clear(juce::dontSendNotification);
        right.clear(juce::dontSendNotification);
        for(int i=active.findNextSetBit(0);i>=0;i=active.findNextSetBit(i+1))
        {
            const auto name=names[i].isNotEmpty()?names[i]:juce::String(i+1);
            left.addItem(juce::String::fromUTF8("왼쪽 마이크: ")+name,i+1);
            right.addItem(juce::String::fromUTF8("오른쪽 마이크: ")+name,i+1);
        }
        restoreEarSelection(left,previousLeft,0);
        restoreEarSelection(right,previousRight,1);
        if(left.getNumItems()>0) initialEarSelection=false;
        updateSetupActions();
    }
    void restoreEarSelection(juce::ComboBox& input,int previous,int defaultIndex) const
    {
        int selection=0;
        if(previous!=0 && input.indexOfItemId(previous)>=0) selection=previous;
        else if(previous==0 && initialEarSelection && defaultIndex<input.getNumItems()) selection=input.getItemId(defaultIndex);
        input.setSelectedId(selection,juce::dontSendNotification);
    }
    void start()
    {
        const auto& s=controller.state();const auto& bank=s.active();const int sub=output.getSelectedId()-1;
        if(busy) return;
        if(!juce::isPositiveAndBelow(sub,static_cast<int>(s.layout.outputChannels.size()))
            || s.layout.outputChannels[static_cast<size_t>(sub)].role!=OutputRole::lfe)
        {
            refreshChannels();
            setStatusText(juce::String::fromUTF8("현재 출력 배정에서 측정할 SUB를 다시 선택하세요."));
            return;
        }
        const int available=engine.getActiveOutputChannelCount();
        if(s.selected!=PlaybackOutputType::headphones||!bank.configured||bank.topology!=engine.getOutputTopologyIdentifier()
            ||!juce::isPositiveAndBelow(bank.headphoneLeft,available)||!juce::isPositiveAndBelow(bank.headphoneRight,available)||bank.headphoneLeft==bank.headphoneRight
            ||!juce::isPositiveAndBelow(sub,available)||!bank.includeSubs||!controller.selectedRoutingInstalled()||!confirm.getToggleState()||identity.getText().trim().isEmpty()
            ||sub<0||left.getSelectedId()==0||right.getSelectedId()==0||left.getSelectedId()==right.getSelectedId()||sub==bank.headphoneLeft||sub==bank.headphoneRight)
        {setStatusText(juce::String::fromUTF8("재생에서 SUB를 포함한 헤드폰 구성을 선택하고, 별도 SUB 출력·귀 마이크 두 개를 지정한 뒤 착용 상태를 확인하세요. 출력 경로가 준비될 때까지 기다리세요."));return;}
        auto& measurement=engine.getMeasurementSession();if(!measurement.beginMeasurementWorkflow(this)){setStatusText(juce::String::fromUTF8("진행 중인 측정을 먼저 완료하세요."));return;}
        setBusy(true);const auto token=++generation;const auto revision=controller.revision();const auto routingRevision=engine.getRoutingRevision(),roomRevision=workspace->changeRevision();const auto route=engine.getRoutingState();const auto topology=engine.getOutputTopologyIdentifier();const auto position=workspace->measurementPositionId();const auto model=identity.getText().trim();const auto microphones=std::array<int,2>{left.getSelectedId()-1,right.getSelectedId()-1};const auto phones=std::array<int,2>{bank.headphoneLeft,bank.headphoneRight};const double gain=juce::Decibels::decibelsToGain(level.getValue());
        setStatusText(juce::String::fromUTF8("저역 스윕·헤드폰 타이밍 표식 준비 중..."));startTimerHz(10);
        const juce::Component::SafePointer<HeadphoneWornMeasurementComponent> safe(this);
        worker.addJob(new Job([safe,token,revision,routingRevision,roomRevision,route,topology,position,model,microphones,phones,gain,sub]
        {
            auto prepared=std::make_shared<Prepared>();BrirMeasurementProcessor::SweepDefinition definition;definition.sampleRate=48000;definition.durationSeconds=3;definition.startHz=10;definition.endHz=200;
            prepared->sweep=BrirMeasurementProcessor::prepareSweep(definition);prepared->timing=measurements::prepareAcousticTimingSequence(48000,prepared->sweep);
            juce::MessageManager::callAsync([safe,token,revision,routingRevision,roomRevision,route,topology,position,model,microphones,phones,gain,sub,prepared]
            {
                if(!safe||token!=safe->generation)return;
                if(!prepared->timing.valid){safe->finish(prepared->timing.error);return;}
                if(safe->controller.revision()!=revision||safe->engine.getRoutingRevision()!=routingRevision||safe->workspace->changeRevision()!=roomRevision
                    ||safe->engine.getOutputTopologyIdentifier()!=topology||safe->workspace->measurementPositionId()!=position)
                {safe->finish(juce::String::fromUTF8("출력이나 청취 조건이 바뀌어 측정을 취소했습니다."));return;}
                auto plan=createRawPlan(prepared->sweep,prepared->timing,sub,phones,microphones,gain);
                juce::String error;const bool started=safe->engine.getMeasurementSession().startSegmentedMeasurementCapture(std::move(plan),
                    [safe,token,revision,routingRevision,roomRevision,route,topology,position,model,phones,gain,sub,prepared](MeasurementCaptureResult capture)
                    {
                        if(!safe||token!=safe->generation)return;
                        safe->engine.getMeasurementSession().beginMeasurementPostProcessing(safe.getComponent());
                        safe->worker.addJob(new Job([safe,token,revision,routingRevision,roomRevision,route,topology,position,model,phones,gain,sub,prepared,capture=std::move(capture)]
                        {
                            juce::String error;auto paths=recover(capture,prepared->sweep,prepared->timing,route,sub,phones,topology,position,model,gain,error);
                            juce::MessageManager::callAsync([safe,token,revision,routingRevision,roomRevision,topology,position,sub,paths=std::move(paths),error]() mutable
                            {
                                if(!safe||token!=safe->generation)return;
                                if(safe->controller.revision()!=revision||safe->engine.getRoutingRevision()!=routingRevision||safe->workspace->changeRevision()!=roomRevision||safe->engine.getOutputTopologyIdentifier()!=topology||safe->workspace->measurementPositionId()!=position){safe->finish(juce::String::fromUTF8("출력이나 청취 조건이 바뀌어 측정 결과를 버렸습니다."));return;}
                                if(paths.empty()){safe->finish(error);return;}
                                juce::String why;if(!safe->workspace->replaceTarget(paths.front().key.target,paths,why)){safe->finish(why);return;}
                                safe->lastSub=sub;safe->measuredEpoch=safe->workspace->replacementGeneration();std::vector<measurement_ui::MeasurementPlotSeries> series;
                                for(const auto& path:paths){measurement_ui::MeasurementPlotSeries item;item.stableId=measurements::measurementPathStableId(path.key);item.name=path.stableLabel;item.impulse=path.impulseSamples;item.colour=path.key.receiver==measurements::MeasurementReceiverRole::leftEar?juce::Colours::cornflowerblue:juce::Colours::orange;item.acousticTiming=path.acousticTiming;series.push_back(std::move(item));}
                                safe->plot.setSeries(std::move(series),48000);safe->selectReference();safe->finish(juce::String::fromUTF8("양쪽 귀 응답을 저장했습니다. 보정 기준 귀를 선택하세요. SUB 지연은 자동으로 바꾸지 않습니다."));
                            });
                        }),true);
                    },error,safe.getComponent());
                if(!started)safe->finish(error);else {const auto clock=safe->engine.getMeasurementSession().separateClockNotice();safe->setStatusText(juce::String::fromUTF8("SUB·헤드폰 타이밍 표식 녹음 중. 헤드폰과 귀 마이크 위치를 유지하세요.")
                    +(clock.isEmpty()?juce::String():"\n"+clock));}
            });
        }),true);
    }
    void selectReference()
    {
        if(lastSub<0 || controller.state().selected!=PlaybackOutputType::headphones
           || measuredEpoch!=workspace->replacementGeneration() || output.getSelectedId()!=lastSub+1)return;
        const auto selected=reference.getSelectedId()==2?measurements::MeasurementReceiverRole::rightEar:measurements::MeasurementReceiverRole::leftEar;
        for(const auto& entry:workspace->designEntriesForUi()){
            const auto* p=workspace->measurementResults().findPath(entry.key);
            if(p && p->captureCondition=="headphones-worn" && p->routingOutputIndex==lastSub)
                workspace->setDesignIncluded(entry.stableId,entry.key.receiver==selected);
        }
    }
    void finish(const juce::String& text){setBusy(false);engine.getMeasurementSession().endMeasurementPostProcessing(this);engine.getMeasurementSession().endMeasurementWorkflow(this);stopTimer();setStatusText(text);}
    void cancelCapture(){if(!busy)return;++generation;engine.getMeasurementSession().cancelMeasurementCapture(this);finish(juce::String::fromUTF8("측정 취소됨. 이전 결과는 유지됩니다."));}
    void timerCallback() override{if(busy)engine.getMeasurementSession().dispatchPendingMeasurementCompletion();else stopTimer();}
    PlaybackOutputController& controller;AudioEngine& engine;std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    juce::ThreadPool worker{1};bool busy=false;std::uint64_t generation=0;int lastSub=-1;std::uint64_t measuredEpoch=0;
    std::array<juce::Rectangle<int>,3> cards;
    measurement_ui::MeasurementWorkflowHeader workflowHeader;juce::Label setupHeading,captureHeading,reviewHeading;
    std::function<void()> preferredSizeChanged;
    bool initialEarSelection=true,initialSubSelection=true;
    std::array<juce::Label,4> fieldLabels;
    juce::Label title,note,status;juce::TextEditor identity;juce::ToggleButton confirm;juce::ComboBox output,left,right,reference;juce::Slider level;
    juce::TextButton refresh,measure,cancel;measurement_ui::MeasurementResultPlotComponent plot;
};
}
