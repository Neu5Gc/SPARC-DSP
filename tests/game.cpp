// SPDX-License-Identifier: Apache-2.0
#include "MatFixture.h"
#include "../apps/game/Monitor.h"

static void set(Bytes& v,unsigned offset,unsigned n)
{
    for(unsigned k=0;k<4;++k) v[offset+k]=std::uint8_t(n>>(8*k));
}

static Bytes snapshot()
{
    Bytes s(208);
    set(s,0,0x52564153); set(s,4,1); set(s,8,208);
    set(s,12,1); set(s,16,4); set(s,68,64);
    unsigned values[]{3,192000,0,8,16,16,16,1599,61440,30720};
    for(unsigned i=0;i<10;++i) set(s,80+4*i,values[i]);
    for(unsigned i:{120,168})
    {
        set(s,i,0x30c);set(s,i+4,0x100cea);set(s,i+8,0xaa000080);set(s,i+12,0x719b3800);
    }
    set(s,136,40); set(s,144,0x8fffe); set(s,148,192000);set(s,152,3072000);
    set(s,156,0x100010);set(s,160,0x100016);set(s,164,1599);
    return s;
}

int main()
{
    using game::Result;
    check(game::supported(2,3)&&game::supported(6,0x60f)&&game::supported(6,63)&&
          game::supported(8,1599)&&!game::supported(8,0),"unsupported channel mask");
    float pcm[]{0,0,0,0,1,2,3,4};
    auto bed=game::unpack(pcm,8,0x63f);
    check(bed[BL]==1&&bed[SR]==4&&bed[BR]==2&&bed[SL]==3,"side/back swapped");
    for(unsigned mask:{0x3fu,0x60fu})
        for(unsigned side=0;side<2;++side)
        {
            float impulse[6]{};
            impulse[4+side]=1;
            Bed expected{};
            expected[(mask==0x3f ? BL : SL)+side]=1;
            const auto mapped=game::unpack(impulse,6,mask);
            check(mapped==expected,"5.1 isolated lane");
            game::Phones monitor;
            monitor.mix(mapped,true);
            const int delay=mask==0x3f ? 17 : 30;
            for(int i=1;i<=delay;++i)
            {
                auto frame=monitor.mix({},true);
                const float farEar=side ? frame.l : frame.r;
                check(i==delay ? farEar>0 : farEar==0,"5.1 ear delay");
            }
        }
    check(game::unpack(pcm,6,0)==Bed{},"unknown mask");
    game::Phones phone;
    auto a=phone.mix({1},true);
    check(a.l==1 && a.r==0,"front left");
    for(int i=1;i<14;++i) check(phone.mix({},true).r==0,"early crosstalk");
    check(phone.mix({},true).r>0,"missing shadow");
    game::Queue q;
    for(int i=0;i<2000;++i) check(q.add({1},false),"queue");
    check(q.pop(1).l>0 && q.pop(1).r==0,"stereo playback");
    for(int i=0;i<9000;++i) if(!q.add({1},false)) break;
    check(!q.ready() && !q.pop(1).l,"overflow");
    game::Receiver reader;
    Bytes s=snapshot(), p=s;
    set(p,48,10000000);set(p,40,300000);set(p,68,0);
    auto send=[&](const Bytes& in,unsigned seq,unsigned at) {
        p.resize(208);
        p.insert(p.end(),in.begin(),in.end());
        set(p,12,unsigned(in.size()));set(p,24,seq);set(p,32,at);
        return reader.receive(s,p,0,10000000,q,true);
    };
    const auto m=make(Scene::moving);
    Bytes x(16,0), y;
    x.insert(x.end(),m.begin(),m.begin()+30720);
    y.assign(m.begin()+30720,m.end());
    check(send(x,0,0)==Result::waiting && !q.ready(),"partial");
    check(send(y,1,unsigned(x.size()))==Result::playing&&q.ready()==960,"fragment alignment");
    check(send(m,2,61456)==Result::playing && q.ready()==1920,"continuous");
    double l=0,r=0;
    for(int i=0;i<1800;++i){auto v=q.pop(1);l+=std::abs(v.l);r+=std::abs(v.r);}
    check(l>1 && r>1,"dynamic output");
    set(s,72,1);
    check(send(m,3,122896)==Result::blocked&&!q.ready(),"protected status");
    set(s,72,0);set(p,72,16);
    check(send(m,4,0)==Result::blocked,"protected packet");
    set(p,72,0);set(p,40,1000);
    check(send(m,5,0)==Result::waiting && !q.ready(),"stale packet");
    set(p,40,300000);
    check(send(x,6,0)==Result::waiting && send(y,8,unsigned(x.size()))==Result::waiting &&
          !q.ready(),"gap");
    check(send(m,10,0)==Result::playing,"resync");
    Bytes broken=m;broken[50000]^=1;
    check(send(broken,11,61440)==Result::muted && !q.ready(),"damaged second half");
    set(p,80,1);
    check(send(m,12,0)==Result::other,"PCM as MAT");
    set(p,80,3);set(p,16,1);
    check(send(m,13,0)==Result::lost,"stale generation");
    check(reader.receive(s,{},0,1,q,false)==Result::invalid,"empty input");
    check(reader.receive({},p,0,1,q,false)==Result::invalid,"missing status");
}
