#include "Persistence/UxLabProfile.h"
#include "Ui/Spatial/WindowsInputController.h"
#include "Ui/Routing/PlaybackInputMonitor.h"
#include "ProcessorWindow.h"
#include "SignalWorkbench.h"
#include "ListeningWizards.h"
#include "Ui/Workflow/SetupAssistant.h"
#include "SpatialTabOrder.h"
#include "TabPageEditLock.h"
#include "Spatialization/SpatialModePolicy.h"
#include "Ui/Spatial/SpatialSession.h"
#include "Ui/Spatial/PlaybackPresentation.h"
#include "Ui/Spatial/RendererRoutingSync.h"
#include "Ui/Project/ProjectComponent.h"
#include "Ui/Project/ProjectController.h"
#include "Ui/Export/IrExportComponent.h"
#include "Audio/Spatial/SpatialGraphArchive.h"
#include "Ui/Spatial/SpatialRendererComponent.h"
#include "Ui/Spatial/SpatializerComponent.h"
#include "Ui/Spatial/OutputRoutingComponent.h"

#include "AppIdentity.h"
#include "Brir/BrirProjectWav.h"
#include "HeadTracking/HeadTrackingStartup.h"
#include "HeadTracking/SceneListenerAdapter.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Persistence/XtcPresetSerializer.h"
#include "Routing/CorrectionEq.h"
#include "Ui/Analysis/AnalysisComponent.h"
#include "Ui/Spatial/SpatialPreparationAnalysisComponent.h"
#include "MeasurementComponent.h"
#include "OmnidirectionalMeasurementComponent.h"
#include "LayoutSweepMeasurementComponent.h"
#include "Ui/Settings/AudioStatusComponent.h"
#include "Ui/Settings/AudioDevicePanelComponent.h"
#include "Ui/Settings/OptionsComponent.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Routing/BusMatrixSnapshot.h"

#include "Ui/RoomCorrection/FilterDesignComponent.h"
#include "Ui/RoomCorrection/DeviceResponsePage.h"
#include "Ui/RoomCorrection/StagedRoomCorrectionComponent.h"
#include "Ui/RoomCorrection/SpeakerLayoutComponent.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/RoomCorrection/HeadphoneWornMeasurementComponent.h"
#include "Ui/RoomCorrection/RoomMeasurementTabs.h"
#include "Persistence/SystemPresetSerializer.h"
#include "UiTheme.h"
#include "Ui/Spatial/SpatialImpulseImportComponent.h"
#include "Ui/StudioModal.h"
#include "Ui/Xtc/MainComponent.h"
#include "Ui/Xtc/StudioXtc.h"
#include "Ui/Xtc/HeadTrackingMonitorComponent.h"
#include "ResponsiveScrollablePage.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#if defined(SPARC_GUARD_REVIEW_APP)
#include "../../../../tests/ProjectDirtyReview.h"
#endif

namespace xtc
{
// Isolated offscreen fixtures. No device, workspace or saved project is changed.
struct StagedRoomCorrectionTestAccess
{
    static void preview(StagedRoomCorrectionComponent& page)
    {
        if(!ux_lab::isReviewMode())return;
        auto& outputs=page.session->routing.routingState.outputChannels;
        if(outputs.empty()||outputs.front().role==OutputRole::none)
        {
            outputs.resize(2);
            outputs[1].speakerPosition="FR";
            outputs[1].role=OutputRole::speaker;
            outputs.front().role=OutputRole::speaker;
            outputs.front().speakerPosition="FL";
        }
        // Review windows have no native peer, so visibility-driven refresh is dormant.
        (void)page.hardware.rebuildRowsIfNeeded();
        page.hardware.resized();
        page.resized();
        measurement_ui::MeasurementPlotSeries item;
        item.name=juce::String::fromUTF8("예시 응답 · 가상 데이터");
        item.stableId="phase6.preview";
        item.colour=ui::signalColour();
        item.highlighted=true;
        MagnitudePreviewSeries curve;
        for(int i=0;i<=512;++i)
        {
            const double hz=20.*std::pow(1000.,i/512.);
            curve.frequenciesHz.push_back(hz);
            curve.rawValuesDb.push_back(3.0*std::sin(i*.043)+1.4*std::sin(i*.139)
                +.6*std::sin(i*.311)-7.*std::exp(-std::pow((hz-84.)/10.,2.))-i*.008);
        }
        item.precomputedMagnitude=std::move(curve);
        page.plot.setPlotInput({item},48000);
    }
};
namespace
{
constexpr int currentTopLevelTabLayoutVersion = 4;

template <typename ContentComponent>
using ScrollablePage = ui::ResponsiveScrollablePage<ContentComponent>;

class PersistedTabbedComponent final : public juce::TabbedComponent
{
public:
    using juce::TabbedComponent::TabbedComponent;
    void paint(juce::Graphics& g) override
    {
        if(getTabBarDepth()==0)g.fillAll(ui::bodyColour());
        else juce::TabbedComponent::paint(g);
    }

    std::function<void(int)> onCurrentTabChanged;

    void currentTabChanged (int newCurrentTabIndex, const juce::String&) override
    {
        if (onCurrentTabChanged)
            onCurrentTabChanged (newCurrentTabIndex);
    }
};

class PeakHistory final : public juce::Component, private juce::Timer
{
public:
    explicit PeakHistory(AudioEngine& audio):engine(audio)
    {
        addAndMakeVisible(reset);
        reset.onClick=[this]{engine.resetRuntimeOutputPeak();};
    }
    void visibilityChanged() override
    {
        if(isVisible())startTimerHz(15);else stopTimer();
    }
    void resized() override {reset.setBounds(getWidth()-164,14,144,38);}
    void paint(juce::Graphics& g) override
    {
        using namespace studio;
        const auto peak=engine.getRuntimeOutputPeak();
        const bool fresh=peak.hasData&&juce::Time::getMillisecondCounter()-peak.updatedMs<500;
        auto area=getLocalBounds().removeFromTop(290);
        card(g,area,tr("출력 피크 · 최종 보호 전"));
        area.reduce(22,18);area.removeFromTop(48);
        const auto meter=[&](const char* title,float value)
        {
            auto row=area.removeFromTop(55);
            text(g,tr(title),row.removeFromLeft(110),15,true);
            text(g,value<=-150?tr("대기"):juce::String(value,1)+" dBFS",row.removeFromRight(110),15,false,juce::Justification::centredRight);
            auto track=row.withSizeKeepingCentre(row.getWidth(),12).toFloat();
            g.setColour(ui::subtleColour());g.fillRoundedRectangle(track,6);
            g.setColour(value>=0?ui::dangerColour():value>=-6?ui::warningColour():ui::signalColour());
            g.fillRoundedRectangle(track.withWidth(track.getWidth()*juce::jlimit(0.f,1.f,(value+60.f)/60.f)),6);
        };
        meter("현재 피크",fresh?peak.peakDb:-160.f);meter("최대 피크",peak.maximumDb);
        area.removeFromTop(20);
        text(g,tr("클리핑  ")+juce::String((juce::int64)peak.clippedSamples)+tr("     보호  ")+juce::String((juce::int64)peak.protectedSamples)
             +tr("     비정상 샘플  ")+juce::String((juce::int64)peak.nonFiniteSamples),area.removeFromTop(38));
    }
private:
    void timerCallback() override {if(isShowing())repaint();}
    AudioEngine& engine;
    studio::Button reset{"기록 초기화"};
};

class SpatializerPage final : public juce::Component, private juce::Timer, private juce::AsyncUpdater
{
public:
    SpatializerPage(spatial::SpatialConfiguration& config,AudioEngine& audio)
      : spatializer(config), engine(audio), configuration(config)
    {
        ui::usePassivePageFocus(*this);
        addAndMakeVisible(viewport);
        viewport.setScrollBarsShown(true,false);
        viewport.setViewedComponent(&spatializer,false);
        spatializer.onContentHeightChanged=[this]{triggerAsyncUpdate();};
        spatializer.onResetPeak=[this]
        {
            engine.resetRuntimeOutputPeak();
            refreshRenderer();
        };
    }
    ~SpatializerPage() override { stopTimer(); cancelPendingUpdate(); spatializer.onContentHeightChanged=nullptr; viewport.setViewedComponent(nullptr,false); }
    std::function<XtcSessionStatus()> readXtcStatus;
    std::function<SpatialSession::PreparationStatus()> readPreparationStatus;
    void refreshRenderer()
    {
        if(isShowing()&&!isTimerRunning())startTimerHz(10);
        const auto accepted=engine.getAcceptedSpatialState();
        const auto& graph=accepted.graph;
        const bool running=accepted.spatialEnabled&&graph;
        const auto fault=engine.getSpatialFault();
        spatializer.setRuntimeState(running,fault);
        spatializer.setGainRuntimeState(graph&&graph->design().hasGainEstimate,
            graph?graph->design().recommendedGainDb:0.0,graph?graph->design().appliedGainDb:0.0);
        // Same pre-protection final-output tap as Speaker, including dry bypass
        // and no-BRIR sessions. Snapshot age, not filter readiness, defines activity.
        const auto outputPeak=engine.getRuntimeOutputPeak();
        spatializer.setRuntimePeak(outputPeak,juce::Time::getMillisecondCounter(),true);
        const auto preparation=readPreparationStatus?readPreparationStatus():SpatialSession::PreparationStatus{};
        const auto xtc=readXtcStatus?readXtcStatus():XtcSessionStatus{};
        const auto summary=makePlaybackPresentation(configuration,graph?&graph->design().configuration:nullptr,
            running,fault,engine.getRealtimeAudioDiagnostics().spatialTransitionActive,
            preparation.preparing||preparation.loading,preparation.detail,xtc,preparation.unappliedSettings);
        spatializer.setPlaybackSummary(summary.title,summary.detail);
        layoutContent();
    }
    void resized() override { viewport.setBounds(getLocalBounds()); layoutContent(); }
    SpatializerComponent spatializer;
private:
    void layoutContent()
    {
        const auto applySize=[this](int width)
        {
            const int height=spatializer.getPreferredContentHeight(viewport.getHeight(),width);
            if(spatializer.getWidth()!=width||spatializer.getHeight()!=height)spatializer.setSize(width,height);
        };
        const int width=std::max(1,viewport.getMaximumVisibleWidth());
        applySize(width);
        const int settled=std::max(1,viewport.getMaximumVisibleWidth());
        if(settled!=width)applySize(settled);
    }
    void handleAsyncUpdate() override {layoutContent();}
    void visibilityChanged() override {if(isShowing()){refreshRenderer();startTimerHz(10);}else stopTimer();}
    void timerCallback() override {if(!isShowing()){stopTimer();return;}refreshRenderer();}
    AudioEngine& engine;
    spatial::SpatialConfiguration& configuration;
    juce::Viewport viewport;
};
struct XtcReportPresentation
{
    bool physical=false,installedVirtual=false;
    juce::String text;
};
static XtcReportPresentation xtcReportPresentation(const spatial::SpatialConfiguration& draft,
    const spatial::SpatialConfiguration* accepted,bool enabled,const juce::String& report,bool unapplied)
{
    XtcReportPresentation result;
    if(draft.destination==spatial::RenderDestination::speakers){result.physical=true;return result;}
    result.installedVirtual=enabled&&accepted&&accepted->destination==spatial::RenderDestination::headphones
        &&!accepted->spatialBypassed&&(spatial::isVirtualXtc(*accepted)||spatial::isVirtualStereoXtc(*accepted))&&report.isNotEmpty();
    result.text=result.installedVirtual
        ?juce::String::fromUTF8("\uac00\uc0c1 \uc2a4\ud53c\ucee4 XTC \ubcf4\uace0\uc11c \u00b7 \uc2e4\uc81c \uc801\uc6a9\ub41c \ud544\ud130\n\uc774 \ubcf4\uace0\uc11c\ub294 \ud604\uc7ac \uc218\ub77d\ub41c \ud5e4\ub4dc\ud3f0 XTC \uadf8\ub798\ud504\uc758 \uc124\uacc4 \uae30\ub85d\uc785\ub2c8\ub2e4. \ud3b8\uc9d1 \uc911\uc778 \uac12\uc740 \uc544\uc9c1 \uc801\uc6a9 \uacb0\uacfc\uac00 \uc544\ub2d0 \uc218 \uc788\uc2b5\ub2c8\ub2e4.\n")
            +(unapplied?juce::String::fromUTF8("\ud604\uc7ac \ud3b8\uc9d1\uc5d0 \ubbf8\uc801\uc6a9 \ubcc0\uacbd\uc774 \uc788\uc2b5\ub2c8\ub2e4.\n"):juce::String{})
            +"\n"+report
        :juce::String::fromUTF8("\uac00\uc0c1 \uc2a4\ud53c\ucee4 XTC \ubcf4\uace0\uc11c \u00b7 \uc801\uc6a9 \uacb0\uacfc \uc5c6\uc74c\n\ud604\uc7ac \ud5e4\ub4dc\ud3f0 \ucd9c\ub825\uc5d0 \uc2e4\uc81c \uc801\uc6a9\ub41c \uac00\uc0c1 XTC \uc124\uacc4 \ubcf4\uace0\uc11c\uac00 \uc5c6\uc2b5\ub2c8\ub2e4. XTC\ub97c \uba85\uc2dc\uc801\uc73c\ub85c \uc124\uacc4\u00b7\uc801\uc6a9\ud55c \ub4a4 \ud655\uc778\ud558\uc138\uc694. \ubb3c\ub9ac \uc2a4\ud53c\ucee4 \ubd84\uc11d\uc774\ub098 \ubc29\u00b7BRIR \uc804\ucc98\ub9ac \uadf8\ub798\ud504\ub97c \ub300\uc2e0 \ud45c\uc2dc\ud558\uc9c0 \uc54a\uc2b5\ub2c8\ub2e4.");
    return result;
}
class SpatialAnalysisPage final : public juce::Component, private juce::AsyncUpdater
{
public:
    explicit SpatialAnalysisPage(std::unique_ptr<ScrollablePage<AnalysisComponent>> old):legacy(std::move(old))
    {
        addAndMakeVisible(*legacy);addChildComponent(viewport);viewport.setViewedComponent(&preparation,false);
        addChildComponent(openXtc);openXtc.setButtonText(juce::String::fromUTF8("가상 스피커 XTC 설정 열기"));
        addChildComponent(xtcReport);xtcReport.setComponentID("workbench.xtcReport.installed");xtcReport.setReadOnly(true);
        xtcReport.setMultiLine(true,true);xtcReport.setScrollbarsShown(true);xtcReport.setFont(juce::FontOptions(16.f));
        viewport.setScrollBarsShown(true,false);preparation.onContentHeightChanged=[this]{triggerAsyncUpdate();};
    }
    std::function<void()> onOpenXtc;
    ~SpatialAnalysisPage() override{cancelPendingUpdate();viewport.setViewedComponent(nullptr,false);}
    void showXtcReport(const XtcReportPresentation& presentation)
    {
        legacy->setVisible(presentation.physical);viewport.setVisible(false);xtcReport.setVisible(!presentation.physical);
        getProperties().set("xtcReportContext",presentation.physical?"physical":presentation.installedVirtual?"installed-virtual":"unavailable-virtual");
        if(xtcReport.getText()!=presentation.text)xtcReport.setText(presentation.text,false);
        openXtc.setVisible(false);
    }
    void showSpatial(bool enabled,const juce::String& text,std::shared_ptr<const spatial::SpatialPreparationAnalysis> data)
    {
        legacy->setVisible(!enabled);viewport.setVisible(enabled);
        preparation.setData(std::move(data));preparation.setStatus(text);
        if(enabled)triggerAsyncUpdate();
    }
    void resized() override
    {
        legacy->setBounds(getLocalBounds());viewport.setBounds(getLocalBounds());
        auto content=getLocalBounds().reduced(16);
        xtcReport.setBounds(openXtc.isVisible()?content.removeFromTop(92):content);
        content.removeFromTop(6);openXtc.setBounds(content.removeFromTop(34).removeFromLeft(200));
        const int width=std::max(1,viewport.getWidth()-viewport.getScrollBarThickness());
        const int height=std::max(viewport.getHeight(),preparation.getPreferredContentHeight(width));
        if(preparation.getWidth()!=width||preparation.getHeight()!=height)preparation.setSize(width,height);
    }
private:
    void handleAsyncUpdate() override{resized();}
    std::unique_ptr<ScrollablePage<AnalysisComponent>> legacy;
    SpatialPreparationAnalysisComponent preparation;juce::Viewport viewport;juce::TextEditor xtcReport;juce::TextButton openXtc;
};

// The retained preparation panel locates this presenter before its Renderer
// ancestor. Source MIMO belongs to the shell pane even while Renderer is hidden.
class PreparationPresenter final : public juce::Component, public ui::InlineFeaturePresenter
{
public:
    PreparationPresenter(std::unique_ptr<juce::Component> panel,spatial::SpatialRendererComponent& owner)
        :content(std::move(panel)),renderer(&owner){addAndMakeVisible(*content);}
    std::function<ui::InlineFeatureHost*()> shellHost;
    bool isInlineFeatureMode()const noexcept override{return renderer&&renderer->isWorkbenchMode();}
    bool showFeatureEditor(std::unique_ptr<juce::Component> editor,const juce::String& title)override
    {
        if(!renderer||!renderer->isEnabled()||!editor)return false;
        if(editor->getComponentID()=="spatial.sourceMimo.panel"&&shellHost)
            if(auto* host=shellHost())return host->push(std::move(editor),title);
        return renderer->showFeatureEditor(std::move(editor),title);
    }
    bool dismissFeatureEditor(juce::Component& editor)override
    {if(shellHost)if(auto* host=shellHost();host&&host->currentEditor()==&editor)return host->dismiss(editor);return renderer&&renderer->dismissFeatureEditor(editor);}
    void invalidateFeatureEditors()override
    {if(shellHost)if(auto* host=shellHost())host->invalidate();if(renderer)renderer->invalidateFeatureEditors();}
    void resized()override{content->setBounds(getLocalBounds());}
private:
    std::unique_ptr<juce::Component> content;
    juce::Component::SafePointer<spatial::SpatialRendererComponent> renderer;
};
class SpatialProcessingTabbedContent final : public juce::Component, private juce::AsyncUpdater
{
public:
    SpatialProcessingTabbedContent (AppStateStore& stateStoreToUse,
                                    AudioEngine& engineToUse,
                                    head_tracking::HeadTrackingService& headTrackingService,
                                    std::function<juce::String (const juce::String&)> terminalHandler)
        : appStateStore (stateStoreToUse),
          tabs (juce::TabbedButtonBar::TabsAtTop)
    {
        session = std::make_unique<SpatialSession>(appStateStore,engineToUse);
        engine = &engineToUse;
        auto processPageToAdd = std::make_unique<ScrollablePage<MainComponent>> (
            720, appStateStore, engineToUse, headTrackingService, !appStateStore.isProjectSession());
        auto analysisPageToAdd = std::make_unique<ScrollablePage<AnalysisComponent>> (1, appStateStore, engineToUse);
        auto binauralPageToAdd = std::make_unique<ScrollablePage<MeasurementComponent>> (
            1,
            appStateStore,
            engineToUse.getMeasurementSession(),
            MeasurementComponent::PageMode::binauralOnly,
            [&stateStoreToUse, &engineToUse, terminalHandler]() -> std::unique_ptr<MeasurementDevicePanel>
            {
                auto panel = std::make_unique<AudioDevicePanelComponent> (stateStoreToUse,
                                                                          engineToUse,
                                                                          AudioDevicePanelComponent::LayoutMode::measurementSidebar);
                panel->setTerminalCommandHandler (terminalHandler);
                return panel;
            },
            std::shared_ptr<measurements::RoomCorrectionWorkspace> {},
            &headTrackingService);
        processPage = processPageToAdd.get();
        analysisPage = analysisPageToAdd.get();
        binauralPage = binauralPageToAdd.get();

        processPage->getContent().setAnalysisStateChangedCallback ([this]
        {
            syncAnalysisFromProcess();
        });

        auto trackingPageToAdd = std::make_unique<ScrollablePage<HeadTrackingMonitorComponent>> (
            1, headTrackingService,
            [this] { return processPage->getContent().getHeadTrackingMonitorState(); },
            [this] { processPage->getContent().openTrackingAlignment(); });
        trackingPage = trackingPageToAdd.get();
        processPage->getContent().setHeadTrackingPageRequestedCallback ([this]
        {
            if(ui::usesCanonicalNavigation(*this))return;
            tabs.setCurrentTabIndex (ui::spatial_tabs::headTracking);
        });
        syncAnalysisFromProcess();

        auto rendererToAdd=std::make_unique<spatial::SpatialRendererComponent>(session->configuration());
        renderer=rendererToAdd.get();
        renderer->attachLiveSources(engineToUse.liveSourcePort());
        renderer->setupStudioControls();
        renderer->onHeadTrackingRequested=[this]{if(!ui::usesCanonicalNavigation(*this))tabs.setCurrentTabIndex(ui::spatial_tabs::headTracking);};
        auto monitor=std::make_unique<LiveInputMonitorComponent>(engineToUse);
        monitor->dockShowsPending=true;
        renderer->setInputMonitor(std::move(monitor));
        renderer->onApplyPreset=[this](const spatial::SpatialConfiguration& prepared)
        {
            session->editRendererControls(prepared);
        };
        renderer->onBypass=[this]{session->useLegacy();};
        renderer->onDraftEdited=[this]{session->editedDraft();};
        const juce::Component::SafePointer<spatial::SpatialRendererComponent> projectRenderer(renderer);
        session->hasPendingEditorChanges=[projectRenderer]{return projectRenderer&&projectRenderer->hasPendingControlEdits();};
        session->flushPendingEditorChanges=[projectRenderer](juce::String& error){return !projectRenderer||projectRenderer->flushPendingControlEdits(error);};
        // Retain mature editor factories privately; there is no second renderer page.
        spatializerPageOwned=std::make_unique<SpatializerPage>(session->configuration(),engineToUse);
        spatializer=spatializerPageOwned.get();
        processPageOwned=std::move(processPageToAdd);
        auto& speaker=processPageOwned->detachContentForExternalHost();
        speaker.setSpatializerHeaderHeight(0);
        const juce::Component::SafePointer<MainComponent> safeSpeaker(&speaker);
        peakHistory=std::make_unique<PeakHistory>(*engine);
        addChildComponent(*peakHistory);
        studioXtc=std::make_unique<StudioXtc>(speaker,*renderer);
        renderer->setOutputTools(studioXtc.get(),[this](int width){return studioXtc->preferredHeight(width);});
        renderer->showXtcExpert=[this]{return studioXtc->expanded();};
        const juce::Component::SafePointer<spatial::SpatialRendererComponent> safeRenderer(renderer);
        speaker.setPreferredContentSizeChangedCallback([safeRenderer]{if(safeRenderer)safeRenderer->resized();});
        renderer->onOutputToolsActivated=[safeSpeaker]{if(safeSpeaker)safeSpeaker->activatePage();};
        renderer->createHeadphoneEditor=[this](const juce::File& measurement){return spatializer->spatializer.createPostEqEditor(measurement);};
        renderer->createSourceEditor=[this]{return spatializer->spatializer.createBrirPreparationEditor();};
        renderer->createTimingEditor=[this]{return spatializer->spatializer.createFilterLatencyEditor();};
        const juce::Component::SafePointer<SpatializerComponent> safePreparationOwner(&spatializer->spatializer);
        auto preparationPresenter=std::make_unique<PreparationPresenter>(spatializer->spatializer.createBrirPreparationPanel(),*renderer);
        preparationBridge=preparationPresenter.get();
        renderer->setPreparationEditor(std::move(preparationPresenter),[safePreparationOwner](int width){return safePreparationOwner?safePreparationOwner->currentBrirPreparationPanelHeight(width):0;},
            [safePreparationOwner](bool prefix){if(safePreparationOwner)safePreparationOwner->selectBrirPreparationSection(prefix);});
        spatializer->spatializer.onBrirPreparationLayoutChanged=[safeRenderer]{if(safeRenderer)safeRenderer->resized();};
        renderer->validateBrirPreparation=[this](const spatial::SpatialConfiguration& c,juce::String& error){return session->validatePreparedBrirSource(c,error);};
        renderer->readBrirSourcePreparationStatus=[this]{return session->getBrirSourcePreparationStatus().detail;};
        renderer->readBrirSourcePreparing=[this]{return session->getBrirSourcePreparationStatus().preparing;};
        renderer->readBrirSourceArmed=[this]
        {
            const auto source=session->getBrirSourcePreparationStatus();
            return source.ready && !source.preparing && !source.failed;
        };
        renderer->onBrirPreparationDraft=[this](const spatial::SpatialConfiguration& c){session->stageRendererDraft(c);};
        renderer->onPrepareBrirSource=[this](bool original)
        {
            if(original||spatializer->spatializer.acceptBrirPreparationDraft())session->prepareBrirSource(original);
        };
        renderer->onPreparationEditorRequested=[this]{if(ui::usesCanonicalNavigation(*this))return;workbenchRoute=ui::WorkbenchPage::source;if(onWorkbenchPageChanged)onWorkbenchPageChanged(ui::WorkbenchPage::source);};
        renderer->usesHardwareInput=[this]{return engine->isUsingPhysicalInput();};
        renderer->readPlaybackSummary=[this]
        {
            const auto accepted=engine->getAcceptedSpatialState();const auto preparation=session->getPreparationStatus();
            const auto p=playbackPresentation();
            return p.title+" | "+p.detail+"\n"+(!accepted.graph&&!preparation.preparing&&!preparation.loading
                ?preparation.detail:engine->getFixedRmsStatus());
        };
        renderer->readPreparationStatus=[this]
        {
            const auto preparation=session->getPreparationStatus();
            if(preparation.preparing||preparation.loading)return preparation.detail;
            if(preparation.retryAvailable)return preparation.detail;
            if(preparation.unappliedSettings)return "Changes not applied: "+preparation.detail;
            if(engine->isSpatialModeTransitionActive())return juce::String("Installing prepared Renderer / warming playback...");
            const auto accepted=engine->getAcceptedSpatialState();
            if(accepted.graph&&accepted.spatialEnabled)
                return engine->getFixedRmsStatus();
            return juce::String();
        };
        speaker.setProjectBypassGainDisplay(session->configuration().spatialBypassGainDb);
        speaker.onProjectBypassGainChanged=[this](double gain)
        {session->configuration().spatialBypassGainDb=gain;session->editedOutputRouting();};
        auto spatialAnalysisToAdd=std::make_unique<SpatialAnalysisPage>(std::move(analysisPageToAdd));
        spatialAnalysis=spatialAnalysisToAdd.get();
        spatializer->spatializer.onMimoAuthoringEdited=[this]{session->editedMimoAuthoring();};
        spatializer->spatializer.onEdited=[this]{session->edited("Renderer controls");};spatializer->spatializer.onBrirSourceEdited=[this]{session->editedBrirSource();};
        spatializer->spatializer.onApply=[this]{session->applySpatializer();};spatializer->spatializer.onBrirSourceApply=[this]{session->prepareBrirSource(false);};
        spatializer->spatializer.onExportInstalledHeadphone=[this]{if(onExportRequested)onExportRequested();};
        renderer->onExportInstalledHeadphone=[this]{if(onExportRequested)onExportRequested();};
        spatializer->spatializer.onAnalyseLatency=[this](const auto& timing,const auto& room){session->analyseFilterLatency(timing,room);};
        spatializer->spatializer.onLegacyRequested=[this]{session->useLegacy();};
        session->onLegacyRequested=[this]{renderer->refreshFromConfiguration();};
        session->onConfigurationChanged=[this]
        {
            spatializer->spatializer.refreshPreparationPanel();
            processPage->getContent().setProjectBypassGainDisplay(session->configuration().spatialBypassGainDb);
            renderer->refreshFromConfiguration(editingLock.isLocked());
            if(onMixMatricesChanged)onMixMatricesChanged();
        };
        renderer->readPreparationRetryAvailable=[this]{return session->getPreparationStatus().retryAvailable;};
        session->onStatus=[this](juce::String status){renderer->setStatus(status);spatializer->spatializer.setStatus(status, true);refreshSpatialAnalysis();};
        session->onAnalysisChanged=[this]
        {
            const auto analysis=session->getPreparationAnalysis();
            spatializer->spatializer.setPreparationAnalysis(analysis);
            renderer->setResponseComparison(analysis,session->getPreparationAnalysisStatus());
            refreshSpatialAnalysis();
        };
        tabs.addTab (juce::String::fromUTF8("공간·XTC"), ui::cardColour(), rendererToAdd.release(), true);
        tabs.addTab (juce::String::fromUTF8("분석"), ui::bodyColour(), spatialAnalysisToAdd.release(), true);
        tabs.addTab (juce::String::fromUTF8("머리 추적"), ui::cardColour(), trackingPageToAdd.release(), true);
        auto measurementPages=std::make_unique<PersistedTabbedComponent>(juce::TabbedButtonBar::TabsAtTop);
        measurementTabs=measurementPages.get();measurementPages->onCurrentTabChanged=[this](int){navigationPending=true;triggerAsyncUpdate();};
        measurementPages->setOutline(0);
        measurementPages->setTabBarDepth(0);
        auto roomMeasurement = std::make_unique<LayoutSweepMeasurementComponent>(
            engineToUse.getMeasurementSession(),[this]{return spatial::listeningLayoutFor(session->configuration());});
        roomMeasurement->poseProvider = [this,&headTrackingService]() -> std::optional<measurement_ui::BrirPose>
        {
            const auto snapshot = headTrackingService.snapshot();
            if (!snapshot.config.enabled || !snapshot.source.latestPose || !snapshot.referenceSample) return {};
            const auto settings = processPage->getContent().getHeadTrackingMonitorState().listenerSettings;
            const auto pose = head_tracking::sceneListenerPose(snapshot,settings);
            if (!pose) return {};
            auto reading = measurement_ui::BrirPose::fromListener(*pose);
            reading.source = head_tracking::headTrackingSourceIdentity(snapshot);
            reading.reference = snapshot.referenceGeneration;
            reading.sequence = snapshot.source.latestPose->sequence;
            reading.landmarkScore = snapshot.source.rawLandmarkScore;
            if (snapshot.config.inputSource==head_tracking::HeadTrackingInputSource::managedWebcam)
            {
                // sceneListenerPose validated the negative-depth OSF branch,
                // metric scale and nose offset. Retain absolute camera space
                // for a measured T_room_cam, separately from recentered tracking.
                const auto& sample=*snapshot.source.latestPose;
                const auto& t=sample.cameraPose->translation;
                const auto scale=(settings.earSpacingCm+settings.faceWidthOffsetCm)/head_tracking::openSeeFaceContourModelSpan;
                const auto rotation=head_tracking::cameraHeadRotationFromNeutral(sample.pose,settings.yawDirectionSign);
                const auto nose=rotation.apply({settings.noseToHeadCentreCm,0,0});
                reading.cameraHead=spatial::measurement::Transform{
                    {scale*t[2]-nose[0],-scale*t[1]-nose[1],scale*t[0]-nose[2]},rotation};
            }
            return reading;
        };
        measurementPages->addTab(juce::String::fromUTF8("스피커·방 BRIR"),ui::cardColour(),roomMeasurement.release(),true);
        measurementPages->addTab(juce::String::fromUTF8("프로세서 입력·머리 추적"),ui::cardColour(),binauralPageToAdd.release(),true);
        auto headphoneMeasurement=std::make_unique<LayoutSweepMeasurementComponent>(engineToUse.getMeasurementSession(),
            std::function<spatial::SpatialLayout()>{},true);
        headphoneMeasurement->onHeadphoneCorrection=[this](const juce::File& file)
        {
            if(ui::usesCanonicalNavigation(*this))return false;
            if(editingLock.isLocked() || engine->getMeasurementSession().isMeasurementWorkflowBusy())return false;
            const juce::Component::SafePointer<SpatialProcessingTabbedContent> safe(this);
            const bool opened=renderer->openHeadphoneCorrection(file);
            if(opened && safe && !safe->editingLock.isLocked()){safe->workbenchRoute=safe->session->configuration().destination==spatial::RenderDestination::headphones?ui::WorkbenchPage::headphone:ui::WorkbenchPage::renderer;safe->tabs.setCurrentTabIndex(ui::spatial_tabs::process);safe->navigationPending=true;safe->triggerAsyncUpdate();}
            return opened;
        };
        measurementPages->addTab(juce::String::fromUTF8("헤드폰"),ui::cardColour(),headphoneMeasurement.release(),true);
        tabs.addTab (juce::String::fromUTF8("측정"), ui::cardColour(), measurementPages.release(), true);
        tabs.setOutline (0);
        tabs.setTabBarDepth (0);
        tabs.onCurrentTabChanged = [this] (int index)
        {
            navigationPending=true;
            appStateStore.deferSelectedSpatialTabState (ui::spatial_tabs::storedIndex (index));
            triggerAsyncUpdate(); // Coalesce header layout outside the tab callback.

            if (index == ui::spatial_tabs::process && processPage->getContent().isShowing())
                processPage->getContent().activatePage();
            else if (index == ui::spatial_tabs::analysis)
            {
                refreshSpatialAnalysis();
                if(!showingHeadphoneAnalysis()){syncAnalysisFromProcess();analysisPage->getContent().refreshIfPending();}
            }
            else if (index == ui::spatial_tabs::measurements && binauralPage != nullptr && binauralPage->isShowing())
            {
                binauralPage->getContent().activatePage();
            }
            else if (index == ui::spatial_tabs::headTracking && trackingPage != nullptr)
                trackingPage->getContent().activatePage();
        };

        addAndMakeVisible (tabs);
        addAndMakeVisible(*session);
        renderer->requestResponseComparison=[this]{session->requestPreparationAnalysis();};
        renderer->requestFieldImpulsePreview=[this](bool endpoint){session->requestFieldImpulsePreview(endpoint);};
        renderer->readFieldImpulsePreview=[this](bool endpoint){return session->getFieldImpulsePreview(endpoint);};
        renderer->readFieldImpulsePreviewStatus=[this](bool endpoint){return session->getFieldImpulsePreviewStatus(endpoint);};
        const auto state = appStateStore.loadMainViewState();
        tabs.setCurrentTabIndex (juce::jlimit (0, tabs.getNumTabs() - 1, ui::spatial_tabs::visualIndex (state.selectedXtcSubTabIndex)));
    }

    ~SpatialProcessingTabbedContent() override
    {cancelPendingUpdate();renderer->showXtcExpert={};renderer->setOutputTools(nullptr,{});session->onAnalysisChanged=nullptr;session->onConfigurationChanged=nullptr;session->onStatus=nullptr;session->onLegacyRequested=nullptr;}
    StudioXtc& xtcOverview(){return *studioXtc;}

    std::function<void()> onMixMatricesChanged, onRoomCorrectionRequested, onExportRequested, onOpenBrirSource, onOpenXtc;
    std::function<void(ui::WorkbenchPage)> onWorkbenchPageChanged;
    SpatialSession& spatialSession(){return *session;}
    PlaybackPresentation playbackPresentation()
    {
        const auto accepted=engine->getAcceptedSpatialState();
        const auto preparation=session->getPreparationStatus();
        auto presentation=makePlaybackPresentation(session->configuration(),accepted.graph?&accepted.graph->design().configuration:nullptr,
            accepted.spatialEnabled,engine->getSpatialFault(),engine->getRealtimeAudioDiagnostics().spatialTransitionActive,
            preparation.preparing||preparation.loading,preparation.detail,processPage->getContent().getSessionStatus(),preparation.unappliedSettings,preparation.retryAvailable);
        presentation.editRevision=session->editRevision();return presentation;
    }
    spatial::SpatialRendererComponent& rendererControls(){return *renderer;}
    void setSourceMimoHost(std::function<ui::InlineFeatureHost*()> resolver,std::function<bool()> environment)
    {if(preparationBridge)preparationBridge->shellHost=std::move(resolver);spatializer->spatializer.readSourceMimoEnvironment=std::move(environment);}
    void openPlaybackSetting (RoutingComponent::PlaybackSetting setting)
    {
        tabs.setCurrentTabIndex (0);
        if (setting == RoutingComponent::PlaybackSetting::headphone) renderer->openHeadphoneCorrection();
        else if (setting == RoutingComponent::PlaybackSetting::sourceTone) renderer->openSourceTone();
        else if (setting == RoutingComponent::PlaybackSetting::filterTiming) renderer->openFilterTiming();
        else if (setting == RoutingComponent::PlaybackSetting::hardwareInputMapping) renderer->openHardwareInputMapping();
    }
    void setProjectEditingLocked (bool locked)
    {
        if(locked)spatializer->spatializer.closeMimoDesigner();
        rendererRoutingSync.setProjectLoading(locked);
        editingLock.setLocked (tabs, locked);
        spatializerPageOwned->setEnabled(!locked);
        session->setEnabled (!locked);
    }
    void setStageBypassed(int stage,bool bypassed)
    {
        juce::ignoreUnused(stage,bypassed); // Playback mode belongs to Renderer.
    }
    ui::RendererRoutingSync rendererRoutingSync;
    void synchroniseInputCount(bool initialBinding=false)
    {
        const auto routing=engine->getRoutingState();
        const auto accepted=engine->getAcceptedSpatialState();
        if(rendererRoutingSync.synchronise(session->configuration(),routing,engine->getActiveInputChannelCount(),
            accepted.graph&&accepted.graph->matchesOutputs(routing.outputChannels)))
        {
            // Startup already prepares the graph from this configuration.
            // Its first endpoint snapshot is part of the document baseline.
            if(!initialBinding)session->edited("Input/output synchronization");
            else if(session->onConfigurationChanged)session->onConfigurationChanged();
        }
    }
    std::array<BusMatrixStageSnapshot, 3> getMixMatrices() const
    {
        return makeBusMatrixSnapshots (session->configuration(), engine->getRoutingState(),engine->getActiveInputChannelCount(),true);
    }
    void editMixMatrix (BusMatrixEdit edit)
    {
        const auto snapshots = getMixMatrices();
        if (! juce::isPositiveAndBelow (edit.stage, (int) snapshots.size())) return;
        const auto& stage = snapshots[(size_t) edit.stage];
        const auto& view = edit.side == BusMatrixSide::beforeVst ? stage.beforeVst
                         : edit.side == BusMatrixSide::afterVst ? stage.afterVst : stage.direct;
        const auto* selectedCell = view.cellAt (edit.source, edit.destination);
        if (stage.bypassed || selectedCell == nullptr || ! selectedCell->editable
            || (edit.kind == BusMatrixEditKind::setGain && ! selectedCell->connected)
            || ((edit.kind == BusMatrixEditKind::setGain || edit.kind == BusMatrixEditKind::setConnection)
                && (! std::isfinite (edit.gain) || std::abs (edit.gain) > 4.0f)))
        {
            if (onMixMatricesChanged) onMixMatricesChanged();
            return;
        }
        if(edit.stage==2)
        {
            if(!juce::isPositiveAndBelow(edit.source,(int)view.sourceIds.size())||!juce::isPositiveAndBelow(edit.destination,(int)view.destinationIds.size()))return;
            edit.source=view.sourceIds[(size_t)edit.source];edit.destination=view.destinationIds[(size_t)edit.destination];
        }
        bool accepted = false;
        if (edit.stage == 0)
        {
            auto& config=session->configuration();
            if(config.rendererMode!=spatial::RendererMode::spatial)return;
            const auto layout=spatial::makeLayout(config.virtualLayout);
            if(edit.source<0||edit.source>=config.inputCount||edit.destination<0||edit.destination>=(int)layout.channels.size())return;
            const auto id=layout.channels[(size_t)edit.destination].id;
            auto found=std::find_if(config.matrix.begin(),config.matrix.end(),[&](const auto& cell){return cell.input==edit.source&&cell.destinationId==id;});
            if(edit.kind==BusMatrixEditKind::setConnection)
            {
                if(edit.connected&&found==config.matrix.end())config.matrix.push_back({edit.source,id,edit.gain});
                else if(!edit.connected&&found!=config.matrix.end())config.matrix.erase(found);
                accepted=true;
            }
            else if(edit.kind==BusMatrixEditKind::setGain&&found!=config.matrix.end()){found->gain=edit.gain;accepted=true;}
            if(accepted)session->edited();
        }
        else if (edit.stage == 2)
        {
            auto& configuration = session->configuration();
            spatial::initialiseOutputRouting (configuration, engine->getRoutingState());
            spatial::updateRoleManagedOutputs(configuration,engine->getRoutingState());
            const bool hardware = edit.stage == 2;
            if (edit.source < 0 || edit.source >= spatial::outputRoutingWidth
                || edit.destination < 0 || edit.destination >= (hardware
                    ? std::min (32, (int) engine->getRoutingState().outputChannels.size())
                    : spatial::outputRoutingWidth))
            {
                if (onMixMatricesChanged) onMixMatricesChanged();
                return;
            }
            auto& routes = configuration.roleManagedOutputs ? configuration.customOutputRoutes : configuration.virtualToHardware;
            const auto found = std::find_if (routes.begin(), routes.end(), [&] (const auto& route)
            { return route.input == edit.source && route.output == edit.destination; });
            if (edit.kind == BusMatrixEditKind::setConnection)
            {
                if (edit.connected && found == routes.end())
                    routes.push_back ({ edit.source, edit.destination, edit.gain });
                else if (! edit.connected && found != routes.end())
                    routes.erase (found);
                accepted = true;
            }
            else if (edit.kind == BusMatrixEditKind::setGain)
            {
                if (std::isfinite (edit.gain) && std::abs (edit.gain) <= 4.0f)
                {
                    if (found == routes.end()) routes.push_back ({ edit.source, edit.destination, edit.gain });
                    else found->gain = edit.gain;
                    accepted = true;
                }
            }
            else if (edit.kind == BusMatrixEditKind::clearFir && found != routes.end())
            {
                found->impulseFile.clear(); found->impulseChannel = 0; accepted = true;
            }
            else if (edit.kind == BusMatrixEditKind::chooseFir && found != routes.end() && ! busFirChooser)
            {
                busFirChooser = std::make_unique<juce::FileChooser> ("Choose FIR for this matrix connection", juce::File(), "*.wav");
                const juce::Component::SafePointer<SpatialProcessingTabbedContent> safe (this);
                busFirChooser->launchAsync (juce::FileBrowserComponent::openMode
                    | juce::FileBrowserComponent::canSelectFiles,
                    [safe, stage = edit.stage, source = edit.source, destination = edit.destination] (const juce::FileChooser& chooser)
                    {
                        if (safe == nullptr) return;
                        const auto file = chooser.getResult();
                        if (file != juce::File())
                        {
                            auto& config = safe->session->configuration();
                            auto& matrix = config.roleManagedOutputs ? config.customOutputRoutes : config.virtualToHardware;
                            const auto cell = std::find_if (matrix.begin(), matrix.end(), [&] (const auto& route)
                                { return route.input == source && route.output == destination; });
                            if (cell != matrix.end() && juce::isPositiveAndBelow(destination,(int)safe->engine->getRoutingState().outputChannels.size())
                                && safe->engine->getRoutingState().outputChannels[(size_t)destination].role==OutputRole::custom)
                            {
                                cell->impulseFile = file.getFullPathName(); cell->impulseChannel = 0;
                                safe->session->editedOutputRouting();
                            }
                        }
                        juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->busFirChooser.reset(); });
                        if (safe != nullptr && safe->onMixMatricesChanged) safe->onMixMatricesChanged();
                    });
                return;
            }
            if (accepted) {spatial::updateRoleManagedOutputs(configuration,engine->getRoutingState());session->editedOutputRouting();}
        }
        // Republish after success and rejection so the optimistic UI always
        // reflects the actual graph draft. The session installs asynchronously.
        (void) accepted;
        if (onMixMatricesChanged) onMixMatricesChanged();
    }
    void resized() override
    {
        auto area=getLocalBounds();
        // Project status lives in A / Result details. Legacy preset actions remain
        // reachable on other legacy pages without duplicating the Spatializer header.
        const bool peaks=workbenchRoute==ui::WorkbenchPage::peaks;
        peakHistory->setVisible(peaks);peakHistory->setBounds(area);
        tabs.setVisible(!peaks);
        const bool showSession=!peaks&&!ui::usesCanonicalNavigation(*this)&&!appStateStore.isProjectSession()
            &&tabs.getCurrentTabIndex()!=ui::spatial_tabs::process;
        session->setVisible(showSession);
        session->setBounds(showSession?area.removeFromTop(72):juce::Rectangle<int>{});
        tabs.setBounds(area);
    }

    LayoutSweepMeasurementComponent& sweepMeasurement(bool headphones)
    {return *static_cast<LayoutSweepMeasurementComponent*>(measurementTabs->getTabContentComponent(headphones?2:0));}
    auto& trackingMonitor(){return trackingPage->getContent();}
    juce::Viewport* trackingViewport(){return trackingPage->getContent().findParentComponentOfClass<juce::Viewport>();}
    MeasurementComponent& stereoMeasurement() {return binauralPage->getContent();}
    bool requiresBrirPreparation() const {return SpatialSession::requiresPreparedBrirSource(session->configuration());}
    bool selectLayoutMicrophones(bool binaural)
    {
        auto* page=dynamic_cast<LayoutSweepMeasurementComponent*>(measurementTabs->getTabContentComponent(0));
        return page&&page->setMicrophoneFamily(binaural);
    }
    void showWorkbenchPage(ui::WorkbenchPage page, bool openEditor)
    {
        workbenchRoute=page;
        using Surface=spatial::SpatialRendererComponent::WorkspaceSurface;
        renderer->setWorkspaceSurface(page==ui::WorkbenchPage::source||page==ui::WorkbenchPage::timing
            ?Surface::headphoneBrirPreparation:page==ui::WorkbenchPage::xtc
            ?(session->configuration().destination==spatial::RenderDestination::headphones?Surface::headphoneVirtualXtc:Surface::speakerPhysicalXtc)
            :Surface::speakerVirtualization);
        const bool layoutCapture=page==ui::WorkbenchPage::layoutMeasurement||page==ui::WorkbenchPage::omniLayoutMeasurement;
        const bool measuring=layoutCapture||page==ui::WorkbenchPage::binauralMeasurement||page==ui::WorkbenchPage::headphoneMeasurement;
        tabs.setCurrentTabIndex(measuring?3:page==ui::WorkbenchPage::analysis?1:page==ui::WorkbenchPage::tracking?2:0);
        if(page==ui::WorkbenchPage::analysis)
        {
            refreshSpatialAnalysis();
            if(!showingHeadphoneAnalysis()){syncAnalysisFromProcess();analysisPage->getContent().refreshIfPending();}
        }
        resized();
        if(measuring)
            if(auto* measurement=dynamic_cast<juce::TabbedComponent*>(tabs.getTabContentComponent(3)))
                measurement->setCurrentTabIndex(layoutCapture?0:page==ui::WorkbenchPage::binauralMeasurement?1:2);
        // The nested speaker tab can already be selected while its parent
        // was hidden. Explicit entry must not depend on visibilityChanged.
        if(layoutCapture)sweepMeasurement(false).activatePage();
        if(openEditor)
        {
            if(page==ui::WorkbenchPage::source)renderer->openSourceTone();
            else if(page==ui::WorkbenchPage::timing)renderer->openFilterTiming();
            else if(page==ui::WorkbenchPage::headphone)renderer->openHeadphoneCorrection();
        }
    }

    void setDeveloperModeEnabled (bool shouldEnable)
    {
        if (processPage != nullptr)
            processPage->getContent().setDeveloperModeEnabled (shouldEnable);
        if (analysisPage != nullptr)
            analysisPage->getContent().setDeveloperModeEnabled (shouldEnable);
    }

    MainComponent& processComponent() { return processPage->getContent(); }
    void openSourceMimoDesigner()
    {if(!editingLock.isLocked()&&session&&session->configuration().destination==spatial::RenderDestination::headphones)spatializer->spatializer.openSourceMimoDesigner();}

    juce::String handleTerminalCommand (const juce::String& command)
    {
        return processPage != nullptr ? processPage->getContent().handleTerminalCommand (command)
                                      : juce::String {};
    }

    bool handleShortcutKeyPress (const juce::KeyPress& key)
    {
        return !editingLock.isLocked() && tabs.getCurrentTabIndex() == ui::spatial_tabs::measurements
            && binauralPage != nullptr && binauralPage->isShowing()
            && binauralPage->getContent().handleShortcutKeyPress (key);
    }

    void activateCurrentPage()
    {
        if (tabs.getCurrentTabIndex() == ui::spatial_tabs::process && processPage != nullptr && processPage->getContent().isShowing())
            processPage->getContent().activatePage();
        else if (tabs.getCurrentTabIndex() == ui::spatial_tabs::analysis && analysisPage != nullptr)
        {
            refreshSpatialAnalysis();
            if(!showingHeadphoneAnalysis()){syncAnalysisFromProcess();analysisPage->getContent().refreshIfPending();}
        }
        else if (tabs.getCurrentTabIndex() == ui::spatial_tabs::measurements && binauralPage != nullptr && binauralPage->isShowing())
            binauralPage->getContent().activatePage();
        else if (tabs.getCurrentTabIndex() == ui::spatial_tabs::headTracking && trackingPage != nullptr)
            trackingPage->getContent().activatePage();
    }

private:
    void handleAsyncUpdate() override
    {
        resized();
        if(navigationPending){navigationPending=false;if(onWorkbenchPageChanged)onWorkbenchPageChanged(currentWorkbenchPage());}
    }
    ui::WorkbenchPage currentWorkbenchPage() const
    {
        if(workbenchRoute==ui::WorkbenchPage::peaks)return workbenchRoute;
        const int index=tabs.getCurrentTabIndex();
        if(index==ui::spatial_tabs::analysis)return ui::WorkbenchPage::analysis;
        if(index==ui::spatial_tabs::headTracking)return ui::WorkbenchPage::tracking;
        if(index==ui::spatial_tabs::measurements){const int child=measurementTabs?measurementTabs->getCurrentTabIndex():0;return child==0?(workbenchRoute==ui::WorkbenchPage::omniLayoutMeasurement?workbenchRoute:ui::WorkbenchPage::layoutMeasurement):child==1?ui::WorkbenchPage::binauralMeasurement:ui::WorkbenchPage::headphoneMeasurement;}
        return workbenchRoute==ui::WorkbenchPage::source||workbenchRoute==ui::WorkbenchPage::timing||workbenchRoute==ui::WorkbenchPage::headphone||workbenchRoute==ui::WorkbenchPage::xtc||workbenchRoute==ui::WorkbenchPage::sourceMimo?workbenchRoute:ui::WorkbenchPage::renderer;
    }
    ui::WorkbenchPage workbenchRoute=ui::WorkbenchPage::renderer;
    bool showingHeadphoneAnalysis() const
    {
        return session&&session->configuration().destination==spatial::RenderDestination::headphones;
    }
    void refreshSpatialAnalysis()
    {
        if(!spatialAnalysis||!engine)return;
        const auto accepted=engine->getAcceptedSpatialState();
        const auto* installed=accepted.graph?&accepted.graph->design():nullptr;
        auto report=installed?installed->report:juce::String{};
        if(installed&&installed->trackedStereo)report+="\n"+installed->trackedStereo->report;
        spatialAnalysis->showXtcReport(xtcReportPresentation(session->configuration(),installed?&installed->configuration:nullptr,
            accepted.spatialEnabled,report,session->getPreparationStatus().unappliedSettings));
    }
    void syncAnalysisFromProcess()
    {
        if (processPage == nullptr || analysisPage == nullptr)
            return;

        auto& process = processPage->getContent();
        auto& analysis = analysisPage->getContent();
        analysis.setAnalysisData (process.getEffectiveMeasurementForAnalysis(),
                                  process.getActiveDesign(),
                                  process.getActiveStaticFilters());
    }

    AppStateStore& appStateStore;
    std::unique_ptr<SpatialSession> session;
    AudioEngine* engine=nullptr;
    WindowsInputController windowsInput;
    bool waitingForStereoInput=false;
    PersistedTabbedComponent tabs;
    PersistedTabbedComponent* measurementTabs=nullptr;bool navigationPending=false;
    ui::TabPageEditLock editingLock;
    spatial::SpatialRendererComponent* renderer=nullptr;PreparationPresenter* preparationBridge=nullptr;
    std::unique_ptr<juce::FileChooser> busFirChooser;
    SpatializerPage* spatializer=nullptr;
    std::unique_ptr<SpatializerPage> spatializerPageOwned;
    SpatialAnalysisPage* spatialAnalysis=nullptr;
    ScrollablePage<MainComponent>* processPage = nullptr;
    std::unique_ptr<ScrollablePage<MainComponent>> processPageOwned;
    std::unique_ptr<PeakHistory> peakHistory;
    std::unique_ptr<StudioXtc> studioXtc;
    ScrollablePage<AnalysisComponent>* analysisPage = nullptr;
    ScrollablePage<MeasurementComponent>* binauralPage = nullptr;
    ScrollablePage<HeadTrackingMonitorComponent>* trackingPage = nullptr;
};

class RoomCorrectionTabbedContent final : public juce::Component, private juce::AsyncUpdater, private juce::ChangeListener
{
public:
    RoomCorrectionTabbedContent (AppStateStore& stateStore,
                                 AudioEngine& audioEngine,
                                 RoutingComponent& routing,
                                 MainComponent& processToUse,
                                 std::shared_ptr<measurements::RoomCorrectionWorkspace> workspaceToUse,
                                 std::function<juce::String (const juce::String&)> terminalHandler)
        : workspace (std::move (workspaceToUse)), processStateStore(stateStore), engine(audioEngine), routingRef(routing), process(processToUse),
          tabs (juce::TabbedButtonBar::TabsAtTop)
    {
        auto measurementPageToAdd = std::make_unique<ScrollablePage<MeasurementComponent>> (
            1,
            stateStore,
            audioEngine.getMeasurementSession(),
            MeasurementComponent::PageMode::omnidirectionalOnly,
            [&stateStore, &audioEngine, terminalHandler]() -> std::unique_ptr<MeasurementDevicePanel>
            {
                auto panel = std::make_unique<AudioDevicePanelComponent> (stateStore,
                                                                          audioEngine,
                                                                          AudioDevicePanelComponent::LayoutMode::measurementSidebar);
                panel->setTerminalCommandHandler (terminalHandler);
                return panel;
            },
            workspace);
        if (auto* omni = measurementPageToAdd->getContent().getOmnidirectionalMeasurementComponent())
        {
            omni->setOutputRoutingProvider ([&audioEngine] { return audioEngine.getRoutingState(); });
            omni->setCorrectionDesignHandoff ([this] (const measurement_ui::MeasurementHandoffIdentity& identity)
            {
                if (measurement_ui::rcHandoffRequestCurrent (*workspace, identity, true,
                    editingLock.isLocked() || engine.getMeasurementSession().isMeasurementWorkflowBusy()))
                    showCorrection();
            }, [this] { return editingLock.isLocked(); });
        }
        stageSession = std::make_shared<RoomCorrectionStageSession>(stateStore, workspace, routing, audioEngine);
        auto layout = std::make_unique<ScrollablePage<SpeakerLayoutComponent>>(1, routing, audioEngine);
        layout->getContent().onAudioDevicesRequested=[this]{if(onAudioDevicesRequested)onAudioDevicesRequested();};
        layoutPage = layout.get();
        auto crossover = std::make_unique<ScrollablePage<StagedRoomCorrectionComponent>>(1, stageSession, RoomCorrectionStage::crossover);
        auto subs = std::make_unique<ScrollablePage<StagedRoomCorrectionComponent>>(1, stageSession, RoomCorrectionStage::subIntegration);
        auto correction = std::make_unique<ScrollablePage<StagedRoomCorrectionComponent>>(1, stageSession, RoomCorrectionStage::correction);
        measurementPage = measurementPageToAdd.get();
        crossoverPage = crossover.get(); subPage = subs.get(); correctionPage = correction.get();
        for (auto* page : {crossoverPage, subPage, correctionPage})
            page->getContent().onNavigate = [this](RoomCorrectionStage stage) {
                if(ui::usesCanonicalNavigation(*this))return;
                tabs.setCurrentTabIndex(stage == RoomCorrectionStage::subIntegration ? 2 : stage == RoomCorrectionStage::crossover ? 3 : 4);
            };
        tabs.addTab(juce::String::fromUTF8("출력 채널 지정"), ui::cardColour(), layout.release(), true);
        auto measurements=std::make_unique<RoomMeasurementTabs>(std::move(measurementPageToAdd),[this]{if(measurementPage)measurementPage->getContent().activatePage();});
        measurementTabs=measurements.get();
        measurementTabs->onPageChanged=[this](bool)
        {
            // A deferred measurement notification has no authority after its
            // parent has moved to another task.
            if(tabs.getCurrentTabIndex()==1&&!settingWorkbenchRoute&&workbenchRoute!=currentWorkbenchPage())
            {workbenchRoute=currentWorkbenchPage();navigationPending=true;}
            triggerAsyncUpdate();
        };
        measurementTabs->readNavigation=[this]
        {
            MeasurementNavigationSnapshot s;s.projectGeneration=measurementProjectGeneration;
            s.projectLocked=editingLock.isLocked();s.headphones=playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones;
            const auto owner=activeMeasurementOwner();
            s.owner=owner==PlaybackMeasurementOwner::room?MeasurementNavigationOwner::room:
                owner==PlaybackMeasurementOwner::headphoneWorn?MeasurementNavigationOwner::headphoneWorn:
                owner==PlaybackMeasurementOwner::none?MeasurementNavigationOwner::none:MeasurementNavigationOwner::other;
            return s;
        };
        measurementTabs->onNavigate=[this](MeasurementNavigationTarget target,int originTab)
        {
            if(editingLock.isLocked()||ui::usesCanonicalNavigation(*this))return;
            if(target==MeasurementNavigationTarget::correction)showCorrection();
            else if(target==MeasurementNavigationTarget::previousCorrectionPage)
            {
                if(originTab>=0&&originTab<tabs.getNumTabs()&&originTab!=1)
                    tabs.setCurrentTabIndex(originTab);
                else showCorrection();
            }
            else if(onMeasurementNavigation)onMeasurementNavigation(target);
        };
        tabs.addTab(juce::String::fromUTF8("측정"), ui::cardColour(), measurements.release(), true);
        tabs.addTab(juce::String::fromUTF8("SUB 통합"), ui::cardColour(), subs.release(), true);
        tabs.addTab(juce::String::fromUTF8("크로스오버"), ui::cardColour(), crossover.release(), true);
        tabs.addTab(juce::String::fromUTF8("보정 설계"), ui::cardColour(), correction.release(), true);
        auto outputs = std::make_unique<ScrollablePage<RoomOutputSettingsComponent>> (720, routing, audioEngine);
        outputPage = outputs.get();
        tabs.addTab (juce::String::fromUTF8("출력 경로"), ui::cardColour(), outputs.release(), true);
        tabs.setOutline(0); tabs.setTabBarDepth(0);
        tabs.onCurrentTabChanged = [this](int)
        {
            if(!settingWorkbenchRoute){workbenchRoute=currentWorkbenchPage();navigationPending=true;}
            triggerAsyncUpdate();
        };
        addAndMakeVisible (tabs);
        lastPlantRevision = engine.getOutputPlantRevision();
        engine.addChangeListener(this);
        routing.onRoomCorrectionApplied = [this](const juce::String& id) { workspace->completeApply(id); };
    }

    ~RoomCorrectionTabbedContent() override
    {
        cancelPendingUpdate();
        if(playbackOutputs)playbackOutputs->removeChangeListener(this);
        engine.removeChangeListener(this);
        routingRef.onRoomCorrectionApplied = {};
    }

    void resized() override
    {
        auto area=getLocalBounds();
        const bool aliases=!ui::usesCanonicalNavigation(*this);mimoDesign.setVisible(aliases);openMeasurements.setVisible(aliases);
        const auto section = tabs.getCurrentTabIndex();
        const bool showTransfer = playbackOutputs && (aliases || section == 4 || section == 6);
        for (juce::Component* item : std::initializer_list<juce::Component*> { &importOutput, &exportOutput, &outputContext })
            item->setVisible (showTransfer);
        measureRoom.setVisible(showTransfer&&!aliases&&section==4&&!hasRoomResponses());
        if(showTransfer)
        {
            auto bar=area.removeFromTop(46).reduced(aliases?12:0,3);
            if(aliases){mimoDesign.setBounds(bar.removeFromRight(180));bar.removeFromRight(8);}
            else if(section==4) bar.removeFromRight(4 + getLookAndFeel().getDefaultScrollbarWidth());
            if(measureRoom.isVisible()){measureRoom.setBounds(bar.removeFromRight(168));bar.removeFromRight(8);}
            importOutput.setBounds(bar.removeFromRight(150));bar.removeFromRight(8);
            exportOutput.setBounds(bar.removeFromRight(150));bar.removeFromRight(8);
            if(aliases){openMeasurements.setBounds(bar.removeFromRight(170));bar.removeFromRight(8);}
            outputContext.setBounds(bar);
        }
        tabs.setBounds(area);
    }
    void parentHierarchyChanged() override { resized(); }
    void attachPlaybackOutputs(PlaybackOutputController& controller)
    {
        playbackOutputs=&controller;controller.addChangeListener(this);
        auto& support=correctionPage->getContent().support;
        support.readDraft=[this]{return playbackOutputs->state().active().mimoRecipe;};
        support.writeDraft=[this](const juce::var& draft){playbackOutputs->saveSupportDraft(draft);};
        mimoDesign.setButtonText(juce::String::fromUTF8("물리 출력 MIMO 설계..."));mimoDesign.setComponentID("rc.mimoDesign");mimoDesign.onClick=[this]{if(!ui::usesCanonicalNavigation(*this))playbackOutputs->showMimoDesigner();};ui::stylePrimaryButton(mimoDesign);addAndMakeVisible(mimoDesign);
        exportOutput.setButtonText(juce::String::fromUTF8("보정 파일 저장…"));importOutput.setButtonText(juce::String::fromUTF8("보정 파일 불러오기…"));
        exportOutput.onClick=[this]{playbackOutputs->chooseCorrectionFile(false);};importOutput.onClick=[this]{playbackOutputs->chooseCorrectionFile(true);};
        measureRoom.setButtonText(juce::String::fromUTF8("음향 측정으로 이동"));
        measureRoom.setComponentID("rc.measure");
        ui::styleSecondaryButton(measureRoom);addChildComponent(measureRoom);
        ui::styleSecondaryButton(exportOutput);ui::styleSecondaryButton(importOutput);
        addAndMakeVisible(exportOutput);addAndMakeVisible(importOutput);addAndMakeVisible(outputContext);refreshOutputContext();resized();
        openMeasurements.setButtonText(juce::String::fromUTF8("측정 목적 선택..."));openMeasurements.setComponentID("rc.openMeasurements");
        openMeasurements.setTooltip("Open the existing Room / speakers or Headphone-worn SUB page. Choose its purpose explicitly; navigation never starts a measurement.");
        ui::styleSecondaryButton(openMeasurements);addAndMakeVisible(openMeasurements);
        openMeasurements.onClick=[this]
        {
            if(ui::usesCanonicalNavigation(*this)||editingLock.isLocked()||!measurementTabs)return;
            if(tabs.getCurrentTabIndex()!=1)
            {
                measurementTabs->beginNavigation(MeasurementNavigationOrigin::correction,measurementProjectGeneration,
                    playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones,tabs.getCurrentTabIndex());
            }
            tabs.setCurrentTabIndex(1);measurementTabs->activatePage();
        };
        auto worn=std::make_unique<ScrollablePage<HeadphoneWornMeasurementComponent>>(1,controller,engine,workspace);
        headphoneMeasurement=&worn->getContent();
        measurementTabs->addHeadphoneWornPage(std::move(worn));
        measurementTabs->setCanonicalNavigation(true);
        FilterDesignComponent::Callbacks callbacks;callbacks.currentOutputTopology=[this]{return routingRef.getCurrentRoomCorrectionTargetSnapshot();};
        auto individual=std::make_unique<ScrollablePage<FilterDesignComponent>>(940,processStateStore,workspace,std::move(callbacks),routingRef,engine);
        individualCorrection=individual.get();tabs.addTab(juce::String::fromUTF8("측정 응답별 보정 설계"),ui::cardColour(),individual.release(),true);
        for (bool tactile : {false, true})
        {
            auto response = std::make_unique<ScrollablePage<DeviceResponsePage>>(540, routingRef, engine, processStateStore, tactile);
            tabs.addTab(juce::String::fromUTF8(tactile ? "TR 응답 보정" : "스피커 무반향 응답 보정"), ui::cardColour(), response.release(), true);
        }
        refreshOutputContext();
    }
    void routingInstalled() { lastPlantRevision=engine.getOutputPlantRevision(); }
    RoomOutputSettingsComponent& outputSettings() { return outputPage->getContent(); }
    void showWorkbenchPage(ui::WorkbenchPage page, bool openEditor)
    {
        const juce::ScopedValueSetter<bool> routeGuard(settingWorkbenchRoute,true);
        if(ui::usesCanonicalNavigation(*this)&&page==ui::WorkbenchPage::correction
            &&playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones)page=ui::WorkbenchPage::outputFilters;
        cancelWorkbenchNotification();workbenchRoute=page;
        const bool measuring=page==ui::WorkbenchPage::roomMeasurement||page==ui::WorkbenchPage::wornMeasurement;
        if(measuring&&measurementTabs)
        {
            if(tabs.getCurrentTabIndex()!=1)
                measurementTabs->beginNavigation(MeasurementNavigationOrigin::correction,measurementProjectGeneration,
                    playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones,tabs.getCurrentTabIndex());
            tabs.setCurrentTabIndex(1);
            if(page==ui::WorkbenchPage::wornMeasurement)measurementTabs->showHeadphoneWorn();else measurementTabs->showRoom();
        }
        else if(page==ui::WorkbenchPage::speakerResponse)tabs.setCurrentTabIndex(7);
        else if(page==ui::WorkbenchPage::trResponse)tabs.setCurrentTabIndex(8);
        else if(page==ui::WorkbenchPage::customMix)tabs.setCurrentTabIndex(5);
        else if(page==ui::WorkbenchPage::correction)showCorrection();
        else tabs.setCurrentTabIndex(page==ui::WorkbenchPage::assignments?0:page==ui::WorkbenchPage::subs?2:page==ui::WorkbenchPage::crossover?3:page==ui::WorkbenchPage::outputFilters?6:4);
        if(page==ui::WorkbenchPage::outputMatrix&&openEditor&&playbackOutputs&&!playbackOutputs->editsLocked())playbackOutputs->showMimoDesigner();
    }
    void cancelWorkbenchNotification(){navigationPending=false;}
    void showCorrection() { tabs.setCurrentTabIndex (playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones?6:4); resized(); }
    void bindSupportReview(std::function<void()> action){correctionPage->getContent().support.review=std::move(action);}
    void cancelOutputWork(){stageSession->cancel();}
    void showOutputAssignments() { tabs.setCurrentTabIndex(0); }
    void setDeviceAction (const std::function<void()>& action)
    {
        for (auto* page : {crossoverPage, subPage, correctionPage})
            page->getContent().setDeviceAction (action);
    }
    SpeakerLayoutComponent& detachOutputAssignments()
    {return layoutPage->detachContentForExternalHost();}
    PlaybackMeasurementOwner activeMeasurementOwner() const
    {
        auto* room=measurementPage?&measurementPage->getContent():nullptr;
        return playbackMeasurementOwner(engine.getMeasurementSession(),room,
            room?room->getOmnidirectionalMeasurementComponent():nullptr,headphoneMeasurement.getComponent());
    }
    bool showActiveMeasurement(PlaybackMeasurementOwner expected)
    {
        if(!measurementTabs||activeMeasurementOwner()!=expected)return false;
        if(expected!=PlaybackMeasurementOwner::room&&expected!=PlaybackMeasurementOwner::headphoneWorn)return false;
        measurementTabs->beginNavigation(MeasurementNavigationOrigin::playback,measurementProjectGeneration,
            playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones);
        tabs.setCurrentTabIndex(1);
        return expected==PlaybackMeasurementOwner::room?measurementTabs->showRoom():measurementTabs->showHeadphoneWorn();
    }
    std::function<void()> onAudioDevicesRequested;
    std::function<void(ui::WorkbenchPage)> onWorkbenchPageChanged;
    std::function<void(MeasurementNavigationTarget)> onMeasurementNavigation;
    bool hasRoomResponses() const
    {
        if(!workspace)return false;
        const auto& paths=workspace->measurementResults().pathsInDisplayOrder();
        return std::any_of(paths.begin(),paths.end(),[](const auto& path)
        {
            return path.key.target.domain==measurements::MeasurementTargetDomain::hardwareOutput
                &&path.captureCondition!="headphones-worn"&&!path.impulseSamples.empty();
        });
    }
    juce::TextButton measureRoom;
    void clearMeasurementNavigationOrigin(){if(measurementTabs)measurementTabs->clearNavigationOrigin();}
    void setProjectEditingLocked (bool locked)
    {
        if(locked&&!editingLock.isLocked()){++measurementProjectGeneration;clearMeasurementNavigationOrigin();}
        editingLock.setLocked (tabs, locked);if(layoutPage)layoutPage->getContent().setEnabled(!locked);openMeasurements.setEnabled(!locked);refreshCorrectionTransferActions();
    }

    bool handleShortcutKeyPress (const juce::KeyPress& key)
    {
        return !editingLock.isLocked() && tabs.getCurrentTabIndex() == 1 && measurementPage != nullptr
            && measurementTabs&&measurementTabs->roomSelected()
            && measurementPage->getContent().handleShortcutKeyPress(key);
    }
    void activateCurrentPage()
    {
        auto* selected=tabs.getCurrentContentComponent();
        if(layoutPage&&selected==layoutPage)layoutPage->getContent().activatePage();
        else if(measurementTabs&&selected==measurementTabs)measurementTabs->activatePage();
        else if(individualCorrection&&selected==individualCorrection)individualCorrection->getContent().activatePage();
        else for(auto* page:{subPage,crossoverPage,correctionPage})
            if(page&&selected==page){page->getContent().activatePage();break;}
    }

private:
    friend class RootTabbedContent;
    ui::WorkbenchPage currentWorkbenchPage() const
    {
        const int index=tabs.getCurrentTabIndex();
        if(index==7)return ui::WorkbenchPage::speakerResponse;
        if(index==8)return ui::WorkbenchPage::trResponse;
        if(index==5)return ui::WorkbenchPage::customMix;
        return index==0?ui::WorkbenchPage::assignments:index==1?(measurementTabs&&measurementTabs->roomSelected()?ui::WorkbenchPage::roomMeasurement:ui::WorkbenchPage::wornMeasurement):index==2?ui::WorkbenchPage::subs:index==3?ui::WorkbenchPage::crossover:index==6?ui::WorkbenchPage::outputFilters:ui::WorkbenchPage::correction;
    }
    void handleAsyncUpdate() override
    {
        resized();
        activateCurrentPage();
        if(navigationPending){navigationPending=false;if(onWorkbenchPageChanged){++workbenchNotificationCount;onWorkbenchPageChanged(workbenchRoute);}}
    }
    void refreshCorrectionTransferActions()
    {
        if(!playbackOutputs)return;
        const auto transferBlocker=playbackOutputs->correctionTransferBlocker();
        const bool transferAllowed=transferBlocker==PlaybackOutputController::CorrectionTransferBlocker::none;
        const auto transferReason=PlaybackOutputController::correctionTransferReason(transferBlocker);
        measureRoom.setEnabled(!playbackOutputs->editsLocked());
        exportOutput.setEnabled(transferAllowed);importOutput.setEnabled(transferAllowed);
        exportOutput.setTooltip(transferAllowed?"Export correction for the selected output type.":transferReason);
        importOutput.setTooltip(transferAllowed?"Import correction into the selected output type, then review it before playback.":transferReason);
    }
    void refreshOutputContext()
    {
        if(!playbackOutputs)return;
        const bool aliases=!ui::usesCanonicalNavigation(*this);mimoDesign.setVisible(aliases);openMeasurements.setVisible(aliases);
        const bool phones=playbackOutputs->state().selected==PlaybackOutputType::headphones;
        mimoDesign.setEnabled(!phones&&!playbackOutputs->editsLocked());
        refreshCorrectionTransferActions();
        outputContext.setText(juce::String::fromUTF8("보정 대상: ")+(phones?juce::String::fromUTF8("헤드폰"):juce::String::fromUTF8("스피커"))+juce::String::fromUTF8(" · 측정 자료와 TR 필터는 대상별로 관리됩니다."),juce::dontSendNotification);
        for(int i:{2,3,4})if(auto* button=tabs.getTabbedButtonBar().getTabButton(i))button->setEnabled(!phones);
        if(!aliases&&isShowing()&&workbenchRoute==ui::WorkbenchPage::correction&&tabs.getNumTabs()>6)
        {
            const int expected=phones?6:4;
            if(phones)workbenchRoute=ui::WorkbenchPage::outputFilters;
            if(tabs.getCurrentTabIndex()!=expected)
            {
                const juce::ScopedValueSetter<bool> routeGuard(settingWorkbenchRoute,true);
                showCorrection();
            }
            if(phones){navigationPending=true;triggerAsyncUpdate();}
        }
        else if(tabs.getNumTabs()>6&&phones&&tabs.getCurrentTabIndex()>=2&&tabs.getCurrentTabIndex()<=4)tabs.setCurrentTabIndex(6);
    }
    void changeListenerCallback(juce::ChangeBroadcaster*) override
    {
        refreshOutputContext();
        const auto revision=engine.getOutputPlantRevision();
        if(revision!=lastPlantRevision) {
            lastPlantRevision=revision;
            if(!playbackOutputs||(playbackOutputs->state().selected==PlaybackOutputType::speakers&&!playbackOutputs->busy()))process.notifyRoomCorrectionPlantChanged();
        }
    }
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    AppStateStore& processStateStore;
    ScrollablePage<FilterDesignComponent>* individualCorrection=nullptr;
    PlaybackOutputController* playbackOutputs=nullptr;
    juce::Label outputContext;juce::TextButton exportOutput,importOutput,mimoDesign,openMeasurements;
    AudioEngine& engine; RoutingComponent& routingRef; MainComponent& process;
    WindowsInputController windowsInput;
    bool waitingForStereoInput=false;
    PersistedTabbedComponent tabs;
    ui::TabPageEditLock editingLock;
    ScrollablePage<MeasurementComponent>* measurementPage=nullptr;
    RoomMeasurementTabs* measurementTabs=nullptr;
    juce::Component::SafePointer<HeadphoneWornMeasurementComponent> headphoneMeasurement;
    std::shared_ptr<RoomCorrectionStageSession> stageSession;
    ScrollablePage<RoomOutputSettingsComponent>* outputPage=nullptr;
    ScrollablePage<SpeakerLayoutComponent>* layoutPage=nullptr;
    ScrollablePage<StagedRoomCorrectionComponent>* crossoverPage=nullptr,*subPage=nullptr,*correctionPage=nullptr;
    std::uint64_t lastPlantRevision=0;
    std::uint64_t measurementProjectGeneration=0;
    ui::WorkbenchPage workbenchRoute=ui::WorkbenchPage::assignments;
    bool settingWorkbenchRoute=false,navigationPending=false;
    std::uint64_t workbenchNotificationCount=0;
};

enum class ConstructionFailurePoint { beforeTabTransfer, afterWorkbenchAttached };

struct ConstructionUnwindCheck
{
    ConstructionFailurePoint failurePoint;
    juce::Component::SafePointer<ProjectComponent> project;
    juce::Component::SafePointer<ui::SignalWorkbench> workbench;
    bool dependenciesWereAlive = false;
    bool ownersReleasedFirst = false;
};

class RootTabbedContent final : public juce::Component, private juce::ChangeListener,
                                private juce::AsyncUpdater, private juce::Timer
{
public:
    explicit RootTabbedContent (AppStateStore& stateStore, ConstructionUnwindCheck* unwindCheck = nullptr)
        : appStateStore (stateStore),
          tabs (juce::TabbedButtonBar::TabsAtTop)
    {
        getProperties().set("sparc.canonicalNavigation",true);
        const bool establishedSetup=appStateStore.loadAudioDeviceStateXml().isNotEmpty()
            ||appStateStore.recentProjectFile().existsAsFile()||appStateStore.loadWindowState().isNotEmpty();
        appStateStore.beginProjectSession();
#if defined(SPARC_GUARD_REVIEW_APP)
        if(ux_lab::isReviewMode() && juce::JUCEApplicationBase::getCommandLineParameterArray().contains("--project-dirty-review"))
            AudioEngineTestAccess::prepare(audioEngine);
#endif
        auto mainViewState = appStateStore.loadMainViewState();
        audioEngine.setXtcInputGainDb (0);
        audioEngine.setBypassGainDb (0);
        audioEngine.setTrGainOffsetDb (0);
        audioEngine.setXtcBypassed (mainViewState.xtcBypassed);

        juce::String audioError;
        const auto auxOutputStates = appStateStore.loadAuxOutputDeviceStateXmls();
        const auto auxOutputCountToRestore = juce::jmax (mainViewState.auxOutputDeviceCount,
                                                         juce::jmax (mainViewState.auxOutputEnabled ? 1 : 0,
                                                                      (int) auxOutputStates.size()));
        if (! ux_lab::isReviewMode())
        {
        audioEngine.initialise (audioError,
                                appStateStore.loadAudioDeviceStateXml(),
                                auxOutputStates,
                                auxOutputCountToRestore);
        audioEngine.setLoopbackTargetLatencyMs ((double) mainViewState.processorLoopbackTargetLatencyMs);
        audioEngine.restoreInputDeviceSelections(mainViewState.processorLoopbackDeviceId,mainViewState.processorPhysicalCaptureDeviceId);
        audioEngine.setInputSourceMode ((ProcessorInputSourceMode) juce::jlimit (0,
                                                                                  4,
                                                                                  mainViewState.processorInputSourceModeIndex),
                                        mainViewState.processorInputSourceModeIndex==3?mainViewState.processorPhysicalCaptureDeviceId:mainViewState.processorLoopbackDeviceId);
        }
        audioEngine.setInputChannelMuted (0, mainViewState.muteLeft);
        audioEngine.setInputChannelMuted (1, mainViewState.muteRight);

        head_tracking::HeadTrackingConfig headTrackingConfig;
        headTrackingConfig.enabled = ! ux_lab::isReviewMode() && mainViewState.headTrackingEnabled;
        headTrackingConfig.openTrackPort = mainViewState.headTrackingOpenTrackPort;
        headTrackingConfig.staleTimeoutSeconds = mainViewState.headTrackingStaleTimeoutMs * 0.001;
        headTrackingConfig.inputSource = head_tracking::headTrackingInputSourceFromStableId(mainViewState.headTrackingInputSourceId)
            .value_or(head_tracking::HeadTrackingInputSource::openTrackUdp);
        headTrackingConfig.managedWebcam.cameraIndex = mainViewState.headTrackingWebcamCameraIndex;
        headTrackingConfig.managedWebcam.cameraName = mainViewState.headTrackingWebcamCameraName;
        // Release-local tracking runtime; never restore paths into older packages.
        headTrackingConfig.managedWebcam.helperExecutableOverride.clear();
        headTrackingConfig.managedWebcam.requestedFramesPerSecond =
            mainViewState.headTrackingWebcamRequestedFps;
        headTrackingConfig.managedWebcam.quality = head_tracking::webcamTrackingQualityFromStableId (
            mainViewState.headTrackingWebcamQualityId).value_or (
                head_tracking::WebcamTrackingQuality::balanced);

        if (! headTrackingConfig.enabled)
        {
            // A disabled draft performs no active lifecycle work. Apply it now so
            // Preferences sees the persisted configuration immediately.
            juce::String headTrackingError;
            headTrackingService.applyConfig (std::move (headTrackingConfig), headTrackingError);
        }
        else
        {
            // Queue startup before creating interactive pages. Starting a UDP
            // receiver or managed webcam helper is worker-only lifecycle work.
            headTrackingStartup.start (std::move (headTrackingConfig));
        }

        const auto terminalHandler = [this] (const juce::String& command)
        {
            return handleTerminalCommand (command);
        };
        auto mixPageToAdd = std::make_unique<ScrollablePage<RoutingComponent>> (1, appStateStore, audioEngine);
        auto spatialPageToAdd = std::make_unique<SpatialProcessingTabbedContent> (
            appStateStore, audioEngine, headTrackingService, terminalHandler);
        spatialPageToAdd->synchroniseInputCount(true);
        auto projectPageToAdd=std::make_unique<ProjectComponent>();
        auto roomCorrectionWorkspace =
            std::make_shared<measurements::RoomCorrectionWorkspace>();
        auto roomCorrectionPageToAdd = std::make_unique<RoomCorrectionTabbedContent> (
            appStateStore,
            audioEngine,
            mixPageToAdd->getContent(),
            spatialPageToAdd->processComponent(),
            roomCorrectionWorkspace,
            terminalHandler);
        auto optionsPageToAdd = std::make_unique<ScrollablePage<OptionsComponent>> (
            1, appStateStore, audioEngine, roomCorrectionWorkspace, headTrackingService);
        mixPage = mixPageToAdd.get();
        spatialPage = spatialPageToAdd.get();
        roomCorrectionPage = roomCorrectionPageToAdd.get();
        spatialPage->onRoomCorrectionRequested=[this]{tabs.setCurrentTabIndex(2);};
        spatialPage->onMixMatricesChanged = [this]
        {
            if (mixPage != nullptr)
            {
                auto stages = spatialPage->getMixMatrices();
                auto& final = stages[2].direct;
                auto& routing = mixPage->getContent();
                for (int output = 0; output < (int) final.destinationLabels.size(); ++output)
                {
                    const auto physical=final.destinationIds.empty()?output:final.destinationIds[(size_t)output];
                    const auto status = routing.getHardwareOutputFirStatus (physical);
                    if (status.sourceText == "No channel FIR") continue;
                    stages[2].status += " Output " + juce::String (physical + 1) + ": "
                        + status.sourceText + " (after sum);";
                }
                roomCorrectionPage->outputSettings().setStages (stages);
                routing.setBusMatrixStages (std::move (stages));
            }
        };
        mixPage->getContent().onBusMatrixEdit = [this] (const BusMatrixEdit& edit)
        {
            spatialPage->editMixMatrix (edit);
        };
        mixPage->getContent().onBusStageBypassChanged=[this](int stage,bool bypassed)
        {spatialPage->setStageBypassed(stage,bypassed);};
        roomCorrectionPage->outputSettings().onEdit = [this] (const BusMatrixEdit& edit)
        { spatialPage->editMixMatrix (edit); };
        mixPage->getContent().onPlaybackSettingRequested = [this] (RoutingComponent::PlaybackSetting setting)
        {
            if(ui::usesCanonicalNavigation(*this))return;
            if (setting == RoutingComponent::PlaybackSetting::deviceBuffer) tabs.setCurrentTabIndex (3);
            else if(setting==RoutingComponent::PlaybackSetting::headphoneConnections)
            {
                tabs.setCurrentTabIndex(3);
                // User navigation only: reveal the existing first hardware card.
                // Keep activation/device work on the page's coalesced path.
                const juce::Component::SafePointer<RootTabbedContent> safe(this);
                juce::MessageManager::callAsync([safe]
                {
                    if(!safe||safe->tabs.getCurrentTabIndex()!=3||!safe->optionsPage)return;
                    auto& content=safe->optionsPage->getContent();
                    content.focusHeadphoneConnections();
                });
            }
            else if(setting == RoutingComponent::PlaybackSetting::outputAssignments)
            {if(workbench)workbench->go(ui::WorkbenchPage::assignments);else {tabs.setCurrentTabIndex(2);roomCorrectionPage->showOutputAssignments();}}
            else if(setting == RoutingComponent::PlaybackSetting::audioStatus)tabs.setCurrentTabIndex(5);
            else if(setting == RoutingComponent::PlaybackSetting::project)tabs.setCurrentTabIndex(4);
            else if(setting==RoutingComponent::PlaybackSetting::roomMeasurement||setting==RoutingComponent::PlaybackSetting::headphoneWornMeasurement)
            {
                const auto expected=setting==RoutingComponent::PlaybackSetting::roomMeasurement?PlaybackMeasurementOwner::room:PlaybackMeasurementOwner::headphoneWorn;
                if(roomCorrectionPage&&roomCorrectionPage->showActiveMeasurement(expected))tabs.setCurrentTabIndex(2);
                else tabs.setCurrentTabIndex(5);
            }
            else if (setting == RoutingComponent::PlaybackSetting::roomTone)
            { tabs.setCurrentTabIndex (2); roomCorrectionPage->showCorrection(); }
            else if(setting==RoutingComponent::PlaybackSetting::headphone)
            {spatialPage->rendererControls().openHeadphoneCorrection();}
            else { tabs.setCurrentTabIndex (1); spatialPage->openPlaybackSetting (setting); }
        };
        mixPage->getContent().readListening=[this]{return spatialPage->rendererControls().listeningSelection();};
        mixPage->getContent().readPlayback=[this]{return spatialPage->playbackPresentation();};
        mixPage->getContent().readMeasurementOwner=[this]{return roomCorrectionPage?roomCorrectionPage->activeMeasurementOwner():PlaybackMeasurementOwner::none;};
        mixPage->getContent().editListening=[this](bool stereo,bool xtc){spatialPage->rendererControls().editListeningSelection(stereo,xtc);};
        mixPage->getContent().editSpatialBypass=[this](bool bypass){spatialPage->rendererControls().editSpatialBypass(bypass);};
        mixPage->getContent().editStereoXtc=[this](bool stereo){spatialPage->rendererControls().editStereoXtc(stereo);};
        mixPage->getContent().editDownmix=[this](bool enabled){spatialPage->rendererControls().editDownmix(enabled);};
        mixPage->getContent().editConventionalPlayback=[this]{spatialPage->rendererControls().editConventionalPlayback();};
        mixPage->getContent().editStereoTracking=[this](bool on){spatialPage->rendererControls().editStereoTracking(on);};
        mixPage->getContent().editTrackingDistance=[this](double metres){spatialPage->rendererControls().editTrackingDistance(metres);};
        spatialPage->rendererControls().readWindowsInput=[this](ListeningSelection& s)
        {
            s.virtualAvrInput=audioEngine.isUsingVirtualAvrInput();
            s.mat21Test=audioEngine.mat21TestEnabled();
            if(!readingPlaybackContext&&audioEngine.isUsingVirtualAvrInput())windowsInput.refreshIfDue();
            const auto& state=windowsInput.state();s.windowsFormat=state.format;
            s.windowsAvailable=state.available&&audioEngine.isUsingVirtualAvrInput();s.windowsBusy=windowsInput.busy();
            s.windowsStatus=juce::String(state.error.empty()?state.description:state.error);
            if(waitingForStereoInput)s.windowsStatus=juce::String::fromUTF8("Windows PCM 스테레오를 적용했습니다. 실제 PCM 2채널 입력을 기다립니다. Atmos 입력이 계속되면 재생 앱이나 트랙을 다시 시작하세요.");
            if(!audioEngine.isUsingVirtualAvrInput())s.windowsStatus=juce::String::fromUTF8("PCM은 선택한 캡처 형식을 사용합니다. 다운믹스와 FL/FR 선택은 Windows 형식과 독립적입니다.");
        };
        spatialPage->rendererControls().editWindowsInput=[this](avr::WindowsInputFormat f)
        {if(audioEngine.isUsingVirtualAvrInput()&&!audioEngine.getMeasurementSession().isMeasurementWorkflowBusy()&&spatialPage->rendererControls().isEnabled())
            {waitingForStereoInput=false;stopTimer();windowsInput.request(f);}};
        spatialPage->rendererControls().refreshWindowsInput=[this]{windowsInput.refresh();};
        mixPage->getContent().editWindowsInput=spatialPage->rendererControls().editWindowsInput;
        mixPage->getContent().refreshWindowsInput=spatialPage->rendererControls().refreshWindowsInput;
        windowsInput.onApplied=[this](avr::WindowsInputFormat f)
        {
            if(!audioEngine.isUsingVirtualAvrInput()||audioEngine.getMeasurementSession().isMeasurementWorkflowBusy())return;
            // Configured Windows format does not prove what the playback app sent.
            // Observe actual PCM2 only to complete the manual format feedback.
            waitingForStereoInput=f==avr::WindowsInputFormat::stereo;
            if(waitingForStereoInput){startTimer(250);return;}
            stopTimer();
            // Windows format is an independent manual endpoint setting.
            // Receiving stereo or multichannel must not change the saved route.
        };
        windowsInput.refresh();
        spatialPage->rendererControls().readAtmosGain=[this]{return audioEngine.getAtmosProgrammeGainDb();};
        spatialPage->rendererControls().editAtmosGain=[this](double db,juce::String& error){return mixPage->getContent().setAtmosGainDb(db,error);};
        mixPage->getContent().addChangeListener (this);
        spatialPage->onMixMatricesChanged();
        roomCorrectionPage = roomCorrectionPageToAdd.get();
        roomCorrectionPage->onAudioDevicesRequested=[this]{if(!ui::usesCanonicalNavigation(*this))tabs.setCurrentTabIndex(3);};
        roomCorrectionPage->onMeasurementNavigation=[this](MeasurementNavigationTarget target)
        {
            if(ui::usesCanonicalNavigation(*this))return;
            if(target==MeasurementNavigationTarget::playback)tabs.setCurrentTabIndex(0);
            else if(target==MeasurementNavigationTarget::audioStatus)tabs.setCurrentTabIndex(5);
        };
        // A failed constructor skips the window destructor. Release these borrowers
        // before the constructor-local pages or the member-owned tabs are destroyed.
        bool constructionComplete = false;
        const juce::ScopeGuard releaseBorrowersOnFailure { [&]
        {
            if (constructionComplete)
                return;

            if (unwindCheck != nullptr)
            {
                const auto* project = unwindCheck->project.getComponent();
                const bool transferred = unwindCheck->failurePoint == ConstructionFailurePoint::afterWorkbenchAttached;
                unwindCheck->dependenciesWereAlive = projectController != nullptr && project != nullptr
                    && project->onNew && project->onOpen && project->onSave && project->onSaveAs && project->onCancel
                    && (transferred
                        ? tabs.getTabContentComponent (4) == project && workbench != nullptr
                            && workbench->isParentOf (&tabs)
                        : projectPageToAdd.get() == project && tabs.getNumTabs() == 0 && workbench == nullptr);
            }

            workbench.reset();
            projectController.reset();

            if (unwindCheck != nullptr)
            {
                const auto* project = unwindCheck->project.getComponent();
                unwindCheck->ownersReleasedFirst = project != nullptr
                    && ! project->onNew && ! project->onOpen && ! project->onSave
                    && ! project->onSaveAs && ! project->onCancel
                    && unwindCheck->workbench == nullptr && tabs.getParentComponent() == nullptr;
            }
        } };

        const auto failConstructionAt = [&] (ConstructionFailurePoint point, ProjectComponent* project)
        {
            if (unwindCheck != nullptr && unwindCheck->failurePoint == point)
            {
                unwindCheck->project = project;
                unwindCheck->workbench = workbench.get();
                throw point;
            }
        };

        // Project dirty decisions and snapshots share the actual ordinary-live
        // editors. Explicit measured/frontal/ITD/IR/MIMO drafts remain untouched.
        const juce::Component::SafePointer<RoutingComponent> projectRouting(&mixPage->getContent());
        const juce::Component::SafePointer<spatial::SpatialRendererComponent> projectRenderer(&spatialPage->rendererControls());
        spatialPage->spatialSession().hasPendingEditorChanges=[projectRouting,projectRenderer]
        {return (projectRouting&&projectRouting->hasPendingLiveEdits())||(projectRenderer&&projectRenderer->hasPendingControlEdits());};
        spatialPage->spatialSession().flushPendingEditorChanges=[projectRouting,projectRenderer](juce::String& error)
        {return (!projectRouting||projectRouting->flushPendingLiveEdits(error))&&(!projectRenderer||projectRenderer->flushPendingControlEdits(error));};
        playbackOutputs=std::make_unique<PlaybackOutputController>(appStateStore,audioEngine,mixPage->getContent(),spatialPage->spatialSession(),roomCorrectionWorkspace);
        playbackOutputs->onEditDestination=[this](PlaybackOutputType type)
        {
            spatialPage->rendererControls().stagePlaybackDestination(type==PlaybackOutputType::headphones,
                playbackOutputs->state().banks[0].speakerXtc);
        };
        playbackOutputs->requestDestination=[this](PlaybackOutputType type,juce::String& error)
        {return spatialPage->rendererControls().selectPlaybackDestination(type==PlaybackOutputType::headphones,error,playbackOutputs->state().banks[0].speakerXtc);};
        playbackOutputs->readSpeakerXtc=[this]{return spatialPage->rendererControls().listeningSelection().xtc;};
        spatialPage->rendererControls().validatePlaybackConfiguration=[this](const spatial::SpatialConfiguration& next,juce::String& error)
        {
            const bool phones=playbackOutputs->state().selected==PlaybackOutputType::headphones;
            if((next.destination==spatial::RenderDestination::headphones)==phones)return true;
            error="Playback held: this Renderer mode requires Speakers. Select Speakers in Playback, or choose Spatial rendering for Headphones.";
            playbackOutputs->holdForIncompatibleRenderer(error);return false;
        };
        playbackOutputs->onPreferences=[this]{if(!ui::usesCanonicalNavigation(*this))tabs.setCurrentTabIndex(3);};
        playbackOutputs->beforeOutputChange=[this]{if(workbench)workbench->invalidateFeatureEditors();mixPage->getContent().invalidateFeatureEditors();roomCorrectionPage->clearMeasurementNavigationOrigin();roomCorrectionPage->cancelOutputWork();};
        playbackOutputs->onRuntimeRoutingInstalled=[this]
        {
            if(projectController)projectController->adoptPlaybackRuntimeRouting();
            spatialPage->rendererRoutingSync.adoptInstalledRouting(audioEngine.getRoutingState());roomCorrectionPage->routingInstalled();
        };
        playbackOutputs->onCorrection=[this]{if(!ui::usesCanonicalNavigation(*this)){tabs.setCurrentTabIndex(2);roomCorrectionPage->showCorrection();}};
        playbackOutputs->onHeadphone=[this]{if(!ui::usesCanonicalNavigation(*this))spatialPage->rendererControls().openHeadphoneCorrection();};
        mixPage->getContent().attachPlaybackOutputs(*playbackOutputs);
        mixPage->getContent().setCanonicalNavigation(true);
        optionsPageToAdd->getContent().attachPlaybackOutputs(*playbackOutputs);
        roomCorrectionPage->attachPlaybackOutputs(*playbackOutputs);
        roomCorrectionPage->bindSupportReview([this]{
            if(workbench&&!playbackOutputs->editsLocked())workbench->go(ui::WorkbenchPage::outputMatrix);
        });
        spatialPage->rendererControls().setPlaybackManaged(true);
        spatialPage->rendererControls().setWorkbenchMode(true);
        playbackOutputs->syncEditDestination();
        // Capture the effective Renderer selection before the first device
        // notification can refresh the migrated output bank.
        playbackOutputs->capture();
        projectController=std::make_unique<ProjectController>(appStateStore,audioEngine,mixPage->getContent(),
            spatialPage->processComponent(),spatialPage->spatialSession(),roomCorrectionWorkspace,*projectPageToAdd,
            [this]{return playbackOutputs->revision();});
        projectController->onProjectLoadingChanged=[this](bool loading)
        {
            if(loading&&workbench)workbench->invalidateFeatureEditors();
            if(playbackOutputs)playbackOutputs->setLocked(loading);
            if(loading){windowsInput.cancelCommit();waitingForStereoInput=false;stopTimer();}
            playbackEditingLock.setLocked (*mixPage, loading);
            spatialPage->setProjectEditingLocked (loading);
            roomCorrectionPage->setProjectEditingLocked (loading);
            if(!loading&&playbackOutputs)playbackOutputs->syncEditDestination();
        };
        projectController->onRoutingInstalled=[this]
        {
            spatialPage->rendererRoutingSync.adoptInstalledRouting(audioEngine.getRoutingState());
            roomCorrectionPage->routingInstalled();
        };
        projectController->capturePlaybackOutputs=[this](persistence::SystemPresetSnapshot& snapshot,juce::String& error){return playbackOutputs->captureProject(snapshot,error);};
        projectController->restorePlaybackOutputs=[this](const persistence::SystemPresetSnapshot& snapshot){playbackOutputs->restore(snapshot);};
        projectToolbar.bind(*projectPageToAdd);
        addAndMakeVisible(projectToolbar);
        optionsPage = optionsPageToAdd.get();
        optionsPage->getContent().setTerminalCommandHandler (terminalHandler);
        auto exportPageToAdd=std::make_unique<ScrollablePage<IrExportComponent>>(1,audioEngine,roomCorrectionWorkspace);
        exportPage=exportPageToAdd.get();
        spatialPage->onExportRequested=[this]{if(!ui::usesCanonicalNavigation(*this)){exportPage->getContent().selectInstalledBrir();tabs.setCurrentTabIndex(6);}};
        optionsPage->getContent().setAudioDeviceResetHandler([this]() -> juce::String
        {
            if(projectController&&projectController->isBusy())return "Finish the Project operation before resetting audio devices.";
            juce::String error;
            if(!audioEngine.resetAudioDeviceConfiguration(error))return error.isNotEmpty()?error:juce::String("The audio device did not disconnect.");
            appStateStore.saveAudioDeviceStateXml(audioEngine.serialiseDeviceState());
            appStateStore.saveAuxOutputDeviceStateXmls({});
            auto state=appStateStore.loadMainViewState();
            state.processorInputSourceModeIndex=0;state.processorLoopbackDeviceId.clear();state.processorPhysicalCaptureDeviceId.clear();
            state.processorLoopbackTargetLatencyMs=20;state.auxOutputDeviceCount=0;state.auxOutputEnabled=false;
            appStateStore.saveMainViewState(state);
            return {};
        });

        failConstructionAt (ConstructionFailurePoint::beforeTabTransfer, projectPageToAdd.get());
        tabs.addTab (juce::String::fromUTF8("재생"), ui::bodyColour(), mixPageToAdd.release(), true);
        tabs.addTab (juce::String::fromUTF8("공간 처리"), ui::cardColour(), spatialPageToAdd.release(), true);
        tabs.addTab (juce::String::fromUTF8("출력 보정"), ui::cardColour(), roomCorrectionPageToAdd.release(), true);
        tabs.addTab (juce::String::fromUTF8("장치·환경"), ui::cardColour(), optionsPageToAdd.release(), true);
        tabs.addTab(juce::String::fromUTF8("프로젝트"),ui::cardColour(),projectPageToAdd.release(),true);
        auto audioStatus = std::make_unique<AudioStatusComponent> (audioEngine);
        audioStatus->readOutputHoldReason=[this]{return currentOutputHoldReason();};
        statusPage = audioStatus.get();
        tabs.addTab(juce::String::fromUTF8("오디오 상태"), ui::cardColour(), audioStatus.release(), true);
        tabs.addTab(juce::String::fromUTF8("내보내기"),ui::bodyColour(),exportPageToAdd.release(),true);
        auto setupToAdd=std::make_unique<ScrollablePage<SetupAssistant>>(320,
            appStateStore.getSharedSettingsDirectory().getChildFile("setup-guide-v1.json"),establishedSetup);
        setupPage=setupToAdd.get();
        setupPage->getContent().read=[this]{return setupSnapshot();};
        setupPage->getContent().onReturnContextChanged=[this]{updateSetupReturnBanner();};
        setupReturnBanner.read=[this]{return setupPage?setupPage->getContent().editorReturnPresentation():SetupReturnPresentation{};};
        setupReturnBanner.onReturn=[this]
        {if(setupPage){setupPage->getContent().resumeFromEditor(false);tabs.setCurrentTabIndex(7);}};
        setupReturnBanner.onContinue=[this]
        {if(setupPage){auto& guide=setupPage->getContent();guide.resumeFromEditor(true);if(!guide.isCompleted())tabs.setCurrentTabIndex(7);}};
        setupReturnBanner.onPause=[this]{if(setupPage)setupPage->getContent().pauseEditorGuidance();};
        addChildComponent(setupReturnBanner);
        setupPage->getContent().onAction=[this](SetupAction action)
        {
            if(projectController&&projectController->isBusy())return;
            if(audioEngine.getMeasurementSession().isMeasurementWorkflowBusy())return;
            switch(action)
            {
                case SetupAction::openProject:if(auto* page=dynamic_cast<ProjectComponent*>(tabs.getTabContentComponent(4)))page->performAction(ProjectComponent::Action::open);break;
                case SetupAction::saveProject:if(auto* page=dynamic_cast<ProjectComponent*>(tabs.getTabContentComponent(4)))page->performAction(ProjectComponent::Action::save);break;
                default:break; // Guidance remains in Setup; only file actions leave its owner.
            }
        };
        tabs.addTab(juce::String::fromUTF8("시작 안내"),ui::bodyColour(),setupToAdd.release(),true);
        tabs.setOutline (0);
        tabs.setTabBarDepth (0);
        tabs.onCurrentTabChanged = [this] (int index)
        {
            appStateStore.deferSelectedTopLevelTabState (currentTopLevelTabLayoutVersion, index);
            activateCurrentPage();
            updateSetupReturnBanner();
            if(workbench)workbench->reflectLegacyPage(index);
            if(index==0&&mixPage)mixPage->getContent().setWorkbenchInputMode(workbench&&workbench->inputAuthoringSelected());
        };

        workbench=std::make_unique<ui::SignalWorkbench>(tabs,*playbackOutputs);
        optionsPage->getContent().onTheme=[this](bool dark){if(workbench)workbench->setDark(dark);};
        workbench->themeChanged=[this](bool dark)
        {
            optionsPage->getContent().setDark(dark);
            projectToolbar.setDark(dark);
            if(auto* window=findParentComponentOfClass<juce::DocumentWindow>())
                window->setBackgroundColour(ui::bodyColour());
        };
        workbench->themeChanged(false);
        auto& assignments=roomCorrectionPage->detachOutputAssignments();
        assignments.hasDevice=[this]{return !ux_lab::isReviewMode()&&audioEngine.getActiveOutputChannelCount()>0;};
        assignments.onAudioDevicesRequested=[this]{if(workbench)workbench->go(ui::WorkbenchPage::preferences);};
        roomCorrectionPage->setDeviceAction(assignments.onAudioDevicesRequested);
        workbench->displayMode=[safe=juce::Component::SafePointer<SpeakerLayoutComponent>(&assignments)](const juce::String& label)
        {
            if(safe&&safe->modeLabel!=label){safe->modeLabel=label;safe->repaint();}
        };

        const juce::Component::SafePointer<SpeakerLayoutComponent> assignmentOwner(&assignments);
        spatialPage->sweepMeasurement(false).setPlaybackSource([this]() -> const PlaybackOutputState*
        {
            if(!playbackOutputs||playbackOutputs->busy()||!playbackOutputs->selectedRoutingInstalled())return nullptr;
            const auto& state=playbackOutputs->state();
            if(playbackOutputSetupError(state,audioEngine.getActiveOutputChannelCount(),
                                        audioEngine.getOutputTopologyIdentifier()).isNotEmpty())return nullptr;
            return &state;
        });
        workbench->selectLayoutMicrophones=[this](bool binaural){return spatialPage->selectLayoutMicrophones(binaural);};
        workbench->setOutputAssignments(assignments,[assignmentOwner](int width){return assignmentOwner?assignmentOwner->getPreferredContentHeight(width):0;});
        const juce::Component::SafePointer<ui::SignalWorkbench> assignmentHost(workbench.get());
        assignments.setPreferredContentSizeChangedCallback([assignmentHost]{if(assignmentHost)assignmentHost->resized();});
        configureMeasurementExports();
        workbench->onAdvancedDiagnostics=[this]{statusPage->setAdvancedExpanded (true);};
        workbench->onReport=[this]{spatialPage->rendererControls().openProcessingReport();};
        workbench->onSourceMimo=[this]{if(playbackOutputs&&!playbackOutputs->editsLocked()&&playbackOutputs->state().selected==PlaybackOutputType::headphones)spatialPage->openSourceMimoDesigner();};
        workbench->readSourceMimoPrerequisite=[this]
        {
            if(playbackOutputs->state().selected!=PlaybackOutputType::headphones)
                return juce::String::fromUTF8("가상 소스 MIMO는 헤드폰 청취에서 사용합니다.");
            if(playbackOutputs->editsLocked())
                return juce::String::fromUTF8("프로젝트를 불러오는 중입니다.");
            if(spatialPage->spatialSession().configuration().destination!=spatial::RenderDestination::headphones)
                return juce::String::fromUTF8("헤드폰 편집 설정을 전환하는 중입니다.");
            return juce::String{};
        };
        workbench->onOutputContextChanged=[this]
        {
            if(!workbench)return;
            const auto page=workbench->currentPage();
            if(page==ui::WorkbenchPage::xtc||page==ui::WorkbenchPage::analysis||page==ui::WorkbenchPage::source)
                spatialPage->showWorkbenchPage(page,false);
            else if(page==ui::WorkbenchPage::subs)
                roomCorrectionPage->showWorkbenchPage(ui::SignalWorkbench::outputSectionPage(workbench->currentOutputSection()),false);
        };
        const auto inlineHost=[this]()->ui::InlineFeatureHost*{return workbench?workbench->sharedInlineFeatureHost():nullptr;};
        spatialPage->setSourceMimoHost(inlineHost,[this]{return playbackOutputs&&playbackOutputs->state().selected==PlaybackOutputType::headphones;});
        mixPage->getContent().resolveInlineFeatureHost=inlineHost;
        playbackOutputs->resolveInlineFeatureHost=inlineHost;
        spatialPage->processComponent().resolveInlineFeatureHost=inlineHost;
        workbench->readPlayback=[this]{return spatialPage->playbackPresentation();};
        workbench->context().readListening=[this]
        {
            // The context consumes the real editor draft and cached Windows
            // state; opening/refreshing it must not start endpoint discovery.
            const juce::ScopedValueSetter<bool> cachedOnly(readingPlaybackContext,true);
            return spatialPage->rendererControls().listeningSelection();
        };
        workbench->context().editListening=[this](bool stereo,bool xtc){spatialPage->rendererControls().editListeningSelection(stereo,xtc);};
        workbench->context().editSpatialBypass=[this](bool bypass){spatialPage->rendererControls().editSpatialBypass(bypass);};
        workbench->context().editStereoXtc=[this](bool stereo){spatialPage->rendererControls().editStereoXtc(stereo);};
        workbench->context().editDownmix=[this](bool enabled){spatialPage->rendererControls().editDownmix(enabled);};
        workbench->context().editMat21=[this](bool enabled){
            if(audioEngine.isUsingVirtualAvrInput()&&!audioEngine.getMeasurementSession().isMeasurementWorkflowBusy())
                audioEngine.setMat21Test(enabled);
        };
        workbench->context().editConventionalPlayback=[this]{spatialPage->rendererControls().editConventionalPlayback();};
        workbench->measuredBrirRequired=[this]{return spatialPage->requiresBrirPreparation();};
        spatialPage->onWorkbenchPageChanged=[this](ui::WorkbenchPage page){if(workbench&&tabs.getCurrentTabIndex()==1)workbench->presentPage(page);};
        roomCorrectionPage->onWorkbenchPageChanged=[this](ui::WorkbenchPage page){if(workbench&&tabs.getCurrentTabIndex()==2)workbench->presentPage(page);};
        spatialPage->trackingMonitor().requestTracker=[this](bool webcam,bool enable,auto completion){
            return optionsPage->getContent().trackerPreferences().requestTracker(webcam,enable,std::move(completion));
        };
        auto& monitor=spatialPage->trackingMonitor();
        auto& devices=optionsPage->getContent();
        monitor.attachPreferences(devices.trackerPreferences());
        devices.openTracking=[this]{if(workbench)workbench->go(ui::WorkbenchPage::tracking);};
        spatialPage->trackingMonitor().showPreferences=[this]{
            if(!workbench)return;
            workbench->go(ui::WorkbenchPage::tracking);
            spatialPage->trackingMonitor().openPreferences();
        };
        spatialPage->stereoMeasurement().useStudioResult=[this]
        {
            if(!workbench||playbackOutputs->editsLocked())return;
            if(auto source=spatialPage->stereoMeasurement().studioResult())
            {
                spatialPage->xtcOverview().stage(source,juce::String::fromUTF8("최근 양 귀 측정 · 4채널 BRIR"));
                workbench->go(ui::WorkbenchPage::xtc);
            }
        };
        workbench->openRoom=[this]{
            if(!playbackOutputs->editsLocked())
                ui::StudioModal::show(*workbench,studio::tr("자동 보정 마법사"),std::make_unique<studio::RoomPreview>());
        };
        workbench->openMaterials=[this]{showMaterials();};
        auto measure=[this]{if(workbench&&!playbackOutputs->editsLocked())workbench->openMeasurement();};
        roomCorrectionPage->measureRoom.onClick=measure;
        spatialPage->xtcOverview().openMeasurement=measure;
        workbench->resultAvailable=[this](ui::WorkbenchPage page)
        {
            using P=ui::WorkbenchPage;
            if(page==P::binauralMeasurement)return bool(spatialPage->stereoMeasurement().studioResult());
            if(page==P::layoutMeasurement||page==P::omniLayoutMeasurement)
                return spatialPage->sweepMeasurement(false).canExportImpulseResponses();
            auto* omni=roomCorrectionPage->measurementPage->getContent().getOmnidirectionalMeasurementComponent();
            return page==P::roomMeasurement&&omni&&omni->canExportSelectedPaths();
        };
        workbench->openMeasuredXtc=[this](ui::WorkbenchPage page)
        {
            if(page==ui::WorkbenchPage::binauralMeasurement)spatialPage->stereoMeasurement().useStudioResult();
            else workbench->go(ui::WorkbenchPage::xtc);
        };
        spatialPage->xtcOverview().chooseResult=workbench->openMaterials;
        spatialPage->xtcOverview().onLoadError=[this](juce::String error){
            if(workbench)ui::StudioModal::showMessage(*workbench,studio::tr("BRIR WAV 가져오기 실패"),error);
        };
        workbench->readDockStatus=[this]{
            const auto state=workbenchDockStatus();
            if(optionsPage)
                optionsPage->getContent().trackerLink.setButtonText(juce::String::fromUTF8(
                    state.trackerReceiving?"머리 추적: 수신 중 · 설정 열기 →":
                    state.trackerEnabled?"머리 추적: 대기 · 설정 열기 →":"머리 추적: 꺼짐 · 설정 열기 →"));
            return state;
        };
        workbench->onRecovery=[this](PlaybackRecoveryAction action)
        {
            using A=PlaybackRecoveryAction;using S=RoutingComponent::PlaybackSetting;
            if(action==A::outputReview){workbench->showPlaybackOutputReview();mixPage->getContent().showOutputReview();return;}
            const auto setting=action==A::roomMeasurement?S::roomMeasurement:action==A::headphoneWornMeasurement?S::headphoneWornMeasurement:
                action==A::renderer?S::renderer:action==A::outputAssignments?S::outputAssignments:action==A::project?S::project:
                action==A::headphoneConnections?S::headphoneConnections:action==A::audioDevices?S::deviceBuffer:S::audioStatus;
            if(mixPage->getContent().onPlaybackSettingRequested)mixPage->getContent().onPlaybackSettingRequested(setting);
        };
        workbench->isDisconnectedReview=[] {return ux_lab::isReviewMode();};
        workbench->onNavigate=[this](const ui::WorkbenchDestination& destination)
        {
            const auto page=destination.preparationPrefix?ui::WorkbenchPage::timing:destination.page==ui::WorkbenchPage::subs
                ?ui::SignalWorkbench::outputSectionPage(destination.outputSection):destination.page;
            navigateWorkbench(page,true);
        };
        workbench->onReviewOutput=[this]
        {if(workbench)workbench->showPlaybackOutputReview();mixPage->getContent().showOutputReview();};
        addAndMakeVisible(*workbench);projectToolbar.toFront(false);
        failConstructionAt (ConstructionFailurePoint::afterWorkbenchAttached,
                            dynamic_cast<ProjectComponent*> (tabs.getTabContentComponent (4)));

        auto selectedIndex = mainViewState.selectedTopLevelTabIndex;
        if (mainViewState.topLevelTabLayoutVersion < 2 && selectedIndex >= 2)
            ++selectedIndex;
        // Resolve the new guide page without reinterpreting old optional Debug selections.
        selectedIndex=setupStartupTab(selectedIndex,mainViewState.topLevelTabLayoutVersion,setupPage->getContent().shouldOfferOnStartup(),tabs.getNumTabs());
        appStateStore.deferSelectedTopLevelTabState (currentTopLevelTabLayoutVersion, selectedIndex);
        tabs.setCurrentTabIndex (selectedIndex);
        workbench->reflectLegacyPage(selectedIndex);
        // Environment configuration is the neutral entry point. Restored Project
        // data still opens through its existing asynchronous owner below.
        workbench->go(ui::WorkbenchPage::playback);
        const juce::Component::SafePointer<RootTabbedContent> safe(this);
        juce::MessageManager::callAsync([safe]{if(!ux_lab::isReviewMode()&&safe&&safe->projectController)safe->projectController->openRecentProject();});
        constructionComplete = true;
#if defined(SPARC_GUARD_REVIEW_APP)
        if(ux_lab::isReviewMode() && juce::JUCEApplicationBase::getCommandLineParameterArray().contains("--project-dirty-review"))
        {
            dirtyReview=std::make_unique<ProjectPromptTestAccess>(*projectController,
                *dynamic_cast<ProjectComponent*>(tabs.getTabContentComponent(4)),audioEngine,
                spatialPage->spatialSession(),spatialPage->processComponent(),
                spatialPage->rendererControls(),*playbackOutputs,
                *roomCorrectionWorkspace,[this](ui::WorkbenchPage page){
                    workbench->go(page);
                    return workbench->currentPage();
                });
            if(!AudioEngineTestAccess::deviceReview())dirtyReview->checkPolish(*workbench,spatialPage->xtcOverview(),roomCorrectionPage->measureRoom);
        }
#endif
    }

    void configureMeasurementExports()
    {
        using F=measurement_ui::MeasurementExportFormat;
        std::vector<IrExportComponent::MeasurementExport> entries;
        const auto add=[&](const char* title,const char* description,auto ready,auto write)
        {
            entries.push_back({juce::String::fromUTF8(title),juce::String::fromUTF8(description),ready,write,{}});
        };
        const auto room=[this]{return roomCorrectionPage->measurementPage->getContent().getOmnidirectionalMeasurementComponent();};
        add("전지향성 · 선택한 측정 경로","방 측정에서 선택한 응답을 WAV와 측정 정보로 저장합니다.",
            [room]{return room()&&room()->canExportSelectedPaths();},[room]{if(auto* owner=room())owner->exportSelectedPaths();});
        const auto addStereo=[&](F format,const char* name,const char* description)
        {
            add(name,description,[this,format]{return spatialPage->stereoMeasurement().canExportMeasurementResult(format);},
                [this,format]{spatialPage->stereoMeasurement().exportMeasurementResult(format);});
        };
        addStereo(F::measurementSet,"프로세서 입력 · 선택한 경로","프로세서 입력·머리 추적에서 선택한 경로의 WAV와 측정 정보를 저장합니다.");
        addStereo(F::brir4Channel,"프로세서 입력 · 4채널 BRIR","FLL, FLR, FRL, FRR 순서의 4채널 BRIR WAV를 저장합니다.");
        addStereo(F::headTrackedBrirBundle,"프로세서 입력 · 머리 추적 BRIR","여러 머리 방향에서 측정한 응답을 한 묶음으로 저장합니다.");
        for(bool headphones:{false,true})
            add(headphones?"양이 · 헤드폰 측정 결과":"스피커·방 · 배치 측정 결과",
                headphones?"헤드폰 보정에서 측정한 응답을 저장합니다.":"Stereo·Quad 등 마지막 배치 측정의 BRIR 또는 전지향성 응답을 WAV와 위치 정보로 저장합니다.",
                [this,headphones]{return spatialPage->sweepMeasurement(headphones).canExportImpulseResponses();},
                [this,headphones]{spatialPage->sweepMeasurement(headphones).exportImpulseResponses();});
        exportPage->getContent().setMeasurementExports(std::move(entries));
    }
    void updateSetupReturnBanner()
    {
        // Presentation only. Snapshot/device work is deferred to the banner's
        // coalesced activation, never added to the tab-change callback.
        const bool show=setupPage&&tabs.getCurrentTabIndex()!=7&&setupPage->getContent().isEditorReturnActive();
        if(setupReturnBanner.isVisible()!=show){setupReturnBanner.setVisible(show);resized();}
        if(show)setupReturnBanner.activatePage();
    }

    void activateCurrentPage()
    {
        const auto index = tabs.getCurrentTabIndex();

        if (index == 0)
            triggerAsyncUpdate();
        else if (index == 1 && spatialPage != nullptr)
            spatialPage->activateCurrentPage();
        else if (index == 2 && roomCorrectionPage != nullptr)
            roomCorrectionPage->activateCurrentPage();
        else if (index == 3 && optionsPage != nullptr)
            optionsPage->getContent().activatePage();
        else if(index==6&&exportPage)exportPage->getContent().activatePage();
        else if(index==7&&setupPage)
        {setupPage->getContent().clearEditorReturnContext();setupPage->getContent().activatePage();}
    }

    ~RootTabbedContent() override
    {
        workbench.reset();
        setupReturnBanner.shutdown();
        if(setupPage)setupPage->getContent().onReturnContextChanged=nullptr;
        stopTimer();windowsInput.cancelCommit();windowsInput.onApplied=nullptr;
        headTrackingStartup.shutdown();
        projectController.reset();
        cancelPendingUpdate();
        if (mixPage != nullptr) {mixPage->getContent().readMeasurementOwner={};mixPage->getContent().removeChangeListener (this);}
    }
    void changeListenerCallback (juce::ChangeBroadcaster* source) override
    {
        if (mixPage != nullptr && source == &mixPage->getContent()
            && spatialPage != nullptr && spatialPage->onMixMatricesChanged)
            triggerAsyncUpdate();
    }
    void timerCallback() override
    {
        if(!waitingForStereoInput||!spatialPage||!audioEngine.isUsingVirtualAvrInput())
        {waitingForStereoInput=false;stopTimer();return;}
        if(audioEngine.getMeasurementSession().isMeasurementWorkflowBusy())return;
        const auto received=audioEngine.getVirtualAvrDiagnostics();
        if(received.connected&&received.receiving&&received.transport==SparcPcm&&received.channels==2)
        {
            auto& renderer=spatialPage->rendererControls();
            if(renderer.isEnabled()&&!renderer.isLoading())
            {
                waitingForStereoInput=false;stopTimer();
                // Observing PCM2 completes format feedback only.
            }
        }
    }
    void handleAsyncUpdate() override
    {
        if(spatialPage&&(!playbackOutputs||!playbackOutputs->busy()))spatialPage->synchroniseInputCount();
        if (mixPage != nullptr && spatialPage != nullptr
            && spatialPage->onMixMatricesChanged)
            spatialPage->onMixMatricesChanged();
    }

    SetupSnapshot setupSnapshot()
    {
        SetupSnapshot s;const auto d=audioEngine.getRealtimeAudioDiagnostics();const auto& state=playbackOutputs->state();const auto& bank=state.active();
        const auto accepted=audioEngine.getAcceptedSpatialState();const auto preparation=spatialPage->spatialSession().getPreparationStatus();
        s.locked=(projectController&&projectController->isBusy())||audioEngine.getMeasurementSession().isMeasurementWorkflowBusy();
        s.deviceReady=d.audioRunning&&d.outputRateReady;s.headphones=state.selected==PlaybackOutputType::headphones;
        const auto inputMode=audioEngine.getInputSourceMode();
        bool mat21Muted=false;
        if(audioEngine.isUsingVirtualAvrInput())
        {
            const auto input=audioEngine.getVirtualAvrDiagnostics();
            mat21Muted=input.mat21Muted();
            s.inputReady=input.connected&&!input.decodeRejected&&!input.renderBlocked;
            s.input=juce::String::fromUTF8(!input.connected?"SPARC Virtual AVR 연결 대기 중":
                mat21Muted?(input.mat21Test?"MAT 2.1 실험 · 지원하지 않는 신호 · 음소거":"MAT 2.1 음소거 · 실험 재생을 켜거나 다채널 PCM을 사용하세요."):
                input.decodeRejected?"입력 디코딩 실패 · 오디오 상태를 확인하세요.":
                input.renderBlocked?"렌더링 보류 · 오디오 상태에서 입력과 출력 설정을 확인하세요.":
                !input.receiving||!input.channels?"SPARC Virtual AVR 연결됨 · 오디오 신호 대기":
                input.transport==SparcMat21?(input.channels==32?"MAT 2.1 실험 · 7.1.4 + 객체 수신 중":input.channels==12?"MAT 2.1 실험 · 7.1.4 수신 중":"MAT 2.1 동기화 대기"):"SPARC Virtual AVR · 오디오 수신 중");
        }
        else if(inputMode==ProcessorInputSourceMode::filePlayer)
        {
            s.inputReady=d.audioRunning && audioEngine.fileInput().state()==BuiltinMultichannelPlayer::State::playing;
            s.input=juce::String::fromUTF8("파일 재생 · ")+juce::String(audioEngine.fileInput().channels())+"ch";
        }
        else if(inputMode==ProcessorInputSourceMode::physicalInput){s.inputReady=d.audioRunning&&audioEngine.getActiveInputChannelCount()>0;s.input=juce::String::fromUTF8 ("물리 입력: ")+juce::String(audioEngine.getActiveInputChannelCount())+juce::String::fromUTF8 ("채널");}
        else{const auto input=audioEngine.getLoopbackCaptureDiagnostics();s.inputReady=input.running&&input.sourceChannels>0;s.input=juce::String(audioEngine.isUsingPhysicalInput()?juce::String::fromUTF8 ("WASAPI 캡처: "):juce::String::fromUTF8 ("루프백: "))+input.deviceName;}
        const auto labels=playbackOutputs->outputLabels();const int count=(int)labels.size();
        s.connectionsReady=false;
        if(s.headphones)s.connectionsReady=bank.headphoneLeft>=0&&bank.headphoneRight>=0&&bank.headphoneLeft<count&&bank.headphoneRight<count&&bank.headphoneLeft!=bank.headphoneRight;
        else
        {
            bool any=false,missing=false;
            for(size_t i=0;i<state.layout.outputChannels.size();++i)if(state.layout.outputChannels[i].role==OutputRole::speaker)
            {any=true;missing|=(int)i>=count||!ui::hasSpeakerPosition(state.layout.outputChannels[i].speakerPosition);}
            s.connectionsReady=any&&!missing;
        }
        for(size_t i=0;i<state.layout.outputChannels.size();++i)
        {
            const auto role=state.layout.outputChannels[i].role;
            if((role==OutputRole::lfe&&bank.includeSubs)||(role==OutputRole::tr&&bank.includeTr))
                if((int)i>=count||(s.headphones&&((int)i==bank.headphoneLeft||(int)i==bank.headphoneRight)))s.connectionsReady=false;
        }
        s.connections=playbackOutputName(state.selected)+" / "+juce::String(count)+juce::String::fromUTF8 ("개 출력 사용 가능");
        if(s.headphones)s.connections+=" / L "+juce::String(bank.headphoneLeft+1)+", R "+juce::String(bank.headphoneRight+1);
        s.rendererReady=accepted.graph&&accepted.spatialEnabled&&!d.spatialTransitionActive&&!preparation.unappliedPluginState&&!preparation.preparing&&!preparation.loading&&!preparation.unappliedSettings&&!preparation.retryAvailable&&!d.spatialFaultCode
            &&((accepted.graph->design().configuration.destination==spatial::RenderDestination::headphones)==s.headphones);
        s.outputReviewed=bank.configured&&bank.correctionReviewed&&playbackOutputs->selectedRoutingInstalled()&&!d.playbackOutputHeld&&!d.spatialFaultCode&&!d.outputMatrixFaultCode&&!d.programSuppressed&&!audioEngine.isFixedRmsCalibrationPending();
        const auto presentation=spatialPage->playbackPresentation();s.installed=presentation.installedText;s.editing=presentation.changeText;
        s.output=playbackOutputs->status();s.next=!s.deviceReady?juce::String::fromUTF8 ("48 kHz로 실행 중인 출력 장치를 설정하세요"):!s.connectionsReady?juce::String::fromUTF8 ("청취할 출력 채널을 연결하세요"):!s.inputReady?juce::String::fromUTF8 ("재생할 신호 입력을 설정하세요"):!s.rendererReady?juce::String::fromUTF8 ("공간 처리 변경을 준비하고 적용하세요"):!s.outputReviewed?currentOutputHoldReason():juce::String::fromUTF8 ("설정 준비 완료 · 실제 소리는 따로 확인하세요");
        if(s.deviceReady&&s.connectionsReady&&mat21Muted)
            s.next=juce::String::fromUTF8("Windows 입력을 다채널 PCM으로 변경하고 재생을 다시 시작하세요.");
        return s;
    }

    bool handleShortcutKeyPress (const juce::KeyPress& key)
    {
        return workbench&&workbench->handleShortcut(key);
    }

    void requestClose(std::function<void()> close)
    {if(projectController)projectController->requestClose(std::move(close));}

    void resized() override
    {
        auto area=getLocalBounds();

        if(setupReturnBanner.isVisible())setupReturnBanner.setBounds(area.removeFromTop(setupReturnBanner.getPreferredHeight(getWidth())));
        else setupReturnBanner.setBounds({});
        projectToolbar.setBounds(area.getX(),area.getY(),std::max(1,area.getWidth()-430),ProjectToolbarComponent::height);
        if(workbench)workbench->setBounds(area);
    }

    void navigateWorkbench(ui::WorkbenchPage page,bool openEditor)
    {
        if(page==ui::WorkbenchPage::sourceMimo&&playbackOutputs->state().selected!=PlaybackOutputType::headphones)return;
        if(workbench&&workbench->hasInlineFeatureEditor()){workbench->go(page);return;}
        // An explicit outer route supersedes queued child navigation, including
        // aliases that share the correction tab. Activation remains coalesced.
        roomCorrectionPage->cancelWorkbenchNotification();
        if(page==ui::WorkbenchPage::debug){setDebugModeEnabled(true);return;}
        if(page==ui::WorkbenchPage::assignments)page=ui::WorkbenchPage::playback;
        mixPage->getContent().setWorkbenchInputMode(page==ui::WorkbenchPage::input);
        const int index=ui::SignalWorkbench::legacyPage(page);tabs.setCurrentTabIndex(index);
        if(index==1)spatialPage->showWorkbenchPage(page,openEditor);
        else if(index==2)
        {
            const bool outputMimo=page==ui::WorkbenchPage::outputMatrix && openEditor;
            roomCorrectionPage->showWorkbenchPage(page,openEditor && !outputMimo);
            if(outputMimo && !outputMimoOpenQueued)
            {
                outputMimoOpenQueued=true;
                juce::MessageManager::callAsync([safe=juce::Component::SafePointer<RootTabbedContent>(this)]
                {
                    if(!safe)return;
                    safe->outputMimoOpenQueued=false;
                    auto* shell=safe->workbench.get();
                    if(shell && shell->currentPage()==ui::WorkbenchPage::subs && shell->currentOutputSection()==2
                        && !shell->hasInlineFeatureEditor() && !safe->playbackOutputs->editsLocked()
                        && safe->playbackOutputs->state().selected==PlaybackOutputType::speakers)
                        safe->playbackOutputs->showMimoDesigner();
                });
            }
        }
        else if(page==ui::WorkbenchPage::input)mixPage->getContent().setInputMappingExpanded(true);
        else if(page==ui::WorkbenchPage::inputTone&&openEditor)mixPage->getContent().openInputToneEditor();
    }
    bool showReviewRoute(const juce::String& route)
    {
        if(ux_lab::isReviewMode()&&workbench&&route.startsWith("wave9-"))
        {
            if(route=="wave9-hrtf-modal")
            {
                if(!showReviewRoute("rev5-materials")||!materialModal)return false;
                auto* action=dynamic_cast<juce::Button*>(reviewVisibleControl(*materialModal,"studio.materials.4"));
                if(!action||!action->onClick)return false;
                action->onClick();
                return personalModal&&!personalModal->isOnDesktop()&&reviewVisibleControl(*personalModal,"studio.personal")!=nullptr;
            }
            return showReviewRoute("rev5-"+route.substring(6));
        }
        if(ux_lab::isReviewMode()&&workbench&&route.startsWith("rev5-"))
        {
            ui::StudioModal::dismissTop(*workbench);
            workbench->setDark(route.contains("dark"));
            if(route.startsWith("rev5-mode-"))
            {
                const auto value=route.fromFirstOccurrenceOf("rev5-mode-",false,false);
                if(value.length()!=1||!value.containsOnly("0123")||!showReviewRoute("spatial"))return false;
                const int mode=value.getIntValue();
                const auto button=[this](const juce::String& id){
                    return dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,id));
                };
                auto* shortcut=button("listening.quick."+juce::String(mode));
                if(!shortcut||!shortcut->onClick||!shortcut->isEnabled())return false;
                shortcut->onClick();
                spatialPage->rendererControls().keepReviewSelectionAsDraft();
                if(!shortcut->getToggleState())return false;
                const bool paths[][5]={{1,0,0,1,0},{1,1,1,1,0},{1,1,0,1,1},{1,1,1,1,1}};
                for(int i=0;i<5;++i)
                {
                    auto* step=button("workbench.flow."+juce::String(i));
                    if(!step||!step->onClick||bool(step->getProperties()["inPath"])!=paths[mode][i])return false;
                }
                return true;
            }
            if(route=="rev5-attached")
            {
                if(!showReviewRoute("xtc"))return false;
                std::array<std::vector<float>,4> channels;
                for(auto& ch:channels){ch.resize(128);ch[0]=.25f;}
                spatialPage->xtcOverview().stage(BrirData::createFromChannels("Review",48000,std::move(channels)),"Review BRIR.wav");
                workbench->refresh();
                auto* step=reviewVisibleControl(*workbench,"workbench.flow.1");
                return step&&step->getTitle().contains("Review BRIR.wav");
            }
            if(route=="rev5-materials"||route=="rev5-import")
            {
                if(!showReviewRoute("options"))return false;
                auto* b=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"workbench.flow.1"));
                if(!b||!b->onClick)return false;
                b->onClick();
                auto* root=materialModal.getComponent();
                if(!root||root->isOnDesktop()||root->getTopLevelComponent()!=workbench->getTopLevelComponent())return false;
                auto* picker=dynamic_cast<juce::Button*>(reviewVisibleControl(*root,"studio.materials.1"));
                if(!picker||picker->isOnDesktop())return false;
                if(route=="rev5-import")picker->onClick();
                return true;
            }
            if(route=="rev5-tracking"||route=="rev5-webcam")
            {
                if(!showReviewRoute("spatial")||reviewVisibleControl(*workbench,"workbench.tracker")
                   ||!reviewVisibleControl(*workbench,"workbench.space.material")||!showReviewRoute("options"))return false;
                auto* link=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"workbench.tracker"));
                if(!link||!link->onClick)return false;
                link->onClick();
                auto* choice=dynamic_cast<juce::ComboBox*>(reviewVisibleControl(*workbench,"tracking.source"));
                auto* fold=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"tracking.diagnostics"));
                if(!choice||!fold||!reviewVisibleControl(*workbench,"tracking.connect"))return false;
                fold->setToggleState(false,juce::sendNotificationSync);
                const bool webcam=route=="rev5-webcam";
                choice->setSelectedId(webcam?2:1,juce::sendNotificationSync);
                if(auto* v=spatialPage->trackingViewport())v->setViewPosition(0,0);
                return !reviewVisibleControl(*workbench,"head-tracking-monitor-source")&&
                       (reviewVisibleControl(*workbench,"head-tracking-monitor-landmarks")!=nullptr)==webcam;
            }
            if(route=="rev5-xtc-link")
            {
                if(!showReviewRoute("xtc"))return false;
                auto* link=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"workbench.xtc.mode"));
                if(!link||!link->isEnabled()||!link->onClick)return false;
                auto& renderer=spatialPage->rendererControls();
                const auto previous=ui::ListeningShortcuts::choice(renderer.listeningSelection());
                link->onClick();renderer.keepReviewSelectionAsDraft();
                return ui::ListeningShortcuts::choice(renderer.listeningSelection())==(previous==1||previous==2?3:2);
            }
            if(route=="rev5-channel-input")
            {
                if(!showReviewRoute("options"))return false;
                for(const auto& id:{juce::String("workbench.channels"),"workbench.function."+juce::String((int)ui::WorkbenchPage::input)})
                {
                    auto* b=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,id));
                    if(!b||!b->onClick||!b->isEnabled())return false;
                    b->onClick();
                }
                return workbench->currentPage()==ui::WorkbenchPage::input;
            }
            if(route=="rev5-tracking-scroll")
            {
                if(!showReviewRoute("tracking"))return false;
                auto* fold=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"tracking.diagnostics"));
                if(!fold)return false;
                fold->setToggleState(true,juce::sendNotificationSync);
                auto* viewport=spatialPage->trackingViewport();
                if(!viewport||!viewport->getViewedComponent())return false;
                const auto maxScroll=viewport->getViewedComponent()->getHeight()-viewport->getViewHeight();
                const auto offset=std::min(380,maxScroll);
                if(offset<=0)return false;
                viewport->setViewPosition(0,offset);
                return viewport->getViewPositionY()==offset;
            }
            if(route=="rev5-mute")
            {
                if(!showReviewRoute("routing"))return false;
                auto* slider=dynamic_cast<juce::Slider*>(reviewControl(*workbench,"workbench.gain.0"));
                auto* mute=dynamic_cast<juce::Button*>(reviewControl(*workbench,"workbench.mute"));
                if(!slider||!mute||!mute->onClick||slider->getMinimum()!=-60.||slider->getMaximum()!=0.
                    ||std::abs(slider->valueToProportionOfLength(-30.)-.3)>1.e-6
                    ||slider->getTextFromValue(-60.)!=juce::String::fromUTF8("음소거"))return false;
                slider->setValue(-23.5,juce::sendNotificationSync);
                mute->onClick();
                if(!mute->getToggleState()||playbackOutputs->state().systemDb!=-60.)return false;
                mute->onClick();
                if(mute->getToggleState()||std::abs(playbackOutputs->state().systemDb+23.5)>.001)return false;
                mute->onClick();
                return mute->getToggleState()&&slider->getValue()==-60.;
            }
            if(route=="rev5-routing"&&playbackOutputs->state().systemDb<=-60.)
            {
                playbackOutputs->setLevel(0,0.);
                workbench->refresh();
            }
            if(route=="rev5-modal")
            {
                if(!showReviewRoute("routing"))return false;
                auto* modal=ui::StudioModal::showMessage(*workbench,juce::String::fromUTF8("출력 설정 확인"),
                    juce::String::fromUTF8("현재 프로젝트의 스피커 출력 배정을 적용할까요?"),
                    {juce::String::fromUTF8("적용"),juce::String::fromUTF8("취소")});
                return modal&&modal->isVisible()&&!modal->isOnDesktop()
                    &&modal->getTopLevelComponent()==workbench->getTopLevelComponent();
            }
            const auto checkFold=[this](const char* id)
            {
                auto* b=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,id));
                if(!b||b->getToggleState())return false;
                b->setToggleState(true,juce::sendNotificationSync);
                const bool open=b->getToggleState();
                b->setToggleState(false,juce::sendNotificationSync);
                return open&&!b->getToggleState();
            };
            if(route=="rev5-xtc"||route=="rev5-xtc-dark")
            {
                if(!showReviewRoute("xtc")||!checkFold("studio.xtc.expert"))return false;
                if(juce::JUCEApplication::getCommandLineParameterArray().contains("--phase6-review"))
                {
                    auto* combo=dynamic_cast<juce::ComboBox*>(reviewVisibleControl(*workbench,"studio.xtc.generator"));
                    if(!combo||combo->getNumItems()!=3)return false;
                    combo->setSelectedItemIndex(2,juce::sendNotificationSync);
                    auto* tracking=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"studio.xtc.tracking"));
                    if(!tracking)return false;
                    for(int mode:{1,0})
                    {
                        auto* seat=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"studio.xtc.seat."+juce::String(mode)));
                        if(!seat||!seat->onClick)return false;
                        seat->onClick();
                        for(bool on:{true,false})
                        {
                            tracking->setToggleState(on,juce::sendNotificationSync);
                            if(!seat->getToggleState()||tracking->getToggleState()!=on)return false;
                        }
                    }
                    return combo->getText()=="SPARC XTC";
                }
                return true;
            }
            const auto compactMic=[this]{
                auto* device=reviewVisibleControl(*workbench,"measurement-microphone-device");
                return device&&device->getParentComponent()&&device->getParentComponent()->getHeight()==device->getHeight()
                    &&!reviewVisibleControl(*workbench,"measurement-microphone-status");
            };
            if(route=="rev5-omni")return showReviewRoute("measurement")&&compactMic();
            if(route=="rev5-sequential"){workbench->go(ui::WorkbenchPage::omniLayoutMeasurement);return workbench->currentPage()==ui::WorkbenchPage::omniLayoutMeasurement;}
            if(route=="rev5-siso-return")
            {
                auto* button=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"workbench.method.0"));
                if(!button||!button->isEnabled()||!button->onClick)return false;
                // Closing the MIMO editor is asynchronous. Capture after the normal review settle period.
                button->onClick();
                return true;
            }
            if(route=="rev5-mimo")
            {
                if(workbench->hasInlineFeatureEditor())return workbench->currentOutputSection()==2;
                if(!showReviewRoute("rc"))return false;
                auto* button=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"room.support.design"));
                if(!button||!button->isEnabled()||!button->onClick)return false;
                button->onClick();
                return workbench->currentOutputSection()==2;
            }
            if(route=="rev5-measurement")return showReviewRoute("binaural")&&compactMic();
            if(route.startsWith("rev5-spatial"))
            {
                if(!showReviewRoute("spatial"))return false;
                const auto angle=route.endsWith("top")?1:route.endsWith("front")?2:route.endsWith("side")?3:0;
                return audioEngine.getNextGenDspSettings().bits()==15u&&spatialPage->rendererControls().reviewRoomAngle(angle);
            }
            if(route=="rev5-rc")
            {
                if(!showReviewRoute("rc"))return false;
                auto* low=dynamic_cast<juce::Slider*>(reviewVisibleControl(*workbench,"stageLowFrequency"));
                auto* high=dynamic_cast<juce::Slider*>(reviewVisibleControl(*workbench,"stageHighFrequency"));
                auto* hardware=reviewVisibleControl(*workbench,"stageHardwareOutputs");
                auto* plot=reviewVisibleControl(*workbench,"stageResponsePlot");
                if(hardware&&juce::JUCEApplication::getCommandLineParameterArray().contains("--phase6-review"))
                    if(auto* page=hardware->findParentComponentOfClass<StagedRoomCorrectionComponent>())
                        StagedRoomCorrectionTestAccess::preview(*page);
                return low&&high&&low->getValue()==20.&&high->getValue()==20000.
                    &&low->getTextFromValue(low->getValue())=="20 Hz"&&high->getTextFromValue(high->getValue())=="20,000 Hz"
                    &&high->getValueFromText("20,000 Hz")==20000.&&high->getValueFromText("18000 Hz")==18000.
                    &&hardware&&plot&&!hardware->getBounds().intersects(plot->getBounds())&&plot->getHeight()>=344 && plot->getWidth()>hardware->getWidth()*2
                    &&reviewVisibleControl(*workbench,"room.support.design");
            }
            if(route=="rev5-devices")
            {
                if(!showReviewRoute("options"))return false;
                auto* fold=dynamic_cast<juce::Button*>(reviewVisibleControl(*workbench,"studio.devices.expert"));
                if(!fold)return false;
                fold->setToggleState(false,juce::sendNotificationSync);
                return true;
            }
            return showReviewRoute(route.substring(5));
        }
        if(ux_lab::isReviewMode()&&workbench&&route.startsWith("studio-"))
        {
            workbench->setDark(route!="studio-light");
            if(route=="studio-dark"||route=="studio-light")return showReviewRoute("playback");
            if(!showReviewRoute("spatial"))return false;
            auto& renderer=spatialPage->rendererControls();
            auto* toggle=dynamic_cast<juce::Button*>(reviewControl(renderer,"renderer.switchRoom"));
            if(!toggle)return false;
            toggle->setToggleState(route=="studio-source",juce::sendNotificationSync);
            return true;
        }
        if(route=="source-mimo-visible-check"&&ux_lab::isReviewMode()&&workbench)
        {
            const auto editRevision=spatialPage->spatialSession().editRevision(),outputRevision=playbackOutputs->revision(),routingRevision=audioEngine.getRoutingRevision();
            if(playbackOutputs->state().selected!=PlaybackOutputType::headphones)
            {
                const auto previous=workbench->currentPage();
                workbench->go(ui::WorkbenchPage::sourceMimo);
                workbench->presentPage(ui::WorkbenchPage::sourceMimo);
                const bool passed=workbench->currentPage()==previous&&!workbench->hasInlineFeatureEditor()
                    &&spatialPage->spatialSession().editRevision()==editRevision&&playbackOutputs->revision()==outputRevision
                    &&audioEngine.getRoutingRevision()==routingRevision;
                juce::var result(new juce::DynamicObject());result.getDynamicObject()->setProperty("passed",passed);
                result.getDynamicObject()->setProperty("speakerRouteRejected",passed);
                result.getDynamicObject()->setProperty("actualSharedEditorVisible",false);
                getTopLevelComponent()->getProperties().set("uxLabSourceMimoVisible",result);
                if(reviewAuxiliaryChecksPending)
                {
                    reviewAuxiliaryChecksPending=false;reviewSourceMimoVisible=false;reviewSourceMimoSpeakerRejected=passed;
                    reviewNavigate(reviewRouteOriginal);
                    publishReviewRouteResult(passed&&reviewReportContext&&reviewMeasurementNarrow?"passed":"failed");
                }
                return passed;
            }
            // Follow the same navigation as the sidebar. No extra click or layout call.
            workbench->go(ui::WorkbenchPage::sourceMimo);
            const juce::Component::SafePointer<RootTabbedContent> safe(this);
            juce::MessageManager::callAsync([safe,editRevision,outputRevision,routingRevision]
            {
                if(!safe||!safe->workbench)return;
                auto* host=safe->workbench->sharedInlineFeatureHost();auto* editor=host?host->currentEditor():nullptr;
                bool ancestors=editor!=nullptr;
                for(auto* component=editor;component&&component!=safe->workbench.get();component=component->getParentComponent())ancestors=ancestors&&component->isVisible();
                const bool opened=host&&host->active()&&editor&&editor->getComponentID()=="spatial.sourceMimo.panel"
                    &&ancestors&&!safe->tabs.isVisible()&&reviewControl(*editor,"mimo.designer")!=nullptr;
                auto* back=host?dynamic_cast<juce::Button*>(reviewControl(*host,"feature.inlineEditor.back")):nullptr;
                const bool persistent=host&&back&&!back->isVisible()&&host->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                juce::MessageManager::callAsync([safe,opened,persistent,editRevision,outputRevision,routingRevision]
                {
                    if(!safe||!safe->workbench)return;
                    auto* host=safe->workbench->sharedInlineFeatureHost();safe->workbench->resized();
                    const bool passed=opened&&persistent&&host&&host->active()&&!safe->tabs.isVisible()&&safe->workbench->currentPage()==ui::WorkbenchPage::sourceMimo
                        &&safe->spatialPage->spatialSession().editRevision()==editRevision&&safe->playbackOutputs->revision()==outputRevision
                        &&safe->audioEngine.getRoutingRevision()==routingRevision;
                    juce::var result(new juce::DynamicObject());result.getDynamicObject()->setProperty("passed",passed);
                    result.getDynamicObject()->setProperty("actualSharedEditorVisible",opened);result.getDynamicObject()->setProperty("rootEditorRetained",persistent&&host&&host->active());
                    safe->getTopLevelComponent()->getProperties().set("uxLabSourceMimoVisible",result);
                    if(safe->reviewAuxiliaryChecksPending)
                    {
                        safe->reviewAuxiliaryChecksPending=false;
                        safe->reviewSourceMimoVisible=passed;
                        safe->reviewSourceMimoSpeakerRejected=false;
                        safe->reviewNavigate(safe->reviewRouteOriginal);
                        safe->publishReviewRouteResult(passed&&safe->reviewReportContext&&safe->reviewMeasurementNarrow?"passed":"failed");
                    }
                });
            });
            return true;
        }
        if(route=="xtc-report-context-check"&&ux_lab::isReviewMode()&&workbench)
        {
            spatial::SpatialConfiguration speaker;speaker.destination=spatial::RenderDestination::speakers;speaker.field.enabled=true;
            auto headphone=speaker;headphone.destination=spatial::RenderDestination::headphones;
            auto installed=headphone;installed.rendererMode=spatial::RendererMode::spatial;installed.stereoListening=true;
            installed.headphoneRoom.mode=1;installed.headphoneRoom.useSpeakerGenerator=true;
            const auto physical=xtcReportPresentation(speaker,&installed,true,"virtual sentinel",false);
            const auto absent=xtcReportPresentation(headphone,&speaker,true,"physical sentinel",false);
            const auto disabled=xtcReportPresentation(headphone,&installed,false,"virtual sentinel",false);
            const auto matching=xtcReportPresentation(headphone,&installed,true,"exact installed virtual sentinel",true);
            const bool passed=physical.physical&&!absent.physical&&!absent.installedVirtual&&!absent.text.contains("physical sentinel")
                &&!disabled.installedVirtual&&matching.installedVirtual&&matching.text.contains("exact installed virtual sentinel")
                &&matching.text.contains(juce::String::fromUTF8("\ubbf8\uc801\uc6a9"));
            juce::var receipt(new juce::DynamicObject());receipt.getDynamicObject()->setProperty("passed",passed);
            receipt.getDynamicObject()->setProperty("speakerFieldUsesPhysical",physical.physical);
            receipt.getDynamicObject()->setProperty("headphoneRejectsForeignOrDisabled",!absent.installedVirtual&&!disabled.installedVirtual);
            receipt.getDynamicObject()->setProperty("installedReportExact",matching.text.contains("exact installed virtual sentinel"));
            getTopLevelComponent()->getProperties().set("uxLabXtcReportContext",receipt);
            reviewNavigate(ui::WorkbenchPage::analysis);return passed;
        }
        if(route=="source-prefix"&&ux_lab::isReviewMode()&&workbench)
        {
            ++reviewRouteGeneration;navigateWorkbench(ui::WorkbenchPage::timing,true);
            workbench->presentPage(ui::WorkbenchPage::source);workbench->refresh();return true;
        }
        if(route=="workbench-route-context-check")
        {
            if(!ux_lab::isReviewMode()||!workbench)return false;
            ++reviewRouteGeneration;reviewRouteStep=0;reviewRouteSteps.clear();reviewRouteOriginal=workbench->currentPage();
            reviewNavigate(ui::WorkbenchPage::setup);
            setupPage->getContent().onAction(SetupAction::playback);
            const bool setupStayed = workbench->currentPage()==ui::WorkbenchPage::setup && tabs.getCurrentTabIndex()==7;
            const auto tabCount=tabs.getNumTabs();
            const bool previouslyExpanded=statusPage->isAdvancedExpanded();
            handleTerminalCommand("debug on");
            const bool diagnosticsOpened=workbench->currentPage()==ui::WorkbenchPage::audioStatus && statusPage->isAdvancedExpanded();
            handleTerminalCommand("debug off");
            const bool diagnosticsClosed=!statusPage->isAdvancedExpanded() && tabs.getNumTabs()==tabCount;
            statusPage->setAdvancedExpanded(previouslyExpanded);
            if(!setupStayed || !diagnosticsOpened || !diagnosticsClosed)
            {
                reviewNavigate(reviewRouteOriginal);
                publishReviewRouteResult("failed");
                return false;
            }
            reviewAuxiliaryChecksPending=reviewReportContext=reviewSourceMimoVisible=reviewSourceMimoSpeakerRejected=reviewMeasurementNarrow=false;
            reviewRouteNotifications=roomCorrectionPage->workbenchNotificationCount;
            publishReviewRouteResult("pending");reviewNavigate(ui::WorkbenchPage::assignments);
            queueReviewRouteStep();return true;
        }
        ++reviewRouteGeneration;
        using P=ui::WorkbenchPage;
        const std::pair<const char*,P> routes[]={{"binaural",P::binauralMeasurement},{"routing",P::playback},{"home",P::renderer},{"setup",P::setup},{"playback",P::playback},{"input",P::input},{"content-eq",P::inputTone},
            {"peaks",P::peaks},
            {"spatial",P::renderer},{"xtc",P::xtc},{"xtc-report",P::analysis},{"source-mimo",P::sourceMimo},{"lowband",P::subs},{"crossover",P::crossover},{"output-mimo",P::outputMatrix},{"assignments",P::assignments},{"measurement",P::roomMeasurement},{"tracking",P::tracking},{"rc",P::correction},
            {"project",P::project},{"export",P::exportIr},{"options",P::preferences},{"audio-status",P::audioStatus},
            {"spatial-measurement",P::layoutMeasurement},{"headphone-measurement",P::headphoneMeasurement},{"worn-measurement",P::wornMeasurement}};
        for(const auto& entry:routes)if(route==entry.first)
        {
            if(workbench && ux_lab::isReviewMode() && juce::JUCEApplication::getCommandLineParameterArray().contains("--rail-review"))
            {
                const auto destination=entry.second;
                // Disconnected comparison fixtures exercise each algorithm in
                // its real environment. Ordinary navigation never selects it.
                if(destination==P::sourceMimo||destination==P::outputMatrix||destination==P::xtc||destination==P::analysis)
                {
                    const auto environment=destination==P::sourceMimo?PlaybackOutputType::headphones:PlaybackOutputType::speakers;
                    if(playbackOutputs->state().selected!=environment)
                    {
                        playbackOutputs->select(environment);
                        workbench->refresh();
                    }
                    if(playbackOutputs->state().selected!=environment)return false;
                    // With no device the controller deliberately holds playback
                    // before renderer installation. Seed only this disconnected
                    // review draft, then test the real editor without applying it.
                    const auto rendererDestination=environment==PlaybackOutputType::headphones?spatial::RenderDestination::headphones:spatial::RenderDestination::speakers;
                    if(spatialPage->spatialSession().configuration().destination!=rendererDestination)
                    {
                        spatialPage->spatialSession().configuration().destination=rendererDestination;
                        spatialPage->rendererControls().refreshFromConfiguration();
                        workbench->refresh();
                    }
                }
                const bool matrix=destination==P::outputMatrix;
                const bool selected=matrix ? workbench->currentPage()==P::subs && workbench->currentOutputSection()==2
                                           : workbench->currentPage()==destination;
                const bool needsEditor=matrix || destination==P::inputTone || destination==P::sourceMimo;
                if(!selected || (needsEditor && !workbench->hasInlineFeatureEditor()))
                    workbench->go(destination);
                // Like ordinary offscreen routes below, rail previews have
                // no visible dock timer, even if the environment was unchanged.
                workbench->refresh();
                if(destination==P::sourceMimo)return workbench->currentPage()==P::sourceMimo;
                return true;
            }
            if(workbench&&entry.second==P::sourceMimo)
            {
                if(workbench->currentPage()!=P::sourceMimo||!workbench->hasInlineFeatureEditor())workbench->go(P::sourceMimo);
                return workbench->currentPage()==P::sourceMimo;
            }
            navigateWorkbench(entry.second,false);
            if(entry.second==P::setup&&setupPage)setupPage->getContent().activatePage();
            if(workbench)
            {
                workbench->presentPage(entry.second);
                // Offscreen windows have no visible-page timer. Consume the
                // real cached owners once rather than capturing empty labels.
                if(ux_lab::isReviewMode())workbench->refresh();
            }
            return true;
        }return false;
    }
private:
    bool outputMimoOpenQueued=false;
    void reviewNavigate(ui::WorkbenchPage page)
    {navigateWorkbench(page,false);workbench->presentPage(page);}
    void publishReviewRouteResult(const juce::String& status)
    {
        juce::var result(new juce::DynamicObject());auto* o=result.getDynamicObject();
        o->setProperty("status",status);o->setProperty("steps",reviewRouteSteps);
        o->setProperty("childNotifications",(juce::int64)(roomCorrectionPage->workbenchNotificationCount-reviewRouteNotifications));
        o->setProperty("xtcReportContext",reviewReportContext);o->setProperty("sourceMimoVisibleAndBack",reviewSourceMimoVisible);
        o->setProperty("sourceMimoSpeakerRejected",reviewSourceMimoSpeakerRejected);
        o->setProperty("sourceMimoEnvironmentGate",reviewSourceMimoVisible||reviewSourceMimoSpeakerRejected);
        o->setProperty("measurementNarrow",reviewMeasurementNarrow);o->setProperty("measurementNarrowSteps",reviewMeasurementSteps);
        getTopLevelComponent()->getProperties().set("uxLabWorkbenchRouteContext",result);
    }
    void queueReviewRouteStep()
    {
        const juce::Component::SafePointer<RootTabbedContent> safe(this);
        const auto generation=reviewRouteGeneration;
        juce::MessageManager::callAsync([safe,generation]{if(safe&&ux_lab::isReviewMode()&&safe->reviewRouteGeneration==generation)safe->advanceReviewRouteCheck();});
    }
    static juce::Component* reviewControl(juce::Component& component,const juce::String& id,int depth=0)
    {
        if(component.getComponentID()==id)return &component;
        if(depth<4)for(auto* child:component.getChildren())if(auto* found=reviewControl(*child,id,depth+1))return found;
        return nullptr;
    }
    static juce::Component* reviewVisibleControl(juce::Component& component,const juce::String& id)
    {
        if(!component.isVisible())return nullptr;
        if(component.getComponentID()==id)return &component;
        // JUCE's owned child hierarchy is acyclic. Room's nested owner must
        // not disappear from the oracle because it has more layout wrappers.
        for(auto* child:component.getChildren())if(auto* found=reviewVisibleControl(*child,id))return found;
        return nullptr;
    }
    struct NarrowMeasurementReview
    {
        juce::Point<int> originalSize,originalPosition;
        ui::WorkbenchPage originalPage=ui::WorkbenchPage::playback;
        int originalSection=-1;
        std::uint64_t generation=0,editRevision=0,outputRevision=0,routingRevision=0;
        size_t index=0;bool passed=true;
    };
    void reviewNarrowMeasurementRoutes()
    {
        auto state=std::make_shared<NarrowMeasurementReview>();
        state->originalSize={getWidth(),getHeight()};state->originalPage=workbench->currentPage();
        state->originalSection=workbench->currentOutputSection();state->generation=reviewRouteGeneration;
        if(auto* outer=dynamic_cast<juce::Viewport*>(reviewControl(*workbench,"workbench.bodyViewport")))
            state->originalPosition=outer->getViewPosition();
        state->editRevision=spatialPage->spatialSession().editRevision();
        state->outputRevision=playbackOutputs->revision();state->routingRevision=audioEngine.getRoutingRevision();
        reviewMeasurementSteps.clear();setSize(860,620);resized();
        advanceNarrowMeasurementReview(state,0);
    }
    void advanceNarrowMeasurementReview(const std::shared_ptr<NarrowMeasurementReview>& state,int phase)
    {
        if(!ux_lab::isReviewMode()||state->generation!=reviewRouteGeneration||!workbench)return;
        using P=ui::WorkbenchPage;
        const P pages[]={P::roomMeasurement,P::wornMeasurement,P::layoutMeasurement,P::binauralMeasurement,P::headphoneMeasurement,P::omniLayoutMeasurement};
        const char* names[]={"room","headphone-worn SUB","layout","binaural","headphone","omni-layout"};
        const auto i=state->index;
        if(phase<2)
        {
            if(phase==0)
            {
                // Exercise the controls a person sees, including each family's
                // secondary choice, before checking the real mounted owner.
                const P family=i==0||i==5?P::roomMeasurement:P::binauralMeasurement;
                auto* entry=dynamic_cast<juce::Button*>(reviewControl(*workbench,"workbench.function."+juce::String((int)family)));
                if(entry&&entry->onClick)entry->onClick();else state->passed=false;
                {
                    auto* target=dynamic_cast<juce::ComboBox*>(reviewControl(*workbench,"workbench.measurement.target"));
                    auto* method=dynamic_cast<juce::ComboBox*>(reviewControl(*workbench,"workbench.measurement.outputMethod"));
                    if(target&&method&&target->isVisible()&&method->isVisible()==(family==P::roomMeasurement))
                    {
                        target->setSelectedId(i==1?3:i==4?2:i==3?4:1,juce::sendNotificationSync);
                        if(family==P::roomMeasurement)method->setSelectedId(i==5?2:1,juce::sendNotificationSync);
                    }
                    else state->passed=false;
                }
                workbench->resized();
            }
            // Normal visibility/activation handlers may post the reviewed
            // owner's next coalesced update. Observe after that message turn;
            // never pump the process-wide event loop or scan another device.
            const juce::Component::SafePointer<RootTabbedContent> safe(this);
            juce::MessageManager::callAsync([safe,state,phase]
            {if(safe)safe->advanceNarrowMeasurementReview(state,phase+1);});
            return;
        }
        auto* outer=dynamic_cast<juce::Viewport*>(reviewControl(*workbench,"workbench.bodyViewport"));
        const bool shellFits=outer&&workbench->currentPage()==pages[i]&&workbench->getWidth()==860&&tabs.getWidth()==outer->getWidth()
            &&tabs.getHeight()==outer->getHeight()&&!outer->getHorizontalScrollBar().isVisible()
            &&!outer->getVerticalScrollBar().isVisible();
        bool headphoneFirstOutputVisible=true;juce::Array<juce::var> headphoneDefaultOutputs;
        if(i==4)
        {
            // Observe normal entry before the reachability probes below scroll
            // the owner. A field reachable only after scrolling is not a pass.
            headphoneFirstOutputVisible=false;
            for(const auto* id:{"measurement.layout.route.FL","measurement.layout.route.FR"})
            {
                auto* control=reviewVisibleControl(tabs,id);
                auto* viewport=control?control->findParentComponentOfClass<juce::Viewport>():nullptr;
                auto* content=viewport?viewport->getViewedComponent():nullptr;
                const auto bounds=content&&control?content->getLocalArea(control,control->getLocalBounds()):juce::Rectangle<int>{};
                bool ancestors=control!=nullptr,reachesTabs=false;
                for(auto* parent=control;parent;parent=parent->getParentComponent())
                {
                    ancestors=ancestors&&parent->isVisible()&&parent->getLocalBounds().contains(parent->getLocalArea(control,control->getLocalBounds()));
                    if(parent==&tabs){reachesTabs=true;break;}
                }
                const bool visible=control&&viewport&&viewport!=outer&&content&&content->isParentOf(control)
                    &&!bounds.isEmpty()&&viewport->getViewPositionY()==0&&viewport->getViewArea().contains(bounds)&&ancestors&&reachesTabs;
                if(juce::String(id)=="measurement.layout.route.FL")headphoneFirstOutputVisible=visible;
                juce::var entry(new juce::DynamicObject());auto* value=entry.getDynamicObject();
                value->setProperty("id",id);value->setProperty("fullyVisibleAtDefaultScroll",visible);
                value->setProperty("bounds",bounds.toString());value->setProperty("initialView",viewport?viewport->getViewArea().toString():juce::String{});
                value->setProperty("scrollY",viewport?viewport->getViewPositionY():-1);
                headphoneDefaultOutputs.add(entry);
            }
        }
        bool controlsReachable=true,localStatusFits=true;juce::Array<juce::var> controls;
        std::vector<std::pair<juce::Component::SafePointer<juce::Viewport>,juce::Point<int>>> positions;
        // Studio replaced the expert fold with two separate screens. Visit
        // both through navigation only, without starting a hardware capture.
        const bool studio=i==0||i==3;
        const char* standardIds[]={"measurement.setup.title","measurement.capture.title","measurement.review.title",
            "measurement.capture.start","measurement.capture.stop","measurement.capture.state"};
        const char* studioIds[]={"studio.sweep.settings","studio.sweep.levelCheck","studio.sweep.state","studio.sweep.next",
            "studio.sweep.band","studio.sweep.start","studio.sweep.state","studio.sweep.back"};
        const auto probe=[&](const char* id)
        {
            auto* control=reviewVisibleControl(tabs,id);
            const bool ownerMatched=i==0
                ?roomCorrectionPage->measurementPage&&control
                    &&control->getParentComponent()==&roomCorrectionPage->measurementPage->getContent()
                    &&roomCorrectionPage->measurementTabs&&roomCorrectionPage->measurementTabs->roomSelected()
                    &&roomCorrectionPage->tabs.getCurrentTabIndex()==1
                :i!=3||tabs.getCurrentTabIndex()==1;
            bool visibleToTabs=control!=nullptr,reachesTabs=false;
            for(auto* parent=control;parent;parent=parent->getParentComponent())
            {
                visibleToTabs=visibleToTabs&&parent->isVisible();
                if(parent==&tabs){reachesTabs=true;break;}
            }
            visibleToTabs=visibleToTabs&&reachesTabs;
            auto* viewport=control?control->findParentComponentOfClass<juce::Viewport>():nullptr;
            auto* content=viewport?viewport->getViewedComponent():nullptr;
            const bool nonOuterViewport=viewport&&viewport!=outer;
            const bool contentOwnsControl=content&&control&&content->isParentOf(control);
            const auto initialView=viewport?viewport->getViewArea():juce::Rectangle<int>{};
            bool reachable=ownerMatched&&visibleToTabs&&control&&nonOuterViewport&&contentOwnsControl
                &&!control->getBounds().isEmpty()&&control->getHeight()<=viewport->getMaximumVisibleHeight();
            juce::Rectangle<int> bounds=contentOwnsControl?content->getLocalArea(control,control->getLocalBounds()):juce::Rectangle<int>{};
            if(reachable)
            {
                if(std::none_of(positions.begin(),positions.end(),[viewport](const auto& item){return item.first.getComponent()==viewport;}))
                    positions.push_back({viewport,viewport->getViewPosition()});
                bounds=content->getLocalArea(control,control->getLocalBounds());
                reachable=content->getLocalBounds().contains(bounds)&&bounds.getX()>=0
                    &&bounds.getRight()<=viewport->getMaximumVisibleWidth();
                viewport->setViewPosition(0,bounds.getY());
                reachable=reachable&&viewport->getViewArea().contains(bounds)&&!viewport->getHorizontalScrollBar().isVisible();
                if(juce::String(id).endsWith(".state"))
                    if(auto* label=dynamic_cast<juce::Label*>(control))
                    {
                        const auto border=label->getBorderSize();
                        const auto required=ui::calculateTextHeight(label->getText(),(float)std::max(1,label->getWidth()-border.getLeftAndRight()),
                            label->getFont(),ui::textColour())+border.getTopAndBottom();
                        localStatusFits=localStatusFits&&required<=label->getHeight();
                    }
            }
            controlsReachable=controlsReachable&&reachable;
            juce::var entry(new juce::DynamicObject());entry.getDynamicObject()->setProperty("id",id);
            entry.getDynamicObject()->setProperty("reachable",reachable);entry.getDynamicObject()->setProperty("bounds",bounds.toString());
            entry.getDynamicObject()->setProperty("foundVisible",visibleToTabs);
            entry.getDynamicObject()->setProperty("actualOwnerMatched",ownerMatched);
            entry.getDynamicObject()->setProperty("nonOuterViewport",nonOuterViewport);
            entry.getDynamicObject()->setProperty("contentOwnsControl",contentOwnsControl);
            entry.getDynamicObject()->setProperty("controlBounds",control?control->getBounds().toString():juce::String{});
            entry.getDynamicObject()->setProperty("viewportBounds",viewport?viewport->getBounds().toString():juce::String{});
            entry.getDynamicObject()->setProperty("contentBounds",content?content->getBounds().toString():juce::String{});
            entry.getDynamicObject()->setProperty("initialView",initialView.toString());
            entry.getDynamicObject()->setProperty("probedView",viewport?viewport->getViewArea().toString():juce::String{});
            controls.add(entry);
            if(studio&&(juce::String(id)=="studio.sweep.next"||juce::String(id)=="studio.sweep.back"))
            {
                auto* button=dynamic_cast<juce::Button*>(control);
                if(reachable&&button&&button->isEnabled()&&button->onClick)button->onClick();
                else controlsReachable=false;
            }
        };
        if(studio)
        {
            for(const auto* id:studioIds)probe(id);
            controlsReachable=controlsReachable&&reviewVisibleControl(tabs,"studio.sweep.next")
                &&!reviewVisibleControl(tabs,"studio.sweep.start");
        }
        else for(const auto* id:standardIds)probe(id);
        for(auto& position:positions)if(position.first)position.first->setViewPosition(position.second);
        const bool rowPassed=shellFits&&controlsReachable&&localStatusFits&&headphoneFirstOutputVisible;
        juce::var row(new juce::DynamicObject());auto* object=row.getDynamicObject();
        object->setProperty("page",names[i]);object->setProperty("passed",rowPassed);
        object->setProperty("topTab",tabs.getCurrentTabIndex());object->setProperty("roomParentTab",roomCorrectionPage->tabs.getCurrentTabIndex());
        object->setProperty("roomSelected",roomCorrectionPage->measurementTabs&&roomCorrectionPage->measurementTabs->roomSelected());
        object->setProperty("shellFits",shellFits);object->setProperty("localStatusFits",localStatusFits);
        object->setProperty("headphoneFirstOutputVisible",headphoneFirstOutputVisible);
        object->setProperty("headphoneDefaultOutputs",headphoneDefaultOutputs);
        object->setProperty("controls",controls);reviewMeasurementSteps.add(row);state->passed=state->passed&&rowPassed;
        if(++state->index<std::size(pages)){advanceNarrowMeasurementReview(state,0);return;}
        reviewNavigate(state->originalPage==P::subs?ui::SignalWorkbench::outputSectionPage(state->originalSection):state->originalPage);
        setSize(state->originalSize.x,state->originalSize.y);resized();
        if(auto* restoredViewport=dynamic_cast<juce::Viewport*>(reviewControl(*workbench,"workbench.bodyViewport")))restoredViewport->setViewPosition(state->originalPosition);
        reviewMeasurementNarrow=state->passed&&spatialPage->spatialSession().editRevision()==state->editRevision
            &&playbackOutputs->revision()==state->outputRevision&&audioEngine.getRoutingRevision()==state->routingRevision;
        reviewReportContext=showReviewRoute("xtc-report-context-check");
        reviewAuxiliaryChecksPending=true;
        if(!showReviewRoute("source-mimo-visible-check"))
        {reviewAuxiliaryChecksPending=false;publishReviewRouteResult("failed");}
    }
    void advanceReviewRouteCheck()
    {
        using P=ui::WorkbenchPage;
        const P expected[]={P::playback,P::subs,P::subs,P::correction,P::subs,P::project,P::subs};
        const P expectedOwner[]={P::playback,P::outputMatrix,P::subs,P::correction,P::outputMatrix,P::project,P::outputMatrix};
        const char* names[]={"initial assignments","programmatic output MIMO survives dispatch","manual SUB updates outer task","manual correction clears MIMO alias","stale child cannot replace newer MIMO alias","stale child cannot replace newer outer Project","output MIMO round trip"};
        const auto expectedPage=reviewRouteStep<7?expected[reviewRouteStep]:reviewRouteOriginal;
        const auto ownerPage=reviewRouteStep<7?expectedOwner[reviewRouteStep]:expectedPage;
        const auto notifications=roomCorrectionPage->workbenchNotificationCount-reviewRouteNotifications;
        const auto expectedNotifications=reviewRouteStep<2?0:reviewRouteStep==2?1:2;
        juce::String expectedTitle;for(const auto& destination:ui::workbenchDestinations())if(destination.page==expectedPage)expectedTitle=destination.title;
        if(expectedPage==P::project)expectedTitle=juce::String::fromUTF8("프로젝트");
        if(expectedPage==P::playback)expectedTitle=juce::String::fromUTF8("장치 · 입출력 배정");
        if(expectedPage==P::subs||expectedPage==P::correction)expectedTitle=juce::String::fromUTF8("룸 · 스피커 보정");
        if(expectedPage==P::wornMeasurement)expectedTitle=juce::String::fromUTF8("음향 측정");
        const auto* title=dynamic_cast<juce::Label*>(reviewControl(*workbench,"workbench.title"));
        auto expectedLeaf=expectedPage;
        switch(expectedPage)
        {
            case P::layoutMeasurement:case P::headphoneMeasurement:case P::wornMeasurement:
                expectedLeaf=P::binauralMeasurement;break;
            case P::omniLayoutMeasurement:expectedLeaf=P::roomMeasurement;break;
            default:break;
        }
        juce::String leafId="workbench.function."+juce::String((int)expectedLeaf);
        if(expectedPage==P::playback)leafId="workbench.playback.section.0";
        if(expectedPage==P::subs)
        {
            const auto section=ownerPage==P::outputMatrix?"2":"0";
            leafId=juce::String("workbench.lowband.section.")+section;
        }
        auto* task=dynamic_cast<juce::TextButton*>(reviewControl(*workbench,leafId));
        // This review oracle derives applicability independently from the
        // selected output bank. An unavailable retained route must preserve its
        // identity while exposing its reason and concealing irrelevant details.
        const auto& outputState=playbackOutputs->state();
        const bool headphones=outputState.selected==PlaybackOutputType::headphones;
        const bool hasSub=std::any_of(outputState.layout.outputChannels.begin(),outputState.layout.outputChannels.end(),
            [](const auto& output){return output.role==OutputRole::lfe;});
        bool expectedApplicable=true;
        if(expectedPage==P::headphone||expectedPage==P::sourceMimo)expectedApplicable=headphones;
        else if(expectedPage==P::source||expectedPage==P::timing)expectedApplicable=headphones||spatialPage->requiresBrirPreparation();
        else if(expectedPage==P::correction)expectedApplicable=!headphones;
        else if(expectedPage==P::subs)expectedApplicable=ownerPage==P::outputMatrix?!headphones:outputState.active().includeSubs&&hasSub;
        else if(expectedPage==P::crossover)expectedApplicable=outputState.active().includeSubs&&hasSub;
        const auto* reason=dynamic_cast<juce::Label*>(reviewControl(*workbench,"workbench.lowband.reason"));
        const bool taskEnabled=task&&task->isEnabled(),taskSelected=task&&task->getToggleState();
        const bool reasonVisible=reason&&reason->isVisible();
        const auto reasonText=task?task->getDescription():juce::String();
        const bool reasonAvailable=task&&reasonText.trim().isNotEmpty()&&task->getTooltip().contains(reasonText);
        const bool hostVisible=tabs.isVisible();
        const bool sectionIdentity=ownerPage!=P::outputMatrix||workbench->currentOutputSection()==2;
        const bool sectionOwnerMatches=ownerPage!=P::outputMatrix||roomCorrectionPage->tabs.getCurrentTabIndex()==4;
        const bool exclusiveToOtherOutput=!expectedApplicable&&(expectedPage==P::headphone||expectedPage==P::sourceMimo
            ||expectedPage==P::source||expectedPage==P::timing||expectedPage==P::correction||ownerPage==P::outputMatrix);
        // Output MIMO is a dedicated editor, not a second visible correction tab.
        // Programmatic dispatch deliberately leaves the editor closed. It must
        // show the status and a way back to the selected correction menu.
        auto* menu=dynamic_cast<juce::Button*>(reviewControl(*workbench,"workbench.menu.3"));
        auto* back=dynamic_cast<juce::Button*>(reviewControl(*workbench,"workbench.method.0"));
        const bool matrixPresentation=menu&&menu->isVisible()&&menu->getToggleState()
            &&back&&back->isVisible()&&back->isEnabled()&&!back->getBounds().isEmpty()
            &&!hostVisible&&reasonVisible&&reason->getText().trim().isNotEmpty()
            &&!workbench->hasInlineFeatureEditor();
        const bool canonical=expectedPage==P::project?task==nullptr:task&&(expectedApplicable
            ?taskEnabled&&taskSelected&&(ownerPage==P::outputMatrix
                ?!task->isVisible()&&matrixPresentation:task->isVisible())
            :!taskEnabled&&!hostVisible&&(exclusiveToOtherOutput?!task->isVisible():task->isVisible()&&reasonAvailable));
        const bool correctionActive=ui::SignalWorkbench::legacyPage(expectedPage)==2;
        const bool correctionAttached=roomCorrectionPage->getParentComponent()!=nullptr;
        const bool aliasControlsVisible=roomCorrectionPage->mimoDesign.isVisible()||roomCorrectionPage->openMeasurements.isVisible();
        // JUCE detaches an inactive tab. Its standalone presentation may then
        // restore local controls, but that detached page must remain invisible.
        const bool aliasesHidden=correctionActive
            ?correctionAttached&&ui::usesCanonicalNavigation(*roomCorrectionPage)&&!aliasControlsVisible
            :!correctionAttached&&!roomCorrectionPage->isVisible();
        const int roomTab = roomCorrectionPage->tabs.getCurrentTabIndex();
        const bool transferExpected = !correctionAttached || roomTab == 4 || roomTab == 6;
        const bool correctionFileActionsRetained = roomCorrectionPage->exportOutput.isVisible() == transferExpected
            && roomCorrectionPage->importOutput.isVisible() == transferExpected;
        const bool correctionOwnerMatches=expectedPage==P::correction
            ?playbackOutputs->state().selected==PlaybackOutputType::speakers&&roomCorrectionPage->tabs.getCurrentTabIndex()==4
            :expectedPage!=P::outputFilters||roomCorrectionPage->tabs.getCurrentTabIndex()==6;
        const bool familyCaptionMatches=expectedLeaf==P::binauralMeasurement
            ?task&&task->getButtonText()==juce::String::fromUTF8("양 귀 측정")
            :expectedLeaf!=P::roomMeasurement||(task&&task->getButtonText()==juce::String::fromUTF8("전지향성 측정"));
        const bool passed=workbench->currentPage()==expectedPage&&familyCaptionMatches
            &&title&&canonical&&title->getText()==expectedTitle
            &&ui::SignalWorkbench::legacyPage(expectedPage)==tabs.getCurrentTabIndex()
            &&notifications==(std::uint64_t)expectedNotifications&&aliasesHidden&&correctionFileActionsRetained&&correctionOwnerMatches&&sectionIdentity&&sectionOwnerMatches;
        juce::var step(new juce::DynamicObject());step.getDynamicObject()->setProperty("step",reviewRouteStep<7?names[reviewRouteStep]:"original route restored");step.getDynamicObject()->setProperty("passed",passed);step.getDynamicObject()->setProperty("actualTitle",title?title->getText():juce::String());step.getDynamicObject()->setProperty("actualTask",task?task->getButtonText():expectedTitle);step.getDynamicObject()->setProperty("nestedTab",roomCorrectionPage->tabs.getCurrentTabIndex());reviewRouteSteps.add(step);
        step.getDynamicObject()->setProperty("canonicalAliasesHidden",aliasesHidden);step.getDynamicObject()->setProperty("sectionIdentity",sectionIdentity);step.getDynamicObject()->setProperty("sectionOwnerMatches",sectionOwnerMatches);step.getDynamicObject()->setProperty("correctionFileActionsRetained",correctionFileActionsRetained);
        step.getDynamicObject()->setProperty("correctionOwnerMatches",correctionOwnerMatches);
        step.getDynamicObject()->setProperty("expectedApplicable",expectedApplicable);
        step.getDynamicObject()->setProperty("canonicalPredicatePassed",canonical);
        step.getDynamicObject()->setProperty("taskFound",task!=nullptr);
        step.getDynamicObject()->setProperty("taskVisible",task&&task->isVisible());
        step.getDynamicObject()->setProperty("matrixPresentation",matrixPresentation);
        step.getDynamicObject()->setProperty("taskEnabled",taskEnabled);step.getDynamicObject()->setProperty("taskSelected",taskSelected);
        step.getDynamicObject()->setProperty("reasonVisible",reasonVisible);step.getDynamicObject()->setProperty("reasonAvailable",reasonAvailable);step.getDynamicObject()->setProperty("reason",reasonText);
        step.getDynamicObject()->setProperty("hostVisible",hostVisible);
        step.getDynamicObject()->setProperty("actualPage",(int)workbench->currentPage());step.getDynamicObject()->setProperty("expectedPage",(int)expectedPage);
        step.getDynamicObject()->setProperty("legacyTab",tabs.getCurrentTabIndex());step.getDynamicObject()->setProperty("expectedLegacyTab",ui::SignalWorkbench::legacyPage(expectedPage));
        step.getDynamicObject()->setProperty("notifications",(juce::int64)notifications);step.getDynamicObject()->setProperty("expectedNotifications",expectedNotifications);
        step.getDynamicObject()->setProperty("headphones",headphones);step.getDynamicObject()->setProperty("includeSubs",outputState.active().includeSubs);step.getDynamicObject()->setProperty("hasSubAssignment",hasSub);
        step.getDynamicObject()->setProperty("correctionActive",correctionActive);step.getDynamicObject()->setProperty("correctionAttached",correctionAttached);step.getDynamicObject()->setProperty("aliasControlsVisible",aliasControlsVisible);
        if(!passed){publishReviewRouteResult("failed");return;}
        switch(reviewRouteStep++)
        {
            case 0:reviewNavigate(P::outputMatrix);break;
            case 1:roomCorrectionPage->tabs.setCurrentTabIndex(2);break;
            case 2:roomCorrectionPage->tabs.setCurrentTabIndex(4);break;
            case 3:roomCorrectionPage->tabs.setCurrentTabIndex(2);reviewNavigate(P::outputMatrix);break;
            case 4:roomCorrectionPage->tabs.setCurrentTabIndex(0);reviewNavigate(P::project);break;
            case 5:reviewNavigate(P::outputMatrix);break;
            case 6:reviewNavigate(reviewRouteOriginal);break;
            default:
                reviewNarrowMeasurementRoutes();
                return;
        }
        publishReviewRouteResult("pending");queueReviewRouteStep();
    }
    bool reviewAuxiliaryChecksPending=false,reviewReportContext=false,reviewSourceMimoVisible=false,reviewSourceMimoSpeakerRejected=false,reviewMeasurementNarrow=false;
    juce::Array<juce::var> reviewMeasurementSteps;
    int reviewRouteStep=0;juce::Array<juce::var> reviewRouteSteps;
    ui::WorkbenchPage reviewRouteOriginal=ui::WorkbenchPage::playback;
    std::uint64_t reviewRouteNotifications=0;
    std::uint64_t reviewRouteGeneration=0;
    juce::String currentOutputHoldReason()
    {
        if(!playbackOutputs)return {};
        const auto setup=playbackOutputSetupError(playbackOutputs->state(),audioEngine.getActiveOutputChannelCount(),audioEngine.getOutputTopologyIdentifier());
        if(setup.isNotEmpty())return setup;
        return playbackOutputs->selectedRoutingInstalled()
            ?juce::String::fromUTF8("출력 연결 적용됨 · 프로그램 재생 대기 중")
            :juce::String::fromUTF8("선택한 출력 경로 적용 대기 중");
    }
    juce::String materialName(bool spaceOnly=false) const
    {
        const auto& c=spatialPage->spatialSession().configuration();
        if(!spaceOnly&&playbackOutputs->state().selected==PlaybackOutputType::speakers)
            if(auto name=spatialPage->xtcOverview().materialName();name.isNotEmpty())return name;
        if(c.learnedHrtfEnabled&&c.learnedHrtfFile.isNotEmpty())return juce::File(c.learnedHrtfFile).getFileName();
        for(const auto& response:c.virtualBrirs)
            if(response.stereoFile.isNotEmpty())return juce::File(response.stereoFile).getFileName();
        return {};
    }
    juce::Component::SafePointer<ui::StudioModal> materialModal,personalModal;
    void showMaterials()
    {
        using namespace studio;
        struct MaterialPanel final : juce::Component { ~MaterialPanel() override {deleteAllChildren();} };
        auto panel=std::make_unique<MaterialPanel>();
        panel->setComponentID("studio.materials");
        panel->setSize(480,322);
        const bool hp=playbackOutputs->state().selected==PlaybackOutputType::headphones;
        const auto name=materialName(workbench->spaceSelected());
        auto* heading=new juce::Label();
        panel->addAndMakeVisible(heading);
        heading->setText(name.isEmpty()?tr("사용할 응답을 선택하세요."):tr("현재 재료  ·  ")+name,juce::dontSendNotification);
        heading->setFont(ui::StudioTheme::font(17,"SemiBold"));heading->setBounds(4,0,472,32);
        const auto safe=juce::Component::SafePointer<RootTabbedContent>(this);
        const auto action=[&](int i,const char* label,bool enabled)
        {
            auto* button=new Button(label,i==0);
            panel->addAndMakeVisible(button);
            button->setComponentID("studio.materials."+juce::String(i));
            button->setBounds(6,44+i*48,468,38);button->setEnabled(enabled);
            button->onClick=[safe,i]{
                if(!safe||!safe->workbench)return;
                ui::StudioModal::dismissTop(*safe->workbench);
                if(!safe||!safe->workbench)return;
                using P=ui::WorkbenchPage;
                if(i==3){safe->workbench->go(P::binauralMeasurement);return;}
                if(safe->playbackOutputs->editsLocked())return;
                if(i==4)
                {
                    auto wizard=std::make_unique<studio::PersonalListening>(safe->audioEngine,[safe]{
                        return safe&&!safe->playbackOutputs->editsLocked()
                            &&safe->playbackOutputs->state().selected==PlaybackOutputType::headphones
                            &&safe->audioEngine.getActiveOutputChannelCount()>0&&!safe->audioEngine.isPlaybackOutputHeld()&&safe->audioEngine.getCurrentOutputSampleRate()==48000;
                    });
                    wizard->headphones=[safe]{return safe&&safe->playbackOutputs->state().selected==PlaybackOutputType::headphones;};
                    wizard->connected=[safe]{
                        return safe&&!ux_lab::isReviewMode()&&safe->audioEngine.getActiveOutputChannelCount()>0
                            &&safe->audioEngine.getCurrentOutputSampleRate()==48000&&!safe->audioEngine.isPlaybackOutputHeld();
                    };
                    wizard->openSettings=[safe]{if(safe&&safe->workbench)safe->workbench->go(ui::WorkbenchPage::preferences);};
                    wizard->switchOutput=[safe]{if(safe&&safe->workbench)safe->workbench->chooseHeadphones();};
                    safe->personalModal=ui::StudioModal::show(*safe->workbench,studio::tr("내 귀에 맞는 입체음 찾기 (약 1분)"),std::move(wizard));
                    return;
                }
                if(i==2){safe->spatialPage->stereoMeasurement().useStudioResult();return;}
                if(i==1){safe->showSpatialImport();return;}
                safe->spatialPage->xtcOverview().chooseWav();
            };
        };
        const bool editable=!playbackOutputs->editsLocked();
        const bool recent=bool(spatialPage->stereoMeasurement().studioResult());
        action(0,"BRIR WAV 가져오기  ·  물리 XTC 4채널",editable&&!hp);
        action(1,"BRIR / HRIR WAV 가져오기  ·  공간 응답",editable);
        action(2,recent?"최근 양 귀 측정 결과 선택  ·  물리 XTC":"최근 양 귀 측정 결과 없음",editable&&recent&&!hp);
        action(3,"양 귀 측정으로 이동",true);
        action(4,"60초 개인 HRTF 찾기...",editable);
        auto* note=new juce::Label();
        panel->addAndMakeVisible(note);
        note->setText(tr(hp?"물리 XTC와 최근 4채널 측정은 스피커 출력에서 사용합니다.":"연결한 응답은 설계 화면에서 재생에 반영할 수 있습니다."),juce::dontSendNotification);
        note->setJustificationType(juce::Justification::centred);note->setBounds(6,288,468,26);note->setFont(ui::StudioTheme::font(15.f));
        materialModal=ui::StudioModal::show(*workbench,tr("BRIR·HRIR 재료 장착"),std::move(panel));
        if(materialModal)
        {
            workbench->showMaterialStep(true);
            materialModal->closeRequest=[safe,modal=materialModal]{
                if(safe&&safe->workbench)safe->workbench->showMaterialStep(false);
                if(modal)modal->finish();
            };
        }
    }
    void showSpatialImport()
    {
        const auto& c=spatialPage->spatialSession().configuration();
        const auto safe=juce::Component::SafePointer<RootTabbedContent>(this);
        auto editor=std::make_unique<SpatialImpulseImportComponent>(c.listeningLayout,c.speakerDistanceMetres,
            [safe](const spatial::ImpulseBatchResult& batch)
            {
                if(!safe||!safe->workbench||safe->playbackOutputs->editsLocked())return;
                juce::String error;
                if(!safe->spatialPage->rendererControls().attachResponses(batch,error,true))
                {
                    ui::StudioModal::showMessage(*safe->workbench,studio::tr("응답 연결 실패"),error);
                    return;
                }
                ui::StudioModal::dismissTop(*safe->workbench);
                safe->workbench->go(safe->playbackOutputs->state().selected==PlaybackOutputType::headphones
                    ||safe->spatialPage->requiresBrirPreparation()?ui::WorkbenchPage::source:ui::WorkbenchPage::renderer);
                safe->workbench->refresh();
            },true);
        editor->setCompactPresentation(true);
        auto weak=juce::Component::SafePointer<SpatialImpulseImportComponent>(editor.get());
        editor->onPreferredHeightChanged=[weak]{if(weak)weak->setSize(820,weak->getPreferredContentHeight(820));};
        editor->onPreferredHeightChanged();
        ui::StudioModal::show(*workbench,studio::tr("공간 응답 연결"),std::move(editor));
    }
    ui::WorkbenchDockStatus workbenchDockStatus()
    {
        const auto d=audioEngine.getRealtimeAudioDiagnostics();const bool transaction=audioEngine.isSystemPresetTransactionActive();
        const bool stale=dockCallbackProgress.stalled(d,juce::Time::getMillisecondCounter());
        const auto accepted=audioEngine.getAcceptedSpatialState();const auto preparation=spatialPage->spatialSession().getPreparationStatus();
        const auto owner=roomCorrectionPage->activeMeasurementOwner();
        bool disconnected=false,blocked=false,mat21Muted=false;
        ui::WorkbenchDockStatus result;
        if(audioEngine.isUsingVirtualAvrInput())
        {
            const auto input=audioEngine.getVirtualAvrDiagnostics();
            disconnected=!input.connected;blocked=input.renderBlocked;mat21Muted=input.mat21Muted();
            result.input=readPlaybackInput(audioEngine,&input);
        }
        else result.input=readPlaybackInput(audioEngine);
        const auto presentation=spatialPage->playbackPresentation();result.headline=ui::korean::text(presentation.title);
        const bool makeup=audioEngine.isFixedRmsCalibrationPending();
        const auto now=juce::Time::getMillisecondCounterHiRes();
        if(now>=nextDockMeterUpdate)
        {
            const auto peak=audioEngine.takeDockOutputPeakDb();
            if(audioEngine.takeDockOutputProtection())dockProtectionUntil=now+2500;
            if(d.audioRunning&&d.callbackLateCount>dockLateCallbacks)dockLateUntil=now+2500;
            dockLateCallbacks=d.callbackLateCount;
            meterPeak=d.audioRunning&&!stale?peak:-160.f;
            dockMeterText=juce::String::fromUTF8("출력 피크 ")+(d.audioRunning&&!stale&&peak>-160.f?juce::String(peak,1)+" dBFS":juce::String::fromUTF8("—"));
            if(d.audioRunning&&!stale&&dockProtectionUntil>now)dockMeterText+=juce::String::fromUTF8(" · 출력 보호 작동");
            if(!transaction&&!makeup&&audioEngine.hasInputCeiling())
                dockMeterText+=juce::String::fromUTF8(" · 권장 입력 ")+juce::String(audioEngine.getRecommendedInputDb(),1)+" dB";
            if(d.audioRunning&&!stale&&d.callbackCount>0&&d.sampleRateHz>0)
            {
                dockMeterText+=juce::String::fromUTF8(" · 공간 경로 ")+juce::String(d.spatialLatencySamples/48.,1)+" ms";
                dockMeterText+=juce::String::fromUTF8(" · 드라이버 ")+juce::String(1000.*d.lastPrimaryDriverLatencyFrames/d.sampleRateHz,1)+" ms";
            }
            if(d.audioRunning&&!stale&&now<dockLateUntil)
                dockMeterText+=juce::String::fromUTF8(" · 오디오 처리 시간 초과 (허용 ")+juce::String(d.callbackBudgetMs,2)+" ms)";
            nextDockMeterUpdate=now+350;
        }
        result.connected=!ux_lab::isReviewMode()&&audioEngine.getActiveOutputChannelCount()>0;
        result.rate=juce::String(audioEngine.getCurrentOutputSampleRate()/1000.,1)+" kHz";
        result.running=result.connected&&d.audioRunning&&d.outputRateReady&&!stale&&!transaction
            &&!d.playbackOutputHeld&&!d.programSuppressed&&!disconnected&&!blocked&&!mat21Muted;
        result.material=materialName(workbench&&workbench->spaceSelected());
        result.spaceMaterial=materialName(true);
        result.roomMeasured=roomCorrectionPage->hasRoomResponses();
        result.xtcMeasured=spatialPage->xtcOverview().materialName().isNotEmpty();
        const auto& bank=playbackOutputs->state().active();
        const auto& config=spatialPage->spatialSession().configuration();
        const bool hp=playbackOutputs->state().selected==PlaybackOutputType::headphones;
        result.spatialReady=accepted.graph&&accepted.spatialEnabled&&!d.spatialFaultCode
            &&(accepted.graph->design().configuration.destination==spatial::RenderDestination::headphones)==hp;
        const auto* installed=result.spatialReady?&accepted.graph->design().configuration:nullptr;
        const bool rendererLive=result.running&&installed&&!d.spatialTransitionActive&&!d.spatialWarmupSamples&&!installed->spatialBypassed;
        result.spatialReady=installed&&!installed->spatialBypassed&&installed->rendererMode==spatial::RendererMode::spatial&&!installed->stereoListening;
        result.spatialLive=rendererLive&&result.spatialReady;
        const bool outputEq=bank.applied.has_value()||bank.mimoEnabled||std::any_of(bank.routing.outputChannels.begin(),
            bank.routing.outputChannels.end(),[](const auto& ch){
                const auto* response=physicalResponseCalibration(ch);
                return (response&&response->enabled)||ch.convolution.mode!=InputConvolutionMode::off;
            });
        result.correctionReady=outputEq||(hp&&config.rawHeadphoneEqEnabled);
        result.corrected=result.running&&((outputEq&&bank.correctionReviewed&&playbackOutputs->selectedRoutingInstalled()
            &&!d.outputMatrixFaultCode&&!d.outputMatrixWarmupSamples)||(hp&&installed&&installed->rawHeadphoneEqEnabled));
        const auto xtc=spatialPage->processComponent().getSessionStatus();
        result.xtcReady=hp?installed&&spatial::isVirtualXtc(*installed):xtc.hasInstalledFilters;
        result.xtcLive=rendererLive&&result.xtcReady&&(hp||(spatial::rendererUsesXtc(*installed)&&!xtc.bypassed));
        result.stereoXtc=result.xtcLive&&installed->stereoListening;
        result.trackingXtc=hp?config.stereoXtcTracking:xtc.trackingMode;
        const auto tracker=headTrackingService.snapshot();
        result.trackerEnabled=tracker.config.enabled;
        result.trackerReceiving=tracker.state==head_tracking::HeadTrackingRuntimeState::tracking;
        result.tracking=rendererLive&&tracker.state==head_tracking::HeadTrackingRuntimeState::tracking&&tracker.relativePose.has_value();
        result.peak=meterPeak;
        result.outputMeter=dockMeterText;
        result.detail=transaction?juce::String::fromUTF8("프로젝트의 필터와 출력 경로 복원 중")
            :d.playbackOutputHeld?juce::String::fromUTF8("선택한 출력 설정 적용 대기")
            :d.programSuppressed?juce::String::fromUTF8("음원 신호 보류 중")
            :makeup?juce::String::fromUTF8("출력 레벨 보상 준비 중")
            :d.spatialWarmupSamples>0||d.outputMatrixWarmupSamples>0?juce::String::fromUTF8("필터 예열 중")
            :d.primaryDevicePeakDb>-150?juce::String::fromUTF8("소프트웨어 출력 신호 감지 · 실제 소리는 미확인")
            :d.programBusPeakDb>-150?juce::String::fromUTF8("음원 신호 감지 · 출력 버퍼 신호 미확인")
            :d.inputPeakDb>-150?juce::String::fromUTF8("입력 신호 감지 · 음원 버스 신호 미확인")
            :juce::String::fromUTF8("입력 신호 대기");
        result.recovery=playbackRecoveryAction(d,transaction,stale,makeup,accepted.graph!=nullptr,disconnected,blocked,owner);
        result.recovery=playbackOutputRecoveryAction(result.recovery,playbackOutputs->state(),audioEngine.getActiveOutputChannelCount(),preparation.retryAvailable);
        const auto& output=playbackOutputs->state();const auto available=audioEngine.getActiveOutputChannelCount();
        PlaybackProblemFacts facts;facts.inputDisconnected=disconnected;facts.inputBlocked=blocked;facts.mat21Muted=mat21Muted;
        facts.outputRunning=d.audioRunning;facts.outputRateReady=d.outputRateReady;facts.callbacksStalled=stale;
        facts.spatialFault=d.spatialFaultCode;facts.matrixFault=d.outputMatrixFaultCode;
        facts.headphonesUnmapped=output.selected==PlaybackOutputType::headphones
            &&(bank.headphoneLeft<0||bank.headphoneRight<0||bank.headphoneLeft>=available||bank.headphoneRight>=available||bank.headphoneLeft==bank.headphoneRight);
        facts.preparationFailed=preparation.retryAvailable;facts.draftUnapplied=preparation.unappliedSettings;facts.rendererInstalled=accepted.graph!=nullptr;
        const auto problem=playbackProblemText(facts);
        if(problem.headline.isNotEmpty())
        {
            result.headline=problem.headline;result.detail=problem.detail;
            if(preparation.retryAvailable&&preparation.detail.isNotEmpty()&&!disconnected&&!blocked
                &&!d.spatialFaultCode&&!d.outputMatrixFaultCode&&d.audioRunning&&d.outputRateReady&&!stale&&!facts.headphonesUnmapped)
                result.detail=preparation.detail.upToFirstOccurrenceOf("\n",false,false);
        }
        else if(result.recovery==PlaybackRecoveryAction::roomMeasurement||result.recovery==PlaybackRecoveryAction::headphoneWornMeasurement||
            (owner==PlaybackMeasurementOwner::unknown&&d.audioRunning&&d.outputRateReady&&!transaction))
        {
            result.headline=juce::String::fromUTF8("측정 진행 · 청취 출력 잠금");
            result.detail=owner==PlaybackMeasurementOwner::room?juce::String::fromUTF8("방·스피커 측정이 출력을 사용 중입니다."):
                owner==PlaybackMeasurementOwner::headphoneWorn?juce::String::fromUTF8("헤드폰 착용 SUB 측정이 출력을 사용 중입니다."):juce::String::fromUTF8("진행 중인 측정이 출력을 사용 중입니다.");
        }
        else if(preparation.preparing||preparation.loading)result.detail=juce::String::fromUTF8("새 재생 설정 준비 중 · 기존 경로 유지");
        else if(preparation.unappliedSettings)result.detail=juce::String::fromUTF8("미적용 변경 있음 · 기존 경로 유지");
        if(d.playbackOutputHeld&&!transaction)
        {
            const auto reason=currentOutputHoldReason();
            if(reason.isNotEmpty())result.detail=problem.headline.isNotEmpty()?result.detail+" / "+reason:reason;
        }
        return result;
    }
    PlaybackCallbackProgress dockCallbackProgress;
    double nextDockMeterUpdate=0,dockProtectionUntil=0,dockLateUntil=0;
    std::uint64_t dockLateCallbacks=0;
    float meterPeak=-160.f;
    juce::String dockMeterText;
    std::unique_ptr<ui::SignalWorkbench> workbench;
    std::unique_ptr<ProjectController> projectController;

    ProjectToolbarComponent projectToolbar;
    SetupReturnBanner setupReturnBanner;
    ui::TabPageEditLock playbackEditingLock;
    juce::String handleTerminalCommand (const juce::String& rawCommand)
    {
        const auto command = rawCommand.trim().toLowerCase();

        if (command == "status")
            return "dev=" + juce::String (developerModeEnabled ? "on" : "off")
                 + ", debug=" + juce::String (statusPage->isAdvancedExpanded() ? "on" : "off");

        if (command == "clock log" || command == "clock diagnostics")
            return "Clock diagnostics log: "
                 + appStateStore.getSharedDiagnosticsDirectory().getChildFile ("clock-diagnostics.txt").getFullPathName();

        if (command == "audio status")
        {
            juce::String status;

            if (auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice())
            {
                status << "Primary: " << device->getName()
                       << " | " << juce::String (device->getCurrentSampleRate(), 0) << " Hz"
                       << " | " << device->getCurrentBufferSizeSamples() << " samples"
                       << " | out " << device->getActiveOutputChannels().countNumberOfSetBits() << " ch";
            }
            else
            {
                status << "Primary: no active output device";
            }

            status << "\nInput source: "
                   << (audioEngine.getInputSourceMode()==ProcessorInputSourceMode::filePlayer ? "File player" : audioEngine.isUsingVirtualAvrInput() ? "SPARC Virtual AVR" : audioEngine.getInputSourceMode() == ProcessorInputSourceMode::wasapiSystemLoopback
                           ? "WASAPI System Loopback"
                           : "Physical input")
                   << " | active input " << audioEngine.getActiveInputChannelCount() << " ch"
                   << " | active output " << audioEngine.getActiveOutputChannelCount() << " ch";

            const auto loopback = audioEngine.getLoopbackCaptureDiagnostics();
            status << "\nLoopback: " << (loopback.running ? "running" : "not running")
                   << " | " << loopback.deviceName
                   << " | " << juce::String (loopback.sampleRate, 0) << " Hz"
                   << " | " << (loopback.idle ? "idle" : (loopback.priming ? "priming" : "active"))
                   << " | fill " << juce::String (loopback.bufferFillMs, 1) << " ms"
                   << " | ratio " << juce::String (loopback.readRatio, 6)
                   << " | peak L/R " << juce::String (juce::Decibels::gainToDecibels (loopback.latestPeakAbs[0], -160.0f), 1)
                   << "/" << juce::String (juce::Decibels::gainToDecibels (loopback.latestPeakAbs[1], -160.0f), 1) << " dBFS"
                   << " | captured " << juce::String ((juce::int64) loopback.capturedFrames)
                   << " | underrun " << juce::String ((juce::int64) loopback.underrunFrames);
            if (loopback.lastError.isNotEmpty())
                status << " | error: " << loopback.lastError;

            const auto realtime = audioEngine.getRealtimeAudioDiagnostics();
            status << "\nSignal peak: input " << juce::String (realtime.inputPeakDb, 1) << " dBFS"
                   << " | bus " << juce::String (realtime.programBusPeakDb, 1) << " dBFS"
                   << " | post-XTC " << juce::String (realtime.postXtcPeakDb, 1) << " dBFS"
                   << " | rendered " << juce::String (realtime.renderedOutputPeakDb, 1) << " dBFS"
                   << " | callback " << juce::String (realtime.callbackDurationMs, 2)
                   << "/" << juce::String (realtime.callbackBudgetMs, 2) << " ms";

            for (int index = 0; index < audioEngine.getAuxOutputDeviceCount(); ++index)
            {
                const auto aux = audioEngine.getAuxOutputDeviceDiagnostics (index);
                status << "\nAux " << juce::String (index + 1) << ": "
                       << (aux.running ? "running" : (aux.enabled ? "enabled/not running" : "disabled"))
                       << " | " << aux.deviceName
                       << " | " << juce::String (aux.deviceSampleRate, 0) << " Hz"
                       << " | " << aux.deviceChannels << " ch"
                       << " | fill " << juce::String (aux.bufferFillMs, 1) << " ms"
                       << " | ratio " << juce::String (aux.readRatio, 6)
                       << " | underrun " << juce::String ((juce::int64) aux.underrunFrames)
                       << " | overrun " << juce::String ((juce::int64) aux.overrunFrames);
            }

            return status;
        }

        if (command == "dev on rft23")
        {
            developerModeEnabled = true;
            if (spatialPage != nullptr)
                spatialPage->setDeveloperModeEnabled (true);
            return "Developer mode enabled. Advanced static diagnostics are now available in Spatial Processing.";
        }

        if (command == "dev off")
        {
            developerModeEnabled = false;
            if (spatialPage != nullptr)
                spatialPage->setDeveloperModeEnabled (false);
            return "Developer mode disabled. Developer diagnostics have been hidden.";
        }

        if (command == "debug on")
        {
            setDebugModeEnabled (true);
            return "Advanced audio status is open.";
        }

        if (command == "debug off")
        {
            setDebugModeEnabled (false);
            return "Advanced audio status is collapsed.";
        }

        if (command == "normal")
        {
            developerModeEnabled = false;
            if (spatialPage != nullptr)
                spatialPage->setDeveloperModeEnabled (false);
            setDebugModeEnabled (false);
            return "Returned to normal mode.";
        }

        if (spatialPage != nullptr)
        {
            const auto xtcResponse = spatialPage->handleTerminalCommand (rawCommand);
            if (xtcResponse.isNotEmpty())
                return xtcResponse;
        }

        return "Unknown command.";
    }

    void setDebugModeEnabled (bool shouldEnable)
    {
        statusPage->setAdvancedExpanded (shouldEnable);
        if (shouldEnable && workbench)
            workbench->go (ui::WorkbenchPage::audioStatus);
    }

    AppStateStore& appStateStore;
    AudioEngine audioEngine;
    head_tracking::HeadTrackingService headTrackingService;
    head_tracking::HeadTrackingStartup headTrackingStartup { headTrackingService };
    WindowsInputController windowsInput;
    bool waitingForStereoInput=false,readingPlaybackContext=false;
    std::unique_ptr<PlaybackOutputController> playbackOutputs;
#if defined(SPARC_GUARD_REVIEW_APP)
    std::unique_ptr<ProjectPromptTestAccess> dirtyReview;
#endif
    PersistedTabbedComponent tabs;
    ScrollablePage<RoutingComponent>* mixPage = nullptr;
    SpatialProcessingTabbedContent* spatialPage = nullptr;
    RoomCorrectionTabbedContent* roomCorrectionPage = nullptr;
    ScrollablePage<OptionsComponent>* optionsPage = nullptr;
    ScrollablePage<IrExportComponent>* exportPage = nullptr;
    ScrollablePage<SetupAssistant>* setupPage = nullptr;
    AudioStatusComponent* statusPage = nullptr;
    bool developerModeEnabled = false;
};
}

juce::Result ProcessorWindow::checkConstructionUnwind (const juce::File& scratchDirectory)
{
    if (! ux_lab::isReviewMode() || scratchDirectory == juce::File() || scratchDirectory.exists())
        return juce::Result::fail ("Construction unwind check needs an empty diagnostics directory.");

    const auto checkFailure = [&] (ConstructionFailurePoint point, const juce::String& name)
    {
        const auto dataDirectory = scratchDirectory.getChildFile (name);
        juce::PropertiesFile::Options options;
        options.applicationName = "construction-unwind";
        options.filenameSuffix = "settings";
        options.folderName = dataDirectory.getFullPathName();
        options.osxLibrarySubFolder = "Application Support";
        options.doNotSave = true;
        if (options.getDefaultFile().getParentDirectory() != dataDirectory)
            return false;

        juce::ApplicationProperties properties;
        properties.setStorageParameters (options);
        AppStateStore state (properties, dataDirectory);
        ConstructionUnwindCheck check { point, {}, {} };
        try
        {
            RootTabbedContent content (state, &check);
        }
        catch (ConstructionFailurePoint failedAt)
        {
            return failedAt == point && check.dependenciesWereAlive && check.ownersReleasedFirst
                && check.project == nullptr && check.workbench == nullptr;
        }
        return false;
    };

    if (! checkFailure (ConstructionFailurePoint::beforeTabTransfer, "local-pages"))
        return juce::Result::fail ("Project controller teardown did not precede local page destruction.");
    if (! checkFailure (ConstructionFailurePoint::afterWorkbenchAttached, "tab-pages"))
        return juce::Result::fail ("Workbench and Project teardown did not precede tab destruction.");

    return juce::Result::ok();
}

ProcessorWindow::ProcessorWindow (AppStateStore& stateStore)
    : juce::DocumentWindow (juce::String(app_identity::processorName)+" "+SPARC_DSP_VERSION_STRING,
                            ui::bodyColour(),
                            juce::DocumentWindow::allButtons),
      appStateStore (stateStore)
{
    setUsingNativeTitleBar (! ux_lab::isReviewMode());
    setResizable (true, true);
    setResizeLimits (840, 400, 16384, 8640);

    // The workbench centres its own 960 px canvas. JUCE already handles
    // native DPI, so a second width-based zoom would stretch every control.
    setContentOwned (new RootTabbedContent (appStateStore), true);

    const auto savedWindowState = appStateStore.loadWindowState();

    ui::restoreOrMaximiseWindow(*this,savedWindowState,ux_lab::isReviewMode(),1440,920);

    setVisible (! ux_lab::isReviewMode());
}

ProcessorWindow::~ProcessorWindow()
{
    saveWindowState();
}

void ProcessorWindow::closeButtonPressed()
{
    requestClose();
}

void ProcessorWindow::requestClose()
{
    const juce::Component::SafePointer<ProcessorWindow> safe(this);
    if(auto* root=ui::responsiveWindowContent<RootTabbedContent>(getContentComponent()))
        root->requestClose([safe]{if(safe){safe->saveWindowState();juce::JUCEApplication::getInstance()->quit();}});
}

bool ProcessorWindow::showUxLabReviewRoute(const juce::String& route)
{
    if(auto* root=ui::responsiveWindowContent<RootTabbedContent>(getContentComponent()))return root->showReviewRoute(route);
    return false;
}
juce::StringArray ProcessorWindow::uxLabReviewRoutes() const
{
    if(ux_lab::isReviewMode()&&juce::JUCEApplication::getCommandLineParameterArray().contains("--wave9-review"))
    {
        if(juce::JUCEApplication::getCommandLineParameterArray().contains("--phase6-review"))
        return {"rev5-spatial","rev5-measurement","rev5-xtc","rev5-rc","rev5-devices","rev5-tracking","rev5-omni","rev5-sequential","rev5-mimo","rev5-spatial-dark","rev5-spatial-top","rev5-spatial-front","rev5-spatial-side"};
        return {"wave9-xtc","wave9-rc","wave9-spatial","wave9-hrtf-modal"};
    }
    if(ux_lab::isReviewMode()&&juce::JUCEApplication::getCommandLineParameterArray().contains("--phase5-review"))
        return {"rev5-devices","rev5-routing","rev5-spatial","rev5-spatial-dark","rev5-spatial-top","rev5-spatial-front","rev5-spatial-side",
                "rev5-tracking","rev5-tracking-scroll","rev5-rc","rev5-xtc","rev5-xtc-report","rev5-measurement","rev5-omni","rev5-sequential","rev5-materials","rev5-import",
                "rev5-mode-0","rev5-mode-1","rev5-mode-2","rev5-mode-3","rev5-attached","rev5-mimo","rev5-siso-return","rev5-channel-input","rev5-xtc-link","rev5-webcam"};
    if(ux_lab::isReviewMode()&&juce::JUCEApplication::getCommandLineParameterArray().contains("--rail-review"))
        return {"xtc","xtc-report","source-mimo","content-eq","output-mimo"};
    if(ux_lab::isReviewMode()&&juce::JUCEApplication::getCommandLineParameterArray().contains("--rev5-review"))
        return {"rev5-routing","rev5-spatial","rev5-xtc","rev5-measurement","rev5-devices","rev5-spatial-dark","rev5-xtc-dark","rev5-modal","rev5-spatial-top","rev5-spatial-front","rev5-spatial-side","rev5-mute"};
    if(ux_lab::isReviewMode()&&juce::JUCEApplication::getCommandLineParameterArray().contains("--studio-review"))
        return {"studio-dark","studio-light","studio-room","studio-source"};
    if(ux_lab::isReviewMode()&&juce::JUCEApplication::getCommandLineParameterArray().contains("--journey-review"))
        return {"xtc","xtc-report","source-mimo"};
    return {"home","setup","playback","input","spatial","measurement","tracking","rc","project","export","options","audio-status","spatial-measurement","headphone-measurement","worn-measurement","workbench-route-context-check"};
}

bool ProcessorWindow::keyPressed (const juce::KeyPress& key)
{
    if (auto* root = ui::responsiveWindowContent<RootTabbedContent>(getContentComponent()))
        if (root->handleShortcutKeyPress (key))
            return true;

    return juce::DocumentWindow::keyPressed (key);
}

void ProcessorWindow::visibilityChanged()
{
    juce::DocumentWindow::visibilityChanged();
    activateCurrentPageIfShowing();
}

void ProcessorWindow::minimisationStateChanged (bool isNowMinimised)
{
    juce::DocumentWindow::minimisationStateChanged (isNowMinimised);

    if (! isNowMinimised)
        activateCurrentPageIfShowing();
}

void ProcessorWindow::activateCurrentPageIfShowing()
{
    if (! isShowing())
        return;

    if (auto* root = ui::responsiveWindowContent<RootTabbedContent>(getContentComponent()))
        root->activateCurrentPage();
}

void ProcessorWindow::saveWindowState()
{
    if (! ux_lab::isReviewMode()) appStateStore.saveWindowState (getWindowStateAsString());
}
} // namespace xtc
