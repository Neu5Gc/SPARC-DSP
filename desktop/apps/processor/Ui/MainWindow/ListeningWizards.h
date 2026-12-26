// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "Spatialization/BayesianHrtfSelector.h"
#include "RoomCorrection/AutoRoomCalibrator.h"
#include "../../../measurement/Ui/Common/StudioCards.h"
#include "Ui/StudioModal.h"

namespace xtc::studio
{
class PersonalListening final : public juce::Component, private juce::Timer
{
    friend struct xtc::AudioEngineTestAccess;
    using Selector=spatial::BayesianHrtfSelector;
    AudioEngine& engine;
    const int original;
    std::function<bool()> available;
    Selector selector;
    Selector::Catalog catalog;
    Selector::Features features[9]{};
    Selector::Pair pairs[36]{};
    double likelihood[324]{},entropy[324]{},posterior[9]{};
    Button output{"전환",true},settings{"장치 설정"},skip{"비슷해요 (건너뛰기)"};
    Button listen[2],prefer[2],apply{"헤드폰에 적용",true},restart{"다시 비교"},disable{"개인 설정 끄기"};
    bool heard[2]{},committed=false,ready=false,finished=false;
    int playing=-1,winner=-1,checkpoint=-1;
    double start=0;

    void audition(int side)
    {
        if(!available())return;
        if(!start)start=juce::Time::getMillisecondCounterHiRes();
        playing=side;
        engine.selectPersonalProfile(selector.pendingPair()[side]);
        refresh();
    }
    void answer(int side)
    {
        if(!available()||finished||!heard[0]||!heard[1])return;
        if(!(side<0?selector.skip():selector.answer(side==0)))return;
        if(selector.answered()>0)checkpoint=selector.result(1).ids[0];
        if(selector.completed()==8){finish();return;}
        selector.ask();
        playing=-1;
        heard[0]=heard[1]=false;
        engine.selectPersonalProfile(original);
        refresh();
    }
    void finish()
    {
        finished=true;
        winner=checkpoint;
        engine.selectPersonalProfile(winner<0?original:winner);
        refresh();
    }
    void refresh()
    {
        ready=available();
        const bool comparing=ready&&!finished;
        for(int i=0;i<2;++i)
        {
            listen[i].setVisible(comparing);
            listen[i].setToggleState(playing==i,juce::dontSendNotification);
            prefer[i].setVisible(comparing);
            prefer[i].setEnabled(heard[0]&&heard[1]);
        }
        skip.setVisible(comparing);
        skip.setEnabled(heard[0]&&heard[1]);
        restart.setVisible(ready&&finished);
        apply.setVisible(ready&&winner>=0);
        output.setVisible(!ready&&(!headphones||!headphones()));
        settings.setVisible(!ready);
        disable.setVisible(original>=0&&ready);
        repaint();
    }
    void timerCallback() override
    {
        if(!available())
        {
            if(ready&&!finished)restart.onClick();
            refresh();
            return;
        }
        if(!finished && playing>=0 && engine.auditioned(selector.pendingPair()[playing]))
            heard[playing]=true;
        if(!finished && selector.answered()>=6 && juce::Time::getMillisecondCounterHiRes()-start>=60000)
            finish();
        refresh();
    }
public:
    std::function<bool()> headphones,connected;
    std::function<void()> switchOutput,openSettings;
    PersonalListening(AudioEngine& audio,std::function<bool()> ready)
        :engine(audio),original(audio.personalProfile()),available(std::move(ready))
    {
        setComponentID("studio.personal");
        setSize(580,340);
        // Uniform prior over the delay / head-shadow grid. A closer matching
        // pair member is more likely, with the selector's lapse floor.
        int q=0;
        for(int i=0;i<9;++i)
        {
            features[i][0]=i/3;
            features[i][1]=i%3;
            for(int j=i+1;j<9;++j,++q)
            {
                pairs[q]={i,j};
                for(int k=0;k<9;++k)
                {
                    const auto distance=[k](int id){return std::hypot(id/3-k/3,id%3-k%3);};
                    likelihood[9*q+k]=.5+.30*std::tanh(distance(j)-distance(i));
                }
            }
        }
        if(!catalog.prepare(features,9,pairs,q,likelihood,entropy,324)
           ||!selector.prepare(catalog,posterior,9))return;
        for(int i=0;i<2;++i)
        {
            addAndMakeVisible(listen[i]);addAndMakeVisible(prefer[i]);
            listen[i].setButtonText(tr("▶  들어보기"));
            listen[i].setTitle(tr(i?"B 들어보기":"A 들어보기"));
            prefer[i].setButtonText(tr("이쪽이 더 자연스러워요"));
            prefer[i].setTitle(tr(i?"B 선택":"A 선택"));
            listen[i].setBounds(22+290*i,144,246,38);
            prefer[i].setBounds(22+290*i,192,246,38);
            listen[i].onClick=[this,i]{audition(i);};
            prefer[i].onClick=[this,i]{answer(i);};
        }
        addChildComponent(skip);
        skip.setBounds(178,270,224,38);
        skip.onClick=[this]{answer(-1);};
        addChildComponent(output);addChildComponent(settings);
        output.setBounds(428,130,122,38);
        settings.setBounds(428,212,122,38);
        output.onClick=[this]{if(switchOutput)switchOutput();refresh();};
        settings.onClick=[this]{
            auto navigate=openSettings;
            ui::StudioModal::dismissTop(*this);
            if(navigate)navigate();
        };
        addChildComponent(apply);addChildComponent(restart);addChildComponent(disable);
        apply.setBounds(288,168,264,38);restart.setBounds(8,168,264,38);
        disable.setBounds(8,270,160,38);
        disable.onClick=[this]{committed=true;engine.selectPersonalProfile(-1);ui::StudioModal::dismissTop(*this);};
        apply.onClick=[this]{
            if(!available()||winner<0)return;
            committed=true;
            engine.selectPersonalProfile(winner);
            ui::StudioModal::dismissTop(*this);
        };
        restart.onClick=[this]{
            engine.selectPersonalProfile(original);
            start=0;finished=false;playing=winner=checkpoint=-1;
            heard[0]=heard[1]=false;
            selector.reset();selector.ask();refresh();
        };
        restart.onClick();
        startTimerHz(10);
    }
    ~PersonalListening() override {if(!committed)engine.selectPersonalProfile(original);}
    void paint(juce::Graphics& g) override
    {
        const int n=ready?selector.completed():0;
        const auto heading=!ready?tr("준비"):finished?tr("비교 완료"):tr("소리 비교");
        text(g,heading,{8,0,280,30},17,true);
        const bool headphonesReady=headphones&&headphones();
        const bool deviceReady=connected&&connected();
        const auto progress=ready?juce::String(finished?n:n+1)+" / 8"
                                 :juce::String(int(headphonesReady)+int(deviceReady))+" / 2";
        text(g,progress,{300,0,272,30},16,true,juce::Justification::centredRight);
        for(int i=0;ready&&!finished&&i<8;++i)
        {
            g.setColour(i<n?ui::signalColour():ready&&i==n&&!finished?ui::accentColour():ui::subtleColour());
            g.fillRoundedRectangle(float(8+i*71),38.f,66.f,6.f,3.f);
        }
        if(!ready)
        {
            text(g,tr("두 가지 준비를 마치면 소리 비교가 시작됩니다."),{8,60,564,32},16,true);
            for(int i=0;i<2;++i)
            {
                const bool ok=i?deviceReady:headphonesReady;
                const int top=114+82*i;
                card(g,{8,top,564,70});
                const float y=float(top+35);
                g.setColour(ok?ui::okColour():ui::warningColour());
                g.drawEllipse(29.f,y-11.f,22.f,22.f,1.6f);
                juce::Path mark;
                if(ok){mark.startNewSubPath(35,y);mark.lineTo(39,y+4);mark.lineTo(45,y-4);}
                else{mark.startNewSubPath(36,y-4);mark.lineTo(44,y+4);mark.startNewSubPath(36,y+4);mark.lineTo(44,y-4);}
                g.strokePath(mark,juce::PathStrokeType(2.f));
                text(g,tr(i?"오디오 장치 연결":"헤드폰 모드"),{68,top+16,200,38},16,true);
                text(g,tr(ok?"준비 완료":i?"연결 필요":"전환 필요"),{268,top+16,145,38});
            }
            text(g,tr("헤드폰을 착용하고 익숙한 음악을 재생해 주세요."),{8,286,564,32},15,false,juce::Justification::centred);
            return;
        }
        if(finished)
        {
            const char* width[]={"가까운","균형 잡힌","넓은"};
            text(g,winner<0?tr("선택한 소리가 없어요."):tr("추천  ·  ")+tr(width[winner/3])+tr(" 공간감"),
                 {8,68,544,32},17,true);
            text(g,winner<0?tr("다시 비교할 때는 한 번 이상 자연스러운 쪽을 골라 주세요."):
                 tr("추천 소리를 듣고 있어요. 적용하면 이번 실행 동안 유지됩니다."),{8,104,564,30});
            return;
        }
        text(g,tr("두 소리를 들어 보고 목소리와 악기 위치가 더 자연스러운 쪽을 고르세요."),{8,52,564,32});
        for(int i=0;i<2;++i)
        {
            const int x=8+290*i;
            card(g,{x,94,274,152});
            if(playing==i)
            {
                g.setColour(ui::signalColour());
                g.drawRoundedRectangle(float(x+1),95.f,272.f,150.f,10.f,2.f);
            }
            text(g,i?"B":"A",{x+16,101,32,32},17,true);
            text(g,playing==i?tr("듣는 중"):heard[i]?tr("들어봄"):juce::String(),
                 {x+64,101,194,32},15,false,juce::Justification::centredRight);
        }
    }
};

class RoomPreview final : public juce::Component
{
    friend struct xtc::AudioEngineTestAccess;
    using Solver=room::AutoRoomCalibrator;
    struct Preview
    {
        Solver::Result result{};
        juce::String status;
    };
    Button choose{"측정 WAV 선택 후 자동 보정",true};
    std::unique_ptr<juce::FileChooser> chooser;
    Preview preview;

    static Preview solve(juce::Array<juce::File> files)
    {
        Preview out;
        out.status=tr("기준 신호와 세 지점 이상의 측정 파일을 함께 선택하세요.");
        if(files.size()<4 || files.size()>25)return out;
        files.sort();
        int channels=0,taps=0,probeTaps=0;
        std::vector<double> ir,probe;
        juce::WavAudioFormat wav;
        for(const auto& file:files)
        {
            const bool reference=file.getFileName().equalsIgnoreCase("probe.wav");
            std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(file.createInputStream().release(),true));
            out.status=tr("파일의 채널 수와 길이, 48 kHz 형식을 확인하세요.  ·  ")+file.getFileName();
            if(!reader || reader->sampleRate!=48000)return out;
            if(!channels)channels=int(reader->numChannels);
            if((channels!=3&&channels!=6&&channels!=12)||channels!=int(reader->numChannels))return out;
            if(reader->lengthInSamples<(reference?2:2048)||reader->lengthInSamples>(reference?720:48000))return out;
            int& length=reference?probeTaps:taps;
            if(length && (reference || length!=reader->lengthInSamples))return out;
            length=int(reader->lengthInSamples);
            juce::AudioBuffer<float> buffer(channels,length);
            if(!reader->read(buffer.getArrayOfWritePointers(),channels,0,length))return out;
            auto& data=reference?probe:ir;
            for(int c=0;c<channels;++c)
                data.insert(data.end(),buffer.getReadPointer(c),buffer.getReadPointer(c)+length);
        }
        if(!probeTaps){out.status=tr("기준 신호 파일을 probe.wav로 지정해 함께 선택하세요.");return out;}
        switch(Solver::solve({ir.data(),probe.data(),48000,1,files.size()-1,channels,taps,probeTaps},out.result))
        {
            case Solver::Status::ok:
                out.status=tr("크로스오버  ")+juce::String(out.result.crossoverHz)+tr(" Hz    ·    지연 및 극성 정렬    ·    최소위상 EQ");break;
            case Solver::Status::ambiguousArrival:out.status=tr("도착 시간을 찾지 못했습니다. 기준 신호와 공통 지연을 확인하세요.");break;
            case Solver::Status::polarityMismatch:out.status=tr("지점마다 극성이 다릅니다. 배선과 채널 순서를 확인하세요.");break;
            case Solver::Status::excessCancellation:out.status=tr("저음이 지나치게 상쇄됩니다. 서브우퍼 위치를 조정해 다시 측정하세요.");break;
            default:out.status=tr("측정 음량과 파일 형식을 확인하세요.");break;
        }
        return out;
    }
public:
    RoomPreview()
    {
        setSize(620,430);
        addAndMakeVisible(choose);
        choose.setBounds(8,126,604,38);
        choose.onClick=[this]{
            chooser=std::make_unique<juce::FileChooser>(tr("기준 신호와 측정 WAV를 함께 선택하세요"),juce::File(),"*.wav");
            using Flags=juce::FileBrowserComponent;
            chooser->launchAsync(Flags::openMode|Flags::canSelectFiles|Flags::canSelectMultipleItems,
                [safe=juce::Component::SafePointer<RoomPreview>(this)](const auto& dialog){
                    if(!safe||dialog.getResults().isEmpty())return;
                    safe->choose.setEnabled(false);
                    safe->preview={};
                    safe->preview.status=tr("지점별 응답을 비교하고 있습니다…");
                    safe->repaint();
                    juce::Thread::launch([safe,files=dialog.getResults()]{
                        auto result=solve(files);
                        juce::MessageManager::callAsync([safe,result]{
                            if(!safe)return;
                            safe->preview=result;
                            safe->choose.setEnabled(true);
                            safe->repaint();
                        });
                    });
                });
        };
    }
    void paint(juce::Graphics& g) override
    {
        text(g,tr("청취 위치별 측정 파일과 기준 신호를 한 번에 선택하세요."),{8,0,604,32},17,true);
        text(g,tr("48 kHz  ·  3 / 6 / 12채널  ·  마지막 채널은 서브우퍼"),{8,34,604,26});
        text(g,tr("측정 3~24곳  ·  2,048~48,000샘플로 길이 통일  ·  파일명순 첫 지점 기준"),{8,60,604,26});
        text(g,tr("기준 신호  probe.wav  ·  2~720샘플  ·  장치 공통 지연 제거 후 측정"),{8,86,604,26});
        text(g,preview.status,{8,178,604,32},16,true);
        const auto& profile=preview.result.profile;
        for(int c=0;c<profile.channels;++c)
        {
            const auto& ch=profile.channel[c];
            const auto name=c==profile.channels-1?tr("서브"):tr("채널 ")+juce::String(c+1);
            text(g,name+"    "+juce::String(ch.delay/48.,2)+" ms    "+(ch.gain<0?tr("반전"):tr("정상"))
                +"    "+juce::String(20*std::log10(std::abs(ch.gain)),1)+" dB",
                {8+(c/6)*306,214+(c%6)*29,300,29});
        }
        text(g,tr("미리보기만 실행하며 현재 재생 설정은 유지됩니다."),{8,394,604,30},15,false,juce::Justification::centred);
    }
};
}
