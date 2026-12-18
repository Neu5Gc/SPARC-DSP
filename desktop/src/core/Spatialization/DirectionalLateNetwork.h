#pragma once
#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace xtc::spatial
{
// Experimental control-thread compiler, not an installed Project recipe.
// Eight fixed world-direction channels; feedback mixes groups, never directions.
// The fixed group injection/observation makes the result eight diagonal FIRs.
// This does not implement the paper's early-reflection tap-in paths.
struct DirectionalLateRecipe
{
    // Convex LPF requires low>=mid>=high RT. Two ordered-cutoff shelves admit
    // any positive three-band ordering with norm<=maximum band loss gain.
    enum class Damping { convexLowpass, shelvingCascade };
    enum class Scattering { none, paraunitary };
    Damping damping = Damping::shelvingCascade;
    Scattering scattering = Scattering::none;
    bool meanDelayLossCompensation = true; // explicit approximation, not a T20 guarantee
    int seed = 17, taps = 32768;
    double lowCrossoverHz = 350, highCrossoverHz = 3500;
    std::array<std::array<double,3>,8> rtSeconds{{
        {.55,.39,.28},{.55,.39,.28},{.55,.39,.28},{.55,.39,.28},
        {.55,.39,.28},{.55,.39,.28},{.55,.39,.28},{.55,.39,.28}}};
};
struct DirectionalLateDesign
{
    std::array<std::vector<float>,8> responses;
    std::array<std::array<int,8>,8> delays{}; // group, direction, at48kHz
    std::array<std::array<double,8>,8> mixing{}, injection{};
    std::array<int,8> scatteringDelays{}; // fixed causal group microdelays; zero when off
    double meanScatteringLossSamples = 0;
    double maximumLossBound = 0;
    size_t workspaceBytes = 0; // peak delay storage, excludes returned FIRs
    std::string error;
    explicit operator bool() const noexcept { return error.empty()&&!responses[0].empty(); }
};
bool validDirectionalLateRecipe(const DirectionalLateRecipe&) noexcept;
DirectionalLateDesign compileDirectionalLate(const DirectionalLateRecipe&,
    const std::function<bool()>& cancelled = {});
}
