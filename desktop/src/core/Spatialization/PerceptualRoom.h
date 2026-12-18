#pragma once
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace xtc::spatial
{
// Offline perceptual design, not a measured material library or CAD simulator.
struct PerceptualRoomSettings
{
    int profile=1; // RFZ / treated occupied hall / intimate diffuse
    double size=1, scattering=1, audience=.7;
    // Authored energy absorption, not a measured material library. Rows are
    // walls / ceiling / floor; columns use the 350 / 3500 Hz model transitions.
    std::array<std::array<double,3>,3> absorption{{{.12,.2,.3},{.15,.25,.4},{.15,.3,.5}}};
    double earlyBuildMs=26, wallSplayDegrees=45;
    double horizontalBeamDegrees=120, verticalBeamDegrees=90;
    double earlyCeilingDb=-18; // continuous 1 ms coherent path-cluster budget
    int algorithm=3; // spectral surfaces, geometric RFZ and constant directivity
};
PerceptualRoomSettings perceptualRoomPreset(int profile);
bool validPerceptualRoom(const PerceptualRoomSettings&) noexcept;
using RoomVector=std::array<double,3>;
double perceptualSourceGain(const RoomVector& source,const RoomVector& target,
    const PerceptualRoomSettings&) noexcept;
struct RoomSurface
{
    RoomVector centre{},normal{},horizontal{};
    double halfWidth=1,halfHeight=1;
    std::array<double,3> absorption{}; // low / mid / high energy absorption
    double scattering=0; // reflected energy fraction, not extra gain
    int identity=0;
};
struct RoomPath
{
    RoomVector image{}; // world point: receiver translation changes arrival
    RoomVector surfacePoint{}; // actual finite-patch hit/scattering point
    double excessSeconds=0,distance=0;
    std::array<double,3> bands{}; // pressure gains including split, range, masks
    std::array<double,3> lateBands{}; // reserved branch before early-only masks
    int surface=0;
    bool diffuse=false;
    int diffusionMode=-1; // algorithm2: one of eight orthogonal finite FIR modes
};
struct PerceptualRoomPaths
{
    std::vector<RoomPath> paths;
    double directDistance=0;
    std::array<double,3> earlyEnergy{}; // incoherent path energy, before HRTF
    int algorithm=3;
    double peakClusterPressure=0,earlyAttenuationDb=0;
    std::string error;
    explicit operator bool()const noexcept{return error.empty()&&directDistance>0;}
};
// Offline continuous 1 ms pressure upper bound, including between-arrival peaks.
double perceptualEarlyClusterBound(const std::vector<RoomPath>&,const std::function<bool()>& cancel={});
std::vector<RoomSurface> perceptualRoomSurfaces(const PerceptualRoomSettings&);
PerceptualRoomPaths compilePerceptualRoom(const RoomVector& source,const RoomVector& receiver,
    const PerceptualRoomSettings&,int seed,const std::function<bool()>& cancel={});
// Remaining half of each scattered branch feeds a common late network. V1 uses
// mid-band power. V2 carrier power is the maximum band power, followed by the
// passive source colour, preserving all three reserved band budgets.
std::array<double,8> perceptualRoomLateSends(const PerceptualRoomPaths&,const RoomVector& receiver);
std::array<double,3> perceptualRoomLateColour(const PerceptualRoomPaths&);
// Unit-gain source colour; finite complementary lowpasses, exactly the same
// kernel as the bounded recurrence used by the factored runtime.
std::vector<float> perceptualRoomColourKernel(const std::array<double,3>& gains);
bool validPerceptualLateColour(const std::array<double,3>&) noexcept;
class PerceptualLateColour
{
public:
    bool prepare(const std::array<double,3>&) noexcept;
    void reset() noexcept;
    float process(float) noexcept;
private:
    std::array<double,3> gains{1,1,1};
    std::array<float,1024> history{};
    double low=0,high=0;int position=0;
};
std::vector<float> perceptualRoomColourResponse(const std::vector<float>&,const std::array<double,3>&);
double perceptualDiffusePower(const RoomSurface&,const RoomVector& source,const RoomVector& receiver,
    const RoomVector& point,double quadratureArea) noexcept;
// Default128 grid; near-surface geometry uses256. Explicit finer grids are
// offline numerical references, never extra scattering output paths.
double perceptualPanelPower(const RoomSurface&,const RoomVector& source,const RoomVector& receiver,int grid=0);
// Experimental offline transport v1. No existing room recipe calls this API.
// The cosine pressure pattern has unity on axis, .5 at each principal half
// beamwidth and zero at the rear. It is authored, not measured directivity.
double perceptualSourceGainV1(const RoomVector& source,const RoomVector& target,
    const PerceptualRoomSettings&);
enum class PerceptualBeamLawV1 { legacy, cosine };
struct PerceptualBeamPatchV1
{
    double power=0; // integral of geometry * pressure beam squared, before split
    RoomVector centroid{}; // positive power barycentre, not a phase/time match
};
struct PerceptualBeamTransportV1
{
    std::array<PerceptualBeamPatchV1,8> patches{}; // fixed 4 horizontal x 2 vertical
    double geometricPower=0,beamPower=0;
    int grid=0;
};
// Explicit grid must be a multiple of4 in4..512. Default256; bounded midpoint
// quadrature, no normalization or extra paths. Front-side clearance >= .25 m.
// Throws on invalid input/cancellation; caller cannot install a partial result.
PerceptualBeamTransportV1 perceptualBeamTransportV1(const RoomSurface&,
    const RoomVector& source,const RoomVector& receiver,const PerceptualRoomSettings&,
    PerceptualBeamLawV1 law=PerceptualBeamLawV1::cosine,int grid=256,
    const std::function<bool()>& cancel={});
// Causal complementary three-band FIR. No per-kernel energy normalization.
std::vector<float> perceptualRoomKernel(const std::array<double,3>& bands,double lowpassHz,double allpass);
std::vector<float> perceptualRoomPathKernel(const RoomPath&,double lowpassHz,double allpass);
struct PreparedRoomPath{int offset=0;std::vector<float> taps;};
// Offline only: bounded 2048-point FFT plan/scratch, reused across all paths.
// Returns the complete guarded129tap fractional-delay convolution, no crop.
class PerceptualEarlyCompiler
{
public:
    PerceptualEarlyCompiler();~PerceptualEarlyCompiler();
    PreparedRoomPath prepare(const RoomPath&,double lowpassHz,double allpass);
private:
    struct Impl;std::unique_ptr<Impl> impl;
};
struct PerceptualLatePolicy
{
    double startSeconds=0,riseSeconds=0,lowMultiplier=1,highMultiplier=1,energyMultiplier=1;
    double midMultiplier=1;
};
PerceptualLatePolicy perceptualLatePolicy(const PerceptualRoomSettings&);
double perceptualLateEnvelope(double seconds,const PerceptualLatePolicy&) noexcept;
std::string perceptualRoomDescription(const PerceptualRoomSettings&);
}
