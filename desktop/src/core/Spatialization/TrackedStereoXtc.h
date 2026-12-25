#pragma once
#include "SphericalHrtfBank.h"
#include "HeadphoneRoomSimulation.h"
#include "PerceptualField.h"
#include "RetargetableBrirConvolver.h"
#include "ItdGeometryEstimate.h"
#include <atomic>
#include <functional>
#include <thread>
#include <mutex>

namespace xtc::spatial
{
// Offline immutable model. Both playback H and C's design input originate in
// the SAME pose plant. No measurement I/O or source conditioning during tracking.
struct TrackedStereoXtcDesign
{
    static constexpr int commonDelay=4096, propagationGuard=256;
    std::shared_ptr<const SphericalHrtfBank> hrtf;
    std::array<SpatialDirection,2> speakers;
    HeadphoneRoomSettings xtcSettings;
    acoustic::EtcSettings envelope;
    PerceptualFieldSettings field;
    double distanceMetres=2;
    double effectiveEarSpacingCm=17.5;
    ItdGeometryEstimate geometryEstimate;
    std::vector<RetargetableBrirConvolver::Response> neutralTransfer; // Exact archived initial state.
    std::array<std::vector<std::vector<float>>,2> late; // speaker -> eight world arrival responses
    juce::String report;
    struct Snapshot
    {
        std::vector<StereoBrir> plant;
        std::vector<MimoConvolver::Path> xtc;
        std::vector<RetargetableBrirConvolver::Response> transfer;
        ListenerPose pose;
        int modellingDelay=0;
        double synthesisMs=0,solverMs=0;
        double hrtfMs=0,propagationMs=0,lateMs=0,roomMs=0;
        int hrtfQueries=0;
        juce::String error;
        explicit operator bool()const noexcept{return error.isEmpty()&&transfer.size()==2;}
    };
    static std::shared_ptr<const TrackedStereoXtcDesign> create(const std::vector<StereoBrir>&,
        ContinuousHrtfField::Settings,const PerceptualFieldSettings&,const HeadphoneRoomSettings&,
        const acoustic::EtcSettings&,double,juce::String&,const std::function<bool()>& cancel={},std::shared_ptr<const LearnedHrtfModel> model={});
    Snapshot design(const ListenerPose&,const std::function<bool()>& cancel={})const;
    void prepareLateCache()const; // immutable derived spectra, control/worker only
    size_t lateCacheBytes()const noexcept;
    int maximumSupport()const noexcept{return field.taps+(hrtf?hrtf->support():ContinuousHrtfField::fftSize)+commonDelay+8192;}
private:
    struct LateCache;
    mutable std::once_flag lateCacheOnce;
    mutable std::shared_ptr<const LateCache> lateCache;
};

class TrackedStereoXtc final
{
public:
    using PoseWork = std::function<TrackedStereoXtcDesign::Snapshot(const ListenerPose&,const std::function<bool()>&)>;
    ~TrackedStereoXtc();
    bool prepareWithWorker(std::shared_ptr<const TrackedStereoXtcDesign>,int,juce::String&,PoseWork);
    bool prepare(std::shared_ptr<const TrackedStereoXtcDesign>,int,juce::String&);
    bool enqueue(const ListenerPose&)noexcept; // one control producer, latest pose only
    bool process(const float*const*,float*const*,int)noexcept;
    void reset()noexcept{convolver.reset();}
    int latencySamples()const noexcept{return convolver.latencySamples();} // Reference delay belongs to the graph.
    int warmupSamples()const noexcept{return convolver.latencySamples()+(design?design->maximumSupport():0);}
    size_t memoryBytes()const noexcept;
    struct Stats{std::uint64_t requested=0,prepared=0,applied=0,rejected=0,failures=0;double workerMs=0;};
    Stats stats()const noexcept;
    juce::String detail()const; // UI/control only, never called by process().
private:
    std::shared_ptr<const TrackedStereoXtcDesign> design;
    RetargetableBrirConvolver convolver;
    struct Request { ListenerPose pose; std::uint64_t generation=0; };
    // Producer and worker each own a slot. Only the middle slot is exchanged.
    static constexpr unsigned pendingBit=4;
    std::array<Request,3> poses{};
    std::atomic<unsigned> middle{1};
    unsigned producer=0;
    ListenerPose lastRequested{};
    std::atomic<std::uint64_t> failedGeneration{0},appliedGeneration{0};
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> requested{0},prepared{0},applied{0},rejected{0},failures{0};
    std::atomic<double> workerMs{0};
    std::thread worker;
    mutable std::mutex detailMutex;
    juce::String lastError;
};
}
