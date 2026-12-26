// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <atomic>
#include <algorithm>

namespace xtc
{
// Nine symmetric virtual speaker pairs at 48 kHz. The far-ear impulse
// combines interaural delay with a two-tap head shadow. Index -1 is dry.
class PersonalStereo
{
public:
    static constexpr int delay(int id) { return 10 + 6 * (id / 3); }
    static constexpr float shadow(int id) { return .10f + .06f * (id % 3); }
    std::atomic<int> selected{-1}, heard{-1};

    void reset() noexcept
    {
        for(auto& ear : history) std::fill_n(ear,32,0.f);
        current=next=-1;
        fade=0;
        heard.store(-1);
    }
    void process(float* l,float* r,int frames) noexcept
    {
        const int target=selected.load();
        if(target<0 && current<0 && !fade)return;
        for(int i=0;i<frames;++i)
        {
            if(!fade && current!=target){next=target;fade=480;}
            history[0][head]=l[i];
            history[1][head]=r[i];
            const auto sample=[this](int ear,int id){
                const float direct=history[ear][head];
                if(id<0)return direct;
                const auto* far=history[1-ear];
                const int t=head-delay(id);
                const float mix=shadow(id);
                return (1.f-mix)*direct+mix*(.6f*far[t&31]+.4f*far[(t-1)&31]);
            };
            const float a=fade/480.f;
            l[i]=a*sample(0,current)+(1.f-a)*sample(0,next);
            r[i]=a*sample(1,current)+(1.f-a)*sample(1,next);
            head=(head+1)&31;
            if(fade && !--fade)current=next;
        }
        if(!fade)
        {
            heard.store(current);
            if(current<0)reset();
        }
    }
private:
    float history[2][32]{};
    int current=-1,next=-1,fade=0,head=0;
};
}
