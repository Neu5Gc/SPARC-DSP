#pragma once

#include <array>
#include "HybridRoom.h"
#include "AdaptiveBass.h"
#include <vector>

namespace xtc::room
{
// 48 kHz, mains in measurement order, subwoofer LAST (remap the LFE slot
// before and after processing). No LFE boost, headroom management or limiter.
class AutoRoomCalibrator final
{
public:
    static constexpr int sampleRate = 48000;
    static constexpr int maxChannels = 12;
    static constexpr int sections = 7;

    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    };
    struct Channel
    {
        double delay = 0, gain = 1; // samples, signed linear trim
        std::array<Biquad, sections> filter{}; // LR4 x 2 sections, AP, four peaks
    };
    struct Profile
    {
        int channels = 0;
        std::array<Channel, maxChannels> channel{};
    };
    struct Arrival
    {
        double samples = 0;
        int polarity = 0;
    };
    struct Result
    {
        Profile profile;
        std::array<Arrival, maxChannels> reference{};
        int crossoverHz = 0;
        double allPassMs = 0, worstCancellationDb = 0;
    };
    struct Measurement
    {
        // Contiguous [repeat][seat][channel][tap], then a separate array of
        // [channel][probeTap] launch-aligned templates of known polarity.
        // Remove common interface latency first. Seat 0 is the timing reference.
        const double* impulses;
        const double* probes;
        int rate, repeats, seats, channels, taps, probeTaps;
    };
    enum class Status { ok, invalidInput, ambiguousArrival, polarityMismatch,
                        invalidLevel, excessCancellation };

    // First significant correlation peak in [115,680) samples. For standalone
    // detection pass a synchronously averaged IR (four repeats recommended).
    static bool estimateArrival (const double* ir, int taps, const double* probe,
                                 int probeTaps, Arrival&) noexcept;

    // Common-clock 48 kHz, 1 second per path, 3 ear pairs then Omni.
    // Each site has FL, FR, SUB1, SUB2 in that order.
    struct HybridResult {
        hybrid::Plan plan;
        double preDb=-300, omniBefore=0, omniAfter=0, modeHz=0;
        static constexpr int taps=4096;
        std::vector<float> fir; // output x input x taps
    };
    static Status solveHybrid(const float* const* paths,int count,int samples,bool active,HybridResult&);

    // Offline only. Averages repeats, fits EQ and searches all 273 LR4/AP pairs.
    // Requires >=3 seats, 3/6/12 channels and 2048..48000 taps. On failure the
    // result is cleared. Do not publish until the measurement succeeds.
    static Status solve (const Measurement&, Result&);
};

// Single owner. Change profiles only while stopped. A successful prepare()
// invalidates the previous profile. Invalid requests leave state unchanged.
class AutoCalibrationProcessor final
{
public:
    using Profile = AutoRoomCalibrator::Profile;
    bool prepare (double sampleRate, int channels, bool redirectBass = true) noexcept;
    bool setConfig (const Profile&) noexcept;
    // Independent stereo -> FL/FR/SUB1/SUB2 bank. No implicit mode switch.
    bool setHybridConfig (const hybrid::Plan& plan) noexcept
    {
        if (!hybridBank.setConfig (plan)) return false;
        hybridReady = true;
        return true;
    }
    void resetHybrid() noexcept { hybridBank.reset(); }
    bool processHybrid(const float* in,float* out,int frames) noexcept {
        if(!hybridReady||!in||!out||in==out||frames<0)return false;
        hybridBank.process(in,out,frames);return true;
    }
    // Separate high-resolution path for synchronized, repeated measurements.
    // Does not silently change latency of the short hybrid / legacy paths.
    bool prepareDirectional(const bass::Plan& plan,int block,std::string& error)
    {return directional.prepare(plan,block,error);}
    bool publishDirectional(const bass::Plan& plan,std::string& error)
    {return directional.publish(plan,error);}
    int directionalLatency() const noexcept {return directional.latency();}
    bool processDirectional(const float* const* in,float* const* out,int frames) noexcept
    {return directional.process(in,out,frames);}
    void reset () noexcept;
    // Interleaved floats, in-place supported. Redirection sums all inputs
    // (including LFE) before the sub filter. False leaves output untouched.
    bool process (const float* input, float* output, int frames) noexcept;

private:
    hybrid::Engine hybridBank{};
    bool hybridReady=false;
    static constexpr int ringSize = 1024;
    static constexpr int capacity = AutoRoomCalibrator::maxChannels;
    struct alignas (16) Stage
    {
        double b0[capacity], b1[capacity], b2[capacity], a1[capacity], a2[capacity];
        double z1[capacity], z2[capacity];
    };
    Stage stages[AutoRoomCalibrator::sections]{};
    int delay[capacity]{};
    double fraction[capacity]{}, gain[capacity]{};
    double history[capacity][ringSize]{};
    int count = 0, head = 0;
    bool redirect = true, configured = false;
    bass::Stream directional;
};
} // namespace xtc::room
