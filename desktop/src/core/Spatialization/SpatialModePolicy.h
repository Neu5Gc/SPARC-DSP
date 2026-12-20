#pragma once
#include "SpatialConfiguration.h"

namespace xtc::spatial
{
// Editing a view does not activate a renderer. Resolve these capabilities from
// either an immutable design request or the installed graph, never a mixture.
enum class RendererKind { stereoXtc, speakerDownmix, sharedSpeakerXtc, measuredSpeakerXtc, measuredHeadphones };
struct ModePolicy
{
    RendererKind renderer;
    bool headphones, directSpeakers, shared, measured;
    bool systemCorrection, voicing, legacyBass, removePreOnset;
};
inline ModePolicy modePolicy(const SpatialConfiguration& c)
{
    const bool hp=c.destination==RenderDestination::headphones;
    const bool direct=!hp&&!c.speakerXtcEnabled;
    const bool shared=!direct&&!hp&&c.sharedModel;
    const bool measured=!direct&&!c.sharedModel;
    const bool voice=hp&&measured&&c.headphoneVoicing.mode!=0;
    return {hp?RendererKind::measuredHeadphones:direct?RendererKind::speakerDownmix:
        shared?RendererKind::sharedSpeakerXtc:RendererKind::measuredSpeakerXtc,
        hp,direct,shared,measured,measured&&c.correctionMode!=0,voice,
        measured&&c.bassReplacementMode!=0&&!voice,hp&&measured&&(c.headphoneRemovePreOnset||voice)};
}
inline const char* rendererName(RendererKind kind)
{
    switch(kind)
    {
        case RendererKind::stereoXtc:return "Stereo XTC path";
        case RendererKind::speakerDownmix:return "Speakers / ordinary downmix";
        case RendererKind::sharedSpeakerXtc:return "Speakers / Shared XTC";
        case RendererKind::measuredSpeakerXtc:return "Speakers / measured XTC";
        case RendererKind::measuredHeadphones:return "Headphones / measured BRIR";
    }
    return "Unknown renderer";
}
inline juce::String modeUnavailableReason(const SpatialConfiguration& c)
{
    if(c.destination==RenderDestination::headphones&&c.sharedModel)
        return "Headphone rendering requires measured BRIRs.";
    if(modePolicy(c).shared)
        for(const auto& d:makeLayout(c.listeningLayout).channels)
            if(!d.isLfe && std::abs(d.elevationDegrees)>0.001 && std::abs(std::abs(d.elevationDegrees)-30.0)>0.001)
                return "Shared HRTF supports only -30 / 0 / +30 degree elevations. Choose a supported listening layout or measured BRIR; Upmix directions can still be downmixed.";
    return {};
}
inline void selectDestination(SpatialConfiguration& c,RenderDestination destination)
{
    if(c.destination==destination)return;
    if(c.destination==RenderDestination::speakers)c.speakerSharedModel=c.sharedModel;
    c.destination=destination;
    c.sharedModel=destination==RenderDestination::headphones?false:c.speakerSharedModel;
}
}
