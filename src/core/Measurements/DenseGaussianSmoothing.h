#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

namespace xtc::measurements
{
// Offline, same-axis Gaussian smoothing. Keep every original FFT-bin weight,
// the exact three-sigma support and accumulation order. Only transcendental
// evaluation is accelerated; there is no log-grid resampling or new bandwidth.
// Direct evaluation is retained as a numerical oracle, never a UI policy.
template<class Divisor>
std::vector<double> smoothDenseGaussianSpectrum(const std::vector<double>& axis,
    const std::vector<double>& values,double minimumFrequency,Divisor divisorAt,
    const std::function<bool()>& cancel={},bool directReference=false,
    double maximumOutputFrequency=std::numeric_limits<double>::infinity())
{
    if(axis.size()!=values.size() || !std::isfinite(minimumFrequency) || minimumFrequency < 0
       || std::isnan(maximumOutputFrequency) || maximumOutputFrequency < 0)return {};
    auto result=values;if(axis.empty())return result;
    const double fwhm=2.*std::sqrt(2.*std::log(2.));
    constexpr size_t tableSize=65536;
    static const auto kernel=[]
    {
        std::vector<double> table(tableSize+1);
        for(size_t i=0;i<=tableSize;++i){const double u=3.*i/tableSize;table[i]=std::exp(-.5*u*u);}
        return table;
    }();
    std::vector<double> logs(axis.size());
    for(size_t i=0;i<axis.size();++i)
    {
        if((i&255u)==0&&cancel&&cancel())return {};
        if(!std::isfinite(axis[i]) || axis[i]<0 || (i && axis[i]<=axis[i-1])
           || !std::isfinite(values[i]))return {};
        logs[i]=std::log2(std::max({1.,minimumFrequency,axis[i]}));
    }
    for(size_t i=0;i<axis.size();++i)
    {
        if((i&31u)==0&&cancel&&cancel())return {};
        // Only restrict output centres, never their original input support.
        // Unrequested bins retain values[i]; callers must not use them as
        // smoothed data.
        if(axis[i]>maximumOutputFrequency)break;
        const double center=std::max({1.,minimumFrequency,axis[i]});
        const double divisor=divisorAt(center);
        if(!std::isfinite(divisor) || divisor<=0)return {};
        const double sigma=(1./divisor)/fwhm;
        if(!std::isfinite(sigma) || sigma<=0)return {};
        const auto first=std::lower_bound(axis.begin(),axis.end(),center*std::pow(2.,-3.*sigma));
        const auto last=std::upper_bound(axis.begin(),axis.end(),center*std::pow(2.,3.*sigma));
        double sum=0,weights=0;
        for(auto it=first;it!=last;++it)
        {
            const size_t n=(size_t)(it-axis.begin());
            if((n&4095u)==0&&cancel&&cancel())return {};
            double weight;
            if(directReference)
            {
                const double u=std::log2(std::max({1.,minimumFrequency,*it})/center)/sigma;
                weight=std::exp(-.5*u*u);
            }
            else
            {
                const double u=std::abs(logs[n]-logs[i])/sigma;
                const double position=std::clamp(u*(tableSize/3.),0.,(double)tableSize);
                const size_t k=std::min(tableSize-1,(size_t)position);
                weight=kernel[k]+(kernel[k+1]-kernel[k])*(position-k);
            }
            sum+=weight*values[n];weights+=weight;
        }
        if(weights>0)result[i]=sum/weights;
    }
    return result;
}
}
