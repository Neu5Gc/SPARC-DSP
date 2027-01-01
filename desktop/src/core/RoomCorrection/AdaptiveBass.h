// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Spatialization/MimoConvolver.h"
#include <atomic>
#include <complex>

namespace xtc::room::bass
{
using C = std::complex<double>;
using Row = std::vector<C>;
using Matrix = std::vector<Row>;
using Convolver = spatial::MimoConvolver;
constexpr int taps=65536;
constexpr double step=48000./taps;

// Rows are synchronized complex responses per physical output. late is a
// separately gated response, repeat is an independent sweep minus the first.
struct Seat
{
    Row left,right,late,repeatLeft,repeatRight;
    double snrDb=0;
    Row lateRight; // optional second late sensor
};
struct Bin
{
    std::vector<Seat> fit,check;
    Row common; // calibrated pressure for each programme input
    std::vector<double> itdSeconds; // signed. Zero for LFE.
    std::vector<double> limits,peaks; // per output and per input
};
struct Decision
{
    Matrix base,weights; // output x input
    double scale=0;
};
// First bin index and consecutive positive DFT bins. The caller supplies the
// unchanged full-band routing outside the measured range.
struct Plan
{
    int first=0;
    std::vector<Decision> bins;
    std::vector<Convolver::Path> paths;
    int inputs=0,outputs=0;
};
Plan design(int first,const std::vector<Bin>&,const Matrix& dry);

// Worker input: synchronous, calibrated 48 kHz sweeps including physical
// routing and delays. Never treat different seats as repeat measurements.
struct Sweep
{
    std::vector<float> left,right,repeatLeft,repeatRight;
    int arrival=0;
};
struct Capture
{
    std::vector<Sweep> outputs;
    bool validation=false;
};
Plan measured(int first,std::vector<Bin> targets,const Matrix& dry,const std::vector<Capture>&);

// One producer and one audio consumer. All lifecycle calls except publish
// require stopped audio. Hold the previous bank until the new history is full.
class Stream
{
public:
    bool prepare(const Plan&,int block,std::string& error);
    bool publish(const Plan&,std::string& error);
    bool process(const float* const*,float* const*,int frames) noexcept;
    int latency() const noexcept {return taps/2+Convolver::partitionSize;}
private:
    static_assert(std::atomic<int>::is_always_lock_free);
    Convolver banks[2];
    std::atomic<int> active{0},pending{-1};
    int ins=0,outs=0,capacity=0,age=0;
    std::vector<float> scratch;
    float* lanes[Convolver::maxChannels]{};
};
}
