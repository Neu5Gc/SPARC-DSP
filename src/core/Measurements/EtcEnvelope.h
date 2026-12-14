#pragma once
#include <vector>
#include <string>
#include <functional>
namespace acoustic {
struct EtcKnot { double frequencyHz=1000,timeMs=0,levelDb=0; };
struct EtcSettings { bool enabled=false; double strength=.5,protectMs=8,transitionMs=12,maximumCutDb=24; bool limitAttenuation=true;
 // Optional band limits for either envelope. Zero leaves that side unbounded.
 double targetMinimumHz=0,targetMaximumHz=0;
 // Empty selects the analytic model. Otherwise supply at most 4096 points,
 // starting at 0 ms per frequency. Specify the reference band above.
 std::vector<EtcKnot> target;
};
struct EtcTrace { double frequencyHz=0; std::vector<double> timeMs,beforeDb,afterDb,targetDb; };
struct EtcResult { std::vector<std::vector<float>> channels; std::vector<EtcTrace> traces; double energyChangeDb=0,lateEnergyChangeDb=0,maximumAppliedCutDb=0; int protectedSamples=0; bool applied=false,cancelled=false; std::string error,report; explicit operator bool()const{return error.empty()&&!cancelled&&!channels.empty();} };
// Offline only. directSample is latest selected ear direct peak; preserve prefix
// exactly through directSample + protectMs. Same STFT mask for every linked ear.
EtcResult matchEtcEnvelope(const std::vector<std::vector<float>>&,double sampleRate,int directSample,const EtcSettings&,const std::function<bool()>& cancel={});
struct MeasuredEtcTarget {
 std::vector<EtcKnot> target;
 std::string report,error;
 bool cancelled=false;
 explicit operator bool()const{return error.empty()&&!cancelled&&!target.empty();}
};
// Same Hann4096/hop256, linked energy, direct reference and frequency/three-frame
// smoothing as the matcher. No IR phase change; no backward-integrated EDC.
// Processing band is explicit; floor limits the target, not the mask strength.
MeasuredEtcTarget measureEtcTarget(const std::vector<std::vector<float>>&,double sampleRate,
 int directSample,double protectMs=8,double minimumHz=125,double maximumHz=20000,
 double floorDb=-70,const std::function<bool()>& cancel={});
}
