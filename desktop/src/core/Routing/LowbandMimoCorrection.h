#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace xtc
{
// Immutable after decode/publication. Source status/provenance is never promoted.
struct LowbandMimoArtifact
{
    enum class Backend { fir, iir };
    using Sos = std::array<double, 6>; // b0,b1,b2,a0,a1,a2; a0=1
    Backend backend = Backend::fir;
    int sampleRate = 48000;
    std::vector<std::string> inputIds, outputIds;
    std::vector<int> primaryOutputs;
    int referenceDelaySamples = 0; // already baked in FIR, always zero for IIR
    int declaredNewBufferSamples = 0; // budget/ledger only, never insert a delay
    int maximumAdditionalSamples = 720;
    std::vector<int> pathDelaySamples; // [output,input], baked FIR; all zero IIR
    bool directEqIncluded = true, lowbandMimoIncluded = true;
    bool offlineQualified = false, timingQualified = false, sourceOnly = false;
    std::string status, originKind, stageId, sourcePackageHash, metadataJson;
    std::vector<std::uint8_t> encodedBytes; // exact single-file bytes for Project persistence
    int firLength = 0;
    std::vector<float> fir; // [output,input,tap], final quantized coefficients
    int parallelSections = 0;
    std::vector<double> feed; // [output,input]
    std::vector<Sos> parallel; // [output,input,section], PARALLEL, shared denominators
    std::vector<Sos> lowpass;
    std::vector<std::vector<Sos>> direct; // one cascade per output, after main+correction
};

bool validateLowbandMimoArtifact (const LowbandMimoArtifact&, std::string& error);
// Control/worker only. Exact serialized G, including baked FIR reference/DirectEQ.
// Excludes backend block buffering, like Python matrix_response. Apply the actual
// processingLatencySamples phase once separately if a full transport model needs it.
std::complex<double> lowbandMimoResponse (const LowbandMimoArtifact&, int output,
                                         int input, double hz) noexcept;

class LowbandMimoCorrection final
{
public:
    struct Binding
    {
        // Root supplies selected pre-output-correction lanes in these exact orders.
        std::vector<std::string> inputIds, outputIds, alreadyAppliedStageIds;
        bool directEqAlreadyApplied = false;
        bool roomCorrectionAlreadyApplied = false;
        int baselineProcessingLatencySamples = 0; // replaced stage's unchanged buffering, for added-delay ledger
    };
    struct Resources
    {
        // Numeric buffer payloads; excludes allocator/container/string overhead.
        std::size_t allocatedBytes = 0, artifactBytes = 0;
        std::size_t complexMultiplyAddsPerPartition = 0;
        int inputChannels = 0, outputChannels = 0, firLength = 0, parallelSections = 0;
        bool diagnosticProbe = false;
    };
    LowbandMimoCorrection();
    ~LowbandMimoCorrection(); // retire on control/lifecycle thread
    LowbandMimoCorrection (LowbandMimoCorrection&&) noexcept;
    LowbandMimoCorrection& operator= (LowbandMimoCorrection&&) noexcept;
    LowbandMimoCorrection (const LowbandMimoCorrection&) = delete;
    LowbandMimoCorrection& operator= (const LowbandMimoCorrection&) = delete;

    // Control/worker, transactional. Ordinary prepare rejects diagnostic_rejected.
    // Root owns publication, fade/rollback, topology and mono/matrix mode selection.
    bool prepare (std::shared_ptr<const LowbandMimoArtifact>, int internalSampleRate,
                  int maximumBlockSize, const Binding&, std::string& error);
    // Explicit offline arithmetic probe; never use for Engine activation.
    bool prepareDiagnosticProbe (std::shared_ptr<const LowbandMimoArtifact>, int internalSampleRate,
                                 int maximumBlockSize, const Binding&, std::string& error);
    void reset() noexcept; // no join/allocate, retains configuration; do not race process
    bool process (const float* const* inputs, int inputChannels,
                  float* const* outputs, int outputChannels, int samples) noexcept;
    bool isPrepared() const noexcept;
    bool hasFault() const noexcept;
    int inputCount() const noexcept;
    int outputCount() const noexcept;
    int maximumBlockSize() const noexcept;
    int processingLatencySamples() const noexcept; // FIR actual 0/256, IIR 0
    int referenceDelaySamples() const noexcept; // metadata, already baked; DO NOT delay again
    int alignmentSamples() const noexcept; // processing + reference, report exactly once
    int additionalLatencySamples() const noexcept; // reference + positive buffer delta from Binding baseline
    int warmupSamples() const noexcept; // FIR support; conservative IIR settling estimate, not added latency
    Resources resources() const noexcept;
    std::shared_ptr<const LowbandMimoArtifact> artifact() const noexcept;
    std::complex<double> response (int output, int input, double hz) const noexcept;
private:
    struct State;
    std::unique_ptr<State> state;
    bool prepareImpl (std::shared_ptr<const LowbandMimoArtifact>, int, int, const Binding&,
                      std::string&, bool diagnosticProbe);
};
} // namespace xtc
