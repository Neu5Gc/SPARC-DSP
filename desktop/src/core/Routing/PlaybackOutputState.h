#pragma once
#include "RoutingModel.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Spatialization/SpatialConfiguration.h"
#include <array>
#include <algorithm>
#include <cmath>

namespace xtc
{
enum class PlaybackOutputType { speakers=0, headphones=1 };
inline juce::String playbackOutputName(PlaybackOutputType type)
{ return type==PlaybackOutputType::headphones?juce::String::fromUTF8("헤드폰"):juce::String::fromUTF8("스피커"); }

// Authored state, never callback storage. Layout/Scene are shared; output
// correction and wearing-condition measurements belong to one playback type.
struct PlaybackOutputBank
{
    bool configured=false, includeSubs=false, includeTr=false;
    // -1 preserves legacy speaker all/none. New explicit applies save counts
    // independently per listening target; shared assignments are not opt-in.
    int includedSubCount=-1,includedTrCount=-1;
    bool correctionReviewed=false;
    bool legacyBindings=false; // Preserve an untouched pre-v3 graph's exact role bindings.
    bool speakerXtc=false;
    std::vector<spatial::SpatialOutputRoute> customRoutes;
    int headphoneLeft=-1, headphoneRight=-1;
    juce::String topology;
    RoutingState routing;
    measurements::RoomCorrectionWorkspace::Snapshot room;
    std::optional<measurements::RoomCorrectionWorkspace::Snapshot> applied,verification;
    juce::String appliedRevision;
    // Matrix correction replaces mono calibration on its explicitly named
    // output rows. The dormant mono settings remain available when disabled.
    juce::String mimoFile, mimoSha256;
    juce::var mimoRecipe;
    bool mimoEnabled=false;
    std::vector<juce::String> mimoOutputIds;
    double headphoneDb=0, trGroupDb=0;
    std::array<double,32> trDb{};
};
struct PlaybackOutputState
{
    PlaybackOutputType selected=PlaybackOutputType::speakers;
    double systemDb=0;
    RoutingState layout;
    std::array<PlaybackOutputBank,2> banks;
    // The physical channels behind each row of the layout and of both banks, at
    // most one per device. Empty in projects of older versions; see OutputPortOrder.h.
    std::vector<juce::StringArray> ports;
    PlaybackOutputBank& active() {return banks[(size_t)selected];}
    const PlaybackOutputBank& active() const {return banks[(size_t)selected];}
};

// Explicit authoring transaction. Match original logical speaker roles, never
// the measurement interface's physicalOutput number or WAV channel ordering.
inline bool applyMeasuredSpeakerGeometry(PlaybackOutputState& state,const spatial::SpatialLayout& measured,juce::String& error)
{
    const auto fail=[&](const juce::String& why){error=why;return false;};
    if(!spatial::validateLayout(measured).empty())return fail(juce::String::fromUTF8("측정한 스피커 위치 값이 잘못되었습니다."));
    auto next=state;const auto catalogue=spatial::channelCatalogue();
    for(const auto& d:measured.channels)
    {
        const int known=spatial::findChannel(catalogue,d.id);
        if(d.isLfe||known<0||catalogue.channels[(size_t)known].isLfe||d.distanceMetres<.1||d.distanceMetres>20)
            return fail(juce::String::fromUTF8("측정 위치에 방향이 있는 스피커 이름과 0.1~20 m 거리가 있어야 합니다."));
        const auto role=juce::String(d.id);
        const auto matches=[&](const auto& o){return o.role==OutputRole::speaker&&o.speakerPosition==role;};
        if(std::count_if(next.layout.outputChannels.begin(),next.layout.outputChannels.end(),matches)!=1)
            return fail(juce::String::fromUTF8("먼저 출력 하나를 ")+role+juce::String::fromUTF8(" 스피커로 배정한 뒤 위치를 가져오세요."));
        for(const auto& bank:next.banks)
            if(std::count_if(bank.routing.outputChannels.begin(),bank.routing.outputChannels.end(),matches)>1)
                return fail(role+juce::String::fromUTF8(" 스피커가 두 출력에 배정되어 있습니다. 배정을 고친 뒤 위치를 가져오세요."));
        const auto update=[&](auto& outputs)
        {for(auto& o:outputs)if(matches(o)){o.endpoint.positioned=true;o.endpoint.azimuth=d.azimuthDegrees;o.endpoint.elevation=d.elevationDegrees;o.endpoint.distance=d.distanceMetres;}};
        update(next.layout.outputChannels);
        // Legacy banks can retain distinct bindings. Match their roles without
        // replacing an ear, SUB/TR, source or correction to make it fit.
        for(auto& bank:next.banks)update(bank.routing.outputChannels);
    }
    state=std::move(next);error.clear();return true;
}

// No count may ask for more outputs than the layout has: the output would wait forever.
inline void limitOptionalCounts(PlaybackOutputState& state)
{
    for(auto& bank:state.banks)for(const auto role:{OutputRole::lfe,OutputRole::tr})
    {
        const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
        const int available=(int)std::count_if(outputs.begin(),outputs.end(),[&](const auto& o){return o.role==role;});
        auto& count=role==OutputRole::lfe?bank.includedSubCount:bank.includedTrCount;
        if(count>available){count=available;(role==OutputRole::lfe?bank.includeSubs:bank.includeTr)=count>0;}
    }
}
inline int playbackOptionalCount(const PlaybackOutputState& state,OutputRole role)
{
    const auto& b=state.active();const bool enabled=role==OutputRole::lfe?b.includeSubs:b.includeTr;
    const int count=role==OutputRole::lfe?b.includedSubCount:b.includedTrCount;
    const auto& outputs=b.legacyBindings?b.routing.outputChannels:state.layout.outputChannels;
    const int available=(int)std::count_if(outputs.begin(),outputs.end(),[&](const auto& o){return o.role==role;});
    return enabled?(count<0?available:count):0;
}
inline bool playbackOptionalIncluded(const PlaybackOutputState& state,int index,OutputRole role)
{
    const auto& b=state.active();const auto& outputs=b.legacyBindings?b.routing.outputChannels:state.layout.outputChannels;
    if(!juce::isPositiveAndBelow(index,(int)outputs.size())||outputs[(size_t)index].role!=role)return false;
    int ordinal=0;for(int i=0;i<=index;++i)ordinal+=outputs[(size_t)i].role==role;
    return ordinal<=playbackOptionalCount(state,role);
}
inline RoutingState playbackOutputRouting(const PlaybackOutputState& state,const RoutingState& input)
{
    auto result=input;
    result.outputChannels=state.active().routing.outputChannels;
    result.outputChannels.resize(input.outputChannels.empty()?state.layout.outputChannels.size():std::min(input.outputChannels.size(),state.layout.outputChannels.size()));
    const auto& bank=state.active();
    for(size_t i=0;!bank.legacyBindings&&i<result.outputChannels.size();++i)
    {
        auto& output=result.outputChannels[i];const auto& layout=state.layout.outputChannels[i];
        output.role=layout.role;output.speakerPosition=layout.speakerPosition;
        output.endpoint.id=layout.endpoint.id;output.endpoint.positioned=layout.endpoint.positioned;
        output.endpoint.azimuth=layout.endpoint.azimuth;output.endpoint.elevation=layout.endpoint.elevation;output.endpoint.distance=layout.endpoint.distance;
        const bool disabled=(layout.role==OutputRole::lfe&&!playbackOptionalIncluded(state,(int)i,OutputRole::lfe))
            ||(layout.role==OutputRole::tr&&!playbackOptionalIncluded(state,(int)i,OutputRole::tr))
            ||(state.selected==PlaybackOutputType::headphones&&layout.role!=OutputRole::lfe&&layout.role!=OutputRole::tr);
        if(disabled){output.role=OutputRole::none;output.source=OutputSourceSelect::off;output.speakerPosition.clear();output.endpoint={};}
        if(state.selected==PlaybackOutputType::headphones&&((int)i==bank.headphoneLeft||(int)i==bank.headphoneRight))
        {
            output.role=OutputRole::headphone;output.speakerPosition=(int)i==bank.headphoneLeft?"HPL":"HPR";
            output.source=(int)i==bank.headphoneLeft?OutputSourceSelect::programBusLeft:OutputSourceSelect::programBusRight;
            output.endpoint={};
        }
    }
    // Legacy bindings can contain optional physical paths too. Their presence
    // never overrides the selected target's explicit membership.
    if(bank.legacyBindings)for(size_t i=0;i<result.outputChannels.size();++i)
    {
        auto& output=result.outputChannels[i];
        if((output.role==OutputRole::lfe||output.role==OutputRole::tr)&&!playbackOptionalIncluded(state,(int)i,output.role))
        {output.role=OutputRole::none;output.source=OutputSourceSelect::off;output.speakerPosition.clear();output.endpoint={};}
    }
    if(bank.mimoEnabled)
        for(auto& output:result.outputChannels)
            if(std::find(bank.mimoOutputIds.begin(),bank.mimoOutputIds.end(),output.speakerPosition)!=bank.mimoOutputIds.end())
            {output.dsp={};output.convolution={};}
    // Output link groups cannot link a disabled path or copy another type's DSP.
    std::erase_if(result.linkGroups,[](const auto& group){return group.layer==ChannelLayer::hardwareOutput;});
    for(auto group:bank.routing.linkGroups)if(group.layer==ChannelLayer::hardwareOutput&&juce::isPositiveAndBelow(group.hostChannel,(int)result.outputChannels.size()))
    {std::erase_if(group.memberChannels,[&](int i){return !juce::isPositiveAndBelow(i,(int)result.outputChannels.size());});if(group.memberChannels.size()>1)result.linkGroups.push_back(std::move(group));}
    return result;
}
// The layout page passes ears=false: the ears are chosen on the page of the headphones.
inline juce::String playbackOutputSetupError(const PlaybackOutputState& state,int outputs,const juce::String& topology,bool ears=true)
{
    const auto& bank=state.active();
    if(outputs<=0)return juce::String::fromUTF8("사용 가능한 물리 출력이 없습니다. 장치·환경 설정에서 출력 장치를 연결하세요.");
    if(bank.routing.outputChannels.size()!=state.layout.outputChannels.size())return juce::String::fromUTF8("저장된 출력 보정과 출력 배정의 채널 수가 다릅니다. 출력 배정을 다시 적용하세요.");
    for(auto role:{OutputRole::lfe,OutputRole::tr})
    {
        const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
        if(playbackOptionalCount(state,role)>(int)std::count_if(outputs.begin(),outputs.end(),[&](const auto& o){return o.role==role;}))
            return juce::String::fromUTF8("요청한 SUB·TR 개수에 필요한 물리 출력 배정이 없습니다. 출력 배정에서 실제 채널을 지정하세요.");
    }
    // The rows still follow the confirmed channel list, so comparing them with
    // the outputs of another list would name the wrong ones.
    if(bank.topology.isNotEmpty()&&bank.topology!=topology)
        return juce::String::fromUTF8("적용한 출력 장치·채널 구성이 현재 장치와 다릅니다. 출력 배정에서 현재 연결로 수정해 적용하세요.");
    // A real missing/overlapping endpoint is actionable even before the first
    // review. Do not hide it behind the generic unconfigured-bank prompt.
    if(ears&&state.selected==PlaybackOutputType::headphones)
    {
        if(bank.headphoneLeft<0||bank.headphoneRight<0)
            return juce::String::fromUTF8("헤드폰 물리 L/R이 지정되지 않았습니다. 재생 환경·출력 배정에서 왼쪽·오른쪽 출력을 고르세요.");
        if(bank.headphoneLeft==bank.headphoneRight)
            return juce::String::fromUTF8("헤드폰 L/R이 같은 물리 출력입니다. 재생 환경·출력 배정에서 서로 다른 두 출력을 고르세요.");
        if(bank.headphoneLeft>=outputs||bank.headphoneRight>=outputs)
            return juce::String::fromUTF8("저장된 헤드폰 물리 출력을 사용할 수 없습니다. 장치 연결을 확인하거나 재생 환경·출력 배정에서 실제 L/R을 고르세요.");
    }
    bool main=false;
    for(int i=0;i<(int)state.layout.outputChannels.size();++i)
    {
        const auto role=state.layout.outputChannels[(size_t)i].role;
        if(i>=outputs&&((role==OutputRole::speaker&&state.selected==PlaybackOutputType::speakers)
            ||(role==OutputRole::lfe&&playbackOptionalIncluded(state,i,role))||(role==OutputRole::tr&&playbackOptionalIncluded(state,i,role))))return juce::String::fromUTF8("사용하도록 배정한 출력이 현재 장치에 없습니다. 장치를 다시 연결하거나 출력 배정을 고쳐 적용하세요.");
        if(role==OutputRole::speaker)main=true;
        if(ears&&state.selected==PlaybackOutputType::headphones&&(i==bank.headphoneLeft||i==bank.headphoneRight)
            &&((role==OutputRole::lfe&&playbackOptionalIncluded(state,i,role))||(role==OutputRole::tr&&playbackOptionalIncluded(state,i,role))))
            return juce::String::fromUTF8("헤드폰 채널이 사용 중인 SUB·TR 출력과 겹칩니다. 다른 헤드폰 채널을 고르거나 SUB·TR 배정을 고쳐 적용하세요.");
    }
    if(state.selected==PlaybackOutputType::speakers&&!main)return juce::String::fromUTF8("배정된 스피커가 없습니다. 재생 환경·출력 배정에서 스피커 역할과 물리 출력을 배정하세요.");
    if(!bank.configured)
        return juce::String::fromUTF8("선택한 출력의 연결이 아직 적용되지 않았습니다. 실제 출력 채널을 배정해 적용하세요.");
    if(bank.topology!=topology)
        return juce::String::fromUTF8("현재 장치의 출력 배정이 없습니다. 실제 채널을 지정해 적용하세요.");
    if(!bank.correctionReviewed)return juce::String::fromUTF8("출력 보정 설정이 아직 적용되지 않았습니다. 보정 설정의 오류를 확인하고 적용하세요.");
    return {};
}
inline std::array<float,32> playbackOutputGains(const PlaybackOutputState& state)
{
    std::array<float,32> gains;const auto& bank=state.active();
    for(size_t i=0;i<gains.size();++i)
    {
        double db=std::clamp(state.systemDb,-100.0,0.0);
        const bool headphone=state.selected==PlaybackOutputType::headphones&&((int)i==bank.headphoneLeft||(int)i==bank.headphoneRight);
        if(!headphone&&i<state.layout.outputChannels.size()&&state.layout.outputChannels[i].role==OutputRole::tr)
            db+=std::clamp(bank.trGroupDb,-100.0,0.0)+std::clamp(bank.trDb[i],-100.0,0.0);
        if(headphone)db+=std::clamp(bank.headphoneDb,-100.0,0.0);
        gains[i]=juce::Decibels::decibelsToGain((float)db,-160.f);
    }
    return gains;
}
}
