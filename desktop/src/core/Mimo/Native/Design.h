// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <juce_core/juce_core.h>
#include <Eigen/Core>
#include <array>
#include <complex>
#include <functional>
#include <vector>
#include <stdexcept>

namespace xtc::mimo::native
{
using C = std::complex<double>;
using Vec = Eigen::VectorXd;
using CVec = Eigen::VectorXcd;
using Mat = Eigen::MatrixXd;
using CMat = Eigen::MatrixXcd;
using Indices = std::vector<int>;
using Sos = std::array<double, 6>;
using Sections = std::vector<Sos>;
using Var = juce::var;
using String = juce::String;
constexpr double pi = 3.14159265358979323846;
constexpr int sr = 48000;

inline Var obj() { return Var (new juce::DynamicObject()); }
inline void put (Var& o, const char* k, const Var& v) { o.getDynamicObject()->setProperty (juce::Identifier (k), v); }
inline void require (bool ok, const char* msg) { if (!ok) throw std::runtime_error (msg); }
inline double db (double a) { return 20.0 * std::log10 (std::max (std::abs (a), 1e-15)); }
inline double amp (double dbValue) { return std::pow (10.0, dbValue / 20.0); }
inline C phase (double f, double delay) { return std::polar (1.0, -2.0 * pi * f * delay / sr); }
struct Control
{
    std::function<bool()> cancelled;
    std::function<void (String)> progress;
    void check() const { if (cancelled && cancelled()) throw std::runtime_error ("MIMO design cancelled"); }
    void report (const String& text) const { check(); if (progress) progress (text); }
};
struct Settings
{
    String backend = "fir";
    String design_domain = "physical";
    double support_high_hz = 120;
    double correction_low_hz = 25;
    double target_rolloff_hz = 10;
    double reference_delay_ms = 9.666666666666666;
    double new_runtime_latency_ms = 5.333333333333333;
    double max_additional_delay_ms = 15;
    int fir_basis_count = 48;
    int fir_stride = 64;
    int lowpass_taps = 8192;
    int iir_sections = 16;
    double helper_extra_ms = 1;
    double max_row_gain_db = 6;
    double max_path_gain_db = 6;
    double max_helper_gain_db = -6;
    double helper_stopband_db = -35;
    double regularization = .01;
    double admm_rho = 1;
    int iterations = 800;
    double solver_tolerance = .002;
    bool direct_enabled = true;
    double direct_max_boost_db = 3;
    double direct_max_cut_db = 12;
    double direct_low_hz = 700;
    double direct_high_hz = 16000;
    int direct_fir_taps = 2048;
    int direct_iir_sections = 12;
    double max_magnitude_rms_db = 3;
    double max_phase_rms_deg = 30;
    double max_position_worsening_db = 1;
    double max_direct_rms_db = 3;
    double late_start_ms = 80;
    double early_weight = 0;
    double late_weight = 0;
    double early_start_ms = -10;
    double early_end_ms = 20;
    double late_end_ms = 300;
    bool seat_normalize = false;
    bool seat_protection = false;
    double seat_max_regression_db = 0;
    bool direct_peq_refine = false;
    String iir_pole_strategy = "logarithmic";
    double iir_max_decay_ms = 500;
    Var json;
    bool fir() const { return backend == "fir"; }
    bool source() const { return design_domain == "source"; }
};
struct Dataset
{
    int P = 0, N = 0, K = 0;
    Indices train, primary;
    std::vector<Vec> impulses; // cell p*N+i, unpadded
    Mat arrivals;
    Eigen::MatrixXi directEnds, lengths;
    Vec helperGainDb; // Optional per-output support cap, independent of the primary path.
    Vec weights, low, high; // raw P weights, N speaker limits
    std::vector<String> positions, speakers, inputs, splits;
    Var sources, warnings;
    bool timingQualified = false;
    const Vec& ir (int p, int i) const { return impulses.at (size_t (p*N+i)); }
};
struct Direct { Vec taps; Sections sos; }; // identity = taps [1]
struct Basis
{
    Vec lowpassTaps;
    Sections lowpassSos;
    std::vector<std::array<double, 3>> denominators, numerators;
    int count = 0, stride = 0;
};
struct Model
{
    int nfft = 0, delay = 0;
    double targetDb = 0;
    Settings s;
    Eigen::MatrixXi pathDelays; // N x K
    Basis basis;
    std::vector<Direct> direct;
    Mat fir; // N*K rows i*K+j, padded taps, quantized to float
    Mat feed; // N x K
    std::vector<Sections> parallel; // N*K
    Var stats = obj();
};

CVec rfft (const Vec&, int nfft);
Vec irfft (const CVec&, int nfft);
double median (Vec);
Vec geomspace (double lo, double hi, int count);
Vec frequencies (const Indices&, int nfft);
Indices fitBins (int nfft);
Indices denseBins (int nfft);
Indices logBins (double lo, double hi, int count, int nfft);
Vec convolve (const Vec&, const Vec&);
Sos butterworth (double fc, bool highpass = false);
CVec sosResponse (const Sections&, const Vec& f);
CMat directResponse (const Model&, const Indices& bins, int nfft = 0); // 0 uses model.nfft
CMat basisResponse (const Model&, const Indices& bins);
void prepareFilters (const Dataset&, Model&, const Control&); // fills direct, basis, targetDb, stats.direct

struct Grid
{
    Vec f;
    CMat B, Q; // normalized F x M, F x N
    std::vector<CMat> H, T; // scaled F x N, F x K per position
};
struct Problem
{
    Grid fit, dense, time;
    Vec weights, blend, fweight, norm; // normalized train weights, fit blend/weight, M norms
    int timeStride = 0;
};
double cap (const Dataset&, const Settings&, int i, int j, double f); // unscaled cap
// Optimizer owns temporal terms, seat protection and source refinement.
// Returns normalized coefficients, N*K rows i*K+j, M columns.
Mat optimize (const Dataset&, Model&, const Problem&, const Control&);

// Evaluation uses the reloaded realization, not normalized basis coefficients.
std::vector<CMat> targetResponse (const Dataset&, const Model&, const Vec& f); // unscaled F x K per position
CMat matrixResponse (const Dataset&, const Model&, int nfft, const Indices& bins); // F x N*K
Var evaluate (const Dataset&, const Model&, const Control&); // Python report incl gates
Dataset loadDataset (const Var&, const juce::File&, const Control&);
Settings readSettings (const Var&, bool source);
Model solve (const Dataset&, const Settings&, const Control&);
Var design (const Var& payload, const juce::File& directory, const Control&);
}
