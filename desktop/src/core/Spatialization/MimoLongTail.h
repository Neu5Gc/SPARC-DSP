#pragma once

// Private cooperative nonuniform tail. All storage and FFT tables are prepared;
// no worker, mutex, allocation, or scheduler-dependent result is used by audio.
#include "MimoConvolver.h"
#include "Math/PreparedFftButterflies.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace xtc::spatial::detail
{
class MimoLongTail
{
public:
    virtual ~MimoLongTail()=default;
    static std::unique_ptr<MimoLongTail> create(int,int,const std::vector<MimoConvolver::Path>&,size_t,int);
    virtual void reset()noexcept=0;
    virtual bool process(const float*,int,float*const*,int)noexcept=0;
    virtual int partitionSize()const noexcept=0;
    virtual size_t bytes()const noexcept=0;
    virtual size_t complexMacsPerCycle()const noexcept=0;
    virtual size_t maximumWorkUnitsPerCheckpoint()const noexcept=0;
};
// Both tiers use the same history, cooperative calendar and exact support
// accounting. Only preselected compile-time FFT/partition sizes differ.
template<int Partition> class MimoLongTailImpl final:public MimoLongTail
{
    using Z=std::complex<float>;
public:
    static_assert(Partition==1024||Partition==4096);
    static constexpr int block=Partition, offset=2*block, fftSize=2*block, bins=block+1;
    static constexpr int quantum=64, checkpoints=block/quantum;
private:
    struct Transform
    {
        std::array<int,fftSize> reverse{};
        std::array<Z,fftSize/2> twiddle{};
        std::array<Z,fftSize> stages{};
        Transform()
        {
            for(int i=0;i<fftSize;++i)
            {
                int source=i,r=0;
                for(int b=fftSize;b>1;b>>=1){r=(r<<1)|(source&1);source>>=1;}
                reverse[(size_t)i]=r;
            }
            for(int i=0;i<fftSize/2;++i)
            {
                const double angle=-2.*3.14159265358979323846*i/fftSize;
                twiddle[(size_t)i]={(float)std::cos(angle),(float)std::sin(angle)};
            }
            for(int width=2;width<=fftSize;width<<=1)for(int k=0;k<width/2;++k)
                stages[(size_t)(width/2-1+k)]=twiddle[(size_t)(k*fftSize/width)];
        }
        void perform(Z* data,bool inverse)const noexcept
        {
            for(int i=0;i<fftSize;++i)if(i<reverse[(size_t)i])std::swap(data[i],data[reverse[(size_t)i]]);
            for(int width=2;width<=fftSize;width<<=1)
            {
                const int half=width/2;
                for(int start=0;start<fftSize;start+=width)
                {
                    const int first=xtc::detail::preparedFftButterflies(data,start,half,stages.data()+half-1,inverse,true);
                    for(int k=first;k<half;++k)
                    {
                        const auto w=twiddle[(size_t)(k*fftSize/width)];
                        const auto odd=data[start+k+half]*(inverse?std::conj(w):w),even=data[start+k];
                        data[start+k]=even+odd;data[start+k+half]=even-odd;
                    }
                }
            }
            if(inverse)for(int i=0;i<fftSize;++i)data[i]*=1.f/fftSize;
        }
    };
    struct Cell{int input=0,output=0,first=0,parts=0;size_t coefficients=0;};
    enum Kind{clear,forward,product,inverse};
    struct Task{Kind kind=clear;int index=0,part=0;};
    static int weight(Kind kind)noexcept{return kind==forward||kind==inverse?32:kind==clear?4:1;}
    int inputs=0,outputs=0,parts=0,fill=0,tick=0;
    std::uint32_t activeInputs=0;
    std::uint64_t sequence=0,jobSequence=0,sample=0;
    bool working=false;
    size_t taskAt=0,progress=0,totalWork=0,allocated=0,macs=0;
    std::array<std::uint64_t,2> readySequence{};
    Transform fft;
    std::array<Z,fftSize> scratch{};
    std::vector<Cell> cells;
    std::vector<Task> tasks;
    std::vector<Z> coefficients,history,spectrum;
    std::vector<std::uint32_t> nonzero;
    // Two alternating input groups: the current job never reads the group
    // being collected. Two output groups cover the unchanged 256-sample delay.
    std::vector<float> inputGroups,ready,overlap;

    static void accumulate(Z* y,const Z* x,const Z* h)noexcept
    {
        int k=0;
       #if defined(_M_X64) || defined(__x86_64__)
        const auto sign=_mm_castsi128_ps(_mm_set_epi32(0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min()));
        auto* destination=reinterpret_cast<float*>(y);
        const auto* signal=reinterpret_cast<const float*>(x);const auto* filter=reinterpret_cast<const float*>(h);
        for(;k+1<bins;k+=2)
        {
            const auto a=_mm_loadu_ps(signal+2*k),b=_mm_loadu_ps(filter+2*k);
            const auto real=_mm_shuffle_ps(a,a,_MM_SHUFFLE(2,2,0,0));
            const auto imag=_mm_shuffle_ps(a,a,_MM_SHUFFLE(3,3,1,1));
            const auto swapped=_mm_shuffle_ps(b,b,_MM_SHUFFLE(2,3,0,1));
            const auto product=_mm_add_ps(_mm_mul_ps(real,b),_mm_xor_ps(_mm_mul_ps(imag,swapped),sign));
            _mm_storeu_ps(destination+2*k,_mm_add_ps(_mm_loadu_ps(destination+2*k),product));
        }
       #endif
        for(;k<bins;++k)y[k]+=x[k]*h[k];
    }

    size_t historyAt(int input,int slot)const noexcept{return ((size_t)input*parts+slot)*bins;}
    bool doTask(const Task& task)noexcept
    {
        const int cursor=(int)(jobSequence%(std::uint64_t)parts);
        if(task.kind==clear)
            std::fill_n(spectrum.data()+(size_t)task.index*bins,bins,Z{});
        else if(task.kind==forward)
        {
            const int input=task.index;
            const auto* source=inputGroups.data()+((size_t)(jobSequence%2)*inputs+input)*block;
            if(std::all_of(source,source+block,[](float x){return x==0.f;}))return true;
            for(int n=0;n<block;++n)scratch[(size_t)n]={source[n],0};
            std::fill(scratch.begin()+block,scratch.end(),Z{});fft.perform(scratch.data(),false);
            for(int k=0;k<bins;++k)
                if(!std::isfinite(scratch[(size_t)k].real())||!std::isfinite(scratch[(size_t)k].imag()))return false;
            std::copy_n(scratch.data(),bins,history.data()+historyAt(input,cursor));
            nonzero[(size_t)cursor]|=std::uint32_t{1}<<input;
        }
        else if(task.kind==product)
        {
            const auto& cell=cells[(size_t)task.index];const int age=cell.first+task.part;
            if((std::uint64_t)age>jobSequence)return true;
            int slot=cursor-age;if(slot<0)slot+=parts;
            if((nonzero[(size_t)slot]&(std::uint32_t{1}<<cell.input))==0)return true;
            const auto* x=history.data()+historyAt(cell.input,slot);
            const auto* h=coefficients.data()+cell.coefficients+(size_t)task.part*bins;
            auto* y=spectrum.data()+(size_t)cell.output*bins;
            // Independent bins preserve each cell/partition accumulation order.
            accumulate(y,x,h);
        }
        else
        {
            const int output=task.index;const auto* y=spectrum.data()+(size_t)output*bins;
            std::copy_n(y,bins,scratch.begin());scratch[0].imag(0);scratch[block].imag(0);
            for(int k=1;k<block;++k)scratch[(size_t)(fftSize-k)]=std::conj(scratch[(size_t)k]);
            fft.perform(scratch.data(),true);
            auto* destination=ready.data()+((size_t)(jobSequence%2)*outputs+output)*block;
            auto* tail=overlap.data()+(size_t)output*block;
            for(int n=0;n<block;++n)
            {
                const float value=scratch[(size_t)n].real()+(jobSequence?tail[n]:0.f);
                const float next=scratch[(size_t)(block+n)].real();
                if(!std::isfinite(value)||!std::isfinite(next))return false;
                destination[n]=value;tail[n]=next;
            }
        }
        return true;
    }
    void begin()noexcept
    {
        jobSequence=sequence++;tick=0;taskAt=progress=0;working=true;
        nonzero[(size_t)(jobSequence%(std::uint64_t)parts)]=0;
    }
    bool advance()noexcept
    {
        const size_t target=(totalWork*(size_t)++tick+checkpoints-1)/checkpoints;
        // A transform is indivisible, so a checkpoint may exceed its target by
        // at most 31 units; subsequent checkpoints inherit that completed work.
        // Clear/forward/product/inverse tasks all share this one calendar: there
        // is no all-input FFT or all-output inverse burst at the cycle wrap.
        while(taskAt<tasks.size()&&progress<target)
        {
            // This ready bank held job k-2. Its last 256 samples are still
            // consumed at the start of this cycle (unchanged head transport).
            // A small tier with many idle output lanes can otherwise reach its
            // first inverse early enough to overwrite those unread samples.
            if(tasks[taskAt].kind==inverse&&tick*quantum<MimoConvolver::partitionSize)break;
            const auto& task=tasks[taskAt++];if(!doTask(task))return false;
            progress+=(size_t)weight(task.kind);
        }
        if(taskAt==tasks.size())
        {readySequence[(size_t)(jobSequence%2)]=jobSequence;working=false;}
        return true;
    }
public:
    static std::unique_ptr<MimoLongTailImpl> create(int in,int out,const std::vector<MimoConvolver::Path>& paths,size_t budget)
    {
        int longest=0;size_t count=0,cellCount=0;
        for(const auto& path:paths)
        {
            int used=(int)path.taps.size();while(used>offset&&path.taps[(size_t)used-1]==0.f)--used;
            if(used<=offset)continue;
            int first=offset;while(first<used&&path.taps[(size_t)first]==0.f)++first;
            if(first==used)continue;
            longest=std::max(longest,used-offset);++cellCount;
            count+=(size_t)((used-offset+block-1)/block-(first-offset)/block);
        }
        if(!longest)return {};
        const int partitions=(longest+block-1)/block;
        const size_t taskCount=count+(size_t)in+2u*out;
        const size_t bytes=sizeof(MimoLongTailImpl)+cellCount*sizeof(Cell)+taskCount*sizeof(Task)
            +(count*bins+(size_t)in*partitions*bins+(size_t)out*bins)*sizeof(Z)
            +(size_t)partitions*sizeof(std::uint32_t)
            +(2u*(size_t)in+3u*(size_t)out)*block*sizeof(float);
        if(bytes>budget)return {};
        auto result=std::make_unique<MimoLongTailImpl>();auto& s=*result;
        s.inputs=in;s.outputs=out;s.parts=partitions;s.allocated=bytes;s.macs=count*bins;
        s.cells.reserve(cellCount);s.tasks.reserve(taskCount);s.coefficients.resize(count*bins);
        s.history.resize((size_t)in*partitions*bins);s.spectrum.resize((size_t)out*bins);
        s.nonzero.resize((size_t)partitions);s.inputGroups.resize(2u*(size_t)in*block);
        s.ready.resize(2u*(size_t)out*block);s.overlap.resize((size_t)out*block);
        size_t at=0;
        for(const auto& path:paths)
        {
            int used=(int)path.taps.size();while(used>offset&&path.taps[(size_t)used-1]==0.f)--used;
            if(used<=offset)continue;
            int first=offset;while(first<used&&path.taps[(size_t)first]==0.f)++first;
            if(first==used)continue;
            const int firstPart=(first-offset)/block,partCount=(used-offset+block-1)/block-firstPart;
            s.cells.push_back({path.input,path.output,firstPart,partCount,at});
            s.activeInputs|=std::uint32_t{1}<<path.input;
            for(int p=0;p<partCount;++p)
            {
                s.scratch.fill({});const int start=offset+(firstPart+p)*block;
                for(int n=0;n<block&&start+n<used;++n)s.scratch[(size_t)n]=path.taps[(size_t)(start+n)];
                s.fft.perform(s.scratch.data(),false);
                for(int k=0;k<bins;++k)
                {
                    if(!std::isfinite(s.scratch[(size_t)k].real())||!std::isfinite(s.scratch[(size_t)k].imag()))return {};
                    s.coefficients[at++]=s.scratch[(size_t)k];
                }
            }
        }
        for(int output=0;output<out;++output)s.tasks.push_back({clear,output,0});
        for(int input=0;input<in;++input)if(s.activeInputs&(std::uint32_t{1}<<input))s.tasks.push_back({forward,input,0});
        for(int cell=0;cell<(int)s.cells.size();++cell)
            for(int p=0;p<s.cells[(size_t)cell].parts;++p)s.tasks.push_back({product,cell,p});
        for(int output=0;output<out;++output)s.tasks.push_back({inverse,output,0});
        for(const auto& task:s.tasks)s.totalWork+=(size_t)weight(task.kind);
        s.reset();return result;
    }
    void reset()noexcept override
    {
        // Logical generation change: no support-sized spectrum/history clear.
        fill=tick=0;sequence=jobSequence=sample=0;working=false;taskAt=progress=0;
        readySequence.fill(std::numeric_limits<std::uint64_t>::max());
    }
    bool process(const float* copied,int stride,float*const* output,int samples)noexcept override
    {
        for(int n=0;n<samples;++n,++sample)
        {
            if(sample>=(std::uint64_t)(offset+MimoConvolver::partitionSize))
            {
                const auto position=sample-offset-MimoConvolver::partitionSize;
                const auto group=position/block;const int index=(int)(position%block);
                if(readySequence[(size_t)(group%2)]!=group)return false;
                for(int out=0;out<outputs;++out)
                {
                    const float value=output[out][n]+ready[((size_t)(group%2)*outputs+out)*block+index];
                    if(!std::isfinite(value))return false;output[out][n]=value;
                }
            }
            for(int input=0;input<inputs;++input)if(activeInputs&(std::uint32_t{1}<<input))
                inputGroups[((size_t)(sequence%2)*inputs+input)*block+fill]=copied[(size_t)input*stride+n];
            ++fill;
            if(fill%quantum==0&&working&&!advance())return false;
            if(fill==block)
            {
                if(working)return false; // Fixed calendar must finish before bank reuse.
                begin();fill=0;
            }
        }
        return true;
    }
    int partitionSize()const noexcept override{return block;}
    size_t bytes()const noexcept override{return allocated;}
    size_t complexMacsPerCycle()const noexcept override{return macs;}
    size_t maximumWorkUnitsPerCheckpoint()const noexcept override{return (totalWork+checkpoints-1)/checkpoints+31;}
};
inline std::unique_ptr<MimoLongTail> MimoLongTail::create(int in,int out,const std::vector<MimoConvolver::Path>& paths,size_t budget,int partition)
{
    if(partition==1024)return MimoLongTailImpl<1024>::create(in,out,paths,budget);
    if(partition==4096)return MimoLongTailImpl<4096>::create(in,out,paths,budget);
    return {};
}
}
