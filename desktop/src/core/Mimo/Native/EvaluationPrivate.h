// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Design.h"

namespace xtc::mimo::native::evaluation
{
inline Var list (std::initializer_list<Var> items = {})
{
    juce::Array<Var> array;
    array.ensureStorageAllocated (static_cast<int> (items.size()));
    for (const auto& item : items)
        array.add (item);
    return Var (std::move (array));
}

inline Var location (const Dataset& data, int p, int j = -1)
{
    auto row = obj();
    put (row, "position", data.positions[p]);
    put (row, "split", data.splits[p]);
    if (j >= 0)
        put (row, "input", data.inputs[j]);
    return row;
}

// One position at a time. H has one column per speaker, Y one per input.
// The full matrix of filters is never allocated on this frequency grid.
struct Prediction { CMat H, Y; };
Prediction predict (const Dataset&, const Model&, int p, int nfft, const Control&);

struct Diagnostics
{
    Var drive, etc, late;
};
using Visitor = std::function<void (int p, const Prediction&)>;
Diagnostics measure (const Dataset&, const Model&, int nfft, const Control&, const Visitor&);
}
