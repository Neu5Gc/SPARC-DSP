// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "OutputPortOrder.h"

namespace xtc
{
// Finds the outputs of a correction file in the current assignment. Row numbers say
// nothing: they change with every channel that is switched on or off.
struct CorrectionRows
{
    std::vector<int> from;  // file row for every stored row, -1 leaves it alone
    std::vector<int> open;  // corrected file rows without a counterpart; -1 and -2 are the left and right ear
    std::vector<int> skipped; // the same for corrections that the file can do without
};
inline bool hasCorrection(const OutputChannelConfig& o)
{
    const auto* device=physicalResponseCalibration(o);
    return !(o.dsp==ChannelDspConfig{})||!(o.convolution==InputConvolutionConfig{})||(device&&!(*device==OutputResponseCalibration{}));
}
// The rows of a bank as they are played: roles from the layout, ears as HPL and HPR.
inline std::vector<OutputChannelConfig> correctionOutputs(const PlaybackOutputState& state,PlaybackOutputType type)
{
    const auto& bank=state.banks[(size_t)type];auto rows=bank.routing.outputChannels;
    for(size_t i=0;i<rows.size();++i)
    {
        if(!bank.legacyBindings&&i<state.layout.outputChannels.size())
        {const auto& layout=state.layout.outputChannels[i];rows[i].role=layout.role;rows[i].speakerPosition=layout.speakerPosition;}
        if(type!=PlaybackOutputType::headphones||((int)i!=bank.headphoneLeft&&(int)i!=bank.headphoneRight))continue;
        const bool right=(int)i==bank.headphoneRight;rows[i].role=OutputRole::headphone;rows[i].speakerPosition=right?"HPR":"HPL";
        rows[i].source=right?OutputSourceSelect::programBusRight:OutputSourceSelect::programBusLeft;
    }
    return rows;
}
// Version a37cfa9 did not mark the ears. They are the rows with the feed of an ear,
// but an earlier pair can still have it. Among several the rows of the present pair
// count, as in that version. Returns -1 if the ear cannot be told.
inline int correctionEar(const std::vector<OutputChannelConfig>& file,const std::vector<OutputChannelConfig>& now,bool right)
{
    const auto feeds=[](const OutputChannelConfig& o,bool side){return o.source==(side?OutputSourceSelect::programBusRight:OutputSourceSelect::programBusLeft);};
    const auto marked=[](const std::vector<OutputChannelConfig>& rows,bool side)
    {
        const auto at=std::find_if(rows.begin(),rows.end(),[&](const auto& o){return o.role==OutputRole::headphone&&o.speakerPosition==(side?"HPR":"HPL");});
        return at==rows.end()?-1:(int)std::distance(rows.begin(),at);
    };
    if(const int row=marked(file,right);row>=0)return row;
    std::vector<int> all;bool corrected=false;
    for(int i=0;i<(int)file.size();++i)if(feeds(file[(size_t)i],right)){all.push_back(i);corrected=corrected||hasCorrection(file[(size_t)i]);}
    if(all.size()==1)return all.front();
    const int left=marked(now,false),other=marked(now,true);
    if(left>=0&&other>=0&&left<(int)file.size()&&other<(int)file.size()&&feeds(file[(size_t)left],false)&&feeds(file[(size_t)other],true))return right?other:left;
    return corrected||all.empty()?-1:all.front();
}
// ports are empty for files of older versions. connected tells whether a stored row
// has a channel: without one it stands behind the others, whatever its old place was.
// used tells which rows the exported output played; older files do not say it.
inline CorrectionRows matchCorrection(const std::vector<OutputChannelConfig>& file,const std::vector<juce::StringArray>& filePorts,
    const std::vector<OutputChannelConfig>& now,const std::vector<juce::StringArray>& ports,const std::vector<bool>& connected,PlaybackOutputType type,const std::vector<bool>& used={})
{
    CorrectionRows result;result.from.assign(now.size(),-1);
    const bool phones=type==PlaybackOutputType::headphones;std::vector<bool> done(file.size(),false);
    const auto plays=[&](const OutputChannelConfig& o){return o.role!=OutputRole::none&&(!phones||o.role==OutputRole::lfe||o.role==OutputRole::tr);};
    if(phones)
        for(const bool right:{false,true})
        {
            const int row=correctionEar(file,now,right);
            const auto feeds=[&](const OutputChannelConfig& o){return o.source==(right?OutputSourceSelect::programBusRight:OutputSourceSelect::programBusLeft);};
            const bool named=std::any_of(file.begin(),file.end(),feeds);
            const auto at=std::find_if(now.begin(),now.end(),[&](const auto& o){return o.role==OutputRole::headphone&&o.speakerPosition==(right?"HPR":"HPL");});
            if(row>=0)done[(size_t)row]=true;
            for(int i=0;row>=0&&file[(size_t)row].role!=OutputRole::headphone&&i<(int)file.size();++i)
                if(i!=row&&feeds(file[(size_t)i])&&hasCorrection(file[(size_t)i])){result.skipped.push_back(right?-2:-1);break;}
            if(row>=0&&at!=now.end())result.from[(size_t)std::distance(now.begin(),at)]=row;
            else if(row>=0?hasCorrection(file[(size_t)row]):std::any_of(file.begin(),file.end(),[&](const auto& o)
                {return hasCorrection(o)&&(named?feeds(o):!plays(o));}))
                result.open.push_back(row>=0?row:right?-2:-1);
        }
    for(size_t first=0;first<file.size();++first)
    {
        if(done[first]||!plays(file[first]))continue;
        const auto same=[&](const OutputChannelConfig& o){return o.role==file[first].role&&o.speakerPosition==file[first].speakerPosition;};
        std::vector<int> theirs,ours;
        for(size_t i=first;i<file.size();++i)if(!done[i]&&same(file[i])){theirs.push_back((int)i);done[i]=true;}
        for(size_t i=0;i<now.size();++i)if(same(now[i]))ours.push_back((int)i);
        // Several TR or custom outputs share one name. Their channels tell them apart,
        // on another device their order does.
        const auto all=theirs;
        if(all.size()>1||ours.size()>1)
            for(const int row:all)
            {
                if((size_t)row>=filePorts.size())continue;
                const auto at=std::find_if(ours.begin(),ours.end(),[&](int i){return (size_t)i<ports.size()&&std::any_of(ports[(size_t)i].begin(),ports[(size_t)i].end(),[&](const auto& p){return filePorts[(size_t)row].contains(p);});});
                if(at==ours.end())continue;
                result.from[(size_t)*at]=row;ours.erase(at);std::erase(theirs,row);
            }
        const bool ordered=(all.size()==1&&ours.size()==1)||std::all_of(ours.begin(),ours.end(),[&](int i){return (size_t)i<connected.size()&&connected[(size_t)i];});
        if(ordered&&theirs.size()==ours.size()){for(size_t i=0;i<ours.size();++i)result.from[(size_t)ours[i]]=theirs[i];continue;}
        // The ears do not wait for a SUB or TR that the headphones did not play.
        for(const int row:theirs)if(hasCorrection(file[(size_t)row]))
            (phones&&!((size_t)row<used.size()&&used[(size_t)row])?result.skipped:result.open).push_back(row);
    }
    return result;
}
}
