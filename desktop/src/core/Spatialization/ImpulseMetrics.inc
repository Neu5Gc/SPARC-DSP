// Worker only. Fit the measured portion of a Schroeder curve, in seconds.
// Zero denotes insufficient support, never a fabricated decay time.
static double decayTime(const std::vector<double>& db,double top,double bottom)
{
    double x=0,y=0,xx=0,xy=0,count=0;
    if(db.empty()||db.back()>bottom)return 0;
    for(size_t i=0;i<db.size()&&db[i]>=bottom;++i)
    {
        if(db[i]>top)continue;
        const double t=double(i)/48000.;
        ++count;x+=t;y+=db[i];xx+=t*t;xy+=t*db[i];
    }
    const double slope=count*xy-x*y;
    return count>=16&&slope<0?-60*(count*xx-x*x)/slope:0;
}

ImpulseMetrics analyseImpulse(const std::vector<float>& ir,const std::vector<float>* second,
                               const std::function<bool()>& cancelled)
{
    ImpulseMetrics m;
    if(ir.empty()||ir.size()>1048576||(second&&ir.size()!=second->size()))return m;
    const size_t length=ir.size();
    int order=12;
    while((size_t(1)<<order)<2*length)++order;
    const size_t n=size_t(1)<<order;
    const double bin=48000./n;
    constexpr double pi=3.141592653589793;
    juce::dsp::FFT fft(order);
    std::vector<std::complex<float>> time(n),spectrum(n);
    std::vector<double> power(length),energy(length);
    for(const auto* channel:{&ir,second})
    {
        if(!channel)break;
        checkpoint(cancelled);
        std::fill(time.begin(),time.end(),0.f);
        for(size_t i=0;i<length;++i)
        {
            const double v=(*channel)[i];
            if(!std::isfinite(v))return {};
            time[i]=float(v);energy[i]+=v*v;
        }
        fft.perform(time.data(),spectrum.data(),false);
        if(!second)
        {
            // Unwrap at native FFT resolution, before display decimation.
            std::vector<double> phase(n/2+1),integral(n/2+2);
            double previous=0;
            for(size_t k=0;k<=n/2;++k)
            {
                const double angle=std::arg(spectrum[k]);
                phase[k]=k?phase[k-1]+std::remainder(angle-previous,2*pi):angle;
                previous=angle;integral[k+1]=integral[k]+std::norm(spectrum[k]);
            }
            for(int j=0;j<=1024;++j)
            {
                const double f=20*std::pow(1000.,j/1024.);
                const size_t k=std::max<size_t>(1,size_t(std::round(f/bin)));
                m.hz.push_back(float(f));
                const double floorPower=integral.back()/(n/2+1)*1e-10;
                const bool valid=std::min({std::norm(spectrum[k-1]),std::norm(spectrum[k]),std::norm(spectrum[k+1])})>floorPower;
                m.delay.push_back(valid?float(-1000*(phase[k+1]-phase[k-1])/(4*pi*bin)):NAN);
                for(int band=0;band<5;++band)
                {
                    const double ratio=std::exp2((band==1?1.:band==2?2.:4.)/24);
                    const double halfErb=12.35*(1+.00437*f);
                    size_t lo=k,hi=k;
                    if(band)
                    {
                        lo=std::min(k,size_t(std::ceil(std::max(0.,band==4?f-halfErb:f/ratio)/bin)));
                        hi=std::max(k,std::min(n/2,size_t((band==4?f+halfErb:f*ratio)/bin)));
                    }
                    const double p=lo==hi?std::norm(spectrum[k]):(integral[hi+1]-integral[lo])/(hi-lo+1);
                    m.magnitude[band].push_back(float(10*std::log10(std::max(1.e-16,p))));
                }
            }
        }
        // DC and Nyquist retain unit gain. Suppress negative frequencies.
        for(size_t k=1;k<n/2;++k)spectrum[k]*=2.f;
        std::fill(spectrum.begin()+n/2+1,spectrum.end(),0.f);
        fft.perform(spectrum.data(),time.data(),true);
        for(size_t i=0;i<length;++i)power[i]+=std::norm(time[i]);
    }
    const auto peak=std::max_element(power.begin(),power.end());
    const double ref=*peak;
    if(!(ref>0))return {};
    const size_t origin=size_t(peak-power.begin());
    m.arrivalMs=origin/48.;m.windowMs=length/48.;
    double sum=0;
    for(size_t i=length;i-->0;)energy[i]=sum+=energy[i];
    auto db=[](double p){return 10*std::log10(std::max(1.e-16,p));};
    for(auto& e:energy)e=db(e/sum);
    m.edt=decayTime(energy,0,-10);m.t20=decayTime(energy,-5,-25);m.t30=decayTime(energy,-5,-35);
    // Count separate local maxima above the guide in [1,20] ms,
    // merging Hilbert sidelobes within 0.5 ms of a stronger peak.
    for(size_t i=origin+48;i<length&&i<=origin+size_t(m.guideMs*48);++i)
    {
        const double level=db(power[i]/ref);
        if(level<std::min(m.guideDb-1.e-4,m.strongestDb))continue;
        if(std::max_element(power.begin()+i-24,power.begin()+std::min(length,i+25))!=power.begin()+i)continue;
        if(level>=m.guideDb-1.e-4)++m.reflections;
        if(level>m.strongestDb){m.strongestDb=level;m.strongestMs=(i-origin)/48.;}
    }
    m.stride=(length+16383)/16384;
    for(size_t i=0;i<length;i+=m.stride)
    {
        m.edc.push_back(float(energy[i]));
        const auto p=std::max_element(power.begin()+i,power.begin()+std::min(length,i+m.stride));
        m.etc.push_back(float(db(*p/ref)));
    }
    return m;
}
