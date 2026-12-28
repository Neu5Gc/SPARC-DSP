#include "RobustPoseTracker.h"

#include <algorithm>
#include <cmath>

namespace xtc::head_tracking
{
using std::abs;
using std::clamp;
using std::copysign;
using std::exp;
using std::max;
using std::min;
using std::sqrt;
using std::tanh;

void RobustPoseTracker::prepare (RobustPoseTrackerConfig newConfig) noexcept
{
    setConfig (newConfig);
}
void RobustPoseTracker::setConfig (RobustPoseTrackerConfig newConfig) noexcept
{
    config = newConfig;
    reset();
}
void RobustPoseTracker::reset() noexcept
{
    estimator = Estimator{};
}

PoseUncertaintySnapshot RobustPoseTracker::process (const RobustPoseInput& input, double endSeconds) noexcept
{
    auto result = estimator.update (input, config, endSeconds);
    if (!isFinite (result.pose) || !std::isfinite (result.leadYawDegrees))
    {
        // Restart poisoned observers without restarting the consumer's sequence.
        estimator = Estimator{};
        estimator.seq = result.sequence;
        result.pose = {};
        result.leadYawDegrees = 0;
        result.flags |= PoseUncertaintySnapshot::invalid;
        result.sigmaPositionMillimetres = 1000;
        result.sigmaRotationDegrees = 180;
    }
    publish (result);
    return result;
}

// Exchange ownership of the middle slot. Only the producer sets ready,
// so a consumer that observes it never needs a retry loop.
void RobustPoseTracker::publish (const PoseUncertaintySnapshot& snapshot) noexcept
{
    slots[writeIndex] = snapshot;
    writeIndex = pending.exchange (writeIndex | ready, std::memory_order_acq_rel) & indexMask;
}
bool RobustPoseTracker::poll (PoseUncertaintySnapshot& snapshot) noexcept
{
    if (!(pending.load (std::memory_order_acquire) & ready))
        return false;
    readIndex = pending.exchange (readIndex, std::memory_order_acq_rel) & indexMask;
    snapshot = slots[readIndex];
    return true;
}

double RobustPoseTracker::MotionMixture::F (double u) noexcept
{
    u = min (u, 1.);
    return u * u * u * (10 + u * (-15 + 6 * u));
}

RobustPoseTracker::State RobustPoseTracker::MotionMixture::tail (State s, double dt) const noexcept
{
    double u = min (1., .5 + age / .46), w = min (1., u + dt / .46);
    double d = 30 * u * u * (1 - u) * (1 - u);
    if (d < .01)
        return {s.x, 0};
    return {s.x + s.v * .46 * (F (w) - F (u)) / d, s.v * 30 * w * w * (1 - w) * (1 - w) / d};
}

void RobustPoseTracker::MotionMixture::observe (double z, double dt, double sigma) noexcept
{
    double p = .96 * prob + .06 * (1 - prob);
    auto mix = [&] (double q) { return State{cv.x + (mj.x - cv.x) * q, cv.v + (mj.v - cv.v) * q}; };
    auto a = mix (.04 * prob / (1 - p)), b = mix (.96 * prob / p);
    if (abs (a.v) >= peak || a.v * b.v < 0)
    {
        age = 0;
        peak = abs (a.v);
    }
    else
        peak *= exp (-dt / .32);
    a.x += dt * a.v;
    b = tail (b, dt);
    age += dt;
    double e = z - a.x, r = z - b.x;
    double odds = exp (clamp ((e * e - r * r) / (4 * sigma * sigma), -20., 20.));
    prob = p * odds / (1 - p + p * odds);
    cv = {a.x + .55 * e, a.v + .14 * e / dt};
    mj = {b.x + .55 * r, b.v + .14 * r / dt};
}

double RobustPoseTracker::MotionMixture::at (double h) const noexcept
{
    return (1 - prob) * (cv.x + h * cv.v) + prob * tail (mj, h).x;
}

void RobustPoseTracker::DampedPredictor::observe (double z, double d) noexcept
{
    double e = z - x - v * d, a = .14 * e / (d * d);
    var = .8 * var + .2 * e * e;
    j = .7 * j + .3 * abs ((a - acc) / d);
    acc = a;
    x += d * v + .55 * e;
    v += a * d;
}

double RobustPoseTracker::DampedPredictor::risk (double h, double s) const noexcept
{
    double jerk = j * h * h * h / (6 * s);
    return max (0., var / (s * s) - 1.6) * .13 + .06 * jerk * jerk;
}

double RobustPoseTracker::DampedPredictor::at (double h, double s) const noexcept
{
    return x + v * h / (1 + risk (h, s));
}

void RobustPoseTracker::InertialAxis::imu (double u, bool angle) noexcept
{
    v = angle ? u : v + .004 * u;
    x += .004 * v;
    hist[++k & 63] = x;
}

void RobustPoseTracker::InertialAxis::camera (double z, double lag, double dt, double s, bool angle) noexcept
{
    if (dt == 0 && angle)
        R = .04;
    double back = clamp (lag * 250, 0., 62.);
    int i = int (back);
    double f = back - i;
    double measured = z - ((1 - f) * hist[(k - i) & 63] + f * hist[(k - i - 1) & 63]);
    double e = measured - b - dt * drift;
    double A = P + 2 * dt * Q + dt * dt * R + (angle ? .0004 : .45) * dt;
    double B = Q + dt * R, D = R + (angle ? .002 : 50) * dt;
    double den = A + s * s;
    b += dt * drift + A / den * e;
    drift += B / den * e;
    P = A * s * s / den;
    Q = B * s * s / den;
    R = D - B * B / den;
}

double RobustPoseTracker::InertialAxis::at (double sinceIMU, double sinceCamera) const noexcept
{
    return x + sinceIMU * v + b + sinceCamera * drift;
}

double RobustPoseTracker::PositionAxis::at (double a, double h) const noexcept
{
    return f.at (a, h) + .5 * h * h * bias;
}

void RobustPoseTracker::PositionAxis::impulse (double t, double uncertainty) noexcept
{
    event = t;
    extra += uncertainty * uncertainty;
}

void RobustPoseTracker::PositionAxis::camera (double z, double t, double imu, double d, double s) noexcept
{
    if (d == 0)
        f.R = 900;
    // Error state [position, velocity, accelerometer bias].
    double d2 = d * d, half = .5 * d2, q = 14.4;
    double A = f.P + 2 * d * f.Q + d2 * (f.R + S) + d * d2 * T + half * half * U + q * d * d2 / 3;
    double B = f.Q + d * (S + f.R) + 1.5 * d2 * T + d * half * U + q * half;
    double D = f.R + 2 * d * T + d2 * U + q * d;
    double E = S + d * T + half * U, H = T + d * U;
    if (extra > 0 && t >= event)
    {
        // Missing velocity increment at event: rank-one covariance at capture time.
        double u = t - event;
        A += u * u * extra;
        B += u * extra;
        D += extra;
        extra = 0;
    }
    double lag = clamp ((imu - t) * 250, 0., 62.);
    int i = int (lag);
    double frac = lag - i;
    double dead = f.hist[(f.k - i) & 63] * (1 - frac) + f.hist[(f.k - i - 1) & 63] * frac;
    double den = A + s * s;
    f.b += d * f.drift + half * bias;
    double e = (z - dead - f.b) / den;
    f.b += A * e;
    f.drift += d * bias + B * e;
    bias += E * e;
    f.P = A * s * s / den;
    f.Q = B * s * s / den;
    f.R = D - B * B / den;
    S = E * s * s / den;
    T = H - B * E / den;
    U += .03 * d - E * E / den;
}

void RobustPoseTracker::Bridge::inertial (const RobustPoseInput& input,
                                          const RobustPoseTrackerConfig& cfg) noexcept
{
    const double now = input.imuSeconds;
    double acc[3]{}, v[3]{}, raw[3]{}, speed2 = 0, power = 0, dot = 0;
    for (int i = 0; i < 3; i++)
    {
        double omega = 0;
        raw[i] = input.millimetresPerSecondSquared[i] - cfg.accelerationBias[i];
        for (int j = 0; j < 3; j++)
        {
            omega += cfg.rotation[i * 3 + j] * (input.degreesPerSecond[j] - cfg.gyroBias[j]);
            acc[i] +=
                cfg.rotation[i * 3 + j] * (input.millimetresPerSecondSquared[j] - cfg.accelerationBias[j]);
        }
        rot[i].imu (omega, true);
        v[i] = pos[i].f.v + pos[i].f.drift;
        speed2 += v[i] * v[i];
        power += acc[i] * acc[i];
        dot += v[i] * acc[i];
    }
    if (now - brakeStamp <= .006 && power > 1.e8)
    {
        // A terminal impulse can straddle two IMU intervals. Do not stop twice.
        double along = 0;
        for (int j = 0; j < 3; j++)
            along += acc[j] * brakeAxis[j];
        if (along < -.7 * sqrt (power))
        {
            for (int j = 0; j < 3; j++)
                acc[j] = -250 * v[j];
            for (auto& x : pos)
                x.impulse (now - .004, 50.);
        }
    }
    else if (input.saturated)
    {
        if (now - lastClip > .006)
        {
            duration = 0;
            energy = 0;
            sustained = prevPower > 25e6;
        }
        if (duration < 1000000)
            ++duration;
        lastClip = now;
        energy += power * .004 * .004;
        double ceiling =
            max ({abs (input.millimetresPerSecondSquared[0]), abs (input.millimetresPerSecondSquared[1]),
                  abs (input.millimetresPerSecondSquared[2])});
        bool clipped[3];
        int n = 0;
        for (int i = 0; i < 3; i++)
        {
            clipped[i] = abs (input.millimetresPerSecondSquared[i]) >= ceiling - .01;
            n += clipped[i];
        }
        double speed = sqrt (speed2);
        bool braking = (!sustained || (duration == 1 && speed < 670 && prevPower > 1.4e9)) && speed > 120 &&
                       dot < -.6 * speed * sqrt (power);
        if (braking)
        {
            brakeStamp = now;
            for (int j = 0; j < 3; j++)
                brakeAxis[j] = v[j] / speed;
        }
        // A single clipped axis with low total impulse may be barely clipped.
        double severity = clamp (sqrt (energy) / (speed + 220.), .25, 2.);
        // For multiple clipped axes use a broad 0.58 m/s launch prior.
        double lift = 255. * min (1., severity);
        if (ceiling > 100000)
            lift = 8;
        double change[3]{}, variance[3]{};
        for (int i = 0; i < 3; i++)
            if (clipped[i])
            {
                double before = 0;
                for (int j = 0; j < 3; j++)
                    before += cfg.rotation[j * 3 + i] * v[j];
                double dv = raw[i] * .004;
                double target = braking && before * dv < 0 ? -before : dv + copysign (lift / duration, dv);
                double sigma = braking ? 25. : 190.;
                if (!braking && n == 1)
                {
                    // Weak upright-head prior: the vertical component of a lateral
                    // impulse has small expected mean. Solve only with leverage.
                    double l = cfg.rotation[6 + i], projected = acc[2] * .004;
                    double missing = clamp (-projected * l / (l * l + .0001) * copysign (1., dv), 0., 700.);
                    double w = abs (l) > .85 ? 0. : clamp (abs (l) / .025, 0., 1.);
                    double broad = (duration > 1 ? 130. : 175.) * min (1., 39240. / ceiling);
                    target = dv + copysign (w * missing + (1 - w) * broad, dv);
                    sigma = clamp (3. / (abs (l) + .006), 24., 220.);
                }
                // A rising edge already present before clipping suggests a finite
                // pulse. Avoid extrapolating a full missing launch on each sample.
                if (sustained && !braking)
                {
                    target = 1.16 * dv;
                    sigma = 80.;
                }
                // Greater lost impulse variance gives subsequent camera frames more weight.
                sigma *= clamp (.55 + .45 * severity + .12 * (duration - 1), .65, 1.8);
                for (int j = 0; j < 3; j++)
                {
                    double r = cfg.rotation[j * 3 + i];
                    change[j] += r * (target - dv);
                    variance[j] += r * r * sigma * sigma;
                }
            }
        for (int i = 0; i < 3; i++)
        {
            acc[i] += change[i] * 250;
            pos[i].impulse (now - .004, sqrt (variance[i]));
        }
    }
    for (int i = 0; i < 3; i++)
        pos[i].f.imu (acc[i], false);
    prevPower = power;
    imu = now;
}

RobustPoseTracker::Prediction RobustPoseTracker::Bridge::step (const RobustPoseInput& input,
                                                               const RobustPoseTrackerConfig& cfg, double end,
                                                               double sa, double sp) noexcept
{
    Prediction result;
    auto& out = result.pose;
    const auto& pose = input.camera;
    const double measurement[] = {pose.yawDegrees,        pose.pitchDegrees,      pose.rollDegrees,
                                  10 * pose.xCentimetres, 10 * pose.yCentimetres, 10 * pose.zCentimetres};

    double t = input.cameraSeconds - cfg.cameraOffsetSeconds, now = input.imuSeconds, dt = t - cam;
    bool on = input.imuEnabled && now <= end && end - now < .024, fresh = dt > 1e-8 && t <= end;
    for (int j = 0; j < 6; j++)
    {
        fresh = fresh && std::isfinite (measurement[j]);
        on = on && std::isfinite (j < 3 ? input.degreesPerSecond[j] : input.millimetresPerSecondSquared[j - 3]);
    }
    if (!initialized && !fresh)
    {
        return result;
    }

    bool change = initialized && (waiting || active != on);
    if (!fresh && change)
    {
        // Never seed a newly connected sensor with an invalid pose.
        for (int j = 0; j < 6; j++)
            out[j] = last[j];
        waiting = true;
        result.leadYaw = previousLead;
        result.age = end - cam;
        return result;
    }
    waiting = false;
    bool recover = initialized && fresh && dt > .12;
    if (change && on)
    {
        prevPower = 0;
        for (auto& x : rot)
            x = InertialAxis{};
        for (auto& x : pos)
            x = PositionAxis{};
        imu = lastClip = brakeStamp = -100;
    }
    if (on && now > imu)
        inertial (input, cfg);
    bool bridge = (change || recover);
    if (bridge)
    {
        fade = on ? 16 : 48;
        settle = 96;
    }
    double age = end - (fresh ? t : cam);
    bool expired = age > .65;
    double h = clamp (age, 0., .65), lead = 0;

    bool rateLimit = !on || settle > 0 || limited;
    limited = false;
    for (int j = 0; j < 6; j++)
    {
        double s = j < 3 ? sa : sp, z = measurement[j], y = 0;
        if (on)
        {
            InertialAxis& f = j < 3 ? rot[j] : pos[j - 3].f;
            if (fresh)
            {
                double u = clamp (end - cam, 0., .65);
                double before = j < 3 ? f.at (end - now, u) : pos[j - 3].at (end - now, u);
                double d = (!initialized || change) ? 0 : dt;
                if (j < 3)
                    f.camera (z, now - t, d, s, true);
                else
                    pos[j - 3].camera (z, t, now, d, s);
                if (bridge)
                    smooth[j] = 0;
                else if (settle > 0)
                    smooth[j] += before - (j < 3 ? f.at (end - now, h) : pos[j - 3].at (end - now, h));
            }
            y = j < 3 ? f.at (end - now, h) : pos[j - 3].at (end - now, h);
            y += smooth[j];
            smooth[j] *= .72;
            if (j == 0)
                lead = .014 * (f.v + f.drift);
        }
        else
        {
            if (fresh)
            {
                if (!initialized || change || recover)
                {
                    motion[j] = MotionMixture{};
                    damped[j] = DampedPredictor{};
                    motion[j].cv.x = motion[j].mj.x = damped[j].x = z;
                }
                else
                {
                    motion[j].observe (z, dt, s);
                    damped[j].observe (z, dt);
                }
            }
            double u = min (h, .08), c = motion[j].at (0);
            double r = damped[j].risk (u, s);

            // CamHybrid limits extrapolation from the filtered camera pose to 4 degrees or 28 mm.
            double scale = (j < 3 ? 4. : 28.) / sqrt (1 + .3 * r);
            y = c + scale * tanh ((.85 * motion[j].at (u) + .15 * damped[j].at (u, s) - c) / scale);
            if (!j)
            {
                double ahead = u + .014;
                lead = c +
                       scale * tanh ((.85 * motion[j].at (ahead) + .15 * damped[j].at (ahead, s) - c) / scale) -
                       y;
            }
        }
        if (bridge)
            carry[j] = last[j] - y;
        if (fade > 0)
        {
            double w = double (fade) / (on ? 16 : 48);
            y = bridge ? last[j] : y + carry[j] * w * w * (3 - 2 * w);
        }
        if (rateLimit && initialized)
        {
            double limit = j < 3 ? .64 : (on ? 3.2 : 2.4);
            limited |= abs (y - last[j]) > limit;
            y = last[j] + clamp (y - last[j], -limit, limit);
        }
        if (expired && initialized)
            y = last[j];
        out[j] = last[j] = y;
    }
    if (bridge)
        leadOffset = previousLead - out[0] - lead;
    if (fade > 0)
    {
        double w = double (fade) / (on ? 16 : 48);
        lead += leadOffset * w * w * (3 - 2 * w);
    }
    if (!bridge && !expired)
        previousLead = out[0] + lead;
    result.leadYaw = previousLead;
    result.recovered = recover;
    result.fading = fade > 0;
    result.age = age;
    if (fade > 0)
        --fade;
    if (settle > 0)
        --settle;
    initialized = true;
    active = on;
    if (fresh)
        cam = t;
    return result;
}

PoseUncertaintySnapshot RobustPoseTracker::Estimator::update (const RobustPoseInput& input,
                                                              const RobustPoseTrackerConfig& cfg,
                                                              double end) noexcept
{
    const double sa = max (cfg.cameraNoiseDegrees, .01), sp = max (cfg.cameraNoiseMillimetres, .01);
    auto o = bridge.step (input, cfg, end, sa, sp);
    PoseUncertaintySnapshot e;
    e.sequence = ++seq;
    e.timeSeconds = end;
    e.leadYawDegrees = o.leadYaw;
    e.pose = {o.pose[3] / 10, o.pose[4] / 10, o.pose[5] / 10, o.pose[0], o.pose[1], o.pose[2]};
    if (start < 0 && bridge.initialized)
        start = end;
    double h = clamp (o.age, 0., 1.);
    if (start < 0 || end - start < 1)
        e.flags |= PoseUncertaintySnapshot::warmup;
    if (h > .045)
        e.flags |= PoseUncertaintySnapshot::blind;
    if (end - bridge.lastClip < .27 || bridge.lastClip > bridge.cam)
        e.flags |= PoseUncertaintySnapshot::clipped;
    if (!bridge.active)
        e.flags |= PoseUncertaintySnapshot::cameraOnly;
    if (bridge.waiting || (input.imuEnabled && end - input.imuSeconds >= .024))
        e.flags |= PoseUncertaintySnapshot::stale;
    if (o.fading || bridge.settle)
        e.flags |= PoseUncertaintySnapshot::returning;
    if (!bridge.initialized || h > .65 || !std::isfinite (input.cameraSeconds))
        e.flags |= PoseUncertaintySnapshot::invalid;
    double p = 0, a = 0;
    for (int i = 0; i < 3; i++)
    {
        auto& l = bridge.pos[i];
        auto& f = l.f;
        auto& g = bridge.rot[i];
        p += f.P + h * (2 * f.Q + h * (f.R + l.S + h * (l.T + .25 * h * l.U + 4.8)));
        a += g.P + h * (2 * g.Q + .0004 + h * (g.R + .002 * h / 3));
    }
    // Public units are RMS 3-vector length. Isotropic covariance = RMS^2 I / 3.
    p = max (p, .01);
    a = max (a, .0001);
    if (e.flags & PoseUncertaintySnapshot::cameraOnly)
    {
        p = 3 * sp * sp + 1e6 * h * h;
        a = 3 * sa * sa + 40000 * h * h;
    }
    double dt = clamp (end - prior, 0., .01);
    prior = end;
    double angular = 0, accel = 0, delta = 0;
    for (int j = 0; j < 3; j++)
    {
        double diff = input.degreesPerSecond[j] - lastGyro[j];
        delta += diff * diff;
        lastGyro[j] = input.degreesPerSecond[j];
        angular += input.degreesPerSecond[j] * input.degreesPerSecond[j];
        double dv = input.millimetresPerSecondSquared[j] - cfg.accelerationBias[j];
        accel += dv * dv;
    }
    if (input.imuSeconds > imu)
    {
        change = delta;
        imu = input.imuSeconds;
    }
    activity = max (angular, activity * (1 - dt * 4));
    excited = max (accel, excited * (1 - dt * 6));
    double risk = clamp ((excited - 1e6) / 5e6, 0., 1.);
    double blind = max (0., h - .035);
    double drift = 68 * blind * blind * risk;
    p = p * .97 + drift * drift;
    a = a * (end - start < 1. ? .85 : 1.46) + min (activity, 50000.) * .00000028 +
        min (change, 3600.) * .000019;
    if (angular > 900 || change > 100)
        e.flags |= PoseUncertaintySnapshot::dynamicMotion;
    if (input.imuEnabled && end - input.imuSeconds > .010)
        e.flags |= PoseUncertaintySnapshot::stale;
    // Early drift observability is low, especially while the camera is blind.
    double early = clamp (4. - (end - start), 0., 1.);
    a *= 1. + early * (.42 * min (1., blind * 15) + .17 * (end - start > 1.) * max (0., 1. - blind * 15));
    double lag = max (0., end - input.imuSeconds - .006);
    a += min (1.e-2, lag * lag * 600.);
    if (dt < .0015 && end - start > 1.)
        a *= .90 - .28 * risk * min (1., activity / 2500.);
    if (end - start < 1.)
        a *= .80;
    // Sensor noise floor under lock. Taper the floor as the gap model takes over.
    p += .16 * p * clamp ((.060 - h) / .020, 0., 1.);
    if (change > 1 && activity > 4000 && h < .045 && !(e.flags & PoseUncertaintySnapshot::returning))
        a += .008 * min (1., change / 6.);
    if (!(e.flags & (PoseUncertaintySnapshot::blind | PoseUncertaintySnapshot::returning)) && activity > 9000 &&
        accel > 1.e6)
        a += .009;
    if (e.flags & PoseUncertaintySnapshot::clipped)
    {
        double d = clamp (end - bridge.lastClip, 0., 1.);
        double missing = 210. * d / (1. + max (0., d - .05) * 30 * (bridge.lastClip <= bridge.cam));
        p += missing * missing;
    }
    if (e.flags & PoseUncertaintySnapshot::stale)
    {
        double t = clamp (end - input.imuSeconds, 0., 2.);
        p += 198 * 198 * t * t;
        a += 27 * 27 * t * t;
    }
    if (o.recovered)
    {
        returned = end;
        postP = postA = 0;
        for (int j = 0; j < 3; j++)
        {
            postP += bridge.carry[3 + j] * bridge.carry[3 + j];
            postA += bridge.carry[j] * bridge.carry[j];
        }
        if (oldFlags & (PoseUncertaintySnapshot::stale | PoseUncertaintySnapshot::clipped))
        {
            postP *= dt < .0015 ? .45 : .60;
            postA *= .30;
        }
        else
        {
            postP = risk * 25.;
            postA = 0;
        }
    }
    if (end - returned < .26)
    {
        double w = max (0., 1. - (end - returned) / .13);
        p += postP * (postA == 0 ? 1. : w * w);
        a += postA * w * w;
    }
    if ((e.flags & PoseUncertaintySnapshot::returning) && !(oldFlags & PoseUncertaintySnapshot::stale))
        a *= 1.04;
    // Reduce steady gyro-drift allowance after convergence, retaining
    // the full estimate on rapid movements and during recovery.
    double settled = clamp ((end - start - 6.) / 8., 0., 1.);
    a *= 1. - .32 * settled * clamp (1. - activity / 6000., 0., 1.);
    // A rapid rate increment can precede a large angular speed.
    // Preserve a transient variance floor before the peak.
    if (change > 9.)
        a = max (a, .023);
    // Shorter return fade in milliseconds on the 1 kHz clock.
    if (dt < .0015 && (e.flags & PoseUncertaintySnapshot::returning))
    {
        p *= .94;
        a *= 1.06 - .27 * risk;
    }
    oldFlags = e.flags;
    if (e.flags & PoseUncertaintySnapshot::invalid)
    {
        p = max (p, 1.e6);
        a = max (a, 32400.);
    }
    if (!std::isfinite (p + a) || !std::isfinite (input.imuSeconds))
    {
        e.flags |= PoseUncertaintySnapshot::invalid;
        p = 1.e6;
        a = 32400.;
    }
    e.sigmaPositionMillimetres = sqrt (p);
    e.sigmaRotationDegrees = sqrt (a);

    return e;
}

} // namespace xtc::head_tracking