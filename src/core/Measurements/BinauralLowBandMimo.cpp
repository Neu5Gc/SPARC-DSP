#include "BinauralLowBandMimo.h"
#include "BinauralMimoMetrics.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <limits>
#include <map>
#include <numbers>
#include <span>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace acoustic {
double exactQuadraticPositiveUpperRoot(double a, double b, double c) {
    constexpr double inf = std::numeric_limits<double>::infinity();
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) || c > 0) return 0;
    if (a == 0) return b > 0 ? -c/b : inf;
    if (c == 0) {
        if (b > 0 || (b == 0 && a > 0)) return 0;
        return a > 0 ? -b/a : inf;
    }
    if (a < 0 && b <= 0) return inf;
    // Substitute x = 2^s y before scaling. A single common exponent can
    // otherwise erase the constant even when the smaller root is normal.
    const int ea = std::ilogb(a), ec = std::ilogb(c);
    const int s = int(std::floor(.5*(ec-ea)));
    const int eb = b == 0 ? -10000 : std::ilogb(b)+s-ec;
    if (eb > 500) return b > 0 ? -c/b : -b/a;
    a = std::scalbn(a, 2*s-ec);
    b = eb < -500 ? 0 : std::scalbn(b, s-ec);
    c = std::scalbn(c, -ec);
    const double d = std::fma(-4*a, c, b*b);
    if (a < 0 && d <= 0) return inf; // Touching a maximum does not leave feasibility.
    const double root = std::sqrt(std::max(0., d));
    return std::scalbn(b >= 0 ? -2*c/(b+root) : (root-b)/(2*a), s);
}

namespace {
using namespace mimo_detail;
using Vec = std::vector<double>;
using Matrix = std::vector<Vec>;
using Settings = BinauralLowBandMimoSettings;
using Channels = std::vector<BinauralMimoChannel>;
using Result = BinauralLowBandMimoResult;
using Complex = std::complex<double>;
constexpr double pi = std::numbers::pi;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Cancelled : std::runtime_error { Cancelled() : runtime_error("MIMO design cancelled.") {} };

// The caller's callback only ever runs on the caller's thread. Once it asks to
// stop, every thread sees that at its next poll.
class Cancel {
    const std::function<bool()>& callback;
    const std::thread::id owner = std::this_thread::get_id();
    mutable std::atomic<bool> stopped{false};
public:
    explicit Cancel(const std::function<bool()>& f) : callback(f) {}
    bool requested() const {
        if (!stopped && callback && std::this_thread::get_id() == owner && callback()) stopped = true;
        return stopped;
    }
};
void poll(const Cancel& cancel) { if (cancel.requested()) throw Cancelled(); }

// Leave half of the processors to the application, which may be playing audio.
size_t workerLimit() { return std::clamp<size_t>(std::thread::hardware_concurrency()/2, 1, 8); }

// Run independent tasks, on this thread too. Tasks start in order, so that the
// error reported is the one a plain loop would have met first.
template <class Task>
void parallelFor(size_t count, const Cancel& cancel, const Task& task, size_t workers = workerLimit()) {
    std::atomic<size_t> next{0};
    std::vector<std::exception_ptr> errors(count);
    const auto work = [&] {
        for (size_t i; (i = next++) < count;) {
            try { task(i); }
            catch (...) { errors[i] = std::current_exception(); next = count; }
        }
    };
    std::vector<std::future<void>> threads; // Each joins when destroyed
    try {
        for (size_t i = 1; i < std::min(workers, count); ++i)
            threads.push_back(std::async(std::launch::async, work));
    } catch (const std::system_error&) {} // Continue with the threads there are.
    work();
    for (const auto& t : threads)
        while (t.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) cancel.requested();
    for (const auto& e : errors) if (e) std::rethrow_exception(e);
}

void validateSettings(const Settings& s, double rate) {
    require(rate >= 8000 && rate <= 192000 && s.lowHz >= 5 && s.highHz > s.lowHz &&
            s.highHz <= 250 && s.earlyProtectMs >= 4 && s.earlyProtectMs <= 100 &&
            s.transitionMs > 0 && s.transitionMs <= 200 && s.targetLateT60Ms > 0 &&
            s.targetLateT60Ms <= 10000 && s.filterLengthMs > 0 && s.filterLengthMs <= 1000 &&
            s.analysisHorizonMs > s.earlyProtectMs && s.analysisHorizonMs <= 3000 &&
            s.regularization > 0 && s.regularization <= 1e6 &&
            s.smoothness >= 0 && s.smoothness <= 1e6 &&
            s.maxRowDriveDb >= 0 && s.maxRowDriveDb <= 60 &&
            s.directCap >= 1 && s.directCap <= 4096 &&
            s.solverMode >= SolverMode::Auto && s.solverMode <= SolverMode::ConjugateGradient,
            "Invalid MIMO rate, band, protection, decay, regularization, drive or solver.");
}

// Independent partial sums let the compiler vectorize without reordering a
// single chain of additions.
double dot(const double* a, const double* b, size_t n) {
    constexpr size_t lanes = 16;
    double sum[lanes]{};
    size_t i = 0;
    for (; i+lanes <= n; i += lanes)
        for (size_t l = 0; l < lanes; ++l) sum[l] += a[i+l]*b[i+l];
    for (size_t l = 0; i+l < n; ++l) sum[l] += a[i+l]*b[i+l];
    for (size_t half = lanes/2; half; half /= 2)
        for (size_t l = 0; l < half; ++l) sum[l] += sum[l+half];
    return sum[0];
}
double dot(const Vec& a, const Vec& b) { return dot(a.data(), b.data(), a.size()); }
void add(Vec& a, const Vec& b, double scale) {
    for (size_t i = 0; i < a.size(); ++i) a[i] += scale*b[i];
}

// Out-of-place radix-4 Stockham transform. One plan serves many transforms of
// the same length, on several threads.
class Transform {
    size_t n;
    Spectrum twiddle;
public:
    explicit Transform(size_t length) : n(length), twiddle(length) {
        // Products of two short tables are as accurate as direct evaluation.
        const size_t fine = std::bit_ceil(size_t(std::sqrt(double(n))));
        Spectrum low(fine);
        for (size_t k = 0; k < fine; ++k) low[k] = std::polar(1., -2*pi*k/n);
        for (size_t base = 0; base < n; base += fine) {
            const auto w = std::polar(1., -2*pi*base/n);
            for (size_t k = 0; k < std::min(fine, n-base); ++k)
                twiddle[base+k] = {w.real()*low[k].real()-w.imag()*low[k].imag(),
                                   w.real()*low[k].imag()+w.imag()*low[k].real()};
        }
    }
    size_t size() const { return n; }
    void operator()(Spectrum& data) const {
        Spectrum work(n);
        (*this)(data, work);
    }
    void operator()(Spectrum& data, Spectrum& work) const {
        // std::complex<double> may be accessed as double[2].
        auto* x = reinterpret_cast<double*>(data.data());
        auto* y = reinterpret_cast<double*>(work.data());
        const auto* w = reinterpret_cast<const double*>(twiddle.data());
        size_t length = n, s = 1;
        for (; length >= 4; length /= 4, s *= 4) {
            const size_t m = length/4;
            for (size_t p = 0; p < m; ++p) {
                const double *w1 = w+2*p*s, *w2 = w+4*p*s, *w3 = w+6*p*s;
                const double c1 = w1[0], s1 = w1[1], c2 = w2[0], s2 = w2[1], c3 = w3[0], s3 = w3[1];
                const double *a = x+2*s*p, *b = a+2*s*m, *c = b+2*s*m, *d = c+2*s*m;
                double *e = y+8*s*p, *f = e+2*s, *g = f+2*s, *h = g+2*s;
                for (size_t q = 0; q < 2*s; q += 2) {
                    const double pr = a[q]+c[q], pi_ = a[q+1]+c[q+1], mr = a[q]-c[q], mi = a[q+1]-c[q+1];
                    const double ur = b[q]+d[q], ui = b[q+1]+d[q+1], vr = b[q]-d[q], vi = b[q+1]-d[q+1];
                    const double fr = mr+vi, fi = mi-vr, gr = pr-ur, gi = pi_-ui, hr = mr-vi, hi = mi+vr;
                    e[q] = pr+ur;        e[q+1] = pi_+ui;
                    f[q] = c1*fr-s1*fi;  f[q+1] = c1*fi+s1*fr;
                    g[q] = c2*gr-s2*gi;  g[q+1] = c2*gi+s2*gr;
                    h[q] = c3*hr-s3*hi;  h[q+1] = c3*hi+s3*hr;
                }
            }
            std::swap(x, y);
        }
        if (length == 2) {
            for (size_t q = 0; q < 2*s; ++q) {
                const double a = x[q], b = x[q+2*s];
                y[q] = a+b;
                y[q+2*s] = a-b;
            }
            std::swap(x, y);
        }
        if (x != reinterpret_cast<double*>(data.data())) data.swap(work);
    }
};

// Transform two real sequences at once. visit(k, A[k], B[k]) for 0 <= k <= n/2.
template <class Visit>
void transformPair(const Transform& transform, std::span<const double> a, std::span<const double> b,
                   Spectrum& z, Spectrum& work, const Visit& visit) {
    const size_t n = transform.size();
    z.assign(n, 0.);
    for (size_t k = 0; k < a.size(); ++k) z[k].real(a[k]);
    for (size_t k = 0; k < b.size(); ++k) z[k].imag(b[k]);
    transform(z, work);
    for (size_t k = 0; k <= n/2; ++k) {
        const auto u = z[k], v = std::conj(z[(n-k)%n]);
        visit(k, .5*(u+v), Complex{.5*(u.imag()-v.imag()), -.5*(u.real()-v.real())});
    }
}

// Without the special cases for infinities that operator* has to provide.
inline Complex product(Complex a, Complex b) {
    return {a.real()*b.real()-a.imag()*b.imag(), a.real()*b.imag()+a.imag()*b.real()};
}

// sum f[k] exp(-j w k). Interleaved Horner recursions need not wait for each other.
Complex fourier(const Vec& f, double w) {
    constexpr size_t lanes = 16;
    const auto z = std::polar(1., -w), step = std::polar(1., -w*lanes);
    const double c = step.real(), s = step.imag();
    double re[lanes]{}, im[lanes]{};
    size_t begin = f.size()/lanes*lanes;
    for (size_t l = 0; begin+l < f.size(); ++l) re[l] = f[begin+l];
    while (begin) {
        begin -= lanes;
        for (size_t l = 0; l < lanes; ++l) {
            const double real = re[l]*c-im[l]*s+f[begin+l];
            im[l] = re[l]*s+im[l]*c;
            re[l] = real;
        }
    }
    Complex sum = 0;
    for (size_t l = lanes; l-- > 0;) sum = product(sum, z)+Complex{re[l], im[l]};
    return sum;
}

// The design matrix sqrt(W) A. Rows sample both ears on the lattice on which the
// coefficients are shifted, so that within an ear, entries depend only on row
// minus tap. Only the last, shorter cell of an ear can lie off the lattice.
struct Design {
    struct Ear {
        size_t row = 0, count = 0; // First row and number of lattice rows
        std::vector<Vec> sequence; // Per source: sequence[tap count-1 + row - tap]
        std::vector<Vec> last;     // Per source and tap, empty without such a row
    };
    size_t taps, columns;
    Vec weight; // Per row
    std::array<Ear, 2> ears;

    size_t rows() const { return weight.size(); }
    Matrix dense() const {
        Matrix a(columns, Vec(rows()));
        for (size_t i = 0; i < columns; ++i) for (const auto& ear : ears) {
            const size_t j = i/taps, k = i%taps;
            const double* v = ear.sequence[j].data()+taps-1-k;
            for (size_t r = 0; r < ear.count; ++r) a[i][ear.row+r] = weight[ear.row+r]*v[r];
            if (!ear.last.empty())
                a[i][ear.row+ear.count] = weight[ear.row+ear.count]*ear.last[j][k];
        }
        return a;
    }
    Vec multiply(const Vec& x) const {
        Vec y(rows()), reversed(taps);
        for (size_t j = 0; j < columns/taps; ++j) {
            std::reverse_copy(x.begin()+j*taps, x.begin()+(j+1)*taps, reversed.begin());
            for (const auto& ear : ears) {
                for (size_t r = 0; r < ear.count; ++r)
                    y[ear.row+r] += dot(ear.sequence[j].data()+r, reversed.data(), taps);
                if (!ear.last.empty())
                    y[ear.row+ear.count] += dot(ear.last[j].data(), x.data()+j*taps, taps);
            }
        }
        for (size_t r = 0; r < y.size(); ++r) y[r] *= weight[r];
        return y;
    }
    Vec transposeMultiply(Vec y) const {
        for (size_t r = 0; r < y.size(); ++r) y[r] *= weight[r];
        Vec x(columns);
        for (size_t i = 0; i < columns; ++i) for (const auto& ear : ears) {
            const size_t j = i/taps, k = i%taps;
            x[i] += dot(ear.sequence[j].data()+taps-1-k, y.data()+ear.row, ear.count);
            if (!ear.last.empty()) x[i] += ear.last[j][k]*y[ear.row+ear.count];
        }
        return x;
    }
    double squaredNorm(size_t column) const {
        double sum = 0;
        const size_t j = column/taps, k = column%taps;
        for (const auto& ear : ears) {
            const double* v = ear.sequence[j].data()+taps-1-k;
            for (size_t r = 0; r < ear.count; ++r) {
                const double a = weight[ear.row+r]*v[r];
                sum += a*a;
            }
            if (!ear.last.empty()) {
                const double a = weight[ear.row+ear.count]*ear.last[j][k];
                sum += a*a;
            }
        }
        return sum;
    }
};

// x -> A' W A x by circular convolution, with the left ear in the real part and
// the right ear in the imaginary part. Never forms the matrix.
class NormalOperator {
    const Design& design;
    const size_t sources, n;
    const Transform transform;
    std::vector<Spectrum> kernel;
    Spectrum sum, pair, work;
public:
    explicit NormalOperator(const Design& d)
        : design(d), sources(d.columns/d.taps),
          n(std::bit_ceil(std::max(d.ears[0].count, d.ears[1].count)+d.taps)), transform(n),
          kernel(sources, Spectrum(n)), sum(n), pair(n), work(n) {
        for (size_t j = 0; j < sources; ++j) {
            for (int e = 0; e < 2; ++e) {
                const auto& v = d.ears[e].sequence[j];
                for (size_t i = 0; i < v.size(); ++i) {
                    auto& z = kernel[j][(i+n+1-d.taps)%n];
                    if (e) z.imag(v[i]);
                    else z.real(v[i]);
                }
            }
            transform(kernel[j], work);
        }
    }
    Vec operator()(const Vec& x) {
        const size_t taps = design.taps;
        const auto part = [&](size_t j) {
            return j < sources ? std::span(x.data()+j*taps, taps) : std::span<const double>();
        };
        const Spectrum* h[2];
        const auto select = [&](size_t j) { h[0] = &kernel[j]; h[1] = &kernel[std::min(j+1, sources-1)]; };
        std::fill(sum.begin(), sum.end(), 0.);
        for (size_t j = 0; j < sources; j += 2) {
            select(j);
            transformPair(transform, part(j), part(j+1), pair, work, [&](size_t k, Complex a, Complex b) {
                sum[k] += product(a, (*h[0])[k])+product(b, (*h[1])[k]);
                if (k && k < n/2)
                    sum[n-k] += product(std::conj(a), (*h[0])[n-k])+product(std::conj(b), (*h[1])[n-k]);
            });
        }
        // Inverse transforms by conjugation. Apply W between the products.
        for (auto& z : sum) z = std::conj(z);
        transform(sum, work);
        const auto& ears = design.ears;
        for (size_t r = 0; r < n; ++r) {
            const auto weigh = [&](const Design::Ear& ear, double v) {
                if (r >= ear.count) return 0.;
                const double w = design.weight[ear.row+r];
                return w*w*v/double(n);
            };
            sum[r] = {weigh(ears[0], sum[r].real()), weigh(ears[1], -sum[r].imag())};
        }
        transform(sum, work);
        // The real part of each correlation, two sources per transform.
        Vec y(design.columns);
        for (size_t j = 0; j < sources; j += 2) {
            select(j);
            const auto real = [&](const Spectrum& kernels, size_t k) {
                const size_t l = (n-k)%n;
                return .5*(product(sum[k], std::conj(kernels[k]))+product(std::conj(sum[l]), kernels[l]));
            };
            for (size_t k = 0; k < n; ++k) {
                const auto a = real(*h[0], k), b = real(*h[1], k);
                pair[k] = {a.real()-b.imag(), -a.imag()-b.real()}; // conj(a+ib)
            }
            transform(pair, work);
            for (size_t k = 0; k < taps; ++k) {
                y[j*taps+k] = pair[k].real()/double(n);
                if (j+1 < sources) y[(j+1)*taps+k] = -pair[k].imag()/double(n);
            }
        }
        for (const auto& ear : ears) if (!ear.last.empty()) {
            double value = 0;
            for (size_t j = 0; j < sources; ++j) value += dot(ear.last[j].data(), x.data()+j*taps, taps);
            const double w = design.weight[ear.row+ear.count];
            for (size_t j = 0; j < sources; ++j)
                for (size_t k = 0; k < taps; ++k) y[j*taps+k] += w*w*value*ear.last[j][k];
        }
        return y;
    }
};

// Lambda is block pentadiagonal. D2 never spans a speaker boundary.
// Store and factor only its three lower diagonals.
struct Penalty {
    using Band = std::vector<std::array<double, 3>>;
    Band a, l;
    Penalty(int n, int taps, double ridge, double smooth) : a(n) {
        constexpr double d[] = {1, -2, 1};
        for (int i = 0; i < n; ++i) {
            a[i][0] += ridge;
            if (i%taps+2 >= taps) continue;
            for (int j = 0; j < 3; ++j)
                for (int k = 0; k <= j; ++k) a[i+j][j-k] += smooth*d[j]*d[k];
        }
        l = a;
        for (int i = 0; i < n; ++i) {
            if (i >= 2) l[i][2] /= l[i-2][0];
            if (i >= 1) l[i][1] = (l[i][1]-l[i][2]*l[i-1][1])/l[i-1][0];
            l[i][0] = std::sqrt(l[i][0]-l[i][1]*l[i][1]-l[i][2]*l[i][2]);
            require(l[i][0] > 0, "Singular regularization.");
        }
    }
    void accumulate(Vec& y, const Vec& x) const {
        for (size_t i = 0; i < a.size(); ++i) {
            y[i] += a[i][0]*x[i];
            for (size_t d = 1; d <= 2 && d <= i; ++d) {
                y[i] += a[i][d]*x[i-d];
                y[i-d] += a[i][d]*x[i];
            }
        }
    }
    void solve(Vec& x) const {
        for (size_t i = 0; i < l.size(); ++i) {
            for (size_t d = 1; d <= 2 && d <= i; ++d) x[i] -= l[i][d]*x[i-d];
            x[i] /= l[i][0];
        }
        for (size_t i = l.size(); i-- > 0;) {
            x[i] /= l[i][0];
            for (size_t d = 1; d <= 2 && d <= i; ++d) x[i-d] -= l[i][d]*x[i];
        }
    }
};

Vec cholesky(Matrix& a, Vec b, const Cancel& cancel) {
    for (size_t i = 0; i < a.size(); ++i) {
        poll(cancel);
        for (size_t j = 0; j <= i; ++j) {
            const double v = a[i][j]-dot(a[i].data(), a[j].data(), j);
            if (i == j) {
                require(v > 0, "MIMO normal matrix is not positive definite.");
                a[i][j] = std::sqrt(v);
            } else a[i][j] = v/a[j][j];
        }
        b[i] = (b[i]-dot(a[i].data(), b.data(), i))/a[i][i];
    }
    for (size_t i = b.size(); i-- > 0;) {
        b[i] /= a[i][i];
        for (size_t j = 0; j < i; ++j) b[j] -= a[i][j]*b[i];
    }
    return b;
}

// A and r already include sqrt(W). The dual identity below avoids the
// subtractive cancellation of two large Lambda^-1 terms.
Vec woodbury(const Design& design, Vec r, const Penalty& penalty, const Cancel& cancel, size_t workers) {
    const auto a = design.dense();
    Matrix gram(r.size(), Vec(r.size()));
    parallelFor(r.size(), cancel, [&](size_t task) {
        poll(cancel);
        const size_t i = r.size()-1-task; // Longest rows first
        Vec row(a.size());
        for (size_t j = 0; j < a.size(); ++j) row[j] = a[j][i];
        penalty.solve(row);
        gram[i][i] = 1;
        for (size_t j = 0; j < a.size(); ++j)
            for (size_t k = 0; k <= i; ++k) gram[i][k] += row[j]*a[j][k];
        r[i] = -r[i];
    }, workers);
    auto x = design.transposeMultiply(cholesky(gram, r, cancel));
    penalty.solve(x);
    return x;
}

Vec solve(const Design& a, const Vec& r, const Settings& s, BinauralMimoFit& fit,
          const Cancel& cancel, size_t workers) {
    const int m = fit.rows = int(r.size()), n = fit.columns = int(a.columns), taps = int(a.taps);
    fit.solverUsed = s.solverMode;
    if (s.solverMode == SolverMode::Auto)
        fit.solverUsed = std::min(m, n) > s.directCap ? SolverMode::ConjugateGradient :
                         n <= m ? SolverMode::Cholesky : SolverMode::Woodbury;
    Vec diagonal(n);
    for (int i = 0; i < n; ++i) diagonal[i] = a.squaredNorm(i);
    const double scale = std::accumulate(diagonal.begin(), diagonal.end(), 0.)/
                         std::max<std::ptrdiff_t>(1, std::count_if(diagonal.begin(), diagonal.end(),
                                                   [](double v){ return v > 0; }));
    Vec x(n), b = a.transposeMultiply(r);
    for (auto& v : b) v = -v;
    fit.constant = dot(r, r);
    const double b2 = dot(b, b);
    if (!b2) return x;
    fit.regularizationLambda = s.regularization*scale;
    Penalty penalty(n, taps, fit.regularizationLambda, s.smoothness*scale);
    auto residual = [&]() {
        auto v = b, y = a.transposeMultiply(a.multiply(x));
        penalty.accumulate(y, x);
        add(v, y, -1);
        return v;
    };
    if (fit.solverUsed == SolverMode::Cholesky) {
        require(n <= 4096, "Forced primal matrix exceeds direct memory budget.");
        const auto dense = a.dense();
        Matrix gram(n, Vec(n));
        parallelFor(n, cancel, [&](size_t row) {
            poll(cancel);
            const int i = n-1-int(row); // Longest rows first
            for (int j = 0; j <= i; ++j)
                gram[i][j] = dot(dense[i], dense[j]) + (i-j <= 2 ? penalty.a[i][i-j] : 0.);
        }, workers);
        x = cholesky(gram, b, cancel);
    } else if (fit.solverUsed == SolverMode::Woodbury) {
        require(m <= 4096, "Forced dual matrix exceeds direct memory budget.");
        x = woodbury(a, r, penalty, cancel, workers);
    } else {
        for (int i = 0; i < n; ++i) diagonal[i] += penalty.a[i][0];
        Vec v = b, direction(n);
        NormalOperator normal(a);
        double previous = 0;
        for (int it = 1; it <= 4*n+64; ++it) {
            poll(cancel);
            Vec z(n);
            for (int i = 0; i < n; ++i) z[i] = v[i]/diagonal[i];
            const double rho = dot(v, z), beta = previous ? rho/previous : 0;
            for (int i = 0; i < n; ++i) direction[i] = z[i]+beta*direction[i];
            auto prod = normal(direction);
            penalty.accumulate(prod, direction);
            const double step = rho/dot(direction, prod);
            add(x, direction, step);
            add(v, prod, -step);
            previous = rho;
            fit.cgIterations = it;
            if (dot(v, v) <= 1e-22*b2) {
                v = residual(); // Test the true residual, not just the recurrence.
                if (dot(v, v) <= 1e-20*b2) break;
                previous = 0;
            }
        }
    }
    auto v = residual();
    fit.relativeResidual = std::sqrt(dot(v, v)/b2);
    require(fit.relativeResidual <= (fit.cgIterations ? 1e-10 : 1e-7), "MIMO solve did not converge.");
    const auto y = a.multiply(x);
    fit.linear = 2*dot(r, y);
    fit.quadratic = dot(y, y);
    // Convex J: bounding the slope at one proves monotonicity on [0,1].
    require(fit.linear+2*fit.quadratic <= 1e-10*fit.constant, "Non-monotone MIMO residual.");
    return x;
}

struct Source {
    std::array<int, 2> onset{}, end{};
    std::array<bool, 2> converged{}, horizonLimited{};
    std::array<Vec, 2> filtered, column;
};
struct Train {
    int shift = 1; // Strictly proper even if the support arrives much later.
    Vec x;
};
using Trains = std::vector<std::vector<Train>>;

// Allow for roundoff in converting milliseconds to samples and adding the
// direct arrival. Keep the tolerance relative to the endpoint in samples.
double sampleRoundoff(double end) {
    return 4*std::numeric_limits<double>::epsilon()*end;
}

Source prepare(const BinauralMimoChannel& c, double rate, const Settings& s) {
    Source src;
    for (int e = 0; e < 2; ++e) {
        const auto& v = c.ears[e];
        // No threshold: even background or quantisation preceding the peak
        // counts as causal support. Absolute times are never re-zeroed.
        src.onset[e] = int(std::find_if(v.begin(), v.end(), [](float x){ return x != 0; })-v.begin());
        auto estimate = estimateLundebyCrossover(v, rate, s.lowHz, s.highHz);
        const double horizon = c.directSamples[e]+rate*s.analysisHorizonMs/1000;
        // Restore the integer sample count before comparing the fractional
        // horizon. Only a strictly earlier horizon truncates a measured decay.
        double available = std::round(estimate.observedSupportSeconds*rate);
        src.converged[e] = estimate.converged;
        if (estimate.converged) available = std::min(available, estimate.crossoverSeconds*rate);
        const double end = std::min(horizon, available);
        const double tolerance = sampleRoundoff(end);
        src.horizonLimited[e] = horizon + tolerance < available;
        src.end[e] = int(std::floor(end + tolerance));
    }
    return src;
}

void fitPrimary(size_t p, const Channels& channels, const std::vector<Source>& sources,
                const std::vector<size_t>& active, Trains& trains, Result& out,
                double rate, const Settings& s, const Cancel& cancel, size_t workers) {
    const int stride = out.stride;
    const int taps = int(std::ceil(s.filterLengthMs*rate/(1000*stride)));
    auto& fit = out.fits[p];
    std::array<double, 2> protectedEnd;
    for (int e = 0; e < 2; ++e) {
        protectedEnd[e] = channels[p].directSamples[e]+rate*s.earlyProtectMs/1000;
        fit.analysisEndSeconds[e] = sources[p].end[e]/rate;
        fit.lundebyConverged[e] = sources[p].converged[e];
    }
    for (auto j : active) {
        auto& t = trains[j][p];
        for (int e = 0; e < 2; ++e)
            t.shift = std::max(t.shift, int(std::floor(protectedEnd[e]))+1-sources[j].onset[e]);
    }
    // Finite quadrature on the shift lattice. Each row is an exact full-rate
    // sample (including the final fractional cell), not a resampled IR.
    Design a{size_t(taps), active.size()*taps, {}, {}};
    Vec r;
    for (int e = 0; e < 2; ++e) {
        auto& ear = a.ears[e];
        ear.row = r.size();
        const int first = int(protectedEnd[e])+1, end = sources[p].end[e];
        for (int start = first; start < end; start += stride) {
            const int width = std::min(stride, end-start), time = start+width/2;
            const double ms = (time-protectedEnd[e])*1000/rate;
            // Give late samples full weight, while retaining a nonzero cost
            // on the first reflections during the handover to the late field.
            const double w = std::sqrt(double(width)/stride)*(.2+.8*std::min(ms/80., 1.));
            const double blend = .5-.5*std::cos(std::numbers::pi*std::min(1., ms/s.transitionMs));
            const double loss = -std::expm1(-std::log(1000.)*ms/s.targetLateT60Ms);
            a.weight.push_back(w);
            r.push_back(w*blend*loss*sources[p].filtered[e][time]);
            ear.count += width == stride;
        }
        const bool shorter = r.size() > ear.row+ear.count;
        const int lastTime = first+int(ear.count)*stride+(end-first-int(ear.count)*stride)/2;
        for (auto j : active) {
            const auto& column = sources[j].column[e];
            const int shift = trains[j][p].shift;
            const auto at = [&](int n) { return n >= 0 && n < int(column.size()) ? column[n] : 0.; };
            Vec sequence(ear.count+taps-1);
            for (size_t i = 0; i < sequence.size(); ++i)
                sequence[i] = at(first+stride/2-shift+(int(i)-taps+1)*stride);
            ear.sequence.push_back(std::move(sequence));
            if (!shorter) continue;
            Vec last(taps);
            for (int k = 0; k < taps; ++k) last[k] = at(lastTime-shift-k*stride);
            ear.last.push_back(std::move(last));
        }
    }
    if (r.empty()) return;
    require(a.columns*a.rows() <= 64000000, "MIMO design matrix exceeds memory budget.");
    poll(cancel);
    auto x = solve(a, r, s, fit, cancel, workers);
    for (size_t j = 0; j < active.size(); ++j)
        trains[active[j]][p].x.assign(x.begin()+j*taps, x.begin()+(j+1)*taps);
}

struct Drive {
    std::complex<double> self{}, sum{};
    double others = 0, power = 0;
    double bound(double g) const {
        const double c = (1-g)*(1+g), u = self.real();
        return std::min({1., others > 0 ? g/others : 1.,
            exactQuadraticPositiveUpperRoot(std::norm(self)-others*others, 2*(u+g*others), c),
            exactQuadraticPositiveUpperRoot(std::norm(sum), 2*sum.real(), c),
            exactQuadraticPositiveUpperRoot(power, 2*u, c)});
    }
};

using View = std::span<const Complex>;

Complex determinant(std::array<Complex, 256>& a, size_t m) {
    Complex det = 1;
    for (size_t k = 0; k < m; ++k) {
        size_t pivot = k;
        for (size_t j = k+1; j < m; ++j)
            if (std::norm(a[j*m+k]) > std::norm(a[pivot*m+k])) pivot = j;
        if (a[pivot*m+k] == Complex{}) return 0;
        if (pivot != k) {
            for (size_t j = k; j < m; ++j) std::swap(a[k*m+j], a[pivot*m+j]);
            det = -det;
        }
        det *= a[k*m+k];
        for (size_t j = k+1; j < m; ++j) {
            const auto ratio = a[j*m+k]/a[k*m+k];
            for (size_t l = k+1; l < m; ++l) a[j*m+l] -= ratio*a[k*m+l];
        }
    }
    return det;
}

// The Fourier polynomial on [u,v] differs from its chord by at most
// (v-u)^2/8 * sup |F''|, with sup |F''| <= sum n^2 |f[n]|.
// This second-derivative bound contracts by four on each subdivision.
// All bounds use the actual finite, full-rate taps returned to the caller.
struct Certificate {
    using Cell = std::array<Complex, 256>;
    const std::vector<size_t>& active;
    Result& out;
    const Cancel& cancel;
    const size_t m, n;
    const double step;
    std::vector<Spectrum> grid; // m*m paths, bins 0..n/2
    std::vector<Vec> norm;      // m rows, L1 norm at those bins
    std::array<double, 16> curvature{};
    std::map<double, Spectrum> extra;
    Cell scratch;
    double guard = 1e-11;

    Certificate(const std::vector<size_t>& indices, Result& result, const Cancel& stop)
        : active(indices), out(result), cancel(stop), m(active.size()), n(out.driveFftSize),
          step(2*pi/n), grid(m*m, Spectrum(n/2+1)), norm(m, Vec(n/2+1)) {
        const Transform transform(n);
        const Vec none;
        const auto filter = [&](size_t i) -> const Vec& {
            return i < m*m ? out.deltaFilters[active[i/m]][active[i%m]] : none;
        };
        parallelFor((m*m+1)/2, cancel, [&](size_t i) {
            poll(cancel);
            const auto &a = filter(2*i), &b = filter(2*i+1);
            if (a.empty() && b.empty()) return;
            auto* first = grid[2*i].data();
            auto* second = 2*i+1 < m*m ? grid[2*i+1].data() : nullptr;
            Spectrum z, work(n);
            transformPair(transform, a, b, z, work, [=](size_t k, Complex u, Complex v) {
                first[k] = u;
                if (second) second[k] = v;
            });
        });
        for (size_t j = 0; j < m; ++j) {
            double sum = 0;
            for (size_t p = 0; p < m; ++p) {
                const auto& f = filter(j*m+p);
                for (size_t k = 0; k < f.size(); ++k) {
                    sum += std::abs(f[k]);
                    curvature[j] += std::abs(f[k])*(k*step)*(k*step)/8;
                }
                const auto& z = grid[j*m+p];
                for (size_t k = 0; k <= n/2; ++k)
                    norm[j][k] += std::sqrt(z[k].real()*z[k].real()+z[k].imag()*z[k].imag());
            }
            guard = std::max(guard, 1e-11*(1+sum));
            curvature[j] *= 1+1e-9;
        }
    }

    View bin(size_t k, Cell& cell) const {
        for (size_t i = 0; i < m*m; ++i) cell[i] = grid[i][k];
        return {cell.data(), m*m};
    }
    View midpoint(double k) {
        auto [it, inserted] = extra.try_emplace(k);
        auto& values = it->second;
        if (inserted) {
            poll(cancel);
            for (auto j : active) for (auto p : active)
                values.push_back(fourier(out.deltaFilters[j][p], step*k));
        }
        return values;
    }
    Drive row(View z, size_t j) const {
        Drive d;
        for (size_t p = 0; p < m; ++p) {
            const auto v = z[j*m+p];
            d.sum += v;
            d.power += std::norm(v);
            if (p == j) d.self = v;
            else d.others += std::abs(v);
        }
        return d;
    }

    // Convexity bounds the row L1 norm on the chord by its larger endpoint.
    // Its interpolation error can be charged as one extra off-diagonal drive.
    // L1 also dominates both equal phase and RSS, including between bins.
    void refineDrive(double k, double width, View left, View right, size_t j, double g) {
        auto a = row(left, j), b = row(right, j);
        const double error = curvature[j]*width*width;
        auto& alpha = out.analyticAlphaBound;
        const auto upper = [&](const Drive& d) {
            return std::abs(1.+alpha*d.self)+alpha*(d.others+error);
        };
        if (std::max(upper(a), upper(b)) <= g) return;
        if (alpha*error < 1e-8) {
            a.others += error;
            b.others += error;
            alpha = std::min({alpha, a.bound(g), b.bound(g)});
            return;
        }
        const double half = width/2;
        const auto mid = midpoint(k+half);
        alpha = std::min(alpha, row(mid, j).bound(g));
        refineDrive(k, half, left, mid, j, g);
        refineDrive(k+half, half, mid, right, j, g);
    }
    void limitDrive(double gain) {
        auto& alpha = out.analyticAlphaBound;
        if (gain <= 1+guard) { alpha = 0; return; }
        const double g = gain-guard;
        // Every drive measure is convex in alpha, one at alpha = 0 and at most
        // 1+alpha*norm. Rows within the limit by that bound, with a margin for
        // roundoff, cannot reduce alpha now or after it has been reduced further.
        const double margin = g-1-1e-12;
        Cell a, b;
        for (size_t j = 0; j < m; ++j) {
            poll(cancel);
            for (size_t k = 0; k <= n/2; ++k)
                if (alpha*norm[j][k] > margin) alpha = std::min(alpha, row(bin(k, a), j).bound(g));
        }
        for (size_t k = 0; k < n/2; ++k)
            for (size_t j = 0; j < m; ++j)
                if (alpha*(std::max(norm[j][k], norm[j][k+1])+curvature[j]) > margin)
                    refineDrive(k, 1, bin(k, a), bin(k+1, b), j, g);
    }

    static constexpr size_t bandSize = 256;
    Vec bands; // Largest spread in each band
    double spread(size_t k) const {
        double sum = 0;
        for (size_t j = 0; j < m; ++j) sum += std::max(norm[j][k], norm[j][k+1]);
        return sum;
    }

    // Last entry is the determinant. For a real causal matrix, the other
    // half circle is its conjugate, so winding = half-circle phase / pi.
    using Values = std::array<Complex, 17>;
    struct Phase {
        double alpha, diagonal = 1, det = 1;
        std::array<double, 17> angle{};
    };
    Values evaluate(View z, double alpha) {
        Values values{};
        auto& a = scratch; // Clearing 4 kB per bin would cost more than a small determinant.
        for (size_t i = 0; i < m*m; ++i) a[i] = alpha*z[i];
        for (size_t j = 0; j < m; ++j) values[j] = (a[j*m+j] += 1.);
        values[m] = determinant(a, m);
        return values;
    }

    // Hadamard + multilinearity. Interpolating the matrix instead of its
    // rows' true paths costs at most prod(R+E)-prod(R) in determinant.
    // For the interpolated matrix the second derivative replaces two rows
    // by their endpoint differences. Track the degree-two coefficient of
    // prod(R_i+t*D_i) so its chord error is bounded by coefficient/4.
    double detError(View a, View b, double alpha, double width) const {
        double base = 1, inflated = 1, first = 0, second = 0;
        for (size_t j = 0; j < m; ++j) {
            double l = 0, r = 0, diff = 0;
            for (size_t p = 0; p < m; ++p) {
                const double id = j == p ? 1 : 0;
                const auto u = id+alpha*a[j*m+p], v = id+alpha*b[j*m+p];
                l += std::norm(u); r += std::norm(v); diff += std::norm(u-v);
            }
            const double radius = std::sqrt(std::max(l, r)), d = std::sqrt(diff);
            second = second*radius+first*d;
            first = first*radius+base*d;
            base *= radius;
            inflated *= radius+alpha*curvature[j]*width*width+guard;
        }
        return inflated-base+second/4+guard;
    }

    bool interval(Phase& state, double k, double width, View a, View b,
                  const Values& left, const Values& right) {
        double diagonal = 1, det = 1;
        for (size_t j = 0; j <= m; ++j) {
            const auto u = left[j], v = right[j], d = v-u;
            if (std::min(std::abs(u), std::abs(v)) < .05) return false;
            const double t = d == Complex{} ? 0 :
                std::clamp(-std::real(u*std::conj(d))/std::norm(d), 0., 1.);
            const double distance = std::abs(u+t*d);
            const double error = j == m ? detError(a, b, state.alpha, width) :
                                 state.alpha*curvature[j]*width*width+guard;
            // The whole path lies in a nonzero convex tube around the
            // chord. Its phase increment is therefore the principal one.
            if (distance-error < .05 || std::real(v*std::conj(u)) <= 0) {
                if (width < 1e-8) return false;
                const double half = width/2;
                const auto z = midpoint(k+half);
                const auto mid = evaluate(z, state.alpha);
                return interval(state, k, half, a, z, left, mid) &&
                       interval(state, k+half, half, z, b, mid, right);
            }
            double& minimum = j == m ? det : diagonal;
            minimum = std::min(minimum, distance-error);
        }
        state.diagonal = std::min(state.diagonal, diagonal);
        state.det = std::min(state.det, det);
        turn(state, left, right);
        return true;
    }
    void turn(Phase& state, const Values& left, const Values& right) const {
        for (size_t j = 0; j <= m; ++j)
            state.angle[j] += std::arg(right[j]*std::conj(left[j]));
    }

    // Let r_j bound alpha times the row norms at both ends of an interval, e_j
    // the errors charged there and x = sum r_j+e_j. All matrix entries, their
    // chords and |det-1| <= prod(1+r_j)-1 then give, with detError(),
    //   distance-error >= 2 - prod(1+r_j+e_j) - prod(1+r_j)*(sum r_j)^2/2 - guard
    //                  >= 2 - exp(x)*(1+x*x/2) - guard.
    // For x <= 1/2 the values are also within 45 degrees of the real axis.
    bool negligible(const Phase& state, double x, double& known) const {
        if (x <= known) return true;
        if (x > .5 || 2-std::exp(x)*(1+x*x/2)-guard-1e-12 < std::max(state.diagonal, state.det)) return false;
        known = x; // Both minima only decrease.
        return true;
    }

    bool minimumPhase(double alpha) {
        Phase phase{alpha};
        // Bands of intervals share a bound, so that the stopband takes no time.
        double error = m*guard, known = -1;
        for (size_t j = 0; j < m; ++j) error += alpha*curvature[j];
        Cell cells[2];
        auto left = evaluate(bin(0, cells[0]), alpha);
        size_t at = 0; // left belongs to this bin
        for (size_t block = 0; block < bands.size(); ++block) {
            if (!(block%16)) poll(cancel);
            if (negligible(phase, alpha*bands[block]+error, known)) continue;
            for (size_t k = block*bandSize; k < std::min(n/2, (block+1)*bandSize); ++k) {
                if (negligible(phase, alpha*spread(k)+error, known)) continue;
                const auto a = bin(k, cells[0]), b = bin(k+1, cells[1]);
                if (at != k) {
                    const auto next = evaluate(a, alpha);
                    turn(phase, left, next);
                    left = next;
                }
                const auto right = evaluate(b, alpha);
                if (!interval(phase, k, 1, a, b, left, right)) return false;
                left = right;
                at = k+1;
            }
        }
        if (at != n/2) turn(phase, left, evaluate(bin(n/2, cells[0]), alpha));
        for (size_t j = 0; j <= m; ++j)
            if (std::abs(phase.angle[j]/pi) > 1e-6) return false;
        out.minDiagonalModulus = phase.diagonal;
        out.minDeterminantModulus = phase.det;
        return true;
    }

    void apply(double gain) {
        limitDrive(gain);
        out.clampedByHeadroom = out.analyticAlphaBound < 1;
        double alpha = out.analyticAlphaBound;
        bands.assign((n/2+bandSize-1)/bandSize, 0);
        for (size_t k = 0; k < n/2; ++k) bands[k/bandSize] = std::max(bands[k/bandSize], spread(k));
        if (alpha > 0 && !minimumPhase(alpha)) {
            out.clampedByMinimumPhase = true;
            double lo = 0, hi = alpha;
            // A diagonal moving towards the negative real axis can enter
            // the exclusion disk. Solve for the first crossing without a
            // subtractive root, then certify the whole matrix at each step.
            for (size_t k = 0; k <= n/2; ++k) for (size_t j = 0; j < m; ++j) {
                const auto z = grid[j*m+j][k];
                if (z.real() >= 0) continue;
                const double c = 1-.05*.05, disc = z.real()*z.real()-c*std::norm(z);
                if (disc > 0) hi = std::min(hi, c/(-z.real()+std::sqrt(disc)));
            }
            while (hi-lo > 1e-12) {
                const double mid = (lo+hi)/2;
                if (minimumPhase(mid)) lo = mid;
                else hi = mid;
            }
            alpha = lo;
        }
        out.appliedAlpha = alpha;
        double coherent = 1, equal = 1, rss = 1;
        auto measure = [&](View z) {
            for (size_t j = 0; j < m; ++j) {
                const auto v = row(z, j);
                coherent = std::max(coherent, std::abs(1.+alpha*v.self)+alpha*v.others);
                equal = std::max(equal, std::abs(1.+alpha*v.sum));
                rss = std::max(rss, 1+2*alpha*v.self.real()+alpha*alpha*v.power);
            }
        };
        Cell cell;
        for (size_t k = 0; k <= n/2; ++k) {
            double bound = 0;
            for (size_t j = 0; j < m; ++j) bound = std::max(bound, norm[j][k]);
            bound = 1+alpha*bound; // on all three
            if (bound > std::min({coherent, equal, std::sqrt(rss)})) measure(bin(k, cell));
        }
        for (const auto& entry : extra) measure(entry.second);
        out.maxCoherentRowDriveDb = 20*std::log10(coherent);
        out.maxEqualPhaseRowDriveDb = 20*std::log10(equal);
        out.maxRssRowDriveDb = 10*std::log10(rss);
        require(std::max({coherent, equal, std::sqrt(rss)}) <= gain, "MIMO drive bound failed.");
        for (auto& row : out.deltaFilters) for (auto& f : row) {
            if (!alpha) f.clear();
            else for (auto& v : f) v *= alpha;
        }
    }
};

void makeFilters(const Trains& trains, const std::vector<size_t>& active, Result& out,
                 double rate, const Settings& s, const Cancel& cancel) {
    // Truncate only the numerically exhausted IIR tail, well after the last tap.
    const size_t length = size_t(std::ceil(rate*std::max(5/s.lowHz, 32/s.highHz)));
    std::vector<float> impulse(length);
    impulse[0] = 1;
    auto kernel = band(impulse, rate, s.lowHz, s.highHz);
    size_t longest = 0;
    for (auto j : active) for (auto p : active) {
        const auto& t = trains[j][p];
        if (!t.x.empty())
            longest = std::max(longest, t.shift+(t.x.size()-1)*out.stride+kernel.size());
    }
    if (!longest) return;
    require(longest*active.size()*active.size() <= 64000000, "MIMO filter budget exceeded.");
    const size_t n = std::bit_ceil(std::max<size_t>(65536, 8*longest));
    require((n/2+1)*active.size()*active.size() <= 150000000, "MIMO grid budget exceeded.");
    out.driveFftSize = int(n);
    const size_t m = active.size();
    parallelFor(m*m, cancel, [&](size_t path) {
        poll(cancel);
        const auto j = active[path/m], p = active[path%m];
        const auto& t = trains[j][p];
        if (std::none_of(t.x.begin(), t.x.end(), [](double x){ return x != 0; })) return;
        auto& f = out.deltaFilters[j][p];
        f.resize(t.shift+(t.x.size()-1)*out.stride+kernel.size());
        for (size_t k = 0; k < t.x.size(); ++k) {
            const size_t start = t.shift+k*out.stride;
            for (size_t i = 0; i < kernel.size(); ++i) f[start+i] += t.x[k]*kernel[i];
        }
    });
    Certificate(active, out, cancel).apply(std::pow(10., s.maxRowDriveDb/20));
}

void reconstruct(const Channels& channels, const std::vector<size_t>& active, Result& out,
                 double rate, const Settings& s, const Cancel& cancel) {
    // Only these inputs contribute to the FFT length. Use the same indices
    // for the packed filter pairs so neither half reads an unused spectrum.
    std::vector<size_t> drives;
    for (auto j : active)
        if (std::any_of(active.begin(), active.end(),
                        [&](size_t p){ return !out.deltaFilters[j][p].empty(); }))
            drives.push_back(j);
    const size_t m = drives.size();
    std::vector<size_t> changed;
    size_t longest = 0;
    const auto length = [&](size_t p, int e) {
        size_t count = out.responses[p].ears[e].size();
        for (auto j : drives) {
            const auto& f = out.deltaFilters[j][p];
            if (!f.empty()) count = std::max(count, channels[j].ears[e].size()+f.size()-1);
        }
        return count;
    };
    for (auto p : active) {
        if (std::none_of(drives.begin(), drives.end(),
                         [&](size_t j){ return !out.deltaFilters[j][p].empty(); })) continue;
        changed.push_back(p);
        longest = std::max({longest, length(p, 0), length(p, 1)});
    }
    if (changed.empty()) return;
    // The filters are real. Carry the left ear in the real part and the right
    // ear in the imaginary part through a single convolution.
    const size_t n = std::bit_ceil(longest);
    const Transform transform(n);
    std::vector<Spectrum> input(m);
    parallelFor(m, cancel, [&](size_t j) {
        poll(cancel);
        const auto& ears = channels[drives[j]].ears;
        auto& z = input[j];
        z.resize(n);
        for (size_t k = 0; k < ears[0].size(); ++k) z[k].real(ears[0][k]);
        for (size_t k = 0; k < ears[1].size(); ++k) z[k].imag(ears[1][k]);
        transform(z);
    });
    parallelFor(changed.size(), cancel, [&](size_t i) {
        const size_t p = changed[i];
        Spectrum sum(n), pair, work(n);
        const Vec none;
        for (size_t j = 0; j < m; j += 2) {
            poll(cancel);
            const auto& a = out.deltaFilters[drives[j]][p];
            const auto& b = j+1 < m ? out.deltaFilters[drives[j+1]][p] : none;
            if (a.empty() && b.empty()) continue;
            const auto& x = input[j];
            const auto& y = input[std::min(j+1, m-1)];
            transformPair(transform, a, b, pair, work, [&](size_t k, Complex u, Complex v) {
                sum[k] += product(u, x[k])+product(v, y[k]);
                if (k && k < n/2) sum[n-k] += product(std::conj(u), x[n-k])+product(std::conj(v), y[n-k]);
            });
        }
        // Inverse by conjugation; the sign returns with the imaginary part.
        for (auto& z : sum) z = std::conj(z);
        transform(sum, work);
        for (int e = 0; e < 2; ++e) {
            const size_t count = length(p, e);
            auto& y = out.responses[p].ears[e];
            y.resize(count);
            // The convolution is identically zero here by construction. Skip
            // only FFT roundoff in the protected prefix, preserving input bits.
            const size_t begin = size_t(channels[p].directSamples[e]+rate*s.earlyProtectMs/1000)+1;
            for (size_t k = begin; k < count; ++k) {
                const double value = y[k]+(e ? -sum[k].imag() : sum[k].real())/double(n);
                require(std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max(),
                        "Non-finite MIMO reconstruction.");
                y[k] = float(value);
            }
        }
    });
}

bool excessiveLateEnergy(const BinauralMimoChannel& before, const BinauralMimoChannel& after,
                         const Source& source, double rate, const Settings& s, const Cancel& cancel) {
    const double direct = std::max(before.directSamples[0], before.directSamples[1]);
    const auto start = size_t(std::ceil(direct + .080*rate));
    const auto support = std::max(after.ears[0].size(), after.ears[1].size());
    const double horizon = direct + rate*s.analysisHorizonMs/1000;
    const auto prefixEnd = std::min(support, size_t(std::ceil(horizon - sampleRoundoff(horizon))));
    auto filtered = [&](const std::vector<float>& input, size_t length) {
        Vec padded(length);
        std::copy_n(input.begin(), std::min(input.size(), length), padded.begin());
        return band(std::move(padded), rate, s.lowHz, s.highHz);
    };
    const auto late = [start](const Vec& v) {
        return std::inner_product(v.begin()+start, v.end(), v.begin()+start, 0.);
    };
    for (int ear = 0; ear < 2; ++ear) {
        poll(cancel);
        // Respect an explicit prefix of a longer decay. If data ran out first,
        // include the entire synthesized tail, even beyond the last nonzero sample.
        const auto end = source.horizonLimited[ear] ? prefixEnd : support;
        if (start >= end) continue;
        const auto x = filtered(before.ears[ear], end);
        const double original = late(x), corrected = late(filtered(after.ears[ear], end));
        // Require both a 1 dB increase and excess above -80 dB of the original band energy.
        if (corrected > original*std::pow(10., .1) && corrected-original > 1e-8*dot(x, x))
            return true;
    }
    return false;
}

void assessCorrection(const Channels& channels, const std::vector<Source>& sources,
                      const std::vector<size_t>& active, Result& out,
                      double rate, const Settings& s, const Cancel& cancel) {
    using Outcome = BinauralMimoOutcome;
    const auto changed = [&](size_t p) {
        return out.fits[p].rows && std::any_of(active.begin(), active.end(),
            [&](size_t j){ return !out.deltaFilters[j][p].empty(); });
    };
    std::vector<char> excessive(channels.size()); // Not vector<bool>: written by several threads.
    parallelFor(active.size(), cancel, [&](size_t i) {
        const auto p = active[i];
        if (changed(p))
            excessive[p] = excessiveLateEnergy(channels[p], out.responses[p], sources[p], rate, s, cancel);
    });
    for (auto p : active) {
        auto& fit = out.fits[p];
        if (!fit.rows) {
            fit.outcome = Outcome::nothingToFit;
            continue;
        }
        if (out.outcome == Outcome::nothingToFit) out.outcome = Outcome::identity;
        fit.outcome = changed(p) ? Outcome::corrected : Outcome::identity;
        if (fit.outcome == Outcome::identity) continue;
        if (excessive[p]) {
            // Dropping just one column would invalidate the joint determinant certificate.
            out.outcome = Outcome::lateEnergyFallback;
            out.responses = channels;
            for (auto& row : out.deltaFilters) for (auto& filter : row) filter.clear();
            out.maxCoherentRowDriveDb = out.maxEqualPhaseRowDriveDb = out.maxRssRowDriveDb = 0;
            out.minDiagonalModulus = out.minDeterminantModulus = 1;
            for (auto j : active)
                out.fits[j].outcome = out.fits[j].rows ? Outcome::lateEnergyFallback : Outcome::nothingToFit;
            break;
        }
        out.outcome = Outcome::corrected;
    }
    if (out.outcome != Outcome::corrected) out.appliedAlpha = 0;
}
}

Result designBinauralLowBandMimo(const Channels& channels, double rate, const Settings& s,
                                 const std::function<bool()>& callback) {
    Result out;
    const Cancel cancel(callback);
    try {
        poll(cancel);
        validateSettings(s, rate);
        require(!channels.empty() && channels.size() <= 16, "MIMO requires 1..16 loudspeakers.");
        const size_t count = channels.size();
        std::vector<size_t> active;
        std::vector<Source> sources(count);
        parallelFor(count, cancel, [&](size_t j) {
            poll(cancel);
            validate(channels[j], rate);
            for (const auto& ear : channels[j].ears)
                require(ear.size() >= 64 && ear.size() <= 524288, "Invalid MIMO input length.");
            if (!channels[j].excluded) sources[j] = prepare(channels[j], rate, s);
        });
        for (size_t j = 0; j < count; ++j) if (!channels[j].excluded) active.push_back(j);
        require(!active.empty(), "All MIMO speakers excluded.");
        std::array<int, 2> end{};
        for (auto p : active) for (int e = 0; e < 2; ++e) end[e] = std::max(end[e], sources[p].end[e]);
        parallelFor(2*active.size(), cancel, [&](size_t i) {
            const auto j = active[i/2];
            const auto e = i%2;
            // A shorter source still has causal filter state at later
            // primary rows. Zero-extend the input, not the filtered IR.
            auto v = channels[j].ears[e];
            v.resize(end[e]);
            sources[j].filtered[e] = band(v, rate, s.lowHz, s.highHz);
            // Analyze both paths through the same causal band. Only the
            // synthesized contribution additionally carries the drive filter.
            sources[j].column[e] = band(sources[j].filtered[e], rate, s.lowHz, s.highHz);
        });
        out.stride = int(std::floor(rate/std::max(1500., 6*s.highHz)));
        out.responses = channels;
        out.deltaFilters.assign(count, Matrix(count));
        out.fits.resize(count);
        Trains trains(count, std::vector<Train>(count));
        // Together the design matrices stay within the budget of a single one.
        const double taps = std::ceil(s.filterLengthMs*rate/(1000*out.stride));
        const double cells = active.size()*taps*(double(end[0])+end[1])/out.stride;
        const auto fits = size_t(std::clamp(64000000/std::max(1., cells), 1., double(workerLimit())));
        parallelFor(active.size(), cancel, [&](size_t i) {
            fitPrimary(active[i], channels, sources, active, trains, out, rate, s, cancel,
                       std::max<size_t>(1, workerLimit()/active.size()));
        }, fits);
        for (auto p : active) {
            out.cgIterations = std::max(out.cgIterations, out.fits[p].cgIterations);
            out.regularizationLambda = std::max(out.regularizationLambda, out.fits[p].regularizationLambda);
            const auto mode = out.fits[p].solverUsed;
            if (p == active.front()) out.solverUsed = mode;
            else if (mode != out.solverUsed) out.solverUsed = SolverMode::Auto;
        }
        makeFilters(trains, active, out, rate, s, cancel);
        reconstruct(channels, active, out, rate, s, cancel);
        assessCorrection(channels, sources, active, out, rate, s, cancel);
        poll(cancel);
        std::ostringstream report;
        report << "Direct binaural 2 x " << active.size() << ", " << s.lowHz << ".." << s.highHz
               << " Hz, stride " << out.stride << ", zero bulk delay, alpha " << out.appliedAlpha
               << ", peak coherent/RSS " << out.maxCoherentRowDriveDb << "/"
               << out.maxRssRowDriveDb << " dB.";
        if (out.outcome == BinauralMimoOutcome::lateEnergyFallback)
            report << " Identity retained: correction increased late low-band energy.";
        else if (out.outcome == BinauralMimoOutcome::nothingToFit)
            report << " Identity retained: no decay samples to fit.";
        else if (out.outcome == BinauralMimoOutcome::identity)
            report << " Identity retained: no correction applied.";
        out.report = report.str();
    } catch (const std::exception& e) {
        out = {};
        out.cancelled = dynamic_cast<const Cancelled*>(&e) != nullptr;
        out.error = e.what();
    }
    return out;
}
}
