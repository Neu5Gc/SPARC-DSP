#pragma once
#include "SceneFrames.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc::avr {
// ETSI TS103448 v1.1.1 table7 and clause5.3. Geometry/panning remains
// SPARC's renderer; this implements the separately specified trim gain.
struct SpeakerTrimLayout {
    int mid=-1,top=-1;
    bool stereo=false;
    int configuration()const noexcept {
        if(mid<0||top<0)return -1;
        return (top==0?0:top==2?3:6)+(mid==0?0:mid<4?1:2);
    }
};
class SpeakerTrim {
public:
    void prepare(SpeakerTrimLayout value)noexcept {layout=value;}
    bool supports(const TrimState& trim,DolbyRenderTarget target)const noexcept {
        if(!validTrim(trim)||(trim.wire==1&&trim.warp==1))return false;
        if(target==DolbyRenderTarget::directBinaural||trim.wire==0)return true;
        if(trim.warp!=0)return false; // Room warp/ProLogic/LoRo are separate algorithms.
        if(trim.global==1)return true;
        const auto index=layout.configuration();if(index<0)return false;
        if(trim.global!=2)return true;
        const auto& config=trim.configs[(size_t)index];
        // Front/back balance needs a position transform, not scalar trim.
        return config.mode!=2||(config.presence&24)==0;
    }
    bool gain(const TrimState& trim,DolbyRenderTarget target,const ObjectPoint& point,
              unsigned object,float& result)const noexcept {
        result=1;
        if(!supports(trim,target)||object>=16)return false;
        if(!std::isfinite(point.x)||!std::isfinite(point.y)||!std::isfinite(point.z))return false;
        if(target==DolbyRenderTarget::directBinaural||trim.wire==0||object==0
           ||trim.global==1||(trim.disabledObjects&(1u<<object)))return true;
        // ObjectTimeline accumulates up to2048 float ramp steps. Allow its
        // bounded rounding at room edges; do not admit genuinely outside-room
        // metadata. Clamp only the coordinates used for trim, never audio gain.
        constexpr float rounding=2048.f*std::numeric_limits<float>::epsilon();
        if(point.x< -rounding||point.x>1+rounding||point.y< -rounding||point.y>1+rounding||std::abs(point.z)>1+rounding)return false;
        const float x=std::clamp(point.x,0.f,1.f),y=std::clamp(point.y,0.f,1.f),z=std::min(1.f,std::abs(point.z));
        const auto& config=trim.configs[(size_t)layout.configuration()];
        if(trim.global==2&&config.mode==1)return true;
        float db=0;
        if(trim.global!=2||config.mode==0){
            const float maximum=std::min(0.f,-4.5f+3.f*std::min(1.f,layout.mid/4.f)+1.5f*std::min(1.f,layout.top/4.f));
            const float rear=std::clamp(y/.6f,0.f,1.f),height=std::clamp((z-.2f)/.8f,0.f,1.f);
            db=maximum*std::clamp(rear+height,0.f,1.f);
        }else{
            // An absent custom control supplies no adjustment. Raw absence is
            // retained in Frame; it is never rewritten as an encoded zero.
            const auto control=[&](unsigned field){return (config.presence&(1u<<field))?decode(config.codes[field],trim.wire):0.f;};
            db=control(2)*z+control(1)*std::min(1.f,2.f*y);
            if(layout.stereo){
                const float distance=std::max({std::abs(x-.5f)-.05f,y-.05f,z-.05f});
                db+=(1.f-std::clamp(distance/.1f,0.f,1.f))*control(0);
            }
        }
        result=std::pow(10.f,db/20.f);return std::isfinite(result);
    }
private:
    SpeakerTrimLayout layout{};
    static float decode(unsigned code,unsigned wire)noexcept {
        constexpr float db[]{6,3,1.5f,.75f,-.75f,-1.5f,-3,-4.5f,-6,-7.5f,-9,-10.5f,-12,-13.5f,-16,-36};
        return code==14&&wire==2?-15.f:db[code];
    }
};
}
