#include "RetargetableBrirConvolver.h"
#include "RetargetableBrirSimd.h"
#include "RetargetableBrirLongTail.h"
#include "Math/PreparedFftButterflies.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <new>
#include <utility>
#include <atomic>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

#if defined(SPARC_RETARGETABLE_TEST_PUBLISH_BARRIER) && SPARC_RETARGETABLE_TEST_PUBLISH_BARRIER
extern "C" void sparcRetargetableTestPublishBarrier();
#endif

namespace xtc::spatial
{
namespace
{
using Complex = std::complex<float>;
constexpr int block = RetargetableBrirConvolver::partitionSize;
constexpr int fftSize = 2 * block, bins = block + 1;
thread_local RetargetableBrirConvolver::Stats* offlineStats=nullptr;

// Both ears consume the same excitation. Share its load and real/imaginary
// shuffle without changing the multiply/add order of either output bin.
void accumulateStereo(Complex* left, Complex* right, const Complex* x,
                      const Complex* hLeft, const Complex* hRight, int count,bool wide=false) noexcept
{
#if defined(_M_X64) || defined(__x86_64__) || defined(__aarch64__)
    if(wide){retarget_detail::stereoWide(left,right,x,hLeft,hRight,count);return;}
#else
    (void)wide;
#endif
    int k=0;
#if defined(_M_X64) || defined(__x86_64__)
    const auto sign=_mm_castsi128_ps(_mm_set_epi32(0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min()));
    for(;k+1<count;k+=2)
    {
        const auto a=_mm_loadu_ps(reinterpret_cast<const float*>(x+k));
        const auto re=_mm_shuffle_ps(a,a,_MM_SHUFFLE(2,2,0,0));
        const auto im=_mm_shuffle_ps(a,a,_MM_SHUFFLE(3,3,1,1));
        const auto l=_mm_loadu_ps(reinterpret_cast<const float*>(hLeft+k));
        const auto r=_mm_loadu_ps(reinterpret_cast<const float*>(hRight+k));
        const auto lp=_mm_add_ps(_mm_mul_ps(re,l),_mm_xor_ps(_mm_mul_ps(im,_mm_shuffle_ps(l,l,_MM_SHUFFLE(2,3,0,1))),sign));
        const auto rp=_mm_add_ps(_mm_mul_ps(re,r),_mm_xor_ps(_mm_mul_ps(im,_mm_shuffle_ps(r,r,_MM_SHUFFLE(2,3,0,1))),sign));
        auto* lo=reinterpret_cast<float*>(left+k);auto* ro=reinterpret_cast<float*>(right+k);
        _mm_storeu_ps(lo,_mm_add_ps(_mm_loadu_ps(lo),lp));
        _mm_storeu_ps(ro,_mm_add_ps(_mm_loadu_ps(ro),rp));
    }
#endif
    for(;k<count;++k){left[k]+=x[k]*hLeft[k];right[k]+=x[k]*hRight[k];}
}

// Fixed radix-2 FFT: prepared tables, caller-owned scratch, no lazy backend
// allocations. Kept independent of the existing fixed-MIMO runtime for now.
struct Transform
{
    std::array<int, fftSize> reverse {};
    std::array<Complex, fftSize / 2> twiddle {};
    std::array<Complex, fftSize> stageTwiddle {};
    Transform()
    {
        for (int i = 0; i < fftSize; ++i)
        {
            int source = i, value = 0;
            for (int bit = fftSize; bit > 1; bit >>= 1)
            { value = (value << 1) | (source & 1); source >>= 1; }
            reverse[(std::size_t)i] = value;
        }
        for (int i = 0; i < fftSize / 2; ++i)
        {
            const double a = -2 * 3.14159265358979323846 * i / fftSize;
            twiddle[(std::size_t)i] = {(float)std::cos(a), (float)std::sin(a)};
        }
        for(int width=2;width<=fftSize;width<<=1)for(int k=0;k<width/2;++k)stageTwiddle[(size_t)(width/2-1+k)]=twiddle[(size_t)(k*fftSize/width)];
    }
    void perform(Complex* data, bool inverse,int size=fftSize) const noexcept
    {
        for (int i = 0; i < size; ++i)
        {const int at=reverse[(std::size_t)i]/(fftSize/size);if(i<at)std::swap(data[i],data[at]);}
        for (int width = 2; width <= size; width <<= 1)
        {
            const int half = width / 2, stride = fftSize / width;
            for (int start = 0; start < size; start += width)
            {
                const int first=detail::preparedFftButterflies(data,start,half,stageTwiddle.data()+half-1,inverse,true);
                for (int k = first; k < half; ++k)
                {
                    auto w = twiddle[(std::size_t)(k * stride)];
                    if (inverse) w = std::conj(w);
                    const auto even = data[start + k], odd = data[start + k + half] * w;
                    data[start + k] = even + odd; data[start + k + half] = even - odd;
                }
            }
        }
        if (inverse) for (int i = 0; i < size; ++i) data[i] /= (float)size;
    }
};
bool overlaps(const float* a, const float* b, int samples) noexcept
{
    const auto x = reinterpret_cast<std::uintptr_t>(a), y = reinterpret_cast<std::uintptr_t>(b);
    const auto bytes = (std::size_t)samples * sizeof(float);
    return x <= y ? y - x < bytes : x - y < bytes;
}
}

struct RetargetableBrirConvolver::State
{
    int block=partitionSize,bins=partitionSize+1,fftSize=2*partitionSize;
    int inputs = 0, maximumCallback = 0, sources = 0, heads = 0;
    int parts = 0, ringSize = 0, write = 0, valid = 0, fill = 0;
    int requestedHead = 0, currentHead = 0, latchedHead = 0, tailProgress = 0;
    bool fault = false;
    bool live = false;
    bool optimized = true, wide = false;
    // Uniform banks retain current + ready + writing so a producer can replace
    // the ready snapshot before audio adoption. Tiered banks prepare only two
    // coefficient slots; their longer adoption work uses bounded backpressure.
    static constexpr int liveSlots = 3, longTailSlots = 2;
    std::array<std::atomic<int>,liveSlots> slotOwner{}; // free / writing / ready / active
    std::atomic<int> readyHead{-1};
    const std::atomic<std::uint64_t>* latestGeneration=nullptr;
    std::array<std::uint64_t,liveSlots> slotGeneration{};
    // Slot indices are reused by the publisher. Expose only the generation
    // copied while the process owner still holds the corresponding slot.
    std::atomic<std::uint64_t> committedGeneration{0}, appliedGeneration{0};
    std::array<std::uint64_t,liveSlots> slotReadySample{};
    std::atomic<std::uint64_t> publishedInputSample{0};
    std::uint64_t inputSample=0;
    std::unique_ptr<retarget_detail::LongTail> longTail;
    Resources usage;
    Stats counters;
    Transform fft;
    std::array<int, maximumInputs> requestedSource {}, emittingSource {};
    std::vector<Complex> coefficients, history;
    std::vector<int> historySource;
    std::vector<float> pendingInput;
    std::array<std::array<float, partitionSize>, 2> pendingOutput {}, previousHeadOutput {}, overlap {};
    std::array<Complex, 2*partitionSize> scratch {};
    using Spectra = std::array<std::array<Complex, partitionSize+1>, 2>;
    Spectra currentSpectrum {}, oldSpectrum {}, previousSpectrum {};

    std::size_t coefficientOffset(int source, int head, int ear, int part) const noexcept
    {
        if(optimized)return ((((std::size_t)head*parts+part)*sources+source)*2+ear)*bins;
        return (((std::size_t)source * heads + head) * 2 * parts + ear * parts + part) * bins;
    }
    std::size_t historyOffset(int input, int slot) const noexcept
    { return (optimized?(std::size_t)slot*inputs+input:(std::size_t)input*ringSize+slot)*bins; }
    std::size_t sourceOffset(int input,int slot)const noexcept
    {return optimized?(std::size_t)slot*inputs+input:(std::size_t)input*ringSize+slot;}
    int slot(int age) const noexcept { return (write + ringSize - age) % ringSize; }

    void clear() noexcept
    {
        if(longTail)
        {
            const int candidate=longTail->candidate();
            // A claimed tail candidate is already a complete published bank.
            // With empty history it needs no old/new tail preparation: preserve
            // its requested configuration rather than silently dropping it.
            if(candidate>=0)
            {
                if(!latestGeneration||slotGeneration[(size_t)candidate]==latestGeneration->load(std::memory_order_acquire))requestedHead=candidate;
                else slotOwner[(size_t)candidate].store(0,std::memory_order_release);
            }
            // Likewise retain a completed bank not yet claimed by the tail job.
            // claimReady never touches a producer's partially written slot.
            const int ready=claimReady();if(ready>=0)requestedHead=ready;
            longTail->reset();
        }
        if(live&&currentHead!=requestedHead)slotOwner[(size_t)currentHead].store(0,std::memory_order_release);
        // Invalid history is ignored, not physically cleared across the bank.
        write = valid = fill = tailProgress = 0; fault = false; currentHead = latchedHead = requestedHead;
        if (live)
        {
            const auto retained = slotGeneration[(size_t)currentHead];
            committedGeneration.store(retained, std::memory_order_release);
            appliedGeneration.store(retained, std::memory_order_release);
        }
        for (auto& ear : pendingOutput) ear.fill(0);
        for (auto& ear : overlap) ear.fill(0);
        counters = {};
    }

    int claimReady()noexcept
    {
        const int ready=readyHead.exchange(-1,std::memory_order_acq_rel);
        if(ready<0)return -1;
        if(latestGeneration&&slotGeneration[(size_t)ready]!=latestGeneration->load(std::memory_order_acquire))
        {slotOwner[(size_t)ready].store(0,std::memory_order_release);return -1;}
        slotOwner[(size_t)ready].store(3,std::memory_order_relaxed);return ready;
    }
    void commit(int head)noexcept
    {
        requestedHead=head;counters.lastPoseCommitSample=inputSample;
        committedGeneration.store(slotGeneration[(size_t)head], std::memory_order_release);
        const auto readyAt=slotReadySample[(size_t)head];
        if(readyAt<=inputSample)counters.maximumObservedReadyToCommitSamples=std::max(counters.maximumObservedReadyToCommitSamples,inputSample-readyAt);
    }
    void beginPartition() noexcept
    {
        if(live)
        {
            if(longTail)
            {
                if(longTail->hasDecision())
                {
                    const int candidate=longTail->candidate();
                    const bool accept=candidate>=0&&(!latestGeneration||slotGeneration[(size_t)candidate]==latestGeneration->load(std::memory_order_acquire));
                    longTail->decide(accept);
                    if(accept)commit(candidate);
                    else if(candidate>=0)slotOwner[(size_t)candidate].store(0,std::memory_order_release);
                }
                if(longTail->needsJob())longTail->begin(requestedHead,claimReady());
            }
            else {const int ready=claimReady();if(ready>=0)commit(ready);}
        }
        emittingSource = requestedSource; latchedHead = requestedHead; tailProgress = 0;
        for (auto& ear : currentSpectrum) ear.fill({});
        if (latchedHead != currentHead)
        {
            for (auto& ear : oldSpectrum) ear.fill({});
            for (auto& ear : previousSpectrum) ear.fill({});
        }
    }

    void advanceTail(int end) noexcept
    {
        // All p>=1 excitation and the entire preceding overlap product are
        // already known while collecting this input partition. Split those
        // MACs over four 64-sample checkpoints instead of one callback spike.
        const bool changing = latchedHead != currentHead;
        for (int p = tailProgress; p < end; ++p)
            for (int input = 0; input < inputs; ++input)
                {
                    if (p > 0 && p <= valid)
                    {
                        const int at = slot(p), source = historySource[sourceOffset(input,at)];
                        const auto* x = history.data() + historyOffset(input, at);
                        const auto* hl=coefficients.data()+coefficientOffset(source,latchedHead,0,p);
                        const auto* hr=coefficients.data()+coefficientOffset(source,latchedHead,1,p);
                        if(changing&&optimized)
                        {
                            const int previousAt=slot(p+1);
                            const bool sharedPrevious=p<valid&&historySource[sourceOffset(input,previousAt)]==source;
                            const auto* xp=sharedPrevious?history.data()+historyOffset(input,previousAt):nullptr;
                            const auto* oldl=coefficients.data()+coefficientOffset(source,currentHead,0,p);
                            const auto* oldr=coefficients.data()+coefficientOffset(source,currentHead,1,p);
                            auto* nl=currentSpectrum[0].data();auto* nr=currentSpectrum[1].data();
                            auto* ol=oldSpectrum[0].data();auto* oright=oldSpectrum[1].data();
                            auto* pl=previousSpectrum[0].data();auto* pr=previousSpectrum[1].data();
#if defined(_M_X64) || defined(__x86_64__) || defined(__aarch64__)
                            if(wide)
                            {
                                if(sharedPrevious)retarget_detail::fadeWide<true>(nl,nr,ol,oright,pl,pr,x,xp,hl,hr,oldl,oldr,bins);
                                else retarget_detail::fadeWide<false>(nl,nr,ol,oright,pl,pr,x,nullptr,hl,hr,oldl,oldr,bins);
                            }
                            else
#endif
                            {
#if defined(_M_X64) || defined(__x86_64__)
                                if(sharedPrevious)retarget_detail::fadeNarrow<true>(nl,nr,ol,oright,pl,pr,x,xp,hl,hr,oldl,oldr,bins);
                                else retarget_detail::fadeNarrow<false>(nl,nr,ol,oright,pl,pr,x,nullptr,hl,hr,oldl,oldr,bins);
#else
                                accumulateStereo(nl,nr,x,hl,hr,bins);accumulateStereo(ol,oright,x,oldl,oldr,bins);
                                if(sharedPrevious)accumulateStereo(pl,pr,xp,hl,hr,bins);
#endif
                            }
                            if(sharedPrevious)continue; // Its exact previous product was included above.
                        }
                        else
                        {
                            accumulateStereo(currentSpectrum[0].data(),currentSpectrum[1].data(),x,hl,hr,bins,wide);
                            if(changing)accumulateStereo(oldSpectrum[0].data(),oldSpectrum[1].data(),x,
                                coefficients.data()+coefficientOffset(source,currentHead,0,p),
                                coefficients.data()+coefficientOffset(source,currentHead,1,p),bins,wide);
                        }
                    }
                    if (changing && p < valid)
                    {
                        const int at = slot(p + 1), source = historySource[sourceOffset(input,at)];
                        accumulateStereo(previousSpectrum[0].data(),previousSpectrum[1].data(),history.data()+historyOffset(input,at),
                            coefficients.data()+coefficientOffset(source,latchedHead,0,p),
                            coefficients.data()+coefficientOffset(source,latchedHead,1,p),bins,wide);
                    }
                }
        tailProgress = end;
    }

    void inverse(const std::array<Complex, partitionSize+1>& spectrum) noexcept
    {
        std::copy_n(spectrum.begin(),bins,scratch.begin());
        scratch[0].imag(0); scratch[block].imag(0);
        for (int k = 1; k < block; ++k) scratch[(std::size_t)(fftSize - k)] = std::conj(scratch[(std::size_t)k]);
        fft.perform(scratch.data(), true,fftSize);
    }

    bool renderHead(const Spectra& spectrum, std::array<std::array<float, partitionSize>, 2>& output,
                    bool storedOverlap, bool saveOverlap) noexcept
    {
        for (int ear = 0; ear < 2; ++ear)
        {
            // Unchanged heads reuse the correctly tagged previous product tail.
            // New heads recompute that tail from history; NEVER reuse old-head
            // overlap. Only the current product's second half is next overlap.
            inverse(spectrum[(std::size_t)ear]);
            for (int n = 0; n < block; ++n)
            {
                const auto value = scratch[(std::size_t)n].real()
                    + (storedOverlap ? overlap[(std::size_t)ear][(std::size_t)n] : 0.f);
                if (!std::isfinite(value)) return false;
                output[(std::size_t)ear][(std::size_t)n] = value;
                const auto tail = scratch[(std::size_t)n + block].real();
                if (!std::isfinite(tail)) return false;
                if (saveOverlap) overlap[(std::size_t)ear][(std::size_t)n] = tail;
            }
            if (!storedOverlap)
            {
                inverse(previousSpectrum[(std::size_t)ear]);
                for (int n = 0; n < block; ++n)
                {
                    auto& value = output[(std::size_t)ear][(std::size_t)n];
                    value += scratch[(std::size_t)n + block].real();
                    if (!std::isfinite(value)) return false;
                }
            }
        }
        return true;
    }

    bool completePartition() noexcept
    {
        for (int input = 0; input < inputs; ++input)
        {
            scratch.fill({});
            for (int n = 0; n < block; ++n) scratch[(std::size_t)n] = pendingInput[(std::size_t)input * block + n];
            fft.perform(scratch.data(), false,fftSize);
            std::copy_n(scratch.data(), bins, history.data() + historyOffset(input, write));
            historySource[sourceOffset(input,write)] = emittingSource[(std::size_t)input];
            const int source=emittingSource[(std::size_t)input];
            accumulateStereo(currentSpectrum[0].data(),currentSpectrum[1].data(),scratch.data(),
                coefficients.data()+coefficientOffset(source,latchedHead,0,0),
                coefficients.data()+coefficientOffset(source,latchedHead,1,0),bins,wide);
            if(latchedHead!=currentHead)accumulateStereo(oldSpectrum[0].data(),oldSpectrum[1].data(),scratch.data(),
                coefficients.data()+coefficientOffset(source,currentHead,0,0),
                coefficients.data()+coefficientOffset(source,currentHead,1,0),bins,wide);
        }
        valid = std::min(valid + 1, ringSize);
        const int next = latchedHead;
        const bool changing = next != currentHead;
        if (changing && !renderHead(oldSpectrum, previousHeadOutput, true, false)) return false;
        if (!renderHead(currentSpectrum, pendingOutput, !changing, true)) return false;
        if (next != currentHead)
        {
            for (int ear = 0; ear < 2; ++ear)
                for (int n = 0; n < block; ++n)
                {
                    const float t = (float)(n + 1) / block;
                    const float value = (1 - t) * previousHeadOutput[(std::size_t)ear][(std::size_t)n]
                        + t * pendingOutput[(std::size_t)ear][(std::size_t)n];
                    if (!std::isfinite(value)) return false;
                    pendingOutput[(std::size_t)ear][(std::size_t)n] = value;
                }
            ++counters.listenerTransitions;
        }
        if(live&&changing)slotOwner[(size_t)currentHead].store(0,std::memory_order_release);
        currentHead = next; ++counters.partitions;
        if (live && changing)
            appliedGeneration.store(slotGeneration[(size_t)currentHead], std::memory_order_release);
        write = (write + 1) % ringSize; fill = 0;
        return true;
    }
};

RetargetableBrirConvolver::RetargetableBrirConvolver() = default;
RetargetableBrirConvolver::~RetargetableBrirConvolver() = default;
RetargetableBrirConvolver::RetargetableBrirConvolver(RetargetableBrirConvolver&&) noexcept = default;
RetargetableBrirConvolver& RetargetableBrirConvolver::operator=(RetargetableBrirConvolver&&) noexcept = default;

RetargetableBrirConvolver::Resources RetargetableBrirConvolver::requirement(int inputs, int sources, int heads, int longest, bool shortPartitions) noexcept
{
    const std::size_t block = shortPartitions ? 128 : partitionSize, bins = block + 1;
    const std::size_t parts = ((std::size_t)longest + block - 1) / block, ring = parts + 1, lanes = (std::size_t)inputs;
    Resources r;
    r.allocatedBytes = sizeof(State) + ((std::size_t)sources * heads * 2 * parts * bins + lanes * ring * bins) * sizeof(Complex)
        + lanes * ring * sizeof(int) + lanes * block * sizeof(float);
    r.maximumComplexMacsPerPartition = lanes * parts * bins * 2 * 2 * 2;
    r.partitions = (int)parts; r.longestImpulse = longest;
    return r;
}
bool RetargetableBrirConvolver::prepare(int inputs, int maximumCallback, const Bank& bank, std::string& error,bool shortPartitions,bool optimizeLayout)
{
    const int block=shortPartitions?128:partitionSize,bins=block+1;
    const auto reject = [&](const char* message) { error = message; return false; };
    if (inputs < 1 || inputs > maximumInputs || maximumCallback < 1 || maximumCallback > maximumBlockSize)
        return reject("Invalid BRIR bank runtime capacity.");
    if (bank.sourceStates < 1 || bank.sourceStates > maximumBankEntries || bank.listenerStates < 1
        || bank.listenerStates > maximumBankEntries || (std::size_t)bank.sourceStates * bank.listenerStates > maximumBankEntries
        || bank.responses.size() != (std::size_t)bank.sourceStates * bank.listenerStates)
        return reject("Invalid source/listener BRIR bank dimensions.");
    int longest = 1;
    for (const auto& response : bank.responses)
        for (const auto& ear : response.ears)
        {
            if (ear.empty() || ear.size() > maximumTaps) return reject("Invalid BRIR support; no implicit truncation.");
            for (float value : ear) if (!std::isfinite(value)) return reject("Nonfinite BRIR coefficient.");
            longest = std::max(longest, (int)ear.size());
        }
    const int parts = (longest + block - 1) / block, ring = parts + 1;
    const std::size_t coefficientCount = bank.responses.size() * 2 * parts * bins;
    const std::size_t historyCount = (std::size_t)inputs * ring * bins;
    const auto needed = requirement(inputs, bank.sourceStates, bank.listenerStates, longest, shortPartitions);
    const std::size_t bytes = needed.allocatedBytes, macs = needed.maximumComplexMacsPerPartition;
    if (bytes > maximumBytes || macs > maximumComplexMacs)
    {
        error="BRIR bank exceeds memory/work budget: inputs="+std::to_string(inputs)
            +", sourceStates="+std::to_string(bank.sourceStates)+", listenerStates="+std::to_string(bank.listenerStates)
            +", longest="+std::to_string(longest)+", partition="+std::to_string(block)
            +", bytes="+std::to_string(bytes)+"/"+std::to_string(maximumBytes)
            +", complexMacs="+std::to_string(macs)+"/"+std::to_string(maximumComplexMacs)+".";
        return false;
    }
    try
    {
        auto next = std::make_unique<State>();
        next->block=block;next->bins=bins;next->fftSize=2*block;
        next->inputs = inputs; next->maximumCallback = maximumCallback;
        next->optimized=optimizeLayout;next->wide=optimizeLayout&&retarget_detail::supportsWide();
        next->sources = bank.sourceStates; next->heads = bank.listenerStates;
        next->parts = parts; next->ringSize = ring;
        next->usage = {bytes, macs, parts, longest};
        next->usage.contiguousBank=optimizeLayout;
#if defined(_M_X64) || defined(__x86_64__)
        next->usage.complexSimdLanes=next->wide?4:2;
#elif defined(__aarch64__)
        next->usage.complexSimdLanes=next->wide?2:1; // 128-bit NEON
#endif
        next->coefficients.resize(coefficientCount); next->history.resize(historyCount);
        next->historySource.resize((std::size_t)inputs * ring); next->pendingInput.resize((std::size_t)inputs * block);
        for (int source = 0; source < next->sources; ++source)
            for (int head = 0; head < next->heads; ++head)
                for (int ear = 0; ear < 2; ++ear)
                {
                    const auto& taps = bank.responses[(std::size_t)source * next->heads + head].ears[(std::size_t)ear];
                    for (int p = 0; p < parts; ++p)
                    {
                        next->scratch.fill({});
                        for (int n = 0; n < block && p * block + n < (int)taps.size(); ++n)
                            next->scratch[(std::size_t)n] = taps[(std::size_t)p * block + n];
                        next->fft.perform(next->scratch.data(), false,next->fftSize);
                        for (int k = 0; k < bins; ++k)
                            if (!std::isfinite(next->scratch[(std::size_t)k].real())
                                || !std::isfinite(next->scratch[(std::size_t)k].imag()))
                                return reject("BRIR spectrum overflow; previous runtime retained.");
                        std::copy_n(next->scratch.data(), bins, next->coefficients.data() + next->coefficientOffset(source, head, ear, p));
                    }
                }
        next->clear(); state = std::move(next); error.clear(); return true;
    }
    catch (const std::bad_alloc&) { return reject("BRIR bank allocation failed; previous runtime retained."); }
}

bool RetargetableBrirConvolver::setSourceState(int input, int source) noexcept
{
    if (!state || input < 0 || input >= state->inputs || source < 0 || source >= state->sources) return false;
    if(state->live&&source!=input)return false;
    state->requestedSource[(std::size_t)input] = source; return true;
}
bool RetargetableBrirConvolver::setListenerState(int head) noexcept
{
    if (!state || state->live || head < 0 || head >= state->heads) return false;
    state->requestedHead = head; return true;
}
bool RetargetableBrirConvolver::prepareLive(int maximumCallback,const std::vector<Response>& filters,std::string& error,bool optimizeLayout)
{
    int longest=0;
    for(const auto& response:filters)for(const auto& ear:response.ears)
    {
        if(ear.empty()||ear.size()>maximumTaps){error="Invalid BRIR support; no implicit truncation.";return false;}
        for(float x:ear)if(!std::isfinite(x)){error="Nonfinite BRIR coefficient.";return false;}
        longest=std::max(longest,(int)ear.size());
    }
    if(optimizeLayout&&longest>=16384&&filters.size()<=maximumInputs)
    {
        try
        {
            Bank prefix;prefix.sourceStates=(int)filters.size();prefix.listenerStates=State::longTailSlots;
            for(const auto& response:filters)for(int head=0;head<State::longTailSlots;++head)
            {
                Response shortResponse;
                for(int ear=0;ear<2;++ear)shortResponse.ears[(size_t)ear].assign(response.ears[(size_t)ear].begin(),response.ears[(size_t)ear].begin()+std::min(response.ears[(size_t)ear].size(),(size_t)retarget_detail::LongTail::offset));
                prefix.responses.push_back(std::move(shortResponse));
            }
            RetargetableBrirConvolver next;std::string why;
            if(next.prepare((int)filters.size(),maximumCallback,prefix,why,true,true)&&next.state->usage.allocatedBytes<maximumBytes)
            {
                auto tail=retarget_detail::LongTail::create(filters,maximumBytes-next.state->usage.allocatedBytes,accumulateStereo,next.state->wide);
                if(tail&&tail->maximumMacs()<=maximumComplexMacs-next.state->usage.maximumComplexMacsPerPartition)
                {
                    auto& s=*next.state;s.usage.allocatedBytes+=tail->bytes();s.usage.maximumComplexMacsPerPartition+=tail->maximumMacs();
                    s.usage.longestImpulse=longest;s.usage.tailPartitionSize=retarget_detail::LongTail::block;
                    s.usage.tailPartitions=tail->partitions();s.usage.tailAllocatedBytes=tail->bytes();s.longTail=std::move(tail);
                    s.live=true;s.slotOwner[0].store(3);for(int input=0;input<s.inputs;++input)s.requestedSource[(size_t)input]=input;
                    state.swap(next.state);error.clear();return true;
                }
            }
        }
        catch(const std::bad_alloc&){} // Optional full-fidelity uniform fallback below.
    }
    Bank bank;bank.sourceStates=(int)filters.size();bank.listenerStates=State::liveSlots;
    for(const auto& response:filters)for(int head=0;head<State::liveSlots;++head)bank.responses.push_back(response);
    if(!prepare((int)filters.size(),maximumCallback,bank,error,true,optimizeLayout))return false;
    state->live=true;state->slotOwner[0].store(3);
    for(int input=0;input<state->inputs;++input)state->requestedSource[(size_t)input]=input;
    return true;
}
void RetargetableBrirConvolver::setLiveGenerationSource(const std::atomic<std::uint64_t>* latest) noexcept
{if(state)state->latestGeneration=latest;}
std::uint64_t RetargetableBrirConvolver::committedLiveGeneration() const noexcept
{return state ? state->committedGeneration.load(std::memory_order_acquire) : 0;}
std::uint64_t RetargetableBrirConvolver::appliedLiveGeneration() const noexcept
{return state ? state->appliedGeneration.load(std::memory_order_acquire) : 0;}
bool RetargetableBrirConvolver::publishLiveFilters(const std::vector<Response>& filters,std::uint64_t generation) noexcept
{
    if(!state||!state->live||filters.size()!=(size_t)state->inputs)return false;
    auto& s=*state;
    int head=-1;
    for(int slot=0;slot<s.heads;++slot){int free=0;if(s.slotOwner[(size_t)slot].compare_exchange_strong(free,1,std::memory_order_acquire)){head=slot;break;}}
    // Backpressure must be cheap: the producer retains its complete batch and
    // retries, without rescanning millions of unchanged taps on each retry.
    if(head<0)return false;
    const auto reject=[&]()noexcept{s.slotOwner[(size_t)head].store(0,std::memory_order_release);return false;};
    for(const auto& filter:filters)for(const auto& ear:filter.ears)
    {
        if(ear.empty()||ear.size()>(size_t)s.usage.longestImpulse)return reject();
        for(float x:ear)if(!std::isfinite(x))return reject();
    }
    std::array<Complex,2*partitionSize> scratch{};const int block=s.block,bins=s.bins;
    for(int job=0;job<s.inputs*2*s.parts;++job)
    {
        const int p=s.optimized?job/(s.inputs*2):job%s.parts;
        const int input=s.optimized?(job/2)%s.inputs:job/(2*s.parts);
        const int ear=s.optimized?job%2:(job/s.parts)%2;
        scratch.fill({});const auto& taps=filters[(size_t)input].ears[(size_t)ear];
        for(int n=0;n<block&&p*block+n<(int)taps.size();++n)scratch[(size_t)n]=taps[(size_t)p*block+n];
        s.fft.perform(scratch.data(),false,s.fftSize);
        for(int k=0;k<bins;++k)if(!std::isfinite(scratch[(size_t)k].real())||!std::isfinite(scratch[(size_t)k].imag()))
        {s.slotOwner[(size_t)head].store(0,std::memory_order_release);return false;}
        std::copy_n(scratch.data(),bins,s.coefficients.data()+s.coefficientOffset(input,head,ear,p));
#if defined(SPARC_RETARGETABLE_TEST_PUBLISH_BARRIER) && SPARC_RETARGETABLE_TEST_PUBLISH_BARRIER
        // Private tests may pause only this publishing control thread.
        if(input==0&&ear==0&&p==0)sparcRetargetableTestPublishBarrier();
#endif
    }
    if(s.longTail&&!s.longTail->publish(head,filters))return reject();
    if(s.latestGeneration&&s.latestGeneration->load(std::memory_order_acquire)!=generation)
    {s.slotOwner[(size_t)head].store(0,std::memory_order_release);return false;}
    s.slotGeneration[(size_t)head]=generation;
    s.slotReadySample[(size_t)head]=s.publishedInputSample.load(std::memory_order_acquire);
    s.slotOwner[(size_t)head].store(2,std::memory_order_relaxed);
    const int superseded=s.readyHead.exchange(head,std::memory_order_acq_rel);
    if(superseded>=0)s.slotOwner[(size_t)superseded].store(0,std::memory_order_release);
    return true;
}
void RetargetableBrirConvolver::reset() noexcept { if (state) state->clear(); }
bool RetargetableBrirConvolver::isPrepared() const noexcept { return state != nullptr; }
bool RetargetableBrirConvolver::hasFault() const noexcept { return state && state->fault; }
int RetargetableBrirConvolver::latencySamples()const noexcept{return state?state->block:0;}
RetargetableBrirConvolver::Resources RetargetableBrirConvolver::resources() const noexcept { return state ? state->usage : Resources{}; }
RetargetableBrirConvolver::Stats* RetargetableBrirConvolver::exchangeThreadStatsTarget(Stats* target)noexcept
{auto* previous=offlineStats;offlineStats=target;return previous;}
RetargetableBrirConvolver::Stats RetargetableBrirConvolver::stats() const noexcept
{
    if(!state)return {};const auto& s=*state;auto result=s.counters;result.captured=true;
    result.tailPartitionSize=s.longTail?retarget_detail::LongTail::block:0;
    result.tailPartitions=s.usage.tailPartitions;result.tailAllocatedBytes=s.usage.tailAllocatedBytes;
    result.maximumReadyToCommitSamples=s.longTail?2*retarget_detail::LongTail::block:s.block;
    if(s.live){result.requestedGeneration=s.latestGeneration?s.latestGeneration->load(std::memory_order_acquire):s.slotGeneration[(size_t)s.requestedHead];result.committedGeneration=s.slotGeneration[(size_t)s.requestedHead];result.appliedGeneration=s.slotGeneration[(size_t)s.currentHead];}
    return result;
}

bool RetargetableBrirConvolver::process(const float* const* input, int inputs, float* const* output, int samples) noexcept
{
    if (!state || inputs != state->inputs || samples < 0 || samples > state->maximumCallback) return false;
    if (samples == 0) return true;
    if (!output || !output[0] || !output[1] || overlaps(output[0], output[1], samples)) return false;
    if (input) for (int c = 0; c < inputs; ++c) if (input[c])
        for (int ear = 0; ear < 2; ++ear)
            if (input[c] != output[ear] && overlaps(input[c], output[ear], samples)) return false;
    auto& s = *state;
    if (!s.fault)
        for (int n = 0; n < samples; ++n)
        {
            if (s.fill == 0) s.beginPartition();
            // Read all lanes before writing any output (exact aliases supported).
            for (int c = 0; c < inputs; ++c)
            {
                const float value = input && input[c] ? input[c][n] : 0;
                if (!std::isfinite(value)) { s.fault = true; break; }
                s.pendingInput[(std::size_t)c * s.block + s.fill] = value;
            }
            if (s.fault) break;
            float audible[2]{s.pendingOutput[0][(size_t)s.fill],s.pendingOutput[1][(size_t)s.fill]};
            if(s.longTail&&!s.longTail->mix(audible)){s.fault=true;break;}
            for (int ear = 0; ear < 2; ++ear) output[ear][n]=audible[ear];
            if(s.longTail&&!s.longTail->capture(s.pendingInput.data(),s.block,s.fill)){s.fault=true;break;}
            ++s.inputSample;if(s.inputSample%64==0)s.publishedInputSample.store(s.inputSample,std::memory_order_release);
            ++s.fill;
            if (s.fill % 64 == 0) s.advanceTail((s.fill * s.parts + s.block - 1) / s.block);
            if (s.fill == s.block && !s.completePartition()) { s.fault = true; break; }
        }
    if (s.fault)
    {
        for (int ear = 0; ear < 2; ++ear) std::fill_n(output[ear], samples, 0.f);
        if(offlineStats)*offlineStats=stats();return false;
    }
    if(offlineStats)*offlineStats=stats();
    return true;
}
}
