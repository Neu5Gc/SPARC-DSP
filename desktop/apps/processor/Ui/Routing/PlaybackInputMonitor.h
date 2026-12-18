#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "UiTheme.h"

namespace xtc
{
struct PlaybackInputPresentation
{
    struct Signal {int slot=0;juce::String label;};
    juce::String title,note;
    std::vector<Signal> signals;
};

inline juce::String hardwareInputLabel(int slot,const std::vector<juce::String>& names,
    const std::vector<spatial::SceneSource>& sources)
{
    juce::StringArray destinations;
    for(const auto& source:sources)if(source.input==slot&&source.gain!=0)destinations.add(source.id);
    return (juce::isPositiveAndBelow(slot,(int)names.size())?names[(size_t)slot]:juce::String::fromUTF8("입력 슬롯 ")+juce::String(slot+1))
        +" -> "+(destinations.isEmpty()?juce::String(juce::String::fromUTF8("미연결")):destinations.joinIntoString(" + "));
}

inline PlaybackInputPresentation describeVirtualInput(const avr::Diagnostics& input)
{
    PlaybackInputPresentation result;
    if(!input.connected){result.title="SPARC Virtual AVR - "+juce::String(input.connecting?juce::String::fromUTF8("연결 중"):juce::String::fromUTF8("사용 불가"));result.note=juce::String(input.message);return result;}
    if(input.mat21Muted())
    {
        result.title=juce::String::fromUTF8("MAT 2.1 수신 · 음소거");
        result.note=input.mat21Test?
            juce::String::fromUTF8("지원하지 않는 신호이거나 수신이 끊겼습니다. 다채널 PCM으로 변경하고 재생을 다시 시작하세요. ")+juce::String(input.message):
            juce::String::fromUTF8("재생 환경·출력 배정에서 실험 재생을 켜거나 Windows에서 다채널 PCM을 선택하세요.");
        return result;
    }
    if(input.decodeRejected)
    {
        result.title=juce::String::fromUTF8("입력 디코딩 실패 · 음소거");
        result.note=juce::String(input.message);
        return result;
    }
    if(input.transport==SparcMat21)
    {
        const bool objects=input.channels==avr::sceneChannels;
        result.title=juce::String::fromUTF8(objects?"MAT 2.1 실험 · 7.1.4 + 동적 객체 / 48 kHz":
            input.channels==avr::matStaticChannels?"MAT 2.1 실험 · 7.1.4 / 48 kHz":"MAT 2.1 · 동기화 대기");
        result.note=juce::String::fromUTF8("미터는 고정 채널만 표시합니다. 동적 객체 위치는 추정값입니다.");
        if(objects||input.channels==avr::matStaticChannels)
            for(unsigned i=0;i<avr::matStaticChannels;++i)result.signals.push_back({int(i),avr::matStaticIds[i]});
    }
    else if(input.channels==16&&input.mask==0)
    {
        result.title=juce::String::fromUTF8("Dolby Atmos / DD+ JOC - LFE + 재구성된 객체 신호 15개");
        result.note=juce::String::fromUTF8("이 디코더는 제작된 BED 채널을 따로 제공하지 않습니다. 코덱 신호 수는 제작된 객체 수와 다릅니다.");
        result.signals.push_back({0,"LFE"});
        for(int i=1;i<16;++i)result.signals.push_back({i,juce::String::fromUTF8("객체 ")+juce::String(i)});
    }
    else if(input.channels>0&&input.channels<=8)
    {
        result.title=(input.transport==SparcPcm?juce::String("PCM"):juce::String(juce::String::fromUTF8("디코딩된 채널 오디오")))+" / "+juce::String(input.channels)+juce::String::fromUTF8("채널");
        result.note=juce::String::fromUTF8("채널 이름은 수신한 스피커 마스크를 따릅니다. 사용하지 않는 무음 슬롯은 표시하지 않습니다.");
        constexpr unsigned masks[]{1,2,4,8,16,32,512,1024};
        constexpr const char* labels[]{"FL","FR","FC","LFE","BL","BR","SL","SR"};
        for(int i=0;i<8;++i)if(input.mask&masks[i])result.signals.push_back({i,labels[i]});
    }
    else{result.title=juce::String::fromUTF8("SPARC Virtual AVR - 디코딩된 형식 대기 중");result.note=juce::String(input.message);}
    if(input.format.content_rate)result.title+=" / "+juce::String(input.format.content_rate)+juce::String::fromUTF8(" Hz 콘텐츠");
    if(input.renderBlocked)result.note=juce::String(input.renderBlockReason)+" "+result.note;
    else if(!input.receiving)result.note=juce::String::fromUTF8("재생 대기 중. ")+result.note;
    return result;
}

class LiveInputMonitorComponent final : public juce::Component,public juce::SettableTooltipClient,private juce::Timer,private juce::ScrollBar::Listener
{
public:
    explicit LiveInputMonitorComponent(AudioEngine& source):engine(source)
    {setComponentID("playback.liveInput");addAndMakeVisible(scroll);scroll.addListener(this);scroll.setWantsKeyboardFocus(true);scroll.setTitle(juce::String::fromUTF8("입력 신호 목록 스크롤"));refresh();}
    static constexpr int preferredHeight=254;
    void setHardwareNames(std::vector<juce::String> names){hardwareNames=std::move(names);refresh();}
    void resized() override
    {
        const int content=signalRows()*64,visible=std::max(1,getHeight()-110);
        scroll.setBounds(getWidth()-14,110,12,visible);scroll.setVisible(content>visible);
        scroll.setRangeLimits(0.,(double)std::max(content,visible));scroll.setCurrentRange(scroll.getCurrentRangeStart(),(double)visible,juce::dontSendNotification);
        repaint();
    }
    void mouseWheelMove(const juce::MouseEvent&,const juce::MouseWheelDetails& wheel) override
    {scroll.setCurrentRangeStart(scroll.getCurrentRangeStart()-wheel.deltaY*180.);}
    void paint(juce::Graphics& g) override
    {
        ui::paintCard(g,getLocalBounds());auto a=getLocalBounds().reduced(14,8);
        g.setColour(ui::textColour());g.setFont(juce::FontOptions(20.f,juce::Font::bold));
        g.drawText(juce::String::fromUTF8("실시간 입력"),a.removeFromTop(26),juce::Justification::left);
        g.setFont(15);g.drawFittedText(presentation.title,a.removeFromTop(26),juce::Justification::left,1);
        g.setFont(14);g.drawFittedText(presentation.note,a.removeFromTop(42),juce::Justification::topLeft,2);
        juce::Graphics::ScopedSaveState clipped(g);g.reduceClipRegion(0,110,std::max(1,getWidth()-16),std::max(0,getHeight()-110));
        for(size_t i=0;i<presentation.signals.size();++i)
        {
            const auto cell=cellBounds((int)i);auto bar=cell.withY(cell.getY()+44).withHeight(10).reduced(3,0);
            const auto db=levels[i];g.setColour(ui::textColour());g.setFont(14);
            g.drawFittedText(presentation.signals[i].label.replace(" -> ","\n"),cell.withHeight(27),juce::Justification::centred,2);
            g.setFont(13);g.drawText(!available[i]?juce::String::fromUTF8("신호 대기"):stale[i]?juce::String::fromUTF8("오래된 값"):juce::String(db,1)+" dBFS",cell.withY(cell.getY()+27).withHeight(17),juce::Justification::centred);
            g.setColour(ui::borderColour());g.fillRect(bar);
            g.setColour(ui::accentColour());g.fillRect(bar.withWidth((int)(bar.getWidth()*juce::jlimit(0.f,1.f,(db+60)/60))));
        }
    }
    void mouseMove(const juce::MouseEvent& e) override
    {
        setTooltip(presentation.note);
        for(size_t i=0;e.y>=110&&i<presentation.signals.size();++i)if(cellBounds((int)i).contains(e.getPosition()))
            setTooltip(juce::String::fromUTF8("입력 슬롯 ")+juce::String(presentation.signals[i].slot+1)+" -> "+presentation.signals[i].label+juce::String::fromUTF8(". 입력 볼륨과 공간 처리 전 신호입니다."));
    }
private:
    friend struct UnifiedInputMonitorTestAccess;
    class Watcher final:public juce::ComponentMovementWatcher
    {
    public:explicit Watcher(LiveInputMonitorComponent& value):ComponentMovementWatcher(&value),owner(value){}
        void componentMovedOrResized(bool,bool) override{}
        void componentPeerChanged() override{owner.activity();}
        void componentVisibilityChanged() override{owner.activity();}
    private:LiveInputMonitorComponent& owner;
    };
    juce::Rectangle<int> cellBounds(int i) const
    {
        const int columns=signalColumns();const int width=std::max(1,(getWidth()-44)/columns);
        return {14+(i%columns)*width,110+(i/columns)*64-(int)scroll.getCurrentRangeStart(),width,60};
    }
    int signalColumns() const{return std::max(1,std::min({8,(int)presentation.signals.size(),std::max(1,(getWidth()-44)/130)}));}
    int signalRows() const{return ((int)presentation.signals.size()+signalColumns()-1)/signalColumns();}
    void scrollBarMoved(juce::ScrollBar*,double) override{repaint();}
    void activity(){if(isShowing()){if(!isTimerRunning()){refresh();startTimerHz(4);}}else stopTimer();}
    void timerCallback() override{if(isShowing())refresh();else stopTimer();}
    void refresh()
    {
        const auto mode=engine.getInputSourceMode();
        if(mode==ProcessorInputSourceMode::virtualAvr)presentation=describeVirtualInput(engine.getVirtualAvrDiagnostics());
        else
        {
            presentation={};int count=engine.getActiveInputChannelCount();
            if(mode==ProcessorInputSourceMode::wasapiSystemLoopback)
            {
                const auto input=engine.getLoopbackCaptureDiagnostics();count=input.sourceChannels;
                presentation.title="WASAPI loopback / "+juce::String(count)+juce::String::fromUTF8("채널");
                presentation.note=juce::String::fromUTF8("캡처한 채널 순서입니다. 이 입력은 모니터에 스피커 마스크를 제공하지 않습니다.");
            }
            else{presentation.title=mode==ProcessorInputSourceMode::wasapiPhysicalInput?juce::String::fromUTF8("하드웨어 입력 / ")+engine.getLoopbackCaptureDiagnostics().deviceName:juce::String(juce::String::fromUTF8("하드웨어 입력"));presentation.note=juce::String::fromUTF8("활성화한 장치 입력 → 적용된 장면 소스입니다. 연결 변경은 공간 처리 준비 후 반영됩니다.");}
            const auto accepted=engine.isUsingPhysicalInput()?engine.getAcceptedSpatialState():AudioEngine::AcceptedSpatialState{};
            const auto& graph=accepted.graph;
            const std::vector<spatial::SceneSource> emptySources;
            for(int i=0;i<std::min(count,maximumProcessorInputChannels);++i)
                presentation.signals.push_back({i,engine.isUsingPhysicalInput()
                    ?hardwareInputLabel(i,mode==ProcessorInputSourceMode::wasapiPhysicalInput?std::vector<juce::String>{}:hardwareNames,graph?graph->design().sceneSources:emptySources):juce::String::fromUTF8("입력 ")+juce::String(i+1)});
            if(engine.isUsingPhysicalInput()&&!graph)presentation.note=juce::String::fromUTF8("공간 처리가 준비되지 않았습니다. 입력 레벨은 확인할 수 있지만 소스 연결은 활성화되지 않았습니다.");
            else if(engine.isUsingPhysicalInput()&&!accepted.spatialEnabled)presentation.note=juce::String::fromUTF8("공간 처리를 건너뛰고 있습니다. 이름은 유지된 장면 연결을 표시하며 입력 레벨은 계속 갱신됩니다.");
        }
        levels.fill(-160);available.fill(false);stale.fill(false);const auto now=juce::Time::getMillisecondCounter();
        for(size_t i=0;i<presentation.signals.size()&&i<levels.size();++i)
        {
            const auto peak=engine.getRuntimeInputPeak(presentation.signals[i].slot);
            available[i]=peak.hasData;stale[i]=peak.hasData&&(std::uint32_t)(now-peak.updatedMs)>=500;
            if(peak.hasData&&!stale[i])levels[i]=peak.peakDb;
        }
        resized();
    }
    AudioEngine& engine;
    std::vector<juce::String> hardwareNames;
    PlaybackInputPresentation presentation;
    std::array<float,maximumProcessorInputChannels> levels{};
    std::array<bool,maximumProcessorInputChannels> available{},stale{};
    juce::ScrollBar scroll{true};
    Watcher watcher{*this};
};
}
