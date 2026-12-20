#pragma once
#include <array>
#include <cstdint>
#include "DolbyMetadata.h"
#include "MatScene.h"
namespace xtc::avr {
// Stable receiver lanes retain the original eight identities; lane8 adds Cs/BC.
inline constexpr std::array<unsigned,9> bedSpeakerBits{1,2,4,8,16,32,512,1024,256};
inline constexpr unsigned supportedBedMask=0x73f;
// Decoder-interface room coordinates: x left->right, y front->back, z ear-plane->ceiling.
// One metadata sample shares the exact source-sample clock with its object PCM.
struct ObjectPoint {float x=.5f,y=.5f,z=0,gain=0;bool operator==(const ObjectPoint&) const=default;};
struct Frame {
    std::array<float,sceneChannels> pcm{};
    std::array<ObjectPoint,sceneChannels> points{};
    MatSceneMetadata mat{};
    TrimState trim{};
    BedMetadata bed{};
    TrueHdMetadata trueHd{};
    std::uint32_t bedMask=0; // 0 preserves the historical raw-PCM eight-lane contract.
    // Consumer epoch, not the driver's generation. Changes also on reconnect,
    // lost input or a receiver reset, so downstream FIR history can be retired.
    std::uint64_t epoch=0;
    bool objects=false;
    std::uint8_t pcmChannels=0; // Negotiated raw-PCM count; 0 for encoded/unknown, never inferred from storage width.
    float& operator[](std::size_t i) noexcept{return pcm[i];}
    const float& operator[](std::size_t i)const noexcept{return pcm[i];}
    void fill(float v)noexcept{pcm.fill(v);}
    bool operator==(const Frame&)const=default;
};
// Keep MAT's static identities separate from the legacy LFE+15-object contract.
// No MAT decoder is admitted merely because storage now has room for 32 sources.
inline bool validMatFrame(const Frame& f)noexcept {
    return validMatScene(f.mat)&&(!f.mat.version||(f.objects&&!f.bedMask&&!f.pcmChannels
        &&f.trueHd==TrueHdMetadata{}&&f.bed==BedMetadata{}&&f.trim==TrimState{}));
}
// Trusted input identities only. JOC/TrueHD object coordinates and storage
// width cannot identify a front BED. MAT explicitly binds its static lanes.
inline std::array<int,2> stereoFrontLanes(const Frame& f)noexcept {
    std::array<int,2> lanes{-1,-1};
    if(!validMatFrame(f))return lanes;
    if(f.mat.version){
        if(activeMatSource(f.mat,1))lanes[0]=1;
        if(activeMatSource(f.mat,2))lanes[1]=2;
        return lanes;
    }
    if(f.objects||f.trueHd.version||(f.bedMask&~supportedBedMask)
       ||(f.bed.codec&&(!f.bedMask||!validBedMetadata(f.bed))))return lanes;
    if(f.bedMask){
        for(int ear=0;ear<2;++ear)if(f.bedMask&bedSpeakerBits[(size_t)ear])lanes[(size_t)ear]=ear;
    }
    else if(!f.bed.codec&&f.pcmChannels>=2&&f.pcmChannels<=16)lanes={0,1};
    return lanes;
}
}
