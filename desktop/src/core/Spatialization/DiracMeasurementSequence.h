#pragma once
#include "SpatialLayout.h"
#include <juce_core/juce_core.h>
#include <set>

namespace xtc::spatial
{
// Named-role default for recorded Dirac responses, not PCM channel order and
// not a promise about device-configurable measurement sequence numbers.
// One contract serves layout imports and raw sweep templates. Device/project
// metadata or an explicit sequence overrides this default without brand tests.
inline juce::String diracLayoutOrder(const SpatialLayout& layout)
{
    static constexpr const char* roles[]{"FL","FC","FR","SL","SR","BL","BR","BC",
        "HFL","HFR","HFC","HSL","HSR","TFL","TFR","TML","TMR","TBL","TBR","TC","FWL","FWR"};
    std::set<std::string> expected;
    for(const auto& channel:layout.channels)
        if(!channel.isLfe&&!expected.insert(channel.id).second)return {};
    juce::StringArray result;
    for(const auto* id:roles)if(expected.erase(id))result.add(id);
    return expected.empty()?result.joinIntoString(", "):juce::String{};
}

enum class DiracSweepRole { response, subwoofer, firstSpeakerReference };
struct DiracSweepEvent { juce::String id; DiracSweepRole role; };
struct DiracSweepPlan
{
    std::vector<DiracSweepEvent> events;
    juce::String error;
    explicit operator bool()const noexcept{return error.isEmpty()&&!events.empty();}
    bool matchesEventCount(size_t count)const noexcept{return (bool)*this&&events.size()==count;}
};
// Subwoofers/reference are events, never extra directional IRs. Call once per
// recorded calibration pass; a packed multi-layout bank deduplicates roles only
// AFTER each pass has been identified, never by dropping raw repeat slots.
inline DiracSweepPlan diracSweepPlan(const SpatialLayout& layout,int subwoofers,
    bool finalReference=true,const juce::String& explicitDirectionSequence={})
{
    DiracSweepPlan plan;
    if(subwoofers<0||subwoofers>4){plan.error="Use 0..4 recorded subwoofer groups.";return plan;}
    auto text=explicitDirectionSequence.isEmpty()?diracLayoutOrder(layout):explicitDirectionSequence;
    std::set<std::string> expected;
    for(const auto& c:layout.channels)if(!c.isLfe)expected.insert(c.id);
    for(auto token:juce::StringArray::fromTokens(text,",",""))
    {
        token=token.trim();
        if(!expected.erase(token.toStdString())){plan.error="Recorded sequence has an unknown or duplicate direction.";plan.events.clear();return plan;}
        plan.events.push_back({token,DiracSweepRole::response});
    }
    if(!expected.empty()||plan.events.empty()){plan.error="Recorded sequence must cover every selected direction once.";plan.events.clear();return plan;}
    for(int sub=0;sub<subwoofers;++sub)plan.events.push_back({"SUB"+juce::String(sub+1),DiracSweepRole::subwoofer});
    if(finalReference)plan.events.push_back({plan.events.front().id,DiracSweepRole::firstSpeakerReference});
    return plan;
}
inline juce::String diracSweepText(const DiracSweepPlan& plan)
{
    if(!plan)return {};
    juce::StringArray text;
    for(const auto& event:plan.events)text.add(event.id+(event.role==DiracSweepRole::firstSpeakerReference?"_repeat":""));
    return text.joinIntoString(", ");
}
}
