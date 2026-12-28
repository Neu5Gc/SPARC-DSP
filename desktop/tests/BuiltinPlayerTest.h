// SPDX-License-Identifier: AGPL-3.0-only
// Part of the device-free integration executable (same allocation probe).
#pragma once
#include "MimoTestWav.h"
namespace xtc
{
void AudioEngineTestAccess::builtin(AudioEngine& e)
{
    const auto root=juce::File::getCurrentWorkingDirectory().getNonexistentChildFile("builtin-fixtures",{},false);
    CHECK(root.createDirectory().wasOk());
    const auto ff=BuiltinMultichannelPlayer::decoder();
    CHECK(ff.existsAsFile());
    auto file=[&](const char* name){return root.getChildFile(name);};
    constexpr int frames=96000;
    auto sample=[](int t,int c)
    {
        return int(2400*std::sin((.009+.0021*c)*t+.21*c));
    };
    auto wave=[&](const char* name,int n,int offset=0,bool faults=false)
    {
        juce::FileOutputStream out(file(name));
        int bytes=faults?4:2;
        out.write("RIFF",4); out.writeInt(36+frames*n*bytes);
        out.write("WAVEfmt ",8); out.writeInt(16);
        out.writeShort(short(faults?3:1)); out.writeShort(short(n));
        out.writeInt(48000); out.writeInt(48000*n*bytes);
        out.writeShort(short(n*bytes)); out.writeShort(short(8*bytes));
        out.write("data",4); out.writeInt(frames*n*bytes);
        for(int i=0;i<frames;++i)
            for(int c=0;c<n;++c)
                if(faults) out.writeFloat(i==2048?NAN:i==2050?INFINITY:sample(i,c)/32768.f);
                else out.writeShort(short(sample(i,c+offset)));
        CHECK(out.getStatus().wasOk());
    };
    wave("six.wav",6); wave("other.wav",6,6); wave("wide.wav",12); wave("fault.wav",6,0,true);
    auto encode=[&](const char* src,const char* codec,const char* dst)
    {
        juce::ChildProcess child;
        CHECK(child.start(ff.getFullPathName().quoted()+" -nostdin -v error -i "
            +file(src).getFullPathName().quoted()+" -c:a "+codec+" "+file(dst).getFullPathName().quoted()));
        auto msg=child.readAllProcessOutput();
        if(msg.isNotEmpty()) std::fprintf(stderr,"%s\n",msg.toRawUTF8());
        CHECK(child.waitForProcessToFinish(5000) && child.getExitCode()==0);
    };
    encode("six.wav","flac","six.flac");
    encode("other.wav","flac","other.flac");
    encode("six.wav","flac","six.mkv");
    encode("wide.wav","pcm_s16le","wide.mkv");
    encode("six.wav","flac -ar 96000","double.flac");
    e.setInputSourceMode(ProcessorInputSourceMode::filePlayer);
    e.requiredOutputSampleRateActive=true;
    e.setNextGenDspSettings(NextGenDspSettings::bypass());
    auto& p=e.player;
    constexpr int cap=128;
    float data[2][cap]{};
    float* outs[]{data[0],data[1]};
    int callbacks=0;
    std::vector<double> timings;
    auto pump=[&]
    {
        auto t0=std::chrono::steady_clock::now();
        counting=true;
        e.audioDeviceIOCallbackWithContext(nullptr,0,outs,2,cap,{});
        counting=false;
        timings.push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count());
        ++callbacks;
        CHECK(allocations==0);
        for(auto& channel:data) for(float v:channel) CHECK(std::isfinite(v));
    };
    auto wait=[&](int n)
    {
        for(int i=0;i<5000 && !p.done && (p.channels()!=n || p.written.load()-p.consumed.load()<8192);++i)
            juce::Thread::sleep(1);
        CHECK(p.channels()==n && !p.failed);
    };
    for(auto name:{"six.wav","six.flac","six.mkv","wide.wav","wide.mkv","pair","fault.wav","double.flac"})
    {
        std::printf("input=%s\n",name);
        std::fflush(stdout);
        bool pair=!std::strcmp(name,"pair"), faults=!std::strcmp(name,"fault.wav");
        bool src=!std::strcmp(name,"double.flac");
        int n=pair || name[0]=='w'?12:6;
        if(pair) p.open(file("six.flac"),file("other.flac"));
        else p.open(file(name));
        pump(); // release the previous generation, even on a width change
        wait(n);
        CHECK(e.getActiveInputChannelCount()==n);
        RoutingState state;
        state.inputChannels.resize(n);
        state.outputChannels.resize(2);
        for(int c=0;c<2;++c)
        {
            state.outputChannels[c].source=outputSourceForInputChannel(c);
            state.outputChannels[c].speakerPosition=c?"FR":"FL";
        }
        e.compiledRoutingPlan=compileRoutingPlan(state,n,2).plan;
        e.staticStftProcessor->prepare(48000,cap);
        e.prepareProcessingObjects(48000,cap);
        e.xtcBypassed=true;
        using namespace spatial;
        SpatialGraphDesign graph;
        graph.matrixInputs=graph.configuration.inputCount=n;
        graph.configuration.rendererMode=RendererMode::legacy;
        graph.configuration.virtualLayout=n==6?LayoutKind::surround51:LayoutKind::atmos714;
        graph.configuration.rawBrirPlayback=true;
        graph.configuration.enabled=true;
        graph.virtualChannels=n;
        graph.physicalOutputs=2;
        graph.outputBindings=e.compiledRoutingPlan.outputChannels;
        for(int c=0;c<n;++c) graph.upmix.push_back({c,c,{1.f}});
        graph.binaural={{n-2,0,{1.f}},{n-1,1,{1.f}}};
        graph.outputs={{0,0,{1.f}},{1,1,{1.f}}};
        juce::String why;
        e.spatialGraph=std::make_shared<SpatialGraph>();
        CHECK(e.spatialGraph->prepare(std::move(graph),cap,{},why));
        e.spatialEnabled=true;
        e.spatialEnableMix=1;
        e.speakerModeSelected=true;
        for(int start:{0,48000})
        {
            p.seek(start);
            pump();
            wait(n);
            float previous[12]{};
            bool seen=false;
            float peak=0;
            for(int block=0;block<64;++block)
            {
                while(!p.done && p.written.load()-p.consumed.load()<4096) juce::Thread::sleep(1);
                auto before=p.position();
                pump();
                for(int c=0;c<2;++c)
                    peak=std::max(peak,e.renderedOutputBuffer.getMagnitude(c,0,cap));
                auto end=p.position();
                if(end==before) continue;
                if(end-before!=cap) { CHECK(end-before>0 && end-before<cap && before==start); continue; }
                for(int c=0;c<n;++c)
                    for(int i=0;i<cap;++i)
                    {
                        int t=int(before)+i;
                        int k=n==12 && c>=4 && c<8?c^2:c;
                        float expected=(faults && (t==2048 || t==2050))?0.f:sample(t,k)/32768.f;
                        float v=e.inputBuffer.getSample(c,i);
                        CHECK(std::isfinite(v));
                        if(t-start>1024)
                        {
                            if(std::abs(v-expected)>(src?.0002f:1.e-7f))
                                std::fprintf(stderr,"t=%d c=%d got=%g expected=%g\n",t,c,v,expected);
                            CHECK(std::abs(v-expected)<=(src?.0002f:1.e-7f));
                            CHECK(!e.spatialFault.load());
                            CHECK(std::abs(e.spatialInputBuffer.getSample(c,i)-v)<1.e-6f);
                            seen=true;
                        }
                        if(!faults) CHECK(std::abs(v-previous[c])<.01f);
                        previous[c]=v;
                    }
            }
            CHECK(seen && p.position()>start+5000 && peak>.001f);
            CHECK(!e.avrSceneRequired && !e.avrStereoFrontsBlocked);
            CHECK(e.inputPeaks.snapshot(n-1).hasData && !e.inputPeaks.snapshot(n).hasData);
            if(!src)
            {
                // Compare with the unchanged physical copy path on identical PCM.
                juce::AudioBuffer<float> pcm(n,cap), copied(n,cap);
                for(int c=0;c<n;++c)
                    for(int i=0;i<cap;++i)
                    {
                        int k=n==12 && c>=4 && c<8?c^2:c;
                        pcm.setSample(c,i,sample(int(p.position())-cap+i,k)/32768.f);
                    }
                copied.clear();
                e.copyInputChannelsToBuffer(pcm.getArrayOfReadPointers(),n,cap,copied);
                for(int c=0;c<n;++c)
                    CHECK(std::memcmp(copied.getReadPointer(c),e.inputBuffer.getReadPointer(c),cap*sizeof(float))==0);
                copied.clear();
                e.copyInputChannelsToBuffer(nullptr,0,cap,copied);
                CHECK(copied.getMagnitude(0,cap)==0.f);
            }
        }
        if(!std::strcmp(name,"wide.mkv") && juce::SystemStats::getEnvironmentVariable("SPARC_PLAYER_CAPTURE",{})=="1")
        {
            juce::AudioBuffer<float> actual(2,frames), reference(2,frames);
            p.seek(0);
            pump();
            wait(n);
            for(int j=0;j<800 && p.position()<frames;++j)
            {
                while(!p.done && p.written.load()-p.consumed.load()<4096) juce::Thread::sleep(1);
                int begin=int(p.position());
                pump();
                int end=int(p.position());
                for(int t=begin;t<end;++t)
                    for(int c=0;c<2;++c)
                    {
                        const int phase=std::min({960,t+1,frames-t-1});
                        float ref=sample(t,c)/32768.f*float(.5-.5*std::cos(juce::MathConstants<double>::pi*phase/960));
                        reference.setSample(c,t,ref);
                        int i=begin==0?cap-end+t:t-begin;
                        actual.setSample(c,t,e.spatialInputBuffer.getSample(c,i));
                        CHECK(std::abs(actual.getSample(c,t)-ref)<1.e-7f);
                    }
            }
            CHECK(p.position()==frames);
            test::writeMimoWav(actual,"player.wav");
            test::writeMimoWav(reference,"player-ref.wav");
        }
        if(!std::strcmp(name,"wide.wav"))
        {
            // Stop the producer at a known boundary without changing its epoch.
            // The consumer must drain through silence and resume at the same PTS.
            p.seek(frames-12000);
            pump();
            wait(n);
            while(!p.done) juce::Thread::sleep(1);
            const auto full=p.written.load();
            p.done=false;
            p.written=full-6144;
            const auto old=p.underruns();
            for(int j=0;j<65;++j) pump();
            CHECK(p.underruns()==old+1 && p.position()==frames-6144);
            p.written=full;
            p.done=true;
            for(int j=0;j<50;++j) pump();
            CHECK(p.position()==frames && p.state()==BuiltinMultichannelPlayer::State::ended);
        }
        e.spatialEnabled=false;
        e.spatialEnableMix=0;
        e.spatialGraph.reset();
        p.stop();
        pump();
    }
    // Cancel during FFmpeg startup, switch files, and consume a short EOF
    // without requiring the regular 4096-frame preroll.
    p.open(file("wide.mkv"));
    p.seek(127);
    p.open(file("six.wav"));
    p.seek(frames-317);
    pump();
    wait(6);
    for(int i=0;i<16;++i) pump();
    CHECK(p.position()==frames && p.state()==BuiltinMultichannelPlayer::State::ended);
    p.stop();
    std::sort(timings.begin(),timings.end());
    std::printf("p99_us=%.2f\n",timings[timings.size()*99/100]);
    CHECK(root.deleteRecursively());
    std::printf("callbacks=%d new=%u nonfinite=0 swaps=0 clicks=0 recovery=ok\n",callbacks,allocations);
}
}
