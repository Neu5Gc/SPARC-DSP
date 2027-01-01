// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Ui/Routing/PlaybackOutputController.h"
#include "Audio/Engine/AudioEngine.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Persistence/PlaybackOutputStateSerializer.h"
#include <iostream>

namespace xtc
{
// Supply silent blocks for real routing crossfades and Project warmup.
struct AudioEngineTestAccess
{
    static void prepare(AudioEngine& e)
    {
        e.reviewDeviceChannels=2;
        e.requiredOutputSampleRateActive=true;
        e.staticStftProcessor->prepare(48000,512);
        e.prepareProcessingObjects(48000,512);
        e.inputBuffer.setSize(2,512);
        e.ensureRoutingStateMatchesCurrentDevice();
        e.audioDeviceRunning=true;
    }
    static void pump(AudioEngine& e)
    {
        float zero[512]{},left[512]{},right[512]{};
        const float* in[]{zero,zero};
        float* out[]{left,right};
        for(int i=0;i<4;++i)e.audioDeviceIOCallbackWithContext(in,2,out,2,512,{});
    }
};

namespace spatial
{
struct RendererFieldTestAccess
{
    static void changePcmOrder(SpatialRendererComponent& renderer)
    {
        auto& order=renderer.pcmOrder;
        order.setSelectedId(order.getSelectedId()==1?2:1,juce::sendNotificationSync);
    }
};
}

struct SystemPresetXtcTestAccess
{
    static bool checkManualWindow(MainComponent& xtc)
    {
        const auto original=xtc.autoWindow.getToggleState();
        const auto check=[&](bool automatic)
        {
            xtc.autoWindow.setToggleState(automatic,juce::dontSendNotification);
            xtc.refreshManualWindow();
            return xtc.designTimeWindowSlider.isEnabled()!=automatic
                && (xtc.designTimeWindowSlider.getAlpha()<.6f)==automatic;
        };
        const bool ok=check(true)&&check(false);
        xtc.autoWindow.setToggleState(original,juce::dontSendNotification);
        xtc.refreshManualWindow();
        return ok;
    }
    static void toggleMute(MainComponent& xtc)
    {xtc.muteLeftToggle.setToggleState(!xtc.muteLeftToggle.getToggleState(),juce::dontSendNotification);}
};

// Runs only in a guarded, disconnected review process. Replace the question,
// never the decision to ask it. Keep pumping the real timers between actions.
struct ProjectPromptTestAccess final : private juce::Timer
{
    ProjectController& controller;
    ProjectComponent& page;
    AudioEngine& engine;
    SpatialSession& session;
    MainComponent& xtc;
    spatial::SpatialRendererComponent& renderer;
    PlaybackOutputController& outputs;
    measurements::RoomCorrectionWorkspace& room;
    std::function<void(bool)> navigate;
    juce::File file;
    juce::String routeBefore;
    juce::var outputBefore;
    bool expectedOrder=false;
    void checkPolish(ui::SignalWorkbench& shell,StudioXtc& overview,juce::TextButton& measureRoom)
    {
        using P=ui::WorkbenchPage;
        expect(SystemPresetXtcTestAccess::checkManualWindow(xtc),"automatic window dims slider and editor");
        expect(overview.seats[0].getButtonText()==studio::tr("분리 우선")
            &&overview.seats[1].getButtonText()==studio::tr("음색 우선")
            &&overview.advanced.getButtonText()==studio::tr("고급 XTC 설정"),"XTC labels");
        const auto initial=shell.measurementDestination();
        measureRoom.onClick();
        expect(shell.currentPage()==initial,"room preserves measurement default");
        shell.go(P::roomMeasurement);
        shell.go(P::xtc);
        overview.measure.onClick();
        expect(shell.currentPage()==P::roomMeasurement,"XTC retains last measurement");
        shell.go(initial);
        shell.go(P::playback);
    }
    void checkPlayback(const char* name,bool order)
    {
        const auto accepted=engine.getAcceptedSpatialState();
        if(!accepted.graph||accepted.graph->playbackConfiguration().directPcmSideSurround!=order)
            std::cout<<"Playback mismatch: "<<session.getPreparationStatus().detail<<std::endl;
        expect(accepted.graph&&accepted.graph->playbackConfiguration().directPcmSideSurround==order,name);
    }
    int ticks=0;
    int step=0, prompts=0, failures=0;
    bool discard=false, continued=false;

    ProjectPromptTestAccess(ProjectController& c,ProjectComponent& p,AudioEngine& e,SpatialSession& s,
                            MainComponent& x,spatial::SpatialRendererComponent& controls,
                            PlaybackOutputController& o,measurements::RoomCorrectionWorkspace& w,
                            std::function<void(bool)> go)
        :controller(c),page(p),engine(e),session(s),xtc(x),renderer(controls),outputs(o),room(w),navigate(std::move(go))
    {
        file=page.getProjectDirectory().getNonexistentChildFile("dirty-review",".sparcproject");
        page.unsavedPromptOverride=[this](auto answer){++prompts;answer(discard?2:0);};
        check("startup",false);
        startTimer(40);
    }
    void expect(bool ok,const char* name)
    {
        if(!ok)++failures;
        std::cout<<(ok?"PASS ":"FAIL ")<<name<<" dirty="<<page.isModified()<<" prompts="<<prompts
                 <<" output="<<outputs.revision()<<" spatial="<<session.editRevision()
                 <<" pending="<<(session.hasPendingEditorChanges&&session.hasPendingEditorChanges())
                 <<" status="<<page.getStatus().toRawUTF8()<<std::endl;
    }
    void check(const char* name,bool edited)
    {
        prompts=0;continued=false;discard=false;
        controller.requestClose([this]{continued=true;});
        expect(page.isModified()==edited&&continued!=edited&&prompts==int(edited),name);
    }
    void fresh()
    {
        discard=true;
        controller.newProject();
    }
    void timerCallback() override
    {
        AudioEngineTestAccess::pump(engine);
        if(controller.isBusy()){ticks=0;return;}
        if(++ticks<16)return;
        ticks=0;
        juce::String error;
        switch(step++)
        {
            case 0: check("settled startup",false);navigate(true);break;
            case 1: navigate(false);outputs.syncEditDestination();break;
            case 2:
                check("navigation and destination sync",false);
                routeBefore=persistence::serialiseRoutingState(engine.getRoutingState());
                outputBefore=persistence::serialisePlaybackOutputs(outputs.state());
                expect(engine.setRoutingState(engine.getRoutingState(),error),"reinstall routing");
                break;
            case 3:
                expect(routeBefore==persistence::serialiseRoutingState(engine.getRoutingState()),"identical route");
                if(outputs.revision()!=0)
                {
                    const auto after=persistence::serialisePlaybackOutputs(outputs.state());
                    std::cout<<"before="<<juce::JSON::toString(outputBefore,true)<<"\nafter="<<juce::JSON::toString(after,true)<<std::endl;
                }
                check("asynchronous routing refresh",false);
                prompts=0;fresh();expect(prompts==0,"new without prompt");break;
            case 4:
                expect(page.getStatus().contains(juce::String::fromUTF8("새 프로젝트")),"created");
                check("new",false);
                expect(page.getProjectDirectory().createDirectory().wasOk(),"fixture directory");
                controller.saveProjectFile(file);break;
            case 5:
                expect(file.existsAsFile()&&page.presentedFile==file,"archive written");
                check("saved",false);
                prompts=0;discard=true;controller.openProjectFile(file);expect(prompts==0,"open without prompt");break;
            case 6:
                expect(page.getStatus().contains(juce::String::fromUTF8("열기 완료")),"loaded");
                check("opened",false);
                expect(engine.setRoutingState(engine.getRoutingState(),error),"refresh opened route");
                break;
            case 7:
                check("settled open after routing refresh",false);
                session.editedMimoAuthoring();check("notification only",false);fresh();break;
            case 8:
            {
                check("before spatial",false);
                auto route=engine.getRoutingState();
                for(int i=0;i<2;++i)
                {
                    auto& output=route.outputChannels[(size_t)i];
                    output.role=OutputRole::headphone;
                    output.speakerPosition=i?"HPR":"HPL";
                    output.source=i?OutputSourceSelect::programBusRight:OutputSourceSelect::programBusLeft;
                }
                expect(engine.setRoutingState(route,error),"headphone route");
                break;
            }
            case 9:
                session.applySpatializer();break;
            case 10:
                checkPlayback("initial playback",session.configuration().directPcmSideSurround);
                controller.saveProjectFile(file);break;
            case 11:
                check("before spatial draft",false);
                session.configuration().directPcmSideSurround=!session.configuration().directPcmSideSurround;
                session.editedDraft();check("spatial draft",true);
                controller.saveProjectFile(file);break;
            case 12:
                check("saved draft",false);discard=true;controller.openProjectFile(file);break;
            case 13:
                expect(page.getStatus().contains(juce::String::fromUTF8("열기 완료")),"draft loaded");
                check("restored draft",false);
                session.editedMimoAuthoring();check("restored draft notification",false);
                expectedOrder=session.configuration().directPcmSideSurround;
                checkPlayback("prior playback retained",!expectedOrder);
                session.apply();break;
            case 14:
                checkPlayback("manual draft installed",expectedOrder);
                check("manual apply",true);
                expectedOrder=!expectedOrder;
                session.configuration().directPcmSideSurround=expectedOrder;
                session.edited();
                controller.saveProjectFile(file);break;
            case 15:
                expect(page.getStatus().contains(juce::String::fromUTF8("저장 완료")),"preparing draft saved");
                check("save while preparing",false);
                discard=true;controller.openProjectFile(file);
                expect(prompts==0,"reopen preparing draft without prompt");break;
            case 16:
                expect(page.getStatus().contains(juce::String::fromUTF8("열기 완료")),"preparing draft loaded");
                checkPlayback("automatic resume installed",expectedOrder);
                check("automatic resume",false);
                expectedOrder=!expectedOrder;
                session.configuration().directPcmSideSurround=expectedOrder;
                session.editedDraft();
                session.apply();
                expect(session.getPreparationStatus().preparing,"manual preparation running");
                controller.saveProjectFile(file);break;
            case 17:
                expect(page.getStatus().contains(juce::String::fromUTF8("저장 완료")),"manual preparation saved");
                checkPlayback("saved manual installation",expectedOrder);
                check("save during manual apply",false);
                fresh();break;
            case 18:
                check("before output",false);
                outputs.setLevel(0,outputs.state().systemDb==-9.?-12.:-9.);
                check("output",true);
                controller.saveProjectFile(file);
                expect(controller.isBusy(),"save dispatched");
                outputs.setLevel(0,-3.);break;
            case 19:
                expect(page.getStatus().contains(juce::String::fromUTF8("저장 완료")),"save completed");
                check("newer edit survives save",true);fresh();break;
            case 20:
                check("before device",false);
                engine.setLoopbackTargetLatencyMs(31);check("audio device",true);fresh();break;
            case 21:
                check("before routing",false);
                expect(engine.setInputSourceVolumeDb(-7.,error),"change routing");
                check("routing",true);fresh();break;
            case 22:
                check("before XTC",false);
                SystemPresetXtcTestAccess::toggleMute(xtc);check("XTC",true);fresh();break;
            case 23:
                check("before room",false);
                room.setMeasurementInputIdentity("review microphone");check("room",true);fresh();break;
            case 24:
                check("before editor",false);
                spatial::RendererFieldTestAccess::changePcmOrder(renderer);
                expect(renderer.hasPendingControlEdits(),"renderer pending");
                check("unapplied editor",true);
                stopTimer();
                if(file.existsAsFile())expect(file.deleteFile(),"cleanup");
                juce::JUCEApplication::getInstance()->setApplicationReturnValue(failures?1:0);
                juce::JUCEApplication::getInstance()->quit();
                break;
        }
    }
};
}
