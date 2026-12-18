#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <span>
#include <type_traits>
#include <vector>

namespace xtc::spatial
{
// Worker-only feasibility helper for an EXPLICIT NEW tracking representation.
// It intentionally replaces excess phase. It is not a learnedNative replacement
// and is not activated by the bank, archive or renderer. Only 48 kHz / 8192 taps
// are qualified here; no response is shortened to fit another support. Give
// each design worker its own instance; render reuses mutable prepared scratch.
class CausalTrackingHrtf
{
public:
    static constexpr int support = 8192, bins = support / 2 + 1;
    enum class Error { none, unsupported, nonfinite, invalidTiming, supportEdge };

    CausalTrackingHrtf() : work(support), kernel(support), chirp(3075), phases(support / 2)
    {
        for (int k = 0; k < support / 2; ++k)
            phases[k] = std::polar(1., -twoPi * k / support);
        // Chirp-z evaluation of exactly the original 131072-point correlation
        // samples at -96.0625 .. 96.0625 samples. This avoids a local peak
        // approximation and uses two 8192-point transforms per timing query.
        for (int j = 0; j < 3075; ++j)
            chirp[j] = std::polar(1., theta * (.5 * j * j + firstBin * j));
        for (int j = -204; j < 3075; ++j)
            kernel[(j + support) % support] = std::polar(1., -.5 * theta * j * j);
        for (int m=0;m<=204;++m)
            timingPhase[m]=std::polar(1.,-twoPi*(firstBin+m)*96.0625/support+.5*theta*m*m);
        fft(kernel, false);
    }

    // Retained object (including fixed arrays) plus four owned vector payloads.
    // Excludes allocator overhead, caller output/query scratch and thread stacks.
    std::size_t retainedBytes() const noexcept
    {
        return sizeof(*this) + (work.capacity() + kernel.capacity()
            + chirp.capacity() + phases.capacity()) * sizeof(Complex);
    }

    template<class Sample>
    Error render(std::span<const double> leftLogMagnitude,
                 std::span<const double> rightLogMagnitude, double targetItd,
                 std::span<Sample> left, std::span<Sample> right)
    {
        static_assert(std::is_same_v<Sample,float> || std::is_same_v<Sample,double>);
        if (leftLogMagnitude.size() != bins || rightLogMagnitude.size() != bins
            || left.size() != support || right.size() != support)
            return Error::unsupported;
        if (!std::isfinite(targetItd) || std::abs(targetItd) > 96.) return Error::invalidTiming;
        // Pack two real transforms into one complex transform. Recover each
        // ear before exponentiating; no cross-ear magnitude mixing occurs.
        for (int k = 0; k < bins; ++k)
        {
            const double l=leftLogMagnitude[k], r=rightLogMagnitude[k];
            if (!std::isfinite(l) || !std::isfinite(r) || l>80. || r>80. || l< -800. || r< -800.) return Error::nonfinite;
            work[k] = {l,r};
            if (k>0 && k<support/2) work[support-k]=work[k];
        }
        fft(work, true);
        for (int k=1;k<support/2;++k) work[k]*=2.;
        std::fill(work.begin()+support/2+1,work.end(),Complex {});
        fft(work,false);
        for (int k=0;k<bins;++k)
        {
            const auto reflected=std::conj(work[(support-k)%support]);
            spectrum[0][k]=std::exp(.5*(work[k]+reflected));
            spectrum[1][k]=std::exp(Complex(0.,-.5)*(work[k]-reflected));
        }
        spectrum[0].back()=spectrum[1].back()=0.; // Explicit Nyquist-zero convention.
        const double shift = targetItd - intrinsicItd(spectrum[0], spectrum[1]);
        if (!std::isfinite(shift)) return Error::invalidTiming;
        const double ld=512.-.5*shift, rd=512.+.5*shift;
        const auto li=std::polar(1.,-twoPi*ld/support), ri=std::polar(1.,-twoPi*rd/support);
        Complex lp=1.,rp=1.;
        for (int k=0;k<bins;++k)
        {
            // Refresh recurrence regularly to bound floating-point phase drift.
            if ((k&127)==0) {lp=std::polar(1.,-twoPi*k*ld/support);rp=std::polar(1.,-twoPi*k*rd/support);}
            else {lp*=li;rp*=ri;}
            const auto l=spectrum[0][k]*lp, r=spectrum[1][k]*rp;
            work[k]=l+Complex(0.,1.)*r;
            if(k>0 && k<support/2) work[support-k]=std::conj(l)+Complex(0.,1.)*std::conj(r);
        }
        fft(work,true);
        const std::array<std::span<Sample>,2> output {left,right};
        for(int ear=0;ear<2;++ear)
        {
            double total = 0., edge = 0.;
            for (int k = 0; k < support; ++k)
            {
                const Sample sample = (Sample)(ear ? work[k].imag() : work[k].real());
                if (!std::isfinite(sample)) return Error::nonfinite;
                output[ear][k] = sample;
                total += (double)sample * sample;
                if (k < 64 || k >= support-64) edge += (double)sample * sample;
            }
            if (total <= 0. || edge >= 1.e-5 * total) return Error::supportEdge;
        }
        return Error::none;
    }

    // Exposed for an independent native/original-FFT equivalence regression.
    double intrinsicItd(std::span<const std::complex<double>> left,
                        std::span<const std::complex<double>> right)
    {
        if (left.size() != bins || right.size() != bins) return NAN;
        std::fill(work.begin(), work.end(), Complex {});
        for (int m = 0; m <= 204; ++m)
        {
            const int k = firstBin + m;
            work[m] = right[k] * std::conj(left[k]) * timingPhase[m];
        }
        fft(work, false);
        for (int k = 0; k < support; ++k) work[k] *= kernel[k];
        fft(work, true);
        for (int j = 0; j < 3075; ++j) correlation[j] = (work[j] * chirp[j]).real();
        int best = 1;
        for (int j = 2; j <= 3073; ++j) if (correlation[j] > correlation[best]) best = j;
        const double a = correlation[best-1], b = correlation[best], c = correlation[best+1];
        const double denominator = a - 2.*b + c;
        const double fraction = std::abs(denominator) > 1.e-30
            ? std::clamp(.5*(a-c)/denominator, -.5, .5) : 0.;
        return -96.0625 + (best + fraction) / 16.;
    }

private:
    using Complex = std::complex<double>;
    static constexpr double twoPi = 6.283185307179586476925286766559;
    static constexpr double theta = twoPi / 131072.;
    static constexpr int firstBin = 52;
    std::vector<Complex> work, kernel, chirp, phases;
    std::array<std::array<Complex, bins>, 2> spectrum {};
    std::array<double, 3075> correlation {};
    std::array<Complex,205> timingPhase {};

    void fft(std::vector<Complex>& values, bool inverse) const
    {
        for (int i = 1, j = 0; i < support; ++i)
        {
            int bit = support >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(values[i], values[j]);
        }
        for (int width = 2; width <= support; width <<= 1)
            for (int start = 0; start < support; start += width)
                for (int k = 0; k < width/2; ++k)
                {
                    const auto w = phases[k * (support / width)];
                    const auto odd = values[start+k+width/2] * (inverse ? std::conj(w) : w);
                    const auto even = values[start+k];
                    values[start+k] = even + odd;
                    values[start+k+width/2] = even - odd;
                }
        if (inverse) for (auto& value : values) value /= support;
    }
};
}
