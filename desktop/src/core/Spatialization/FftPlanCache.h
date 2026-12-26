#pragma once
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <cstddef>
#include <memory>
#include <stdexcept>

namespace xtc::spatial
{
// Reuses juce::dsp::FFT plans within one thread. Building a plan costs far more
// than running it (macOS: vDSP_create_fftsetup), and a plan is immutable once
// built, so a reused plan gives bit-identical results. Nothing is shared
// between threads: each thread builds its own plans and frees them on exit.
class FftPlanCache
{
public:
    // A vDSP plan takes about 430 bytes per point: 14 MB at order 15, 56 MB at
    // order 17. Keeping orders 0..15 costs a thread 28 MB at most. Larger plans
    // are never kept; a Lease owns them and frees them at the end of its scope.
    static constexpr int maximumRetainedOrder=15;
    // The longest transform any caller admits (fftConvolve: 2^30 samples).
    static constexpr int maximumOrder=30;

    // Throws std::invalid_argument outside 0..maximumOrder.
    //
    // A Lease belongs to the thread that created it. Up to maximumRetainedOrder
    // it refers to that thread's own plan, which is freed when the thread exits,
    // so never pass a Lease, or a reference taken from it, to another thread.
    // Do not store one in an object that can outlive or leave its thread; take a
    // new Lease where the transform runs instead, it is only a table lookup.
    class Lease
    {
    public:
        explicit Lease(int order):owned(large(order)),plan(owned?*owned:retained(order)){}
        Lease(const Lease&)=delete;
        Lease& operator=(const Lease&)=delete;
        // Valid while this Lease exists.
        const juce::dsp::FFT& fft() const noexcept {return plan;}
        operator const juce::dsp::FFT&() const& noexcept {return plan;}
        operator const juce::dsp::FFT&() const&& =delete; // would outlive a large plan
        void perform(const juce::dsp::Complex<float>* input,juce::dsp::Complex<float>* output,bool inverse) const noexcept
        {plan.perform(input,output,inverse);}
    private:
        static std::unique_ptr<const juce::dsp::FFT> large(int order)
        {
            if(order<0||order>maximumOrder)throw std::invalid_argument("FFT order is outside the supported range.");
            return order>maximumRetainedOrder?std::make_unique<const juce::dsp::FFT>(order):nullptr;
        }
        static const juce::dsp::FFT& retained(int order)
        {
            thread_local std::array<std::unique_ptr<const juce::dsp::FFT>,(std::size_t)maximumRetainedOrder+1> plans;
            auto& plan=plans[(std::size_t)order];
            if(!plan)plan=std::make_unique<const juce::dsp::FFT>(order);
            return *plan;
        }
        std::unique_ptr<const juce::dsp::FFT> owned;
        const juce::dsp::FFT& plan;
    };

    // Shorthand for a fixed order: const auto& fft=FftPlanCache::get(12);
    // The reference keeps the returned Lease alive to the end of the scope.
    static Lease get(int order){return Lease(order);}
};
}
