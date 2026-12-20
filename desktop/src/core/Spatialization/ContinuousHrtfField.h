#pragma once
#include "SpatialBrir.h"
#include <memory>
#include <complex>

namespace xtc::spatial
{
/** Offline continuous-direction, fixed-distance HRTF model. A rigid-sphere
    diffraction prior supplies ITD outside coverage; low-band timing-aligned measured
    complex responses supply colour and measured ITD residuals.
    No independent ear gain normalization or minimum-phase conversion.
    Queries outside measured coverage are estimates, never new measurements.
    Build/query/grid/validation allocate/FFT and MUST NOT run in an audio callback.
*/
class ContinuousHrtfField final
{
public:
    static constexpr int fftSize = 2048, centreSample = 512, bodyCentre = 256;
    struct Settings
    {
        double earSpacingCm = 17.5, referenceDistanceMetres = 1;
        double directWindowMs = 2.5;
        bool operator==(const Settings&) const = default;
    };
    struct Prior;
    struct Query
    {
        StereoBrir response;
        double itdSamples = 0, nearestMeasuredDegrees = 0;
        bool measuredAnchor = false;
        juce::String error;
        explicit operator bool() const noexcept {return error.isEmpty() && !response.ears[0].empty();}
    };
    struct Build
    {
        std::shared_ptr<const ContinuousHrtfField> field;
        juce::String error;
        explicit operator bool() const noexcept {return field != nullptr;}
    };
    static Build create(const std::vector<StereoBrir>& measured, const Settings&,
                        const std::function<bool()>& cancel = {}, std::shared_ptr<const Prior> prior = {},bool allowStereoPair=false);
    Query query(double azimuthDegrees, double elevationDegrees) const;
    // Baseline: same geometry/weights but mix unaligned canonical direct HRIRs.
    Query rawBlend(double azimuthDegrees, double elevationDegrees) const;
    std::vector<StereoBrir> measuredDirects() const;
    std::shared_ptr<const Prior> prior() const noexcept {return sphere;}
    const Settings& settings() const noexcept {return config;}
    juce::String summary() const;
    // Prepared native state, not source measurements or a baked directional bank.
    // Offline only. Restore assigns stored coefficients; it never fits a prior,
    // detects arrivals, realigns taps or falls back to another representation.
    // v1 admits 2..128 directional anchors, fixed 48 kHz/2048 support and 65
    // prior spectra. IDs are canonical UTF8 with <=65536 bytes. A field whose
    // metadata exceeds these serialization bounds is refused, never truncated.
    // Cancellation/corruption returns no accepted bytes/field; caller ownership
    // of an existing field is unchanged. These calls allocate and may hash/IO
    // memory, so they must stay off audio callbacks.
    // Version binds both layout and native query semantics. A later change to
    // interpolation/phase/window policy requires a distinct version/reader.
    static constexpr int stateFormatVersion = 1;
    static constexpr size_t maximumStateBytes = 16u * 1024u * 1024u;
    static constexpr size_t maximumDirectionIdBytes = 65536;
    struct StateSnapshot
    {
        juce::MemoryBlock bytes;
        juce::String stateSha256; // Payload digest; NOT a raw measurement/file SHA.
        juce::String error;
        explicit operator bool() const noexcept { return error.isEmpty() && bytes.getSize() != 0; }
    };
    StateSnapshot snapshot(const std::function<bool()>& cancel = {}) const;
    static Build restoreSnapshot(const juce::MemoryBlock&, const std::function<bool()>& cancel = {});

    enum StorageUnknown : unsigned
    {
        allocatorMetadata = 1u, sharedPointerControlBlock = 2u, stringBackingCapacity = 4u
    };
    struct StorageOwner
    {
        const void* identity = nullptr; // Non-owning identity, valid during field lifetime.
        size_t objectBytes = 0, vectorSizeBytes = 0, vectorCapacityBytes = 0;
        size_t vectorCount = 0, vectorSizeElements = 0, vectorCapacityElements = 0;
        unsigned unknown = 0;
        bool overflow = false;
        bool accountedBytes(size_t& output) const noexcept;
    };
    struct RetainedStorage
    {
        StorageOwner field, sharedPrior;
        std::array<StorageOwner,128> measuredNodes{};
        size_t nodeCount = 0;
        // Standalone inclusive subtotal: sizeof(objects) + vector CAPACITIES.
        // Aggregators MUST deduplicate identities across field copies/shared priors.
        // Node vectors: L/R direct, L/R aligned, omni. Prior vectors: 65 spectra.
        // Element totals mix float/complex/shared_ptr; byte totals use each type.
        // Strings/control blocks/allocator overhead, query/build/snapshot scratch,
        // external owners and OS/process peak are UNKNOWN, never covered here.
        bool accountedBytes(size_t& output) const noexcept;
    };
    // Allocation-free observation of retained owners/capacities, not a peak meter
    // or a replacement for the whole-scene 192 MiB admission gate.
    RetainedStorage retainedStorage() const noexcept;
    struct ValidationRow
    {
        juce::String id;
        double modelItdErrorSamples = 0, rawItdErrorSamples = 0;
        double modelSpectralErrorDb = 0, rawSpectralErrorDb = 0;
    };
    struct Validation
    {
        std::vector<ValidationRow> rows;
        juce::String error;
        explicit operator bool() const noexcept {return error.isEmpty() && !rows.empty();}
    };
    static Validation leaveOneOut(const std::vector<StereoBrir>&,const Settings&,
                                 const std::function<bool()>& cancel = {});
private:
    struct Node;
    Settings config;
    std::shared_ptr<const Prior> sphere;
    std::vector<std::shared_ptr<const Node>> nodes;
};
}
