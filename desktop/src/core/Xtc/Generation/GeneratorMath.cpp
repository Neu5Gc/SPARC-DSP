#include "GeneratorMath.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace xtc::generation::math
{
namespace
{
constexpr double pi = 3.1415926535897932384626433832795;
bool powerOfTwo (std::size_t n) { return n >= 2 && (n & (n - 1)) == 0; }
void require (bool ok, const char* why) { if (!ok) throw std::invalid_argument(why); }
void fft (std::vector<Complex>& a, bool inverse)
{
    const auto n = a.size();
    for (std::size_t i=1,j=0;i<n;++i)
    {
        auto bit=n>>1; for (;j&bit;bit>>=1) j^=bit; j^=bit;
        if (i<j) std::swap(a[i],a[j]);
    }
    for (std::size_t length=2;length<=n;length<<=1)
    {
        const auto step=std::polar(1.0,(inverse?2.0:-2.0)*pi/(double)length);
        for (std::size_t start=0;start<n;start+=length)
        {
            Complex w=1.0;
            for (std::size_t j=0;j<length/2;++j)
            {
                const auto u=a[start+j],v=a[start+j+length/2]*w;
                a[start+j]=u+v; a[start+j+length/2]=u-v; w*=step;
            }
        }
    }
    if (inverse) for (auto& v:a) v/=(double)n;
}
}
Spectrum spectrumFromImpulses (const Impulses& impulses,std::size_t n)
{
    require(powerOfTwo(n) && n>=4,"FFT size must be a power of two >= 4.");Spectrum out(n/2+1);
    for(int c=0;c<4;++c)
    {
        require(impulses[c].size()<=n,"Impulse exceeds FFT size; truncation is forbidden.");std::vector<Complex> data(n);
        for(std::size_t i=0;i<impulses[c].size();++i){require(std::isfinite(impulses[c][i]),"Nonfinite impulse.");data[i]=impulses[c][i];}
        fft(data,false);for(std::size_t f=0;f<out.size();++f)out[f][c]=data[f];
        out.front()[c]={out.front()[c].real(),0};out.back()[c]={out.back()[c].real(),0};
    }
    return out;
}
}
