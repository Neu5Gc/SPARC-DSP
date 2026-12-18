#pragma once
#include "ContinuousHrtfField.h"
#include "LearnedHrtfModel.h"
#include <span>

namespace xtc::spatial
{
// Right-handed renderer frame: +X front, +Y left, +Z up. Unit quaternion
// transforms head coordinates into world coordinates. Only rotation is modelled.
struct ListenerRotation
{
    double w=1,x=0,y=0,z=0;
    static ListenerRotation fromDegrees(double yawLeft,double pitchUp,double rollRight) noexcept;
    ListenerRotation inverse() const noexcept {return {w,-x,-y,-z};}
    ListenerRotation operator*(const ListenerRotation&) const noexcept;
    std::array<double,3> apply(std::array<double,3>) const noexcept;
    bool valid() const noexcept;
};
// Metres in the reference listener/world frame (+X front,+Y left,+Z up).
// Position is an estimate when supplied by a monocular camera, never anatomy.
struct ListenerPose
{
    ListenerRotation rotation;
    std::array<double,3> position{};
    bool positionEstimated=false;
    bool valid() const noexcept
    {
        if(!rotation.valid())return false;
        for(double x:position)if(!std::isfinite(x)||std::abs(x)>.15)return false;
        return true;
    }
};
class CausalTrackingHrtf;
class SphericalHrtfBank final
{
public:
    enum class Interpolation { legacyLinear=0, phaseAligned=1, learnedNative=2, calibratedMinimumPhase=3 };
    struct Build {std::shared_ptr<const SphericalHrtfBank> bank;juce::String error;explicit operator bool()const noexcept{return bank!=nullptr;}};
    static Build create(const ContinuousHrtfField&,const std::function<bool()>& cancel={});
    static Build create(std::shared_ptr<const LearnedHrtfModel>,const std::function<bool()>& cancel={});
    // Explicit modelled phase policy. Existing create(model,cancel) remains policy2.
    static Build createForInterpolation(std::shared_ptr<const LearnedHrtfModel>,Interpolation,const std::function<bool()>& cancel={});
    // Offline/control worker only. 5 degree grid, aligned 4-neighbour HRIR
    // interpolation with separate ITD. Pole/seam topology is explicit.
    ContinuousHrtfField::Query query(double azimuth,double elevation) const;
    ContinuousHrtfField::Query queryWorld(double azimuth,double elevation,const ListenerRotation&) const;
    // Policy3 is worker-only and requires an independent prepared context per worker.
    // Returned response vectors allocate on the control worker, never a callback.
    ContinuousHrtfField::Query query(double azimuth,double elevation,CausalTrackingHrtf&) const;
    ContinuousHrtfField::Query queryWorld(double azimuth,double elevation,const ListenerRotation&,CausalTrackingHrtf&) const;
    size_t directions()const noexcept{return nodes.size();}
    size_t measuredAnchors()const noexcept{return anchors.size();}
    int gridDegrees()const noexcept{return gridStep;}
    bool isLearned()const noexcept{return policy==Interpolation::learnedNative||policy==Interpolation::calibratedMinimumPhase;}
    const juce::String& learnedFingerprint()const noexcept{return learnedHash;}
    int support()const noexcept{return fftCount;}
    juce::int64 serializedSize()const noexcept{return isLearned()?84+(juce::int64)nodes.size()*(8+2ll*fftCount*4)+(juce::int64)anchors.size()*(24+2ll*fftCount*4):serializedBytes;}
    juce::String description()const;
    Interpolation interpolation()const noexcept{return policy;}
    // Retained bank storage only. Caller helper/workspace/output storage is additional.
    size_t bytes()const noexcept;
    static constexpr juce::int64 serializedBytes=4+2522ll*(8+2*ContinuousHrtfField::fftSize*4);
    bool write(juce::OutputStream&)const;
    // Missing v5 archive metadata means the original linear-delay behaviour.
    static Build read(juce::InputStream&,Interpolation=Interpolation::legacyLinear);
private:
    friend class AuditoryHrtfRefiner;
    Interpolation policy=Interpolation::phaseAligned;
    // Immutable, positive-frequency bodies with each node's ear delay removed.
    // Built off-thread and included in the existing runtime memory budget.
    using AlignedPair=std::array<std::vector<std::complex<float>>,2>;
    std::vector<AlignedPair> aligned;
    std::vector<AlignedPair> anchorDelta;
    std::vector<double> anchorItdDelta;
    ContinuousHrtfField::Query queryImpl(double,double,bool correctAnchors)const;
    bool prepareAligned(const std::function<bool()>& cancel={});
    using MagnitudePair=std::array<std::vector<double>,2>;
    std::vector<MagnitudePair> logMagnitude,anchorMagnitudeDelta;
    std::vector<std::array<double,3>> minimumNodeUnits,minimumAnchorUnits;
    bool minimumPhaseControls(double,double,std::span<double>,std::span<double>,double&,bool corrected=true)const;
    bool prepareMinimumPhase(const std::function<bool()>&,juce::String& error);
    // Immutable lossless time-domain backing. Only worker queries/serialization
    // decode it; audio callbacks consume already-prepared convolution spectra.
    using Ears=std::array<std::vector<float>,2>;
    std::vector<juce::MemoryBlock> packedNodes;
    Ears nodeEars(size_t)const;
    bool packNodes(const std::function<bool()>&);
    std::vector<ContinuousHrtfField::Query> nodes;
    std::vector<ContinuousHrtfField::Query> anchors;
    int fftCount=ContinuousHrtfField::fftSize;
    int gridStep=5;
    juce::String learnedHash;
    std::array<int,37> row{};
};
}
