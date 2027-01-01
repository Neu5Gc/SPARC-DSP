// SPDX-License-Identifier: AGPL-3.0-only
#include "AdaptiveBass.h"
#include <Eigen/Cholesky>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>

namespace xtc::room::bass
{
namespace
{
constexpr double pi=3.141592653589793;
using Mat=Eigen::MatrixXcd;
using Vec=Eigen::RowVectorXcd;
auto row(const Row& r) {return Eigen::Map<const Vec>(r.data(),r.size());}
bool valid(const Row& r,size_t size)
{
    return r.size()==size && row(r).allFinite();
}
double db(double x) {return 20*std::log10(std::max(x,1e-12));}
bool reliable(const Seat& s,const Bin& b)
{
    if (!(s.snrDb>=25 && std::isfinite(s.snrDb))
        || !valid(s.repeatLeft,b.limits.size()) || !valid(s.repeatRight,b.limits.size())) return false;
    // Eigenvalues of the 2 x 2 row Gramian of the drive-scaled plant.
    auto eigen=[&](const Row& l,const Row& r,bool upper)
    {
        double a=0,d=0;
        C cross{};
        for (size_t j=0;j<l.size();++j)
        {
            const auto x=l[j]*b.limits[j],y=r[j]*b.limits[j];
            a+=std::norm(x);
            d+=std::norm(y);
            cross+=x*std::conj(y);
        }
        const double gap=std::hypot(a-d,2*std::abs(cross));
        return .5*(a+d+(upper?gap:-gap));
    };
    const double small=eigen(s.left,s.right,false),noise=eigen(s.repeatLeft,s.repeatRight,true);
    return std::isfinite(small) && std::isfinite(noise) && small>9*noise;
}

Mat solve(const Bin& b,double hz,double scale,const Decision* previous=nullptr,const Mat* base=nullptr)
{
    const int n=int(b.limits.size()),m=int(b.common.size());
    Mat lhs=1e-7*Mat::Identity(n,n),rhs=Mat::Zero(n,m);
    auto add=[&](const Vec& h,const Vec& target,double weight)
    {
        lhs.noalias()+=weight*h.adjoint()*h;
        rhs.noalias()+=weight*h.adjoint()*target;
    };
    const Vec zero=Vec::Zero(m);
    Vec mean=Vec::Zero(n),diff(m);
    if (scale>0)
        for (int i=0;i<m;++i)
            diff[i]=b.common[i]*C(0,std::tan(pi*hz*b.itdSeconds[i]*scale));
    for (const auto& s:b.fit)
        mean+=.5*(row(s.left)+row(s.right))/double(b.fit.size());
    for (const auto& s:b.fit)
    {
        Vec mid=.5*(row(s.left)+row(s.right));
        add(mid,row(b.common),1);
        add(mid-mean,zero,1);
        add(row(s.late),zero,s.lateRight.empty()?.2:.1);
        if (!s.lateRight.empty()) add(row(s.lateRight),zero,.1);
        if (scale>0) add(.5*(row(s.left)-row(s.right)),diff,1);
    }
    // Penalize changes in the added directional drive. Pulling the entire
    // matrix toward the preceding modal solution would undo narrow ART nulls.
    if (previous && base)
        for (int j=0;j<n;++j)
        {
            lhs(j,j)+=1e-6;
            rhs.row(j)+=1e-6*(base->row(j)+row(previous->weights[j])-row(previous->base[j]));
        }
    return lhs.ldlt().solve(rhs);
}
Matrix copy(const Mat& w)
{
    Matrix out(w.rows(),Row(w.cols()));
    for (int j=0;j<w.rows();++j)
        for (int i=0;i<w.cols();++i) out[j][i]=w(j,i);
    return out;
}
double load(const Mat& w,const Bin& b)
{
    if (!w.allFinite()) return INFINITY;
    double worst=0;
    for (int j=0;j<w.rows();++j)
    {
        double sum=0;
        for (int i=0;i<w.cols();++i) sum+=b.peaks[i]*std::abs(w(j,i));
        worst=std::max(worst,sum/b.limits[j]);
    }
    return worst;
}
bool passes(const Mat& w,const Mat& base,const Bin& b,double hz,double scale)
{
    if (!(load(w,b)<=std::pow(10.,-3./20))) return false;
    for (int i=0;i<w.cols();++i)
    {
        double lo[2]={1e6,1e6},hi[2]={-1e6,-1e6};
        for (const auto& s:b.check)
        {
            auto response=[&](const Row& h,const Mat& x){return (row(h)*x.col(i))(0);};
            if (std::abs(response(s.late,w))>std::max(1.e-7,std::abs(response(s.late,base)))*std::pow(10.,1./20)) return false;
            if (!s.lateRight.empty() && std::abs(response(s.lateRight,w))>
                std::max(1.e-7,std::abs(response(s.lateRight,base)))*std::pow(10.,1./20)) return false;
            const C l=response(s.left,w),r=response(s.right,w);
            const double phase=2*pi*hz*b.itdSeconds[i]*scale;
            const double level=db(std::abs(b.common[i])/std::cos(.5*phase));
            if (!(std::abs(std::arg(l*std::conj(r)*std::polar(1.,-phase)))<=2*pi*hz*1e-4
                && std::abs(db(std::abs(l))-level)<=2 && std::abs(db(std::abs(r))-level)<=2
                && std::abs(db(std::abs(l))-db(std::abs(r)))<=1)) return false;
            for (int k=0;k<2;++k)
            {
                const auto& x=k?w:base;
                const double mid=db(.5*std::abs(response(s.left,x)+response(s.right,x)));
                lo[k]=std::min(lo[k],mid);
                hi[k]=std::max(hi[k],mid);
            }
        }
        if (hi[1]-lo[1]>hi[0]-lo[0]+.5) return false;
    }
    return true;
}
}

Plan design(int first,const std::vector<Bin>& data,const Matrix& dry)
{
    if (first<1 || data.empty() || first>=taps/2 || data.size()>size_t(taps/2-first)
        || dry.empty() || dry.size()>32 || dry.front().empty() || dry.front().size()>32) return {};
    const size_t n=dry.size(),m=dry.front().size();
    if (n*m>128) return {};
    for (auto& r:dry)
        if (!valid(r,m) || !row(r).imag().isZero()) return {};
    Plan p;
    p.first=first;
    p.inputs=int(m);
    p.outputs=int(n);
    p.bins.resize(data.size());
    auto positive=[](double x){return x>0 && std::isfinite(x);};
    for (size_t k=0;k<data.size();++k)
    {
        auto& d=p.bins[k];
        const auto& b=data[k];
        const double hz=(first+k)*step;
        if (b.fit.empty() || !valid(b.common,m) || b.peaks.size()!=m || b.limits.size()!=n
            || !std::all_of(b.limits.begin(),b.limits.end(),positive)
            || !std::all_of(b.peaks.begin(),b.peaks.end(),positive)) return {};
        bool ok=!b.check.empty() && b.itdSeconds.size()==m;
        for (auto t:b.itdSeconds) if (!(std::abs(hz*t)<.5)) ok=false;
        for (const auto* seats:{&b.fit,&b.check})
            for (const auto& s:*seats)
            {
                if (!valid(s.left,n) || !valid(s.right,n) || !valid(s.late,n)
                    || (!s.lateRight.empty() && !valid(s.lateRight,n))) return {};
                ok=ok && reliable(s,b);
            }
        Mat base=solve(b,hz,0);
        if (!base.allFinite()) return {};
        const double drive=load(base,b);
        if (drive>1) base/=drive;
        d.weights=d.base=copy(base);
        if (!ok) continue;
        for (int q=4;q>0;--q)
        {
            const double scale=.25*q;
            auto w=solve(b,hz,scale,k?&p.bins[k-1]:nullptr,&base);
            if (passes(w,base,b,hz,scale))
            {
                d.scale=scale;
                d.weights=copy(w);
                break;
            }
        }
    }
    // Each failed realization permanently removes at least one D bin.
    // Recompute its neighbours and the FIR until all remaining bins pass.
    bool retry;
    do
    {
        retry=false;
        p.paths.clear();
        // Lower envelope only. Re-solve every reduced target, never interpolate
        // drive coefficients into a rejected bin. Include unmeasured edges.
        auto smooth=[&](size_t i,double neighbour)
        {p.bins[i].scale=std::min(p.bins[i].scale,neighbour+.25);};
        for (size_t i=0;i<data.size();++i) smooth(i,i?p.bins[i-1].scale:0);
        for (size_t i=data.size();i-->0;) smooth(i,i+1<data.size()?p.bins[i+1].scale:0);
        bool repeat;
        do
        {
            repeat=false;
            for (size_t i=0;i<data.size();++i)
            {
                auto& d=p.bins[i];
                const double before=d.scale;
                smooth(i,i?p.bins[i-1].scale:0);
                smooth(i,i+1<data.size()?p.bins[i+1].scale:0);
                Mat base(n,m);
                for (size_t j=0;j<n;++j) base.row(j)=row(d.base[j]);
                while (d.scale>0)
                {
                    auto w=solve(data[i],(first+i)*step,d.scale,i?&p.bins[i-1]:nullptr,&base);
                    if (passes(w,base,data[i],(first+i)*step,d.scale)) {d.weights=copy(w); break;}
                    d.scale-=.25;
                }
                if (d.scale==0) d.weights=d.base;
                repeat|=before!=d.scale;
            }
        } while (repeat);

        juce::dsp::FFT fft(16);
        std::vector<std::complex<float>> spectrum(taps),time(taps);
        for (int j=0;j<p.outputs;++j)
            for (int i=0;i<p.inputs;++i)
            {
                std::fill(spectrum.begin(),spectrum.end(),std::complex<float>{});
                for (int k=0;k<int(data.size());++k)
                {
                    spectrum[first+k]=std::complex<float>(p.bins[k].weights[j][i]-dry[j][i]);
                    spectrum[taps-first-k]=std::conj(spectrum[first+k]);
                }
                fft.perform(spectrum.data(),time.data(),true);
                std::vector<float> h(taps);
                for (int k=0;k<taps;++k) h[(k+taps/2)%taps]=time[k].real();
                h[taps/2]+=float(dry[j][i].real());
                p.paths.push_back({i,j,std::move(h)});
            }
        // Verify realized float taps, including the common delay. A frequency
        // solution is never published if rounding loses a validated constraint.
        std::vector<Mat> realized(data.size(),Mat(n,m));
        for (const auto& path:p.paths)
        {
            for (int k=0;k<taps;++k) time[k]=path.taps[(k+taps/2)%taps];
            fft.perform(time.data(),spectrum.data(),false);
            for (size_t i=0;i<data.size();++i)
                realized[i](path.output,path.input)=spectrum[first+i];
        }
        for (size_t i=0;i<data.size();++i)
        {
            const auto& w=realized[i];
            auto& d=p.bins[i];
            Mat baseline(n,m);
            for (size_t j=0;j<n;++j)
            {
                baseline.row(j)=row(d.base[j]);
                if ((w.row(j)-row(d.weights[j])).norm()>1.e-5) return {};
            }
            if (!(load(w,data[i])<=1.+1.e-6)) return {};
            if (d.scale>0 && !passes(w,baseline,data[i],(first+i)*step,d.scale))
            {
                d.scale=0;
                d.weights=d.base;
                retry=true;
            }
        }
    } while (retry);
    return p;
}

Plan measured(int first,std::vector<Bin> targets,const Matrix& dry,const std::vector<Capture>& captures)
{
    if (targets.empty() || first<1 || first>=taps/2 || targets.size()>size_t(taps/2-first)) return {};
    for (auto& b:targets) { b.fit.clear(); b.check.clear(); }
    juce::dsp::FFT fft(16);
    std::vector<std::complex<float>> time(taps),spectrum(taps);
    for (const auto& capture:captures)
    {
        if (capture.outputs.size()!=dry.size()) return {};
        std::vector<Seat> seats(targets.size());
        for (auto& s:seats) s.snrDb=180;
        for (const auto& path:capture.outputs)
        {
            if (path.arrival<0 || path.arrival>taps-19200 || path.left.size()>taps
                || path.left.size()<size_t(path.arrival+19200) || path.right.size()!=path.left.size()) return {};
            const auto transform=[&](const std::vector<float>& h,Row Seat::* field,bool late)
            {
                std::fill(time.begin(),time.end(),0.f);
                const int begin=late?path.arrival+3840:0,end=late?path.arrival+19200:int(h.size());
                std::copy(h.begin()+begin,h.begin()+end,time.begin()+begin);
                fft.perform(time.data(),spectrum.data(),false);
                for (size_t i=0;i<seats.size();++i) (seats[i].*field).emplace_back(spectrum[first+i]);
            };
            transform(path.left,&Seat::left,false);
            transform(path.right,&Seat::right,false);
            transform(path.left,&Seat::late,true);
            transform(path.right,&Seat::lateRight,true);
            if (path.repeatLeft.size()!=path.left.size() || path.repeatRight.size()!=path.right.size()) continue;
            transform(path.repeatLeft,&Seat::repeatLeft,false);
            transform(path.repeatRight,&Seat::repeatRight,false);
            for (auto& s:seats)
            {
                s.repeatLeft.back()-=s.left.back();
                s.repeatRight.back()-=s.right.back();
                // Conservative noise estimate includes repeat drift.
                s.snrDb=std::min({s.snrDb,db(std::abs(s.left.back()))-db(std::abs(s.repeatLeft.back())),
                    db(std::abs(s.right.back()))-db(std::abs(s.repeatRight.back()))});
            }
        }
        for (size_t i=0;i<seats.size();++i)
            (capture.validation?targets[i].check:targets[i].fit).push_back(std::move(seats[i]));
    }
    return design(first,targets,dry);
}

bool Stream::prepare(const Plan& p,int block,std::string& error)
{
    if (p.paths.empty() || !banks[0].prepare(p.inputs,p.outputs,block,p.paths,error,false,true)) return false;
    ins=p.inputs; outs=p.outputs; capacity=block;
    scratch.resize(size_t(block)*outs);
    for (int j=0;j<outs;++j) lanes[j]=scratch.data()+j*block;
    age=0;
    active.store(0);
    pending.store(-1);
    return true;
}
bool Stream::publish(const Plan& p,std::string& error)
{
    if (!capacity || pending.load()!=-1 || p.inputs!=ins || p.outputs!=outs || p.paths.empty()) return false;
    const int next=1-active.load();
    if (!banks[next].prepare(ins,outs,capacity,p.paths,error,false,true)) return false;
    pending.store(next);
    return true;
}
bool Stream::process(const float* const* in,float* const* out,int frames) noexcept
{
    if (!capacity || frames<0 || frames>capacity) return false;
    const int next=pending.load();
    if (next>=0 && !banks[next].process(in,ins,lanes,outs,frames)) return false;
    if (!banks[active.load()].process(in,ins,out,outs,frames)) return false;
    if (next>=0)
    {
        constexpr int warm=taps+Convolver::partitionSize,fade=2400;
        for (int k=0;k<frames;++k,++age)
        {
            const float a=std::clamp(float(age-warm)/fade,0.f,1.f);
            for (int j=0;j<outs;++j) out[j][k]+=a*(lanes[j][k]-out[j][k]);
        }
        if (age>=warm+fade)
        {
            age=0;
            active.store(next);
            pending.store(-1);
        }
    }
    return true;
}
}
