#include "MultiHeadphoneIemBridgeEq.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>

namespace xtc::iem
{
namespace
{
constexpr double radians = 6.283185307179586 / 48000;
constexpr int resolution = 48;

bool valid(const Curve& curve)
{
    double previous = 0;
    for (auto p : curve)
    {
        if (!(p.hz >= 1 && p.hz <= 24000 && p.hz > previous && std::abs(p.db) <= 240))
            return false;
        previous = p.hz;
    }
    return curve.size() >= 2 && curve.size() <= 65536;
}

double interpolate(const Curve& c, double hz)
{
    auto b = std::lower_bound(c.begin(), c.end(), hz, [](Point p, double f){ return p.hz < f; });
    if (b == c.begin()) return b->db;
    if (b == c.end()) return c.back().db;
    auto a = b - 1;
    return a->db + (b->db - a->db) * std::log(hz/a->hz) / std::log(b->hz/a->hz);
}

double anchor(const Curve& c)
{
    double sum = 0;
    for (int i = 0; i <= resolution; ++i)
        sum += interpolate(c, 500 * std::exp2(double(i)/resolution));
    return sum / (resolution+1);
}

double smooth(const Curve& c, int i, double sigma)
{
    double sum = 0, weight = 0;
    const int radius = int(std::ceil(4*sigma*resolution));
    for (int j = std::max(0,i-radius); j <= std::min(int(c.size())-1,i+radius); ++j)
    {
        const double x = (j-i)/(sigma*resolution), w = std::exp(-0.5*x*x);
        sum += w*c[j].db;
        weight += w;
    }
    return sum/weight;
}

double blend(double f, double low, double high)
{
    double x = std::clamp(std::log(f/low)/std::log(high/low),0.,1.);
    return x*x*(3-2*x);
}

// Magnitude of the same 48 kHz RBJ peak used by the manual JUCE bank.
double response(Bell b, double hz)
{
    double w = radians*hz, centre = radians*b.hz;
    double x = std::cos(w)-std::cos(centre), y = std::sin(w)*std::sin(centre)/(2*b.q);
    double g = std::pow(10., b.gainDb/20);
    return 10*std::log10((x*x+y*y*g)/(x*x+y*y/g));
}

void fit(Design& d)
{
    // Greedy residual fitting with a search over broad and narrow bells.
    Curve residual = d.target;
    for (auto& band : d.bands)
    {
        double best = 0;
        band = {1000, 0, 1};
        for (size_t k = 0; k < residual.size(); k += 6)
        {
            for (double q : {0.55, 1.25, 2.5})
            {
                Bell candidate {residual[k].hz, std::clamp(residual[k].db,-12.,3.), q};
                double improvement = 0;
                for (auto p : residual)
                {
                    double r = response(candidate,p.hz);
                    improvement += r*(2*p.db-r);
                }
                if (improvement > best) { best = improvement; band = candidate; }
            }
        }
        for (auto& p : residual) p.db -= response(band,p.hz);
    }
    // Each bell is monotone on either side of its centre. Sum interval
    // maxima to bound the cascade even between sampled frequencies.
    for (int i = 0; i < 24000; ++i)
    {
        double upper = 0;
        for (auto b : d.bands)
            upper += std::max({response(b,i),response(b,i+1),response(b,std::clamp(b.hz,double(i),i+1.))});
        d.gainDb = std::min(d.gainDb,2.995-upper);
    }
    for (int ch : {0,1})
    {
        d.profile.taps[0][ch] = std::pow(10.,d.gainDb/20);
        for (size_t i = 0; i < d.bands.size(); ++i)
        {
            auto b = d.bands[i];
            double a = std::pow(10.,b.gainDb/40), w = radians*b.hz;
            double alpha = std::sin(w)/(2*b.q), norm = 1/(1+alpha/a);
            auto& s = d.profile.sos[i];
            s[0][ch] = (1+alpha*a)*norm;
            s[1][ch] = s[3][ch] = -2*std::cos(w)*norm;
            s[2][ch] = (1-alpha*a)*norm;
            s[4][ch] = (1-alpha/a)*norm;
        }
    }
}
}

bool parse(std::string_view text, Curve& output)
{
    if (text.size() > 4194304 || text.find('\0') != text.npos) return false;
    if (text.substr(0,3) == "\xef\xbb\xbf") text.remove_prefix(3);
    Curve c;
    bool header = false;
    while (!text.empty())
    {
        auto line = text.substr(0,text.find('\n'));
        text.remove_prefix(std::min(text.size(),line.size()+1));
        auto trim = [&] { line.remove_prefix(std::min(line.size(),line.find_first_not_of(" \t\r"))); };
        trim();
        if (line.empty() || line.front() == '#' || line.front() == '*') continue;
        if (!header && c.empty() && (line.front() == 'f' || line.front() == 'F'))
        {
            std::string key;
            for (char x : line)
                if (x != ' ' && x != '\t' && x != '\r') key += char(x >= 'A' && x <= 'Z' ? x+32 : x);
            if (key != "frequency,raw" && key != "frequency,db" && key != "freq,db"
                && key != "frequencyhz,db" && key != "freqdb") return false;
            header = true;
            continue;
        }
        auto number = [&](double& value)
        {
            if (!line.empty() && line.front() == '+')
            {
                line.remove_prefix(1);
                if (line.empty() || line.front() == '-') return false;
            }
            auto r = std::from_chars(line.data(),line.data()+line.size(),value);
            if (r.ec != std::errc{} || !std::isfinite(value)) return false;
            line.remove_prefix(size_t(r.ptr-line.data()));
            return true;
        };
        Point p {};
        if (!number(p.hz) || line.empty() || line.find_first_of(" \t,") != 0) return false;
        trim();
        if (!line.empty() && line.front() == ',') { line.remove_prefix(1); trim(); }
        if (!number(p.db)) return false;
        trim();
        if (!line.empty() || c.size() == 65536) return false;
        c.push_back(p);
    }
    if (!valid(c)) return false;
    output = std::move(c);
    return true;
}

bool design(const std::vector<Reference>& refs, const Curve& iem, Design& output)
{
    if (refs.empty() || !valid(iem)) return false;
    double low = std::max(20.,iem.front().hz), high = std::min(20000.,iem.back().hz);
    for (auto& r : refs)
    {
        if (!valid(r.personal) || !valid(r.published) || !(r.prior > 0 && r.prior <= 100
            && r.variance >= 0 && r.variance <= 10000 && r.prior >= 0.001)) return false;
        low = std::max({low,r.personal.front().hz,r.published.front().hz});
        high = std::min({high,r.personal.back().hz,r.published.back().hz});
    }
    if (low > 500 || high < 12000) return false;
    Design d;
    for (double f = low; f <= high; f *= std::exp2(1./resolution)) d.common.push_back({f,0});
    const int n = int(d.common.size());
    std::vector<double> weights(n);
    for (auto& r : refs)
    {
        Curve delta = d.common;
        double offset = anchor(r.personal)-anchor(r.published);
        for (auto& p : delta)
            p.db = interpolate(r.personal,p.hz)-interpolate(r.published,p.hz)-offset;
        // With a single capture use local roughness as an uncertainty proxy.
        Curve noise = delta;
        for (int i = 0; i < n; ++i)
        {
            double e = delta[i].db-smooth(delta,i,0.12);
            noise[i].db = e*e;
        }
        for (int i = 0; i < n; ++i)
        {
            double w = r.prior/(0.35+r.variance+smooth(noise,i,0.12));
            d.common[i].db += w*delta[i].db;
            weights[i] += w;
        }
    }
    Curve measured = d.common;
    const double level = anchor(iem);
    for (int i = 0; i < n; ++i)
        measured[i].db = (d.common[i].db /= weights[i]) + interpolate(iem,measured[i].hz)-level;
    for (int i = 0; i < n; ++i)
    {
        double f = measured[i].hz, t = blend(f,3000,6000);
        double db = (1-t)*smooth(measured,i,0.085)+t*smooth(measured,i,0.205);
        d.target.push_back({f,std::clamp(-db*(1-0.16*blend(f,4000,12000)),-18.,3.)});
    }
    fit(d);
    output = std::move(d);
    return true;
}
}
