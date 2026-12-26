#include "AuditoryHrtfRefiner.h"
#include "FftPlanCache.h"
#include <cmath>
#include <limits>

namespace xtc::spatial
{
namespace
{
using Z = std::complex<float>;
constexpr double pi = juce::MathConstants<double>::pi;
constexpr double targetEdge = .98*AuditoryHrtfRefiner::edgeLimit;
double edge(const std::array<std::vector<float>,2>& h)
{
    double worst = 0;
    for (const auto& ear : h)
    {
        double total = 0, boundary = 0;
        for (size_t i = 0; i < ear.size(); ++i)
        { const double x = ear[i]; total += x*x; if (i < 64 || i >= ear.size()-64) boundary += x*x; }
        if (!std::isfinite(total) || !std::isfinite(boundary)) return std::numeric_limits<double>::infinity();
        worst = std::max(worst,boundary/std::max(1.e-30,total));
    }
    return worst;
}
}
AuditoryHrtfRefiner::Build AuditoryHrtfRefiner::create(
    std::shared_ptr<const SphericalHrtfBank> source,const std::function<bool()>& cancel)
{
    Build out;
    if (!source || !source->isLearned())
    { out.error = "Auditory refinement requires a prepared learned HRTF bank."; return out; }
    if (cancel && cancel()) { out.error = "Auditory refinement superseded."; return out; }
    auto r = std::make_shared<AuditoryHrtfRefiner>(); r->bank = std::move(source);
    const int n = r->bank->fftCount, bins = n/2+1;
    r->kernel.resize((size_t)bands*bins); r->nodeLogPower.resize(r->bank->nodes.size());
    const auto erb = [](double f) { return 21.4*std::log10(1+.00437*f); };
    for (int b = 0; b < bands; ++b)
    {
        const double centre = (std::pow(10.,(erb(50)+(erb(20000)-erb(50))*b/(bands-1))/21.4)-1)/.00437;
        r->centres[(size_t)b] = centre;
        const double bandwidth = 1.019*24.7*(1+.00437*centre);
        double denominator = 0;
        for (int k = 0; k < bins; ++k)
        { const double d = (48000.*k/n-centre)/bandwidth; denominator += std::pow(1+d*d,-4); }
        for (int k = 0; k < bins; ++k)
        { const double d = (48000.*k/n-centre)/bandwidth; r->kernel[(size_t)b*bins+k] = (float)(std::pow(1+d*d,-4)/denominator); }
    }
    const FftPlanCache::Lease fftPlan((int)std::log2(n));const auto& fft=fftPlan.fft(); std::vector<Z> time(n), spectrum(n);
    for (size_t j = 0; j < r->bank->nodes.size(); ++j)
    {
        if (cancel && cancel()) { out.error = "Auditory refinement superseded."; return out; }
        const auto ears = r->bank->nodeEars(j);
        for (int ear = 0; ear < 2; ++ear)
        {
            for (int i = 0; i < n; ++i) time[(size_t)i] = ears[(size_t)ear][(size_t)i];
            fft.perform(time.data(),spectrum.data(),false);
            for (int b = 0; b < bands; ++b)
            {
                double power = 0;
                for (int k = 0; k < bins; ++k) power += (double)std::norm(spectrum[(size_t)k])*r->kernel[(size_t)b*bins+k];
                r->nodeLogPower[j][(size_t)ear][(size_t)b] = (float)(.5*std::log(std::max(1.e-16,power)));
            }
        }
    }
    if (cancel && cancel()) { out.error = "Auditory refinement superseded."; return out; }
    out.refiner = std::move(r); return out;
}
size_t AuditoryHrtfRefiner::additionalBytes() const noexcept
{ return sizeof(*this)+kernel.capacity()*sizeof(float)+nodeLogPower.capacity()*sizeof(BandPair); }
AuditoryHrtfRefiner::Result AuditoryHrtfRefiner::query(double az,double el) const
{
    if (std::isfinite(az) && std::abs(el) == 90) az = -180;
    Result out; out.query = bank->query(az,el);
    if (!out.query) return out;
    const auto& baseline = out.query.response.ears;
    out.baselineEdge = out.candidateEdge = out.acceptedEdge = edge(baseline);
    if (out.baselineEdge >= edgeLimit)
    { out.query.error = "Original HRTF bank violates the unchanged edge-support gate."; return out; }
    const int step = bank->gridStep, columns = 360/step, last = 180/step, n = bank->fftCount, bins = n/2+1;
    const double a = (std::remainder(az,360.)+180)/step, r = (el+90)/step;
    const int a0 = ((int)std::floor(a)+columns)%columns, a1 = (a0+1)%columns;
    const int r0 = std::min(last,(int)std::floor(r)), r1 = std::min(last,r0+1);
    const double af = a-std::floor(a), rf = r-r0;
    const auto index = [&](int rr,int aa) { return bank->row[(size_t)rr]+(rr == 0 || rr == last ? 0 : aa); };
    const std::array<int,4> ids{index(r0,a0),index(r0,a1),index(r1,a0),index(r1,a1)};
    const std::array<double,4> w{(1-rf)*(1-af),(1-rf)*af,rf*(1-af),rf*af};
    out.fraction = 1;
    if (out.query.measuredAnchor || std::any_of(w.begin(),w.end(),[](double x){return x == 1;}) || std::abs(el) == 90)
        return out;
    const auto unit = [](double a,double e) { a*=pi/180; e*=pi/180; return std::array<double,3>{std::cos(a)*std::cos(e),std::sin(a)*std::cos(e),std::sin(e)}; };
    const auto u = unit(az,el);
    const auto weight = [&](const auto& q)
    {
        const auto v = unit(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees);
        const double angle = std::acos(std::clamp(u[0]*v[0]+u[1]*v[1]+u[2]*v[2],-1.,1.))*180/pi;
        const double d2 = angle*angle, scale = (double)step*step;
        return scale/std::max(1.e-20,d2)*std::exp(-d2/scale);
    };
    double anchorSum = 0, denominator = 1;
    for (const auto& anchor : bank->anchors) anchorSum += weight(anchor);
    denominator += anchorSum;
    for (int j = 0; j < 4; ++j) denominator += weight(bank->nodes[(size_t)ids[(size_t)j]]);
    out.anchorConfidence = 1-anchorSum/denominator;
    auto candidate = baseline;
    const FftPlanCache::Lease fftPlan((int)std::log2(n));const auto& fft=fftPlan.fft();
    std::vector<Z> time(n), spectrum(n), transform(n);
    std::array<double,bands> correction{};
    for (int ear = 0; ear < 2; ++ear)
    {
        for (int i = 0; i < n; ++i) time[(size_t)i] = baseline[(size_t)ear][(size_t)i];
        fft.perform(time.data(),spectrum.data(),false);
        for (int b = 0; b < bands; ++b)
        {
            double target = 0, power = 0;
            for (int j = 0; j < 4; ++j) target += w[(size_t)j]*nodeLogPower[(size_t)ids[(size_t)j]][(size_t)ear][(size_t)b];
            for (int k = 0; k < bins; ++k) power += (double)std::norm(spectrum[(size_t)k])*kernel[(size_t)b*bins+k];
            correction[(size_t)b] = out.anchorConfidence*(target-.5*std::log(std::max(1.e-16,power)));
        }
        int b = 0;
        for (int k = 0; k < bins; ++k)
        {
            const double frequency = 48000.*k/n;
            while (b+1 < bands && centres[(size_t)(b+1)] < frequency) ++b;
            double value = correction[(size_t)b];
            if (frequency > centres[0] && b+1 < bands)
            { const double x = (frequency-centres[(size_t)b])/(centres[(size_t)(b+1)]-centres[(size_t)b]); value += x*(correction[(size_t)(b+1)]-value); }
            out.maxCorrectionDb = std::max(out.maxCorrectionDb,std::abs(value)*20/std::log(10.));
            transform[(size_t)k] = (float)value;
        }
        for (int k = 1; k < n/2; ++k) transform[(size_t)(n-k)] = transform[(size_t)k];
        fft.perform(transform.data(),time.data(),true);
        time[0] = time[0].real(); time[(size_t)n/2] = time[(size_t)n/2].real();
        for (int k = 1; k < n/2; ++k) time[(size_t)k] = 2.f*time[(size_t)k].real();
        std::fill(time.begin()+n/2+1,time.end(),Z{});
        fft.perform(time.data(),transform.data(),false);
        for (int k = 0; k < bins; ++k) transform[(size_t)k] = spectrum[(size_t)k]*std::exp(transform[(size_t)k]);
        transform[0].imag(0); transform[(size_t)n/2].imag(0);
        for (int k = 1; k < n/2; ++k) transform[(size_t)(n-k)] = std::conj(transform[(size_t)k]);
        fft.perform(transform.data(),time.data(),true);
        for (int i = 0; i < n; ++i) candidate[(size_t)ear][(size_t)i] = time[(size_t)i].real();
    }
    out.candidateEdge = edge(candidate);
    if (!std::isfinite(out.candidateEdge))
    { out.query.error = "Nonfinite auditory refinement candidate."; return out; }
    if (out.candidateEdge > targetEdge)
    {
        for (int ear = 0; ear < 2; ++ear)
        {
            double aa = 0, bb = 0, cc = 0;
            const auto& old = baseline[(size_t)ear]; const auto& h = candidate[(size_t)ear];
            for (size_t i = 0; i < h.size(); ++i)
            {
                const double delta = (double)h[i]-old[i];
                const double weight = (i < 64 || i >= h.size()-64 ? 1. : 0.)-targetEdge;
                aa += weight*delta*delta; bb += weight*2*old[i]*delta; cc += weight*(double)old[i]*old[i];
            }
            if (cc > 0) { out.fraction = 0; break; }
            if (aa+bb+cc <= 0) continue;
            double low = 0, high = 1;
            for (int iteration = 0; iteration < 48; ++iteration)
            { const double x = (low+high)*.5; if ((aa*x+bb)*x+cc <= 0) low = x; else high = x; }
            out.fraction = std::min(out.fraction,low);
        }
    }
    out.limited = out.fraction < 1;
    if (out.fraction == 0) candidate = baseline;
    else if (out.fraction < 1) for (int ear = 0; ear < 2; ++ear) for (size_t i = 0; i < candidate[(size_t)ear].size(); ++i)
        candidate[(size_t)ear][i] = (float)(baseline[(size_t)ear][i]+out.fraction*((double)candidate[(size_t)ear][i]-baseline[(size_t)ear][i]));
    out.acceptedEdge = edge(candidate);
    if (out.acceptedEdge >= edgeLimit)
    { out.query.error = "Auditory refinement violates the unchanged edge-support gate."; return out; }
    out.query.response.ears = std::move(candidate); return out;
}
}
