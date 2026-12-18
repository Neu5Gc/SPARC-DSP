#pragma once

namespace xtc::analysis_ui
{
struct AnalysisSnapshotIdentity
{
    const void* measurement = nullptr;
    const void* design = nullptr;
    const void* staticFilters = nullptr;

    bool matches (const AnalysisSnapshotIdentity& other) const noexcept
    {
        return measurement == other.measurement
            && design == other.design
            && staticFilters == other.staticFilters;
    }
};

enum class AnalysisActivationAction
{
    none,
    awaitCurrentJob,
    keepInstalledDisplay,
    installCompletedDisplay,
    rebuildDisplay,
    rebuildAnalysis
};

struct AnalysisActivationState
{
    bool showing = false;
    bool refreshPending = false;
    bool processStateChanged = false;
    bool jobInFlight = false;
    bool installedDisplayCurrent = false;
    bool completedDisplayCurrent = false;
    bool rawAnalysisCurrent = false;
};

inline AnalysisActivationAction chooseAnalysisActivationAction (
    const AnalysisActivationState& state) noexcept
{
    if (! state.showing || (! state.refreshPending && ! state.processStateChanged))
        return AnalysisActivationAction::none;
    if (state.jobInFlight)
        return AnalysisActivationAction::awaitCurrentJob;
    if (state.installedDisplayCurrent)
        return AnalysisActivationAction::keepInstalledDisplay;
    if (state.completedDisplayCurrent)
        return AnalysisActivationAction::installCompletedDisplay;
    if (state.rawAnalysisCurrent)
        return AnalysisActivationAction::rebuildDisplay;
    return AnalysisActivationAction::rebuildAnalysis;
}
} // namespace xtc::analysis_ui
