#pragma once
#include "PlaybackOutputState.h"
#include <numeric>
#include <optional>
#include <utility>

namespace xtc
{
// Roles, corrections, routes and links are stored by position in the list of
// enabled device channels. Enabling or disabling a channel shifts that list, so
// PlaybackOutputState::ports remembers the physical channel behind every row.
struct OutputPortOrder
{
    std::vector<int> source; // stored row behind each output; -1 is a new, unused row
    int connected=0;         // the first outputs are the connected channels, the others are gone
    juce::StringArray to;    // the connected channels
    std::vector<bool> reused; // outputs that take over an unused row of another channel
    juce::String error; // Refuse a mapping that would discard a configured row.
    bool changes(size_t rows) const
    {
        if(source.size()!=rows)return true;
        for(size_t i=0;i<rows;++i)if(source[i]!=(int)i)return true;
        return false;
    }
    int find(int stored) const
    {
        const auto at=stored<0?source.end():std::find(source.begin(),source.end(),stored);
        return at==source.end()?-1:(int)std::distance(source.begin(),at);
    }
};
// One key per enabled channel in engine order, for example "ASIO|Interface|3".
inline juce::StringArray outputDevicePorts(const juce::String& topology)
{
    juce::StringArray ports;
    for(const auto& device:juce::StringArray::fromTokens(topology,";",""))
        if(device.contains("|outputs:"))
            for(const auto& channel:juce::StringArray::fromTokens(device.fromLastOccurrenceOf("|outputs:",false,false),",",""))
                if(channel.isNotEmpty())ports.add(device.upToLastOccurrenceOf("|outputs:",false,false)+"|"+channel);
    return ports;
}
inline juce::String outputPortDevice(const juce::String& port){return port.upToLastOccurrenceOf("|",false,false);}
// In every renderer mode but legacy, a custom route starts at an output. A legacy
// route starts at a renderer lane or at an input channel.
inline bool customRouteStartsAtOutput(spatial::RendererMode mode){return mode!=spatial::RendererMode::legacy;}

namespace port_order
{
inline bool names(const std::vector<juce::StringArray>& ports,const juce::StringArray& list)
{
    const int count=ports.size()==32?std::min(32,list.size()):list.size();
    if(count==0||count>(int)ports.size())return false;
    for(int i=0;i<count;++i)
    {
        if(!ports[(size_t)i].contains(list[i]))return false;
        // An alias from another interface is valid, but a physical port
        // cannot also name another row of this bank.
        for(size_t row=0;row<ports.size();++row)
            if(row!=(size_t)i&&ports[row].contains(list[i]))return false;
    }
    return true;
}
inline bool sameDevices(const juce::StringArray& a,const juce::StringArray& b)
{
    const auto within=[](const auto& x,const auto& y){return std::all_of(x.begin(),x.end(),[&](const auto& p)
        {return std::any_of(y.begin(),y.end(),[&](const auto& q){return outputPortDevice(p)==outputPortDevice(q);});});};
    return within(a,b)&&within(b,a);
}
inline bool hasProcessing(const OutputChannelConfig& output)
{
    return !(output.dsp==ChannelDspConfig{})||!(output.convolution==InputConvolutionConfig{})
        ||!(output.speakerCalibration==OutputResponseCalibration{})||!(output.trCalibration==OutputResponseCalibration{});
}
// Nothing would be lost if this row were given to another channel.
inline bool unused(const PlaybackOutputBank& bank,int row)
{
    const auto& output=bank.routing.outputChannels[(size_t)row];
    if(row==bank.headphoneLeft||row==bank.headphoneRight||(row<(int)bank.trDb.size()&&bank.trDb[(size_t)row]!=0)||(bank.legacyBindings&&output.role!=OutputRole::none)
        ||hasProcessing(output))return false;
    for(const auto& route:bank.customRoutes)if(route.output==row||route.input==row)return false;
    for(const auto& group:bank.routing.linkGroups)if(group.layer==ChannelLayer::hardwareOutput
        &&(group.hostChannel==row||std::find(group.memberChannels.begin(),group.memberChannels.end(),row)!=group.memberChannels.end()))return false;
    return true;
}
inline bool unused(const PlaybackOutputState& state,int row)
{
    const auto& output=state.layout.outputChannels[(size_t)row];
    return output.role==OutputRole::none&&!hasProcessing(output)
        &&std::all_of(state.banks.begin(),state.banks.end(),[&](const auto& bank){return unused(bank,row);});
}
template <typename Values,typename Value> void reorder(Values& values,const std::vector<int>& source,const Value& blank)
{
    const auto old=values;values.assign(source.size(),blank);
    for(size_t i=0;i<source.size();++i)if(juce::isPositiveAndBelow(source[i],(int)old.size()))values[i]=old[(size_t)source[i]];
}
// source names the old row behind each new one, or -1 for a new row.
inline void reorder(PlaybackOutputBank& bank,const std::vector<int>& source,bool routesStartAtOutput)
{
    const auto find=[&](int row)
    {const auto at=row<0?source.end():std::find(source.begin(),source.end(),row);return at==source.end()?-1:(int)std::distance(source.begin(),at);};
    OutputChannelConfig none;none.role=OutputRole::none;reorder(bank.routing.outputChannels,source,none);
    const auto levels=bank.trDb;bank.trDb={};
    for(size_t i=0;i<source.size()&&i<levels.size();++i)if(juce::isPositiveAndBelow(source[i],(int)levels.size()))bank.trDb[i]=levels[(size_t)source[i]];
    bank.headphoneLeft=find(bank.headphoneLeft);bank.headphoneRight=find(bank.headphoneRight);
    for(auto& route:bank.customRoutes){route.output=find(route.output);if(routesStartAtOutput)route.input=find(route.input);}
    std::erase_if(bank.customRoutes,[](const auto& route){return route.output<0||route.input<0;});
    for(auto& group:bank.routing.linkGroups)if(group.layer==ChannelLayer::hardwareOutput)
    {group.hostChannel=find(group.hostChannel);for(auto& member:group.memberChannels)member=find(member);std::erase(group.memberChannels,-1);}
    std::erase_if(bank.routing.linkGroups,[](const auto& group){return group.layer==ChannelLayer::hardwareOutput&&(group.hostChannel<0||group.memberChannels.empty());});
}
}
// Older projects do not store the ports. Their rows follow a confirmed channel list:
// the connected one if either output was confirmed on it, else the selected output's.
inline std::vector<juce::StringArray> storedOutputPorts(const PlaybackOutputState& state,const juce::String& topology)
{
    auto ports=state.ports;
    if(ports.empty())
    {
        const auto& own=state.active().topology;const auto& other=state.banks[(size_t)(1-(int)state.selected)].topology;
        const auto list=outputDevicePorts(own==topology||other==topology?topology:outputDevicePorts(own).isEmpty()?other:own);
        for(const auto& port:list)ports.push_back(juce::StringArray(port));
    }
    ports.resize(state.layout.outputChannels.size());return ports;
}
// SUB and TR outputs that an output type plays, including those whose channel is gone.
inline bool playbackOptionalUsed(const PlaybackOutputState& state,PlaybackOutputType type,int row)
{
    const auto& bank=state.banks[(size_t)type];const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
    if(!juce::isPositiveAndBelow(row,(int)outputs.size()))return false;
    const auto role=outputs[(size_t)row].role;
    if((role!=OutputRole::lfe||!bank.includeSubs)&&(role!=OutputRole::tr||!bank.includeTr))return false;
    const int count=role==OutputRole::lfe?bank.includedSubCount:bank.includedTrCount;
    return count<0||std::count_if(outputs.begin(),outputs.begin()+row+1,[&](const auto& o){return o.role==role;})<=count;
}
// Rows that an output type plays, including those whose channel is gone.
inline bool playbackRowUsed(const PlaybackOutputState& state,PlaybackOutputType type,int row)
{
    const auto& bank=state.banks[(size_t)type];const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
    if(!juce::isPositiveAndBelow(row,(int)outputs.size()))return false;
    if(type==PlaybackOutputType::headphones&&(row==bank.headphoneLeft||row==bank.headphoneRight))return true;
    const auto role=outputs[(size_t)row].role;
    if(role!=OutputRole::lfe&&role!=OutputRole::tr)return type==PlaybackOutputType::speakers&&(role==OutputRole::speaker||role==OutputRole::custom);
    return playbackOptionalUsed(state,type,row);
}
// Gives the rows of an older project their ports. That version numbered the rows of
// each output by the list on which it was confirmed. With two different lists one
// output keeps its rows, the connected one if possible, and the rows of the other one
// move to their own channels. Nothing is decided before a device is connected.
inline void adoptOutputPorts(PlaybackOutputState& state,const juce::String& topology,bool routesStartAtOutput)
{
    if(!state.ports.empty())
    {
        state.ports.resize(state.layout.outputChannels.size());
        for(auto& bank:state.banks)
            if(!port_order::names(state.ports,outputDevicePorts(bank.topology)))bank.topology.clear();
        return;
    }
    const std::array<juce::StringArray,2> lists{outputDevicePorts(state.banks[0].topology),outputDevicePorts(state.banks[1].topology)};
    const auto rows=state.layout.outputChannels.size();
    const bool consistent=rows<=32&&std::all_of(state.banks.begin(),state.banks.end(),[&](const auto& bank){return bank.routing.outputChannels.size()==rows;});
    if(lists[0].isEmpty()||lists[1].isEmpty()||lists[0]==lists[1]||!consistent){state.ports=storedOutputPorts(state,topology);return;}
    const auto to=outputDevicePorts(topology);if(to.isEmpty())return;
    const size_t own=(size_t)state.selected,kept=lists[own]==to||lists[1-own]!=to?own:1-own,moved=1-kept;const auto& list=lists[moved];
    state.ports.resize(rows);for(int i=0;i<lists[kept].size()&&i<(int)rows;++i)state.ports[(size_t)i].add(lists[kept][i]);
    // The layout belongs to the speakers. Headphones use it for SUB and TR only. If the
    // two lists put one of those on different channels, nobody knows which one is meant.
    bool shared=true;
    for(int row=0;row<(int)rows;++row)
        if(playbackOptionalUsed(state,PlaybackOutputType::headphones,row)&&(row<lists[0].size()?lists[0][row]:juce::String())!=(row<lists[1].size()?lists[1][row]:juce::String()))shared=false;
    const bool layoutMoves=moved==0;
    // The two legacy lists are the only record of the separate bindings.
    // Publishing headphone ports for the untouched speaker rows would turn
    // that record into a contradictory modern document on the next save.
    if(!shared&&layoutMoves)
    {
        state.ports.clear();
        state.banks[moved].correctionReviewed=false;
        return;
    }
    {
        auto ports=state.ports;std::vector<int> source(rows,-1);
        const auto open=[&](size_t row){return source[row]<0&&(layoutMoves||state.layout.outputChannels[row].role==OutputRole::none)&&port_order::unused(state.banks[kept],(int)row);};
        const auto put=[&](size_t row,int from){if(row>=source.size()){source.resize(row+1,-1);ports.resize(row+1);}source[row]=from;};
        const int known=std::min(list.size(),(int)rows);std::vector<int> later;
        for(int i=0;i<known;++i)
        {
            const auto at=std::find_if(ports.begin(),ports.end(),[&](const auto& row){return row.contains(list[i]);});
            if(at!=ports.end())put((size_t)std::distance(ports.begin(),at),i);else later.push_back(i);
        }
        for(const int i:later)
        {
            // Different interfaces share a row, as they do after a replacement.
            const auto& here=ports[(size_t)i];const bool other=std::none_of(here.begin(),here.end(),[&](const auto& p){return outputPortDevice(p)==outputPortDevice(list[i]);});
            size_t row=source[(size_t)i]<0&&(here.isEmpty()?open((size_t)i):other)?(size_t)i:ports.size();
            for(size_t n=0;row==ports.size()&&n<ports.size();++n)if(ports[n].isEmpty()&&open(n))row=n;
            put(row,i);ports[row].add(list[i]);
        }
        for(int i=known;i<(int)rows;++i)
        {
            if(port_order::unused(state.banks[moved],i)&&(!layoutMoves||state.layout.outputChannels[(size_t)i].role==OutputRole::none))continue;
            size_t row=source[(size_t)i]<0&&ports[(size_t)i].isEmpty()?(size_t)i:ports.size();
            for(size_t n=0;row==ports.size()&&n<ports.size();++n)if(ports[n].isEmpty()&&open(n))row=n;
            put(row,i);
        }
        if(source.size()<=32)
        {
            OutputChannelConfig none;none.role=OutputRole::none;
            port_order::reorder(state.banks[moved],source,routesStartAtOutput);
            if(layoutMoves)port_order::reorder(state.layout.outputChannels,source,none);else state.layout.outputChannels.resize(source.size(),none);
            state.banks[kept].routing.outputChannels.resize(source.size(),none);state.ports=std::move(ports);
            for(size_t i=0;!state.banks[1].legacyBindings&&i<source.size();++i)
            {
                const auto& layout=state.layout.outputChannels[i];auto& output=state.banks[1].routing.outputChannels[i];
                if(output.role!=layout.role&&(layout.role==OutputRole::lfe||layout.role==OutputRole::tr))output.source=layout.source;
                output.role=layout.role;output.speakerPosition=layout.speakerPosition;output.endpoint.id=layout.endpoint.id;output.endpoint.positioned=layout.endpoint.positioned;
                output.endpoint.azimuth=layout.endpoint.azimuth;output.endpoint.elevation=layout.endpoint.elevation;output.endpoint.distance=layout.endpoint.distance;
            }
        }
        else {state.ports.clear();state.banks[moved].correctionReviewed=false;return;}
    }
    for(size_t i=0;i<2;++i)if(!port_order::names(state.ports,lists[i])||(i==moved&&!shared))state.banks[i].topology.clear();
}
inline OutputPortOrder orderOutputs(const PlaybackOutputState& state,const juce::String& topology)
{
    OutputPortOrder order;order.to=outputDevicePorts(topology);order.connected=std::min(32,order.to.size());
    auto ports=storedOutputPorts(state,topology);const int rows=(int)ports.size();
    order.source.resize((size_t)rows);std::iota(order.source.begin(),order.source.end(),0);
    if(order.to.isEmpty())return order;
    for(const auto& bank:state.banks)if((int)bank.routing.outputChannels.size()!=rows)
    {
        order.connected=std::min(rows,order.connected);
        order.error=juce::String::fromUTF8("출력 배정과 보정의 채널 수가 다릅니다. 프로젝트를 확인하세요.");
        return order;
    }
    if(rows>32)
    {
        // Ear indices and TR levels cannot move beyond lane 32. A wide
        // document can name blank rows, but must keep its physical order.
        for(int i=0;i<rows&&i<order.to.size();++i)
            if(ports[(size_t)i].isEmpty())ports[(size_t)i].add(order.to[i]);
        if(!port_order::names(ports,order.to))
            order.error=juce::String::fromUTF8("32행을 넘는 프로젝트는 출력 순서를 바꿀 수 없습니다. 장치의 채널 설정을 원래대로 복원하세요.");
        return order;
    }
    std::vector<int> source((size_t)order.connected,-1);std::vector<bool> used((size_t)rows,false);
    order.reused.resize((size_t)order.connected);
    const auto take=[&](int output,const auto& fits)
    {
        for(int row=0;row<rows&&source[(size_t)output]<0;++row)
            if(!used[(size_t)row]&&fits(ports[(size_t)row],row)){source[(size_t)output]=row;used[(size_t)row]=true;}
    };
    for(int i=0;i<order.connected;++i)take(i,[&](const auto& row,int){return row.contains(order.to[i]);});
    juce::StringArray present,known;for(const auto& port:order.to)present.addIfNotAlreadyThere(outputPortDevice(port));
    std::vector<bool> connected((size_t)rows,false);
    for(int row=0;row<rows;++row)for(const auto& port:ports[(size_t)row])
    {const auto device=outputPortDevice(port);known.addIfNotAlreadyThere(device);if(present.contains(device))connected[(size_t)row]=true;}
    for(int i=0;i<order.connected;++i)
    {
        if(source[(size_t)i]>=0)continue;
        const bool seen=known.contains(outputPortDevice(order.to[i]));
        // A device seen for the first time replaces one that is gone, output by output.
        // A new channel of a known device never takes over another channel's settings.
        take(i,[&](const auto& names,int row){return names.isEmpty()||(!seen&&!connected[(size_t)row]);});
        if(source[(size_t)i]>=0)continue;
        take(i,[&](const auto&,int row){return port_order::unused(state,row);});order.reused[(size_t)i]=true;
    }
    for(int row=0;row<rows;++row)if(!used[(size_t)row])source.push_back(row);
    while(source.size()>32)
    {
        auto last=std::find_if(source.rbegin(),source.rend()-order.connected,[&](int row){return port_order::unused(state,row);});
        if(last==source.rend()-order.connected)
        {
            order.connected=std::min(rows,order.connected);
            order.error=juce::String::fromUTF8("기존 출력 보정을 유지하려면 32행을 초과합니다. 장치에서 사용할 채널 수를 줄인 뒤 다시 배정하세요.");
            return order;
        }
        source.erase(std::next(last).base());
    }
    order.source=std::move(source);return order;
}
// The SUB and TR outputs that headphones keep when the given outputs become the ears.
// The page of the headphones can always switch one off, so it never has to wait for
// the layout page, which in turn never looks at the ears.
struct HeadphoneOptionals
{
    int subs=0,tr=0;
    bool changes=false;   // the headphones have another count now
    bool overlaps=false;  // an ear takes a playing output although two others are free
    std::vector<int> off; // outputs that stop, in the numbering of the order
    std::vector<int> ahead; // connected outputs that were not used and now come before one that was
    bool blocked=false;   // an output stops because its channel is gone or becomes an ear
};
inline HeadphoneOptionals headphoneOptionals(const PlaybackOutputState& state,const OutputPortOrder& order,int left,int right)
{
    HeadphoneOptionals result;const auto& bank=state.banks[1];const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
    int available=0;for(int i=0;i<order.connected&&i<(int)order.source.size();++i)available+=!playbackOptionalUsed(state,PlaybackOutputType::headphones,order.source[(size_t)i]);
    for(const auto role:{OutputRole::lfe,OutputRole::tr})
    {
        // Counts mean the first outputs of a role. Whatever follows a missing one stops
        // too, because no count could keep it without starting an unwanted output.
        int& kept=role==OutputRole::lfe?result.subs:result.tr;bool running=true;int ahead=-1;
        for(int i=0;i<(int)order.source.size();++i)
        {
            const int row=order.source[(size_t)i];
            if(!juce::isPositiveAndBelow(row,(int)outputs.size())||outputs[(size_t)row].role!=role)continue;
            const bool used=playbackOptionalUsed(state,PlaybackOutputType::headphones,row),ear=i==left||i==right;
            result.overlaps=result.overlaps||(used&&ear&&i<order.connected&&available>=2);
            if(running&&!used&&i<order.connected)ahead=i;
            running=running&&used&&!ear&&i<order.connected;
            if(running)++kept;
            if(running||!used)continue;
            result.off.push_back(i);
            if(ear||i>=order.connected||ahead<0)result.blocked=true;
            else if(std::find(result.ahead.begin(),result.ahead.end(),ahead)==result.ahead.end())result.ahead.push_back(ahead);
        }
        const bool enabled=role==OutputRole::lfe?bank.includeSubs:bank.includeTr;const int count=role==OutputRole::lfe?bank.includedSubCount:bank.includedTrCount;
        const int declared=!enabled?0:count>=0?count:(int)std::count_if(outputs.begin(),outputs.end(),[&](const auto& o){return o.role==role;});
        result.changes=result.changes||kept!=declared;
    }
    return result;
}
// Commit only a checked order, using exactly the rows shown in the preview.
inline void alignAdoptedOutputs(PlaybackOutputState& state,const juce::String& topology,
                                const OutputPortOrder& order,bool routesStartAtOutput)
{
    jassert(order.error.isEmpty());
    if(state.ports.empty()&&!state.layout.outputChannels.empty()&&!order.changes(state.layout.outputChannels.size())
        &&state.banks[1].topology==topology)
    {
        // Changing only the ears does not resolve ambiguous legacy SUB/TR ports.
        return;
    }
    auto ports=storedOutputPorts(state,topology);
    std::array<bool,2> named{},carried{};std::array<std::vector<bool>,2> used;
    for(size_t i=0;i<2;++i)
    {
        const auto list=outputDevicePorts(state.banks[i].topology);
        named[i]=port_order::names(ports,list);carried[i]=named[i]&&port_order::sameDevices(list,order.to);
        for(const int row:order.source)used[i].push_back(playbackRowUsed(state,(PlaybackOutputType)i,row));
        for(size_t n=(size_t)order.connected;n<order.source.size();++n)carried[i]=carried[i]&&!used[i][n];
    }
    if(order.changes(state.layout.outputChannels.size()))
    {
        OutputChannelConfig none;none.role=OutputRole::none;
        port_order::reorder(state.layout.outputChannels,order.source,none);port_order::reorder(ports,order.source,juce::StringArray{});
        for(auto& bank:state.banks)port_order::reorder(bank,order.source,routesStartAtOutput);
    }
    const int namedRows=ports.size()>32?order.to.size():order.connected;
    for(int i=0;i<namedRows&&i<(int)ports.size();++i)
    {
        // A row keeps the port of a replaced device for the way back, but never the
        // port of another connected output or of a channel that only lent its row.
        auto& row=ports[(size_t)i];const auto port=order.to[i];
        for(int n=row.size();--n>=0;)if(row[n]!=port&&((i<(int)order.reused.size()&&order.reused[(size_t)i])
            ||order.to.contains(row[n])||outputPortDevice(row[n])==outputPortDevice(port)))row.remove(n);
        row.addIfNotAlreadyThere(port);
    }
    state.ports=std::move(ports);
    // Every channel kept its settings, so a confirmation for the same device still
    // holds. For another list it must not match again while the rows disagree with it.
    for(size_t i=0;i<2;++i)
    {
        auto& bank=state.banks[i];
        // A returning SUB can come before the one that was chosen. Then the count means another output.
        for(size_t n=0;n<used[i].size();++n)carried[i]=carried[i]&&playbackRowUsed(state,(PlaybackOutputType)i,(int)n)==used[i][n];
        if(carried[i])bank.topology=topology;
        else if(!named[i]||!port_order::names(state.ports,outputDevicePorts(bank.topology)))bank.topology.clear();
    }
}
// Legacy migration may itself move rows, so keep it tentative until the
// complete mapping fits. Modern documents need no extra copy of room data.
inline juce::String alignOutputs(PlaybackOutputState& state,const juce::String& topology,bool routesStartAtOutput)
{
    std::optional<PlaybackOutputState> migrated;
    if(state.ports.empty())migrated=state;
    auto& candidate=migrated?*migrated:state;
    if(migrated)adoptOutputPorts(candidate,topology,routesStartAtOutput);
    const auto order=orderOutputs(candidate,topology);
    if(order.error.isNotEmpty()||order.to.isEmpty())return order.error;
    if(!migrated)adoptOutputPorts(candidate,topology,routesStartAtOutput);
    alignAdoptedOutputs(candidate,topology,order,routesStartAtOutput);
    if(migrated)state=std::move(candidate);
    return {};
}
// Connects the headphones to two connected outputs. Returns the reason if that is not possible.
inline juce::String applyHeadphoneOutputs(PlaybackOutputState& state,const juce::String& topology,int left,int right,bool routesStartAtOutput)
{
    auto next=state;adoptOutputPorts(next,topology,routesStartAtOutput);
    const auto order=orderOutputs(next,topology);
    if(order.error.isNotEmpty())return order.error;
    if(!juce::isPositiveAndBelow(left,order.connected)||!juce::isPositiveAndBelow(right,order.connected))
        return juce::String::fromUTF8("헤드폰은 연결된 첫 32개 출력 중에서 지정하세요.");
    const auto optional=headphoneOptionals(next,order,left,right);
    alignAdoptedOutputs(next,topology,order,routesStartAtOutput);
    auto& bank=next.banks[1];bank.headphoneLeft=left;bank.headphoneRight=right;
    bank.configured=bank.correctionReviewed=true;bank.legacyBindings=false;bank.topology=topology;
    if(optional.changes&&!optional.overlaps)
    {bank.includeSubs=optional.subs>0;bank.includeTr=optional.tr>0;bank.includedSubCount=optional.subs;bank.includedTrCount=optional.tr;}
    const auto selected=std::exchange(next.selected,PlaybackOutputType::headphones);
    const auto error=playbackOutputSetupError(next,outputDevicePorts(topology).size(),topology);
    next.selected=selected;if(error.isEmpty())state=std::move(next);
    return error;
}
}
