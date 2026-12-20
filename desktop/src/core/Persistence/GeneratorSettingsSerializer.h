#pragma once

#include "Xtc/Generation/GeneratorSettings.h"

namespace xtc::persistence
{
// A missing key belongs to the pre-generator schema, regardless of the current
// default for newly created settings. Never substitute a future default on load.
inline generation::Settings legacyGeneratorSettings() noexcept
{
    generation::Settings settings;
    settings.kind = generation::GeneratorKind::fdrpLegacy;
    settings.raceModel = generation::RaceModel::smooth;
    settings.regularization = generation::RegularizationPolicy::spectralEnergy;
    return settings;
}

inline juce::var serialiseGeneratorSettings (const generation::Settings& settings)
{
    if (!generation::valid (settings)) return {};
    auto* object = new juce::DynamicObject();
    const bool monoSettings = settings.monoCorrection != generation::MonoCorrectionMode::off || settings.monoLatencyBudgetMs != 100.0;
    const int version = settings.monoQuality != generation::MonoCorrectionQuality::legacy ? 6
        : monoSettings ? 5 : settings.centreMode == generation::CentreMode::legacySplit ? 2
        : settings.centreMode == generation::CentreMode::commonPhaseFir ? 3 : settings.centreAmount > 0 ? 4 : 1;
    object->setProperty ("schemaVersion", version);
    if (version >= 2) object->setProperty ("centreAmount", settings.centreAmount);
    if (version >= 5)
    {
        object->setProperty("centreMode",(int)settings.centreMode);
        object->setProperty("monoCorrection",(int)settings.monoCorrection);
        object->setProperty("monoLatencyBudgetMs",settings.monoLatencyBudgetMs);
        if (version == 6) object->setProperty("monoQuality",(int)settings.monoQuality);
    }
    object->setProperty ("kind", (int) settings.kind);
    object->setProperty ("raceModel", (int) settings.raceModel);
    object->setProperty ("regularization", (int) settings.regularization);
    object->setProperty ("positionRange", (int) settings.positionRange);
    object->setProperty ("relativeRegularization", settings.relativeRegularization);
    juce::Array<juce::var> attenuation, delay;
    for (const auto value : settings.raceAttenuationDb) attenuation.add (value);
    for (const auto value : settings.raceDelayUs) delay.add (value);
    object->setProperty ("raceAttenuationDb", attenuation);
    object->setProperty ("raceDelayUs", delay);
    object->setProperty ("weakShaping", settings.weakShaping);
    object->setProperty ("positionPenalty", settings.positionPenalty);
    return juce::var (object);
}

// Strict and transactional. Missing-field migration is the caller's decision;
// corrupt or unsupported present data must not silently select another solver.
inline bool deserialiseGeneratorSettings (const juce::var& value, generation::Settings& destination)
{
    const auto* object = value.getDynamicObject();
    if (object == nullptr) return false;
    const auto number = [] (const juce::var& v, double& out)
    {
        if (!v.isDouble() && !v.isInt() && !v.isInt64()) return false;
        out = (double) v;
        return std::isfinite (out);
    };
    const auto integer = [&] (const char* key, int low, int high, int& out)
    {
        double n{};
        if (!number (object->getProperty (key), n) || n < low || n > high || std::floor (n) != n) return false;
        out = (int) n;
        return true;
    };
    int version{}, kind{}, race{}, regularization{}, range{};
    generation::Settings candidate;
    if (!integer ("schemaVersion", 1, 6, version) || !integer ("kind", 0, 5, kind)
        || !integer ("raceModel", 0, 2, race) || !integer ("regularization", 0, 2, regularization)
        || !integer ("positionRange", 0, 3, range)
        || !number (object->getProperty ("relativeRegularization"), candidate.relativeRegularization)
        || !object->getProperty ("weakShaping").isBool()
        || !object->getProperty ("positionPenalty").isBool()) return false;
    candidate.kind = (generation::GeneratorKind) kind;
    candidate.raceModel = (generation::RaceModel) race;
    candidate.regularization = (generation::RegularizationPolicy) regularization;
    candidate.positionRange = (generation::PositionRange) range;
    candidate.weakShaping = (bool) object->getProperty ("weakShaping");
    candidate.positionPenalty = (bool) object->getProperty ("positionPenalty");
    if (version == 1 && object->hasProperty("centreAmount")) return false;
    if (version >= 2 && !number(object->getProperty("centreAmount"), candidate.centreAmount)) return false;
    if (version == 2) candidate.centreMode = generation::CentreMode::legacySplit;
    if (version == 3) candidate.centreMode = generation::CentreMode::commonPhaseFir;
    if (version < 5 && (object->hasProperty("monoCorrection") || object->hasProperty("monoLatencyBudgetMs"))) return false;
    if (version < 6 && object->hasProperty("monoQuality")) return false;
    if (version == 6)
    {
        int quality{};
        if (!integer("monoQuality",1,3,quality)) return false;
        candidate.monoQuality=(generation::MonoCorrectionQuality)quality;
    }
    if (version >= 5)
    {
        int mono{},centre{};
        if(!integer("monoCorrection",0,2,mono)||!integer("centreMode",0,2,centre)
            ||!number(object->getProperty("monoLatencyBudgetMs"),candidate.monoLatencyBudgetMs))return false;
        candidate.monoCorrection=(generation::MonoCorrectionMode)mono;candidate.centreMode=(generation::CentreMode)centre;
    }
    const auto readPair = [&] (const char* key, std::array<double, 2>& out)
    {
        // Keep the owning var alive while inspecting its array.
        const auto pairValue = object->getProperty (key);
        const auto* pair = pairValue.getArray();
        return pair != nullptr && pair->size() == 2
            && number (pair->getReference (0), out[0]) && number (pair->getReference (1), out[1]);
    };
    if (!readPair ("raceAttenuationDb", candidate.raceAttenuationDb)
        || !readPair ("raceDelayUs", candidate.raceDelayUs) || !generation::valid (candidate)) return false;
    destination = candidate;
    return true;
}
} // namespace xtc::persistence
