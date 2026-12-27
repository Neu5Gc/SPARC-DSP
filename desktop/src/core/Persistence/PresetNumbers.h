// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc::persistence::detail
{
// Keep absent legacy fields optional. Validate before JUCE's permissive
// numeric casts, especially float-to-int conversion outside the int range.
inline bool validPresetNumbers (const juce::DynamicObject& object,
                                std::initializer_list<const char*> reals,
                                std::initializer_list<const char*> integers,
                                const char* bands)
{
    const auto numeric = [] (const juce::var& v)
    {
        return v.isInt() || v.isInt64() || (v.isDouble() && std::isfinite (double (v)));
    };
    for (auto key : reals)
        if (object.hasProperty (key) && !numeric (object.getProperty (key))) return false;
    for (auto key : integers)
    {
        if (!object.hasProperty (key)) continue;
        const auto& value = object.getProperty (key);
        if (!numeric (value)) return false;
        const double x = double (value);
        if (x != std::trunc (x) || x < std::numeric_limits<int>::lowest()
            || x > std::numeric_limits<int>::max()) return false;
    }
    if (!object.hasProperty (bands)) return true;
    const auto* values = object.getProperty (bands).getArray();
    return values && std::all_of (values->begin(), values->end(), numeric);
}
}
