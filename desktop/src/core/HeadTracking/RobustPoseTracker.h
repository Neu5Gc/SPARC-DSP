#pragma once

#include "HeadTrackingTypes.h"
#include <array>
#include <atomic>

namespace xtc::head_tracking
{
using PoseAxes = std::array<double, 3>;

struct RobustPoseTrackerConfig
{
    // Row-major sensor to host rotation and biases in sensor coordinates.
    std::array<double, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1};
    PoseAxes gyroBias{}, accelerationBias{};
    double cameraOffsetSeconds = 0;
    double cameraNoiseDegrees = .4, cameraNoiseMillimetres = 5;
};

struct RobustPoseInput
{
    // Repeat the last capture during loss. Use unwrapped angles and calibrated
    // left/front/up coordinates. Subtract cameraOffsetSeconds to get host time.
    double cameraSeconds = 0;
    Pose6D camera;
    double imuSeconds = 0;
    PoseAxes degreesPerSecond{}, millimetresPerSecondSquared{};
    bool saturated = false, imuEnabled = false;
};

struct PoseUncertaintySnapshot
{
    enum Flag : unsigned
    {
        warmup = 1,
        blind = 2,
        clipped = 4,
        stale = 8,
        returning = 16,
        invalid = 32,
        cameraOnly = 64,
        dynamicMotion = 128
    };
    double timeSeconds = 0;
    std::uint64_t sequence = 0;
    Pose6D pose;
    double leadYawDegrees = 0; // 14 ms ahead, excluded from covariance.
    unsigned flags = 0;
    // RMS lengths at timeSeconds. Sigma_pos and Sigma_rot are each
    // (sigma^2 / 3) I_3. Position variance is mm^2 even though Pose6D uses cm.
    double sigmaPositionMillimetres = 0, sigmaRotationDegrees = 0;
    [[nodiscard]] double positionVarianceMm2() const noexcept
    {
        return sigmaPositionMillimetres * sigmaPositionMillimetres / 3;
    }
    [[nodiscard]] double rotationVarianceDegrees2() const noexcept
    {
        return sigmaRotationDegrees * sigmaRotationDegrees / 3;
    }
};

// One producer per cadence (375 Hz or 1 kHz), calibrated 250 Hz IMU.
// All methods except poll() belong to the producer. Use monotonic host time.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // Deliberate cache-line separation of mailbox owners.
#endif
class RobustPoseTracker
{
public:
    void prepare (RobustPoseTrackerConfig config = {}) noexcept;
    void setConfig (RobustPoseTrackerConfig config) noexcept;
    // Restart the estimator and sequence. A previously published snapshot
    // remains readable until the next process(), even during reset.
    void reset() noexcept;
    [[nodiscard]] PoseUncertaintySnapshot process (const RobustPoseInput& input, double endSeconds) noexcept;
    // Single consumer. Intermediate snapshots can be skipped.
    [[nodiscard]] bool poll (PoseUncertaintySnapshot& snapshot) noexcept;

private:
    RobustPoseTrackerConfig config;
    static_assert (std::atomic<unsigned>::is_always_lock_free);
    static constexpr unsigned ready = 4u, indexMask = 3u;
    alignas (64) PoseUncertaintySnapshot slots[3]{};
    alignas (64) std::atomic<unsigned> pending{1};
    alignas (64) unsigned writeIndex = 0;
    alignas (64) unsigned readIndex = 2;
    void publish (const PoseUncertaintySnapshot& snapshot) noexcept;
    struct Prediction
    {
        double pose[6]{}, leadYaw = 0, age = 0;
        bool recovered = false, fading = false;
    };
    // MotionMixture with two interacting fixed-gain observers. Minimum jerk tail after speed peak.
    struct State
    {
        double x = 0, v = 0;
    };
    struct MotionMixture
    {
        State cv, mj;
        double prob = .2, peak = 0, age = 0;
        static double F (double u) noexcept;
        State tail (State s, double dt) const noexcept;
        void observe (double z, double dt, double sigma) noexcept;
        double at (double h) const noexcept;
    };
    struct DampedPredictor
    {
        double x = 0, v = 0, var = 0, acc = 0, j = 0;
        void observe (double z, double d) noexcept;
        double risk (double h, double s) const noexcept;
        double at (double h, double s) const noexcept;
    };
    // Camera measures the slowly varying error of an inertial integral.
    // Fixed lag ring allows correction at capture time, not delivery time.
    struct InertialAxis
    {
        double hist[64]{}, x = 0, v = 0, b = 0, drift = 0, P = 10000, Q = 0, R = 10000;
        unsigned k = 0;
        void imu (double u, bool angle) noexcept;
        void camera (double z, double lag, double dt, double s, bool angle) noexcept;
        double at (double sinceIMU, double sinceCamera) const noexcept;
    };
    struct PositionAxis
    {
        InertialAxis f;
        double event = -100, extra = 0;
        double bias = 0, S = 0, T = 0, U = 144;
        double at (double a, double h) const noexcept;
        void impulse (double t, double uncertainty) noexcept;
        void camera (double z, double t, double imu, double d, double s) noexcept;
    };
    struct Bridge
    {
        InertialAxis rot[3];
        PositionAxis pos[3];
        MotionMixture motion[6];
        DampedPredictor damped[6];
        double cam = -100, imu = -100, last[6]{}, carry[6]{}, smooth[6]{};
        double previousLead = 0, leadOffset = 0;
        double lastClip = -100, energy = 0, brakeStamp = -100, brakeAxis[3]{};
        double prevPower = 0;
        bool sustained = false;
        unsigned duration = 0, fade = 0, settle = 0;
        bool initialized = false, active = false, limited = false, waiting = false;
        void inertial (const RobustPoseInput& input, const RobustPoseTrackerConfig& cfg) noexcept;
        Prediction step (const RobustPoseInput& input, const RobustPoseTrackerConfig& cfg, double end,
                         double sa, double sp) noexcept;
    };

    struct Estimator
    {
        Bridge bridge;
        double start = -1, prior = 0, activity = 0, lastGyro[3]{}, change = 0, imu = -1, excited = 0,
               returned = -2, postP = 0, postA = 0;
        unsigned oldFlags = 0;
        std::uint64_t seq = 0;
        PoseUncertaintySnapshot update (const RobustPoseInput& input, const RobustPoseTrackerConfig& cfg,
                                        double end) noexcept;
    };
    alignas (64) Estimator estimator;
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif
} // namespace xtc::head_tracking
