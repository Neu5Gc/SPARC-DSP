#include "../FiniteAudio.h"
#include "DynamicVirtualRoomProcessor.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(_MSC_VER) && defined(_M_X64) && !defined(__clang__) && !defined(XTC_ROOM_SCALAR)
#include <intrin.h>
#include <immintrin.h>
#define XTC_ROOM_SIMD
#pragma float_control(precise, on, push)
#endif

namespace xtc::spatial
{
using Room = DynamicVirtualRoomProcessor;
using std::clamp;
using std::isfinite;
using std::min;

namespace
{
constexpr double pi = 3.14159265358979323846;
// The reference pose transform uses a single-precision pi promoted to double.
constexpr double posePi = static_cast<float>(pi);
constexpr int fdnLengths[8] = {809, 947, 1061, 1201, 1327, 1481, 1601, 1789};
double wrap(double x) noexcept
{
    return x - 360. * std::floor((x + 180.) / 360.);
}
double limit(double x) noexcept
{
    return clamp(x, -.28, .28);
}

// Portable decoder. Initialise once outside the audio thread. Half subnormals
// map to normal floats and do not depend on the callback's flush-to-zero mode.
float unpack(std::uint16_t h) noexcept
{
    const int exponent = (h >> 10) & 31;
    const int mantissa = h & 1023;
    if (!exponent)
        return (h & 0x8000 ? -mantissa : mantissa) * 0x1p-24f;
    const std::uint32_t bits = ((h & 0x8000u) << 16) | ((exponent + 112u) << 23) | (mantissa << 13);
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}
const auto decoded = []
{
    std::array<float, 65536> values{};
    for (unsigned h = 0; h < 65536; ++h)
        if ((h & 0x7c00) != 0x7c00)
            values[h] = unpack(std::uint16_t(h));
    return values;
}();

#ifdef XTC_ROOM_SIMD
// Isolate ISA-specific code so an ordinary x64 /O2 build also runs without AVX-512.
int vectorWidth() noexcept
{
    int regs[4];
    __cpuid(regs, 0);
    if (regs[0] < 7)
        return 1;
    __cpuidex(regs, 1, 0);
    constexpr int required = (1 << 27) | (1 << 28) | (1 << 29) | (1 << 12);
    if ((regs[2] & required) != required)
        return 1;
    const auto state = _xgetbv(0);
    __cpuidex(regs, 7, 0);
    if ((state & 6) != 6 || !(regs[1] & (1 << 5)))
        return 1;
#ifndef XTC_ROOM_AVX2_ONLY
    constexpr unsigned features = (1u << 16) | (1u << 17) | (1u << 30) | (1u << 31);
    if ((state & 0xe6) == 0xe6 && (unsigned(regs[1]) & features) == features)
        return 16;
#endif
    return 8;
}

__declspec(noinline) void expandAvx2(float* out, const VirtualRoomBank::Cell* const* cells, const float* g,
                                     int used, int ear) noexcept
{
    for (int k = 0; k < 384; k += 8)
    {
        auto v = _mm256_setzero_ps();
        for (int i = 0; i < used; ++i)
        {
            auto h = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cells[i]->h[ear] + k));
            v = _mm256_fmadd_ps(_mm256_set1_ps(g[i]), _mm256_cvtph_ps(h), v);
        }
        _mm256_storeu_ps(out + k, v);
    }
}

// Accumulate across 32 adjacent frames to avoid horizontal reductions.
template <int taps, int frames>
__declspec(noinline) void filterAvx2(const float* input, const float* a, const float* b, float* output,
                                     int stride) noexcept
{
    for (int i = 0; i < frames; i += 32)
    {
        auto u0 = _mm256_setzero_ps(), u1 = u0, u2 = u0, u3 = u0;
        auto v0 = u0, v1 = u0, v2 = u0, v3 = u0;
        for (int k = 0; k < taps; ++k)
        {
            auto left = _mm256_set1_ps(a[k]), right = _mm256_set1_ps(b[k]);
            const float* x = input + i + k;
            auto x0 = _mm256_loadu_ps(x), x1 = _mm256_loadu_ps(x + 8);
            auto x2 = _mm256_loadu_ps(x + 16), x3 = _mm256_loadu_ps(x + 24);
            u0 = _mm256_fmadd_ps(left, x0, u0);
            v0 = _mm256_fmadd_ps(right, x0, v0);
            u1 = _mm256_fmadd_ps(left, x1, u1);
            v1 = _mm256_fmadd_ps(right, x1, v1);
            u2 = _mm256_fmadd_ps(left, x2, u2);
            v2 = _mm256_fmadd_ps(right, x2, v2);
            u3 = _mm256_fmadd_ps(left, x3, u3);
            v3 = _mm256_fmadd_ps(right, x3, v3);
        }
        float l[32], r[32];
        _mm256_storeu_ps(l, u0);
        _mm256_storeu_ps(l + 8, u1);
        _mm256_storeu_ps(l + 16, u2);
        _mm256_storeu_ps(l + 24, u3);
        _mm256_storeu_ps(r, v0);
        _mm256_storeu_ps(r + 8, v1);
        _mm256_storeu_ps(r + 16, v2);
        _mm256_storeu_ps(r + 24, v3);
        for (int j = 0; j < 32; ++j)
            output[(i + j) * stride] = l[j] + (float(i + j) / frames) * (r[j] - l[j]);
    }
}

__declspec(noinline) void expand(float* out, const VirtualRoomBank::Cell* const* cells, const float* g,
                                 int used, int ear) noexcept
{
    for (int k = 0; k < 384; k += 16)
    {
        __m512 v = _mm512_setzero_ps();
        for (int i = 0; i < used; ++i)
        {
            auto h = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(cells[i]->h[ear] + k));
            v = _mm512_fmadd_ps(_mm512_set1_ps(g[i]), _mm512_cvtph_ps(h), v);
        }
        _mm512_storeu_ps(out + k, v);
    }
}
float sum(__m256 v) noexcept
{
    __m128 t = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    t = _mm_hadd_ps(t, t);
    return _mm_cvtss_f32(_mm_hadd_ps(t, t));
}
__declspec(noinline) float halfbandOdd(const float* q, const float* odd, float y, float a, float b) noexcept
{
    __m256 x0 = _mm256_setzero_ps(), x1 = x0;
    for (int i = 0; i < 32; i += 8)
    {
        auto c = _mm256_loadu_ps(odd + i);
        x0 = _mm256_fmadd_ps(c, _mm256_loadu_ps(q + 1 + i), x0);
        x1 = _mm256_fmadd_ps(c, _mm256_loadu_ps(q + i), x1);
    }
    return y + a * sum(x0) + b * sum(x1);
}
template <int taps, int frames>
__declspec(noinline) void filterWide(const float* input, const float* a, const float* b, float* output,
                                     int stride) noexcept
{
    // Share coefficient loads across adjacent frames. Keep each frame's FMA
    // chains and horizontal reduction in the original order.
    static_assert(frames % 2 == 0);
    for (int i = 0; i < frames; i += 2)
    {
        __m512 u0 = _mm512_setzero_ps(), v0 = u0, x0 = u0, y0 = u0;
        __m512 u1 = _mm512_setzero_ps(), v1 = u1, x1 = u1, y1 = u1;
        for (int k = 0; k < taps; k += 32)
        {
            const auto a0 = _mm512_loadu_ps(a + k), b0 = _mm512_loadu_ps(b + k);
            const auto a1 = _mm512_loadu_ps(a + k + 16), b1 = _mm512_loadu_ps(b + k + 16);
            const auto z0 = _mm512_loadu_ps(input + i + k + 0);
            u0 = _mm512_fmadd_ps(z0, a0, u0);
            v0 = _mm512_fmadd_ps(z0, b0, v0);
            const auto z1 = _mm512_loadu_ps(input + i + k + 1);
            u1 = _mm512_fmadd_ps(z1, a0, u1);
            v1 = _mm512_fmadd_ps(z1, b0, v1);
            const auto r0 = _mm512_loadu_ps(input + i + k + 16);
            const auto r1 = _mm512_loadu_ps(input + i + k + 17);
            if constexpr (taps == 384)
            {
                x0 = _mm512_fmadd_ps(r0, a1, x0);
                y0 = _mm512_fmadd_ps(r0, b1, y0);
                x1 = _mm512_fmadd_ps(r1, a1, x1);
                y1 = _mm512_fmadd_ps(r1, b1, y1);
            }
            else
            {
                u0 = _mm512_fmadd_ps(r0, a1, u0);
                v0 = _mm512_fmadd_ps(r0, b1, v0);
                u1 = _mm512_fmadd_ps(r1, a1, u1);
                v1 = _mm512_fmadd_ps(r1, b1, v1);
            }
        }
        {
            auto left = _mm512_add_ps(u0, x0);
            auto delta = _mm512_sub_ps(_mm512_add_ps(v0, y0), left);
            output[stride * (i + 0)] =
                _mm512_reduce_add_ps(_mm512_fmadd_ps(_mm512_set1_ps(float(i + 0) / frames), delta, left));
        }
        {
            auto left = _mm512_add_ps(u1, x1);
            auto delta = _mm512_sub_ps(_mm512_add_ps(v1, y1), left);
            output[stride * (i + 1)] =
                _mm512_reduce_add_ps(_mm512_fmadd_ps(_mm512_set1_ps(float(i + 1) / frames), delta, left));
        }
    }
}
#else
int vectorWidth() noexcept
{
    return 1;
}
#endif

template <int taps, int frames>
void filter(const float* input, const float* a, const float* b, float* output, int stride, int lanes) noexcept
{
#ifdef XTC_ROOM_SIMD
    if (lanes == 8)
        return filterAvx2<taps, frames>(input, a, b, output, stride);
    if (lanes == 16)
        return filterWide<taps, frames>(input, a, b, output, stride);
#else
    (void)lanes;
#endif
    float left[frames]{}, right[frames]{};
    for (int k = 0; k < taps; ++k)
        for (int i = 0; i < frames; ++i)
        {
            left[i] += input[i + k] * a[k];
            right[i] += input[i + k] * b[k];
        }
    for (int i = 0; i < frames; ++i)
        output[stride * i] = left[i] + (float(i) / frames) * (right[i] - left[i]);
}
} // namespace

bool VirtualRoomBank::initialise(const int* sizes, int count, const Cell* data, std::size_t numCells,
                                 const Stencil* nodes, std::size_t numNodes, const float (&up)[65],
                                 const DistanceTable& dvf, const BalanceTable* grid) noexcept
{
    if (!sizes || !data || !nodes || count < 2 || count > 241 || numCells == 0 || numCells > 65536)
        return false;
    VirtualRoomBank next;
    for (int i = 0; i < count; ++i)
    {
        if (sizes[i] < 1 || sizes[i] > 65536)
            return false;
        next.offset[i + 1] = next.offset[i] + sizes[i];
    }
    if (std::size_t(next.offset[count]) != numNodes)
        return false;
    for (std::size_t i = 0; i < numNodes; ++i)
    {
        float total = 0;
        for (int k = 0; k < 4; ++k)
        {
            if (nodes[i].id[k] >= numCells || !(nodes[i].weight[k] >= 0 && nodes[i].weight[k] <= 1))
                return false;
            total += nodes[i].weight[k];
        }
        if (std::abs(total - 1) > 1e-5f)
            return false;
    }
    for (std::size_t i = 0; i < numCells; ++i)
    {
        for (float d : data[i].delay)
            if (!(d >= 18 && d < 105))
                return false;
        for (const auto& ear : data[i].h)
            for (auto h : ear)
                if ((h & 0x7c00) == 0x7c00)
                    return false;
    }
    for (int i = 0; i < 65; ++i)
        if (!isfinite(up[i]) || (i % 2 == 0 && i != 32 && std::abs(up[i]) > 1e-12f))
            return false;
    for (const auto& depth : dvf)
        for (const auto& angle : depth)
            for (float v : angle)
                if (!isfinite(v))
                    return false;
    if (grid)
        for (const auto& pitch : *grid)
            for (const auto& yaw : pitch)
                for (const auto& depth : yaw)
                    for (const auto& source : depth)
                        for (float v : source)
                            if (!isfinite(v))
                                return false;
    next.rows = count;
    next.cells = data;
    next.map = nodes;
    next.centre = up[32];
    for (int i = 0; i < 32; ++i)
        next.odd[i] = up[63 - 2 * i];
    next.distance = &dvf;
    next.balance = grid;
    *this = next;
    return true;
}

void Room::buildRoom() noexcept
{
    // First and second order images of the nominal 2 m 7.0.4 rig.
    constexpr double size[] = {8.7, 7.6, 5.4}, listener[] = {3.88, 3.32, 2.32};
    constexpr double reflection[3][2] = {{.52, .29}, {.41, .58}, {.36, .47}};
    constexpr int azimuth[C] = {30, -30, 0, 90, -90, 150, -150, 36, -36, 144, -144};
    auto direction = [](double az, double el)
    {
        double a = az * pi / 180, b = el * pi / 180;
        return Vec{std::cos(a) * std::cos(b), std::sin(a) * std::cos(b), std::sin(b)};
    };
    Vec images[C * 24];
    double power[C * 24];
    int index = 0;
    for (int j = 0; j < C; ++j)
    {
        Vec v = directions[j] = direction(azimuth[j], j < 7 ? 0 : 40);
        const double src[] = {listener[0] + 2 * v.x, listener[1] + 2 * v.y, listener[2] + 2 * v.z};
        for (int x = -2; x <= 2; ++x)
            for (int y = -2; y <= 2; ++y)
                for (int z = -2; z <= 2; ++z)
                {
                    const int order = std::abs(x) + std::abs(y) + std::abs(z);
                    if (order < 1 || order > 2)
                        continue;
                    int k[] = {x, y, z};
                    double r[3], gain = 1;
                    for (int a = 0; a < 3; ++a)
                    {
                        const int n = k[a], odd = std::abs(n) % 2;
                        r[a] = (n + odd) * size[a] + (odd ? -src[a] : src[a]) - listener[a];
                        for (int m = 0; m < std::abs(n); ++m)
                            gain *= reflection[a][(n > 0) ^ (m == 1)];
                    }
                    const double d = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                    gain *= 2 / d;
                    images[index] = {r[0] / d, r[1] / d, r[2] / d};
                    power[index] = gain * gain;
                    taps[index++] = {j, 0, float((d - 2) * sampleRateHz / 343), float(gain)};
                }
    }
    Vec* centres = directions + C;
    centres[0] = {1, 0, 0};
    centres[1] = {0, 1, 0};
    centres[2] = {0, 0, 1};
    centres[3] = {-1, 0, 0};
    centres[4] = {0, -1, 0};
    centres[5] = {0, 0, -1};
    centres[6] = direction(60, 45);
    centres[7] = direction(240, -45);
    // Spherical k-means. Retain each path's own gain and fractional delay.
    for (int pass = 0; pass <= 24; ++pass)
    {
        Vec sums[8]{};
        for (int i = 0; i < index; ++i)
        {
            const Vec v = images[i];
            int best = 0;
            double score = -2;
            for (int b = 0; b < 8; ++b)
            {
                const Vec u = centres[b];
                const double dot = v.x * u.x + v.y * u.y + v.z * u.z;
                if (dot > score)
                {
                    score = dot;
                    best = b;
                }
            }
            taps[i].bus = C + best;
            auto& s = sums[best];
            s.x += power[i] * v.x;
            s.y += power[i] * v.y;
            s.z += power[i] * v.z;
        }
        if (pass == 24)
            break;
        for (int b = 0; b < 8; ++b)
        {
            const auto& s = sums[b];
            const double norm = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);
            if (norm > 0)
                centres[b] = {s.x / norm, s.y / norm, s.z / norm};
        }
    }
}
Room::Pose Room::Tracker::step(Sensor s) noexcept
{
    if (!(std::abs(s.yaw) <= 1e9 && std::abs(s.pitch) <= 1e9))
        s.valid = false;
    if (!ready)
    {
        if (s.valid && isfinite(s.yaw) && isfinite(s.pitch))
        {
            ready = true;
            p = {wrap(s.yaw), clamp(s.pitch, -89., 89.)};
        }
        return p;
    }
    // Explicit missing gyro (NaN). Coast for 300 ms, then decay.
    double wy = s.yawRate, wp = s.pitchRate;
    if (std::abs(wy) <= 1e9 && std::abs(wp) <= 1e9)
    {
        if (missing == 0)
        {
            velocity.az += .08 * (wy - velocity.az);
            velocity.el += .08 * (wp - velocity.el);
        }
        else
            velocity = {wy, wp};
        missing = 0;
    }
    else
    {
        if (missing < 451)
            ++missing;
        if (missing > 450)
        {
            velocity.az *= .99;
            velocity.el *= .99;
        }
        wy = velocity.az;
        wp = velocity.el;
    }
    p.az += clamp(wy / 1500., -.26, .26);
    p.el += clamp(wp / 1500., -.26, .26);
    if (s.valid && isfinite(s.yaw) && isfinite(s.pitch))
    {
        p.az += clamp(.065 * wrap(s.yaw - p.az), -.025, .025);
        p.el += clamp(.065 * (s.pitch - p.el), -.085, .085);
    }
    p.az = wrap(p.az);
    p.el = clamp(p.el, -89., 89.);
    return p;
}

void Room::Fdn::tick(float x, float (*out)[B], int n) noexcept
{
    float v[8];
    for (int j = 0; j < 8; j++)
    {
        float a = line[j][pos[j]];
        out[j][n] += .36f * a;
        v[j] = lp[j] = .87f * a + .13f * lp[j];
    }
    for (int h = 1; h < 8; h *= 2)
        for (int i = 0; i < 8; i += 2 * h)
            for (int j = i; j < i + h; j++)
            {
                float a = v[j], b = v[j + h];
                v[j] = a + b;
                v[j + h] = a - b;
            }
    for (int j = 0; j < 8; j++)
    {
        line[j][pos[j]] = .35355339f * ((j % 4 == 1 || j % 4 == 2 ? -x : x) + gain[j] * v[j]);
        if (++pos[j] == fdnLengths[j])
            pos[j] = 0;
    }
}

float Room::Wall::Section::tick(float x, float b0, float b1, float b2, float a1, float a2) noexcept
{
    float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
}

float Room::Wall::tick(float x) noexcept
{
    x = hp.tick(x, 9.57429048508e-01f, -1.91485809702e+00f, 9.57429048508e-01f, -1.91304498926e+00f,
                9.16671204766e-01f);
    x = lp1.tick(x, 9.27646202923e-05f, 1.85529240585e-04f, 9.27646202923e-05f, -1.64106973724e+00f,
                 6.77732211380e-01f);
    return lp2.tick(x, 1.00000000000e+00f, 2.00000000000e+00f, 1.00000000000e+00f, -1.81211540035e+00f,
                    8.52599136359e-01f);
}

void Room::Balance::update(const VirtualRoomBank::BalanceTable& grid, Pose p, double d) noexcept
{
    now = 1 - now;
    double a = p.az / 10.;
    a -= 36 * std::floor(a / 36.);
    double b = clamp(p.el / 10. + 3, 0., 6.);
    int j = min(int(a), 35), k = min(int(b), 5);
    float f = float(a - j), g = float(b - k);
    double depth = clamp(1 / d - 1. / 3., 0., 3.);
    int plane = min(int(depth), 2);
    float z = float(depth - plane);
    for (int side = 0; side < 2; side++)
    {
        const auto& l = grid[k + side][j];
        const auto& r = grid[k + side][(j + 1) % 36];
        for (int i = 0; i < C; i++)
            for (int h = 0; h < 2 * L + 1; h++)
            {
                float left = l[plane][i][h] + z * (l[plane + 1][i][h] - l[plane][i][h]);
                float right = r[plane][i][h] + z * (r[plane + 1][i][h] - r[plane][i][h]);
                float tmp = left + f * (right - left);
                auto& v = coef[now][i][h];
                v = side ? v + g * (tmp - v) : tmp;
            }
    }
    if (!ready)
        memcpy(coef[1 - now], coef[now], sizeof(coef[0]));
    ready = true;
}
float Room::Balance::send(int j, int i) const noexcept
{
    float a = coef[1 - now][j][2 * L];
    return a + (coef[now][j][2 * L] - a) * (float(i) / B);
}

void Room::Balance::apply(float* x, int j, int lanes) noexcept
{
    for (int e = 0; e < 2; ++e)
    {
        auto u = hist[j][e];
        for (int i = 0; i < B; ++i)
            u[L + i] = x[2 * i + e];
        filter<L, B>(u + 1, coef[1 - now][j] + L * e, coef[now][j] + L * e, x + e, 2, lanes);
        std::memmove(u, u + B, L * sizeof(float));
    }
}

namespace
{
constexpr double radius = .0875, speed = 343.;
double ray(double d, double u) noexcept
{
    if (u >= radius / d)
        return std::sqrt(d * d + radius * radius - 2 * d * radius * u);
    return std::sqrt(d * d - radius * radius) + radius * (std::acos(u) - std::acos(radius / d));
}
double residual(double d, double u) noexcept
{
    return (ray(d, u) - ray(d, -u) - ray(2, u) + ray(2, -u)) * (Room::sampleRateHz / (2 * speed));
}
} // namespace
void Room::Voice::setTarget(const VirtualRoomBank::DistanceTable& lut, double d, double mu) noexcept
{
    const double u = (1 / d - 1. / 3) * 12;
    const int i = std::min(35, int(u));
    const double delay = residual(d, mu);
    for (int e = 0; e < 2; e++)
    {
        const double v = (1 + (e ? -mu : mu)) * 32;
        const int j = std::min(63, int(v));
        for (int k = 0; k < 5; k++)
        {
            auto row = [&](int n) { return lut[n][j][k] * (1 - (v - j)) + lut[n][j + 1][k] * (v - j); };
            to.weight[e][k] = float((row(i) * (1 - (u - i)) + row(i + 1) * (u - i)) / d);
        }
        const double x = e ? -delay : delay;
        for (int t = -3; t <= 3; t++)
        {
            double g = 1;
            for (int b = -3; b <= 3; b++)
                if (t != b)
                    g *= (x - b) / (t - b);
            to.tap[e][t + 3] = float(g);
        }
    }
    to.air = float(.026 * d);
    if (!primed)
    {
        from = to;
        primed = true;
    }
}
void Room::Voice::process(float* stereo, const float* p) noexcept
{
    if (!primed)
        return;
    for (int n = 0; n < B; n++, pos++)
    {
        const float t = (n + 1) * (1.f / B);
        auto blend = [&](float l, float r) { return l + t * (r - l); };
        for (int e = 0; e < 2; e++)
        {
            auto h = history[e];
            auto read = [&](unsigned lag) { return h[(pos - lag) & 15]; };
            float x = stereo[2 * n + e];
            h[pos & 15] = x;
            float aligned = 0;
            for (int j = 0; j < 7; j++)
                aligned += read(j + 1) * blend(from.tap[e][j], to.tap[e][j]);
            float dry = aligned * blend(from.weight[e][0], to.weight[e][0]);
            for (int j = 0; j < 4; j++)
            {
                float& s = low[e][j];
                s = aligned + (s - aligned) * p[j];
                dry += s * blend(from.weight[e][j + 1], to.weight[e][j + 1]);
            }
            auto& y = z[e];
            stereo[2 * n + e] = 2.f * (y[0] + blend(from.air, to.air) * (.5f * (dry + y[1]) - y[0]));
            y[1] = y[0];
            y[0] = dry;
        }
    }
    from = to;
}

// Lossless nested all-pass sections before the ear-specific FIRs.
void Room::Diffuser::process(const float (*in)[B], float (*stereo)[2][B]) noexcept
{
    constexpr int lengths[2][7] = {{44, 3, 5, 7, 11, 13, 17}, {68, 5, 7, 11, 13, 17, 19}};
    constexpr float gain = .86f;
    for (int n = 0; n < B; n++)
        for (int e = 0; e < 2; e++)
        {
            auto p = cursor[e];
            auto m = memory[e];
            float wet[N];
            std::copy_n(m[0][p[0]], N, wet);
            for (int i = 1; i <= 6; i++)
            {
                float a = (i - 1 + e) % 2 ? .67f : -.64f;
                for (int j = 0; j < N; j++)
                {
                    auto& tap = m[i][p[i]][j];
                    float y = a * wet[j] + tap;
                    tap = wet[j] - a * y;
                    wet[j] = y;
                }
                if (++p[i] == lengths[e][i])
                    p[i] = 0;
            }
            for (int j = 0; j < N; j++)
            {
                float x = in[j][n];
                float y = gain * x + wet[j];
                m[0][p[0]][j] = x - gain * y;
                stereo[j][e][n] = y;
            }
            if (++p[0] == lengths[e][0])
                p[0] = 0;
        }
}

// Limit phase drift only for a stable coherent tone.
void Room::Carrier::process(const float (*in)[B], int channels, float* out) noexcept
{
    // Common AR(2) predictor across input channels.
    double aa = 0, ab = 0, bb = 0;
    for (int c = 0; c < channels; c++)
    {
        const float* x = in[c];
        for (int i = 1; i < B - 1; i++)
        {
            double a = 2. * x[i], b = double(x[i - 1]) + x[i + 1];
            aa += a * a;
            ab += a * b;
            bb += b * b;
        }
    }
    double rho = ab / (aa + 1e-30);
    bool valid = aa > 1.e-10 && std::fabs(rho) < .9999 && bb - rho * ab < aa * 2e-9;
    double target = valid ? std::acos(rho) : 0;
    if (valid && std::fabs(target - w) < w * .0002)
    {
        w += .12 * (target - w);
        stable = min(stable + 1, 1000);
    }
    else if (mix == 0)
    {
        w = target;
        stable = 0;
        return;
    }
    else
        stable = 0;
    if (stable < 20 && mix == 0)
        return;
    double next = clamp(mix + (stable >= 20 ? .0625 : -.125), 0., 1.);
    double c[B], s[B], cc = 0, cs = 0, ss = 0;
    double a = std::cos(phase), b = std::sin(phase), u = std::cos(w), v = std::sin(w);
    for (int i = 0; i < B; i++)
    {
        c[i] = a;
        s[i] = b;
        cc += a * a;
        cs += a * b;
        ss += b * b;
        double tmp = a * u - b * v;
        b = a * v + b * u;
        a = tmp;
    }
    for (int e = 0; e < 2; e++)
    {
        double l = 0, r = 0;
        for (int i = 0; i < B; i++)
        {
            l += c[i] * out[2 * i + e];
            r += s[i] * out[2 * i + e];
        }
        double det = cc * ss - cs * cs;
        double re = (l * ss - r * cs) / det, im = (l * cs - r * cc) / det;
        double mag = std::hypot(re, im), theta = std::atan2(im, re);
        if (mix == 0)
        {
            level[e] = mag;
            angle[e] = theta;
        }
        double diff = std::remainder(theta - angle[e], 6.283185307179586);
        // 0.60 cents, leave margin for the changing envelope.
        double cap = w * B * .0003465;
        double end = angle[e] + clamp(diff, -cap, cap);
        double amp = level[e] + .25 * (mag - level[e]);
        double x0 = std::cos(angle[e]) * level[e], y0 = std::sin(angle[e]) * level[e];
        double x1 = std::cos(end) * amp, y1 = std::sin(end) * amp;
        for (int i = 0; i < B; i++)
        {
            double f = (i + 1.) / B;
            double z = c[i] * (x0 + f * (x1 - x0)) - s[i] * (y0 + f * (y1 - y0));
            auto& y = out[2 * i + e];
            y += float((mix + f * (next - mix)) * (z - y));
        }
        level[e] = amp;
        angle[e] = std::remainder(end, 6.283185307179586);
    }
    phase = std::remainder(phase + B * w, 6.283185307179586);
    mix = next;
}

void Room::Fine32::lookup(const VirtualRoomBank& bank, Edge& dst, Pose p, int ear, int lanes) const noexcept
{
    double row = clamp((p.el + 90.) * (bank.rows - 1) / 180., 0., double(bank.rows - 1));
    int j = min(int(row), bank.rows - 2);
    double frac = p.az / 360. - floor(p.az / 360.);
    const VirtualRoomBank::Cell* ptr[16];
    float g[16];
    int used = 0;
    for (int a = 0; a < 2; ++a)
    {
        int n = bank.offset[j + a + 1] - bank.offset[j + a];
        double t = frac * n;
        int i = min(int(t), n - 1);
        for (int b = 0; b < 2; ++b)
        {
            const auto& st = bank.map[bank.offset[j + a] + (i + b) % n];
            float w = float((a ? row - j : 1. - (row - j)) * (b ? t - i : 1. - (t - i)));
            for (int l = 0; l < 4; ++l)
            {
                float weight = st.weight[l] * w;
                if (weight == 0)
                    continue;
                auto cell = bank.cells + st.id[l];
                int u = 0;
                while (u < used && ptr[u] != cell)
                    ++u;
                if (u == used)
                {
                    ptr[used] = cell;
                    g[used++] = weight;
                }
                else
                    g[u] += weight;
            }
        }
    }

    if (ear < 0)
    {
        for (int e = 0; e < 2; ++e)
        {
            float d = 0;
            for (int i = 0; i < used; ++i)
                d += ptr[i]->delay[e] * g[i];
            dst.d[e] = d;
        }
        return;
    }
#ifdef XTC_ROOM_SIMD
    if (lanes == 8)
        return expandAvx2(dst.h[ear], ptr, g, used, ear);
    if (lanes == 16)
        return expand(dst.h[ear], ptr, g, used, ear);
#else
    (void)lanes;
#endif
    std::fill_n(dst.h[ear], T, 0.f);
    for (int i = 0; i < used; ++i)
        for (int k = 0; k < T; ++k)
            dst.h[ear][k] += decoded[ptr[i]->h[ear][k]] * g[i];
}

float Room::Fine32::delayed(const VirtualRoomBank& bank, int ear, float delay, int lanes) const noexcept
{
    float x = 2 * delay;
    int k = int(x);
    float t = x - k;
    const float w[] = {-t * (1 - t) * (2 - t) / 6, (1 + t) * (1 - t) * (2 - t) / 2, (1 + t) * t * (2 - t) / 2,
                       -(1 + t) * t * (1 - t) / 6};
    // Even branch of this halfband filter is a single central tap.
    int even = (k - 1) & 1;
    unsigned u = pos - unsigned((k + even - 1) / 2);
    float y = bank.centre * (w[even] * history[ear][u & 127u] + w[even + 2] * history[ear][(u - 1) & 127u]);
    int a = 1 - even;
    // Mirrored history gives two contiguous windows (lag decreases with i).
    unsigned first = (pos - unsigned((k + a - 1 + 63 - 32) / 2) - 1) & 127u;
    const float* q = history[ear] + first;

#ifdef XTC_ROOM_SIMD
    if (lanes >= 8)
        return halfbandOdd(q, bank.odd, y, w[a], w[a + 2]);
#else
    (void)lanes;
#endif
    float x0 = 0, x1 = 0;
    for (int i = 0; i < 32; ++i)
    {
        x0 += bank.odd[i] * q[i + 1];
        x1 += bank.odd[i] * q[i];
    }
    return y + w[a] * x0 + w[a + 2] * x1;
}
void Room::Fine32::fetch(const VirtualRoomBank& bank, Edge& dst, Pose now, Pose before, int lanes) noexcept
{
    const double az = limit(wrap(now.az - before.az)), el = limit(now.el - before.el);
    velocity.az = primed ? .3 * velocity.az + .7 * az : az;
    velocity.el = primed ? .3 * velocity.el + .7 * el : el;
    primed = true;
    // Keep physical timing at the observation, predict the aligned body per ear.
    lookup(bank, dst, now, -1, lanes);
    for (int ear = 0; ear < 2; ++ear)
    {
        double steps = dst.d[ear] / 32.;
        lookup(bank, dst, {now.az + steps * velocity.az, clamp(now.el + steps * velocity.el, -90., 90.)}, ear,
               lanes);
    }
}

void Room::Fine32::render(const VirtualRoomBank& bank, const Pose* p, const float (*in)[B], float* stereo,
                          int lanes) noexcept
{
    for (int e = 0; e < 2; ++e)
        std::memcpy(input[e] + T, in[e], sizeof(in[e]));
    if (!primed)
        fetch(bank, edge[0], p[0], {2 * p[0].az - p[1].az, 2 * p[0].el - p[1].el}, lanes);
    for (int j = 0; j < 4; ++j)
    {
        Edge& a = edge[j & 1];
        Edge& b = edge[1 - (j & 1)];
        fetch(bank, b, p[j + 1], p[j], lanes);
        float values[2][32];
        for (int e = 0; e < 2; ++e)
            filter<T, 32>(input[e] + 32 * j + 1, a.h[e], b.h[e], values[e], 1, lanes);
        for (int i = 0; i < 32; ++i, ++pos)
        {
            const unsigned k = pos & 127u;
            const float f = float(i) / 32;
            for (int e = 0; e < 2; ++e)
            {
                history[e][k] = history[e][k + 128] = values[e][i];
                stereo[2 * (32 * j + i) + e] = delayed(bank, e, (1 - f) * a.d[e] + f * b.d[e], lanes);
            }
        }
    }
    for (auto& x : input)
        std::memmove(x, x + B, T * sizeof(float));
}

bool Room::prepare(double rate, int block, int count) noexcept
{
    if (rate != sampleRateHz || block != B || count < 1 || count > C)
        return false;
    lanes = vectorWidth();
    sources = count;
    bank = {};
    buildRoom();
    constexpr double rates[] = {310, 650, 1200, 2500};
    for (int k = 0; k < 4; ++k)
        poles[k] = float(std::exp(-2 * pi * rates[k] / sampleRateHz));
    reset();
    return true;
}

bool Room::setBank(const VirtualRoomBank& data) noexcept
{
    if (!sources || !data.cells)
        return false;
    bank = data;
    reset();
    return true;
}

void Room::reset() noexcept
{
    configured = positioned = false;
    head = 0;
    tracker = {};
    previousSend = roomSend = 0;
    for (auto& v : wall)
        v = {};
    for (auto& v : fine)
        v = {};
    for (auto& v : voice)
        v = {};
    fdn = {};
    balance = {};
    diffuser = {};
    carrier = {};
    for (int j = 0; j < 8; ++j)
        fdn.gain[j] = float(std::pow(10., -3. * fdnLengths[j] / (sampleRateHz * .42)));
    std::memset(history, 0, sizeof history);
}

bool Room::setConfig(const Config& cfg) noexcept
{
    if (!bank.cells || configured)
        return false;
    const double d = isfinite(cfg.distanceMetres) ? clamp(cfg.distanceMetres, .3, 3.) : 2.;
    previousSend = roomSend;
    roomSend = float(std::pow(2. / d, .92));
    if (!positioned)
        previousSend = roomSend;
    positioned = true;
    poses[0] = tracker.ready ? tracker.p : tracker.step(cfg.sensors[0]);
    for (int i = 1; i <= 4; ++i)
        poses[i] = tracker.step(cfg.sensors[i]);
    if (bank.balance)
        balance.update(*bank.balance, poses[4], d);
    const double yaw = poses[4].az * posePi / 180.;
    for (int j = 0; j < sources; ++j)
    {
        const Vec v = directions[j];
        voice[j].setTarget(*bank.distance, d, clamp(v.y * std::cos(yaw) - v.x * std::sin(yaw), -1., 1.));
    }
    configured = true;
    return true;
}

void Room::reflect() noexcept
{
    for (int j = 0; j < sources; ++j)
    {
        for (int i = 0; i < B; ++i)
        {
            const float send = previousSend + (roomSend - previousSend) * ((i + 1.f) / B);
            history[j][head + i] = wall[j].tick(bus[j][i]) * send * (bank.balance ? balance.send(j, i) : 1.f);
        }
        // Mirror the first block for contiguous fractional reads across wrap.
        if (!head)
            std::memcpy(history[j] + D, history[j], B * sizeof(float));
    }
    for (int k = 0; k < sources * 24; ++k)
    {
        const Tap& tap = taps[k];
        const int delay = int(tap.delay);
        const float f = tap.delay - delay;
        const float* read = history[tap.source] + ((head - delay - 1) & (D - 1));
        float* out = bus[tap.bus];
        const float g0 = tap.gain * f, g1 = tap.gain * (1 - f);
        for (int i = 0; i < B; ++i)
            out[i] += read[i] * g0 + read[i + 1] * g1;
    }
    for (int i = 0; i < B; ++i)
    {
        float sum = 0;
        for (int j = 0; j < sources; ++j)
            sum += history[j][(head + i - 960) & (D - 1)];
        fdn.tick(sum, bus + C, i);
    }
    head = (head + B) & (D - 1);
}

bool Room::process(const float* const* inputs, float* stereo) noexcept
{
    if (!configured || !inputs || !stereo)
        return false;
    configured = false;
    for (int j = 0; j < sources; ++j)
    {
        if (inputs[j])
            copyFiniteSamples(bus[j], inputs[j], B);
        else
            std::fill_n(bus[j], B, 0.f);
    }
    std::memset(bus + sources, 0, (N - sources) * sizeof bus[0]);
    reflect();
    diffuser.process(bus, paired);
    std::fill_n(stereo, 2 * B, 0.f);
    double ca[5], sa[5], cb[5], sb[5];
    for (int i = 0; i <= 4; ++i)
    {
        const double yaw = poses[i].az * posePi / 180., pitch = poses[i].el * posePi / 180.;
        ca[i] = std::cos(yaw);
        sa[i] = std::sin(yaw);
        cb[i] = std::cos(pitch);
        sb[i] = std::sin(pitch);
    }
    for (int j = 0; j < N; ++j)
    {
        if (j >= sources && j < C)
            continue;
        Pose relative[5];
        const Vec v = directions[j];
        for (int i = 0; i <= 4; ++i)
        {
            const double front = v.x * ca[i] + v.y * sa[i], left = v.y * ca[i] - v.x * sa[i];
            const double f = front * cb[i] + v.z * sb[i], up = v.z * cb[i] - front * sb[i];
            relative[i] = {std::atan2(left, f) * 180. / posePi,
                           std::atan2(up, std::hypot(f, left)) * 180. / posePi};
        }
        float tmp[2 * B];
        fine[j].render(bank, relative, paired[j], tmp, lanes);
        if (j < C)
        {
            voice[j].process(tmp, poles);
            if (bank.balance)
                balance.apply(tmp, j, lanes);
        }
        for (int i = 0; i < 2 * B; ++i)
            stereo[i] += .25f * tmp[i];
    }
    carrier.process(bus, sources, stereo);
    return true;
}

#ifdef XTC_ROOM_SIMD
#pragma float_control(pop)
#undef XTC_ROOM_SIMD
#endif
} // namespace xtc::spatial
