// SPDX-License-Identifier: AGPL-3.0-only
#include "BuiltinMultichannelPlayer.h"
#include "FiniteAudio.h"
#include <cmath>
#include <cstdio>
#include <numeric>

namespace xtc
{
namespace
{
unsigned le(const unsigned char* b,int n)
{
    unsigned v=0;
    while(n) v=(v<<8)|b[--n];
    return v;
}

// Both the local file and FFmpeg stdout carry a WAVE header. Never request
// -ac: a wrong stream width must fail instead of silently remixing channels.
struct Wave
{
    juce::ChildProcess* pipe=nullptr;
    std::unique_ptr<FILE,decltype(&fclose)> file{nullptr,fclose};
    unsigned channels=0, bytes=0, format=0, rate=0, remaining=0;

    unsigned get(void* dst,unsigned n)
    {
        if(pipe) return unsigned(pipe->readProcessOutput(dst,int(n)));
        return unsigned(fread(dst,1,n,file.get()));
    }

    bool header()
    {
        unsigned char b[4096];
        if(get(b,12)!=12 || memcmp(b,"RIFF",4) || memcmp(b+8,"WAVE",4)) return false;
        for(int i=0;i<256 && get(b,8)==8;++i)
        {
            auto n=le(b+4,4);
            if(!memcmp(b,"data",4))
            {
                remaining=n;
                return (channels==6 || channels==12) && rate>0 &&
                    ((format==1 && bytes>=2 && bytes<=4) || (format==3 && bytes==4));
            }
            if(!memcmp(b,"fmt ",4))
            {
                if(n<16 || n>sizeof b || get(b,n)!=n) return false;
                format=le(b,2);
                channels=le(b+2,2);
                rate=le(b+4,4);
                bytes=le(b+14,2)/8;
                if(le(b+14,2)!=bytes*8 || le(b+12,2)!=channels*bytes) return false;
                if(format==65534)
                {
                    if(n<40) return false;
                    format=le(b+24,4);
                    auto mask=le(b+20,4);
                    if(mask && (channels==6 ? mask!=0x3f && mask!=0x60f : mask!=0x2d63f)) return false;
                }
                n&=1;
            }
            else if(n==UINT_MAX) return false;
            else n+=n&1;
            if(file)
            {
                if(_fseeki64(file.get(),n,SEEK_CUR)) return false;
            }
            else while(n)
            {
                auto k=std::min(n,unsigned(sizeof b));
                if(get(b,k)!=k) return false;
                n-=k;
            }
        }
        return false;
    }

    int block(float* dst,unsigned count)
    {
        unsigned char raw[256*12*4];
        const auto stride=channels*bytes;
        auto request=std::min(remaining,count*stride);
        unsigned n=get(raw,request);
        if(n%stride || (!pipe && n!=request)) return -1;
        if(!pipe) remaining-=n;
        for(unsigned i=0;i<n;i+=bytes)
        {
            float v;
            if(format==3) memcpy(&v,raw+i,4);
            else v=float(int32_t(le(raw+i,bytes)<<(32-bytes*8)))/2147483648.f;
            *dst++=finiteSample(v);
        }
        return int(n/stride);
    }
};

}

juce::File BuiltinMultichannelPlayer::decoder()
{
    auto env=juce::SystemStats::getEnvironmentVariable("FFMPEG",{});
    if(juce::File::isAbsolutePath(env)) return juce::File(env);
    juce::StringArray paths;
    paths.addTokens(juce::SystemStats::getEnvironmentVariable("PATH",{}),";","\"");
    for(auto path:paths)
        if(juce::File::isAbsolutePath(path.unquoted()))
        {
            auto exe=juce::File(path.unquoted()).getChildFile("ffmpeg.exe");
            if(exe.existsAsFile()) return exe;
        }
    return juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory)
        .getChildFile("freac/codecs/cmdline/ffmpeg.exe");
}

BuiltinMultichannelPlayer::BuiltinMultichannelPlayer()
{
    for(int i=0;i<=fade;++i)
        envelope[i]=float(.5-.5*std::cos(juce::MathConstants<double>::pi*i/fade));
}

BuiltinMultichannelPlayer::~BuiltinMultichannelPlayer() { stop(); }

void BuiltinMultichannelPlayer::stop()
{
    ++epoch; // odd: cancel, no new reads
    {
        std::lock_guard guard(processLock);
        for(auto& pipe:pipes) if(pipe.isRunning()) pipe.kill();
    }
    if(worker.joinable()) worker.join();
    width=0;
    origin=0;
    running=failed=done=false;
    start=written.load();
    ++epoch;
}

void BuiltinMultichannelPlayer::open(juce::File first,juce::File second)
{
    // The previous decoder may still be reading the file names.
    stop();
    files[0]=first;
    files[1]=second;
    launchWorker(0);
}

void BuiltinMultichannelPlayer::seek(int64_t frame)
{
    stop();
    launchWorker(frame);
}

void BuiltinMultichannelPlayer::launchWorker(int64_t frame)
{
    if(files[0]==juce::File{} || frame<0 || frame>INT64_MAX/48) return;
    if(!ring) ring=std::make_unique<Frame[]>(capacity);
    origin=frame;
    const auto generation=(epoch+=2);
    worker=std::thread([this,generation,frame]
    {
        try { decode(generation,frame); }
        catch(...) { failed=true; }
        std::lock_guard guard(processLock);
        for(auto& pipe:pipes) if(pipe.isRunning()) pipe.kill();
        done=true;
    });
}

void BuiltinMultichannelPlayer::decode(unsigned generation,int64_t frame)
{
    const bool pair=files[1]!=juce::File{};
    Wave input[2];
    failed=true;
    for(int i=0;i<1+int(pair);++i)
    {
        auto& w=input[i];
        auto& path=files[i];
        if(!path.existsAsFile() || !path.hasFileExtension(pair?"flac":"wav;flac;mkv")) return;
        if(path.hasFileExtension("wav"))
        {
            FILE* local=nullptr;
            if(_wfopen_s(&local,path.getFullPathName().toWideCharPointer(),L"rb")) return;
            w.file.reset(local);
            if(!w.file || !w.header()) return;
            if(w.rate==48000)
            {
                auto offset=frame*w.channels*w.bytes;
                if(offset>w.remaining || _fseeki64(w.file.get(),offset,SEEK_CUR)) return;
                w.remaining-=unsigned(offset);
                continue;
            }
            w.file.reset();
        }
        auto exe=decoder();
        if(!exe.existsAsFile()) return;
        const auto prefix=exe.getFullPathName().quoted()+" -nostdin -v error -xerror -protocol_whitelist file";
        const auto demuxer=path.hasFileExtension("mkv")?"matroska":path.hasFileExtension("wav")?"wav":"flac";
        const auto source=juce::String(" -f ")+demuxer+" -i "+path.getFullPathName().quoted()+" -map 0:a:0 ";
        auto launch=[&](Wave& wave,const juce::String& args)
        {
            wave.pipe=&pipes[i];
            {
                std::lock_guard guard(processLock);
                if(epoch!=generation || !wave.pipe->start(prefix+args+" -ar 48000 -c:a pcm_f32le -f wav pipe:1",
                    juce::ChildProcess::wantStdOut)) return false;
            }
            return wave.header() && wave.rate==48000;
        };
        auto seekTo=frame;
        if(frame && path.hasFileExtension("mkv"))
        {
            // Millisecond Matroska timestamps round PCM packet boundaries.
            // For regular packets seek at a whole packet AND whole millisecond,
            // then discard the residual decoded samples instead of rounding PTS.
            Wave probe;
            if(!launch(probe,source+" -frames:a 1")) return;
            float scratch[256*12];
            int packet=0;
            for(;;)
            {
                int n=probe.block(scratch,256);
                if(n<0 || packet>65536 || epoch!=generation) return;
                if(!n) break;
                packet+=n;
            }
            if(!packet || !probe.pipe->waitForProcessToFinish(1000) || probe.pipe->getExitCode()!=0) return;
            seekTo-=frame%std::lcm(packet,48);
        }
        const auto trim=seekTo==frame?juce::String{}:
            " -af aresample=48000,atrim=start_sample="+juce::String(juce::int64(frame-seekTo));
        if(!launch(w," -ss "+juce::String(double(seekTo)/48000.,9)+source+trim)
            || (pair && w.channels!=6)) return;
    }
    const int count=pair?12:int(input[0].channels);
    width=count;
    failed=false;
    // WAVE orders back before side. SPARC orders side before back.
    constexpr int map[]={0,1,2,3,6,7,4,5,8,9,10,11};
    float a[256*12],b[256*6];
    while(epoch==generation)
    {
        auto at=written.load();
        if(at-consumed.load()>capacity-256)
        {
            juce::Thread::sleep(1);
            continue;
        }
        int n=input[0].block(a,256);
        if(n<0 || (pair && input[1].block(b,256)!=n)) { failed=true; return; }
        if(!n)
        {
            for(auto& w:input)
                if(w.pipe && (!w.pipe->waitForProcessToFinish(1000) || w.pipe->getExitCode()!=0))
                    failed=true;
            return;
        }
        for(int j=0;j<n;++j)
            for(int c=0;c<count;++c)
            {
                int k=count==12?map[c]:c;
                ring[(at+j)%capacity][c]=pair && k>=6?b[j*6+k-6]:a[j*input[0].channels+k];
            }
        written=at+n;
    }
}

BuiltinMultichannelPlayer::State BuiltinMultichannelPlayer::state() const noexcept
{
    if(done && failed) return State::failed;
    if(done && consumed==written.load()) return State::ended;
    if(running) return State::playing;
    if(width) return State::buffering;
    return worker.joinable()?State::loading:State::idle;
}

void BuiltinMultichannelPlayer::read(float* const* out,int channelsOut,int samples) noexcept
{
    const auto generation=epoch.load();
    // A seek can span several callbacks while a child process exits.
    // Continue the release without reading a single cancelled frame.
    auto release=[&]
    {
        if(gain) tail=fade;
        gain=0;
        for(int i=0;tail && i<samples;++i,--tail)
            for(int c=0;c<channelsOut && c<12;++c) out[c][i]=last[c]*envelope[tail];
    };
    if(generation&1) { release(); return; }
    if(current!=generation)
    {
        const auto begin=start.load();
        const auto pos=origin.load();
        if(epoch!=generation) { release(); return; }
        current=generation;
        consumed=begin;
        cursor=pos;
        if(gain) tail=fade;
        gain=0;
        running=false;
    }
    auto at=consumed.load();
    const bool eof=done.load();
    auto available=written.load()-at;
    auto playing=running.load();
    const int count=width.load();
    if(epoch!=generation) { release(); return; }
    int used=0;
    for(int i=0;i<samples;++i)
    {
        if(tail)
        {
            for(int c=0;c<channelsOut && c<12;++c) out[c][i]=last[c]*envelope[tail];
            --tail;
            continue;
        }
        if(!count || channelsOut!=count || (!playing && available<4096 && !eof)) break;
        if(!available)
        {
            if(playing && !eof) ++starved;
            playing=false;
            gain=0;
            break;
        }
        playing=true;
        gain=std::min({gain+1,fade,int(available)-1});
        const auto& frame=ring[at++%capacity];
        for(int c=0;c<count;++c) out[c][i]=last[c]=frame[c]*envelope[gain];
        if(count==6) std::fill(last.begin()+6,last.end(),0.f);
        --available;
        ++used;
    }
    consumed=at;
    cursor+=used;
    running=playing;
}
}
