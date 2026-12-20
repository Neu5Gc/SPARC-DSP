#pragma once

#include "XtcRawMetrics.h"
#include "Math/ComplexMatrix2x2.h"

#include <juce_core/juce_core.h>

namespace xtc::design
{
struct XtcRawState
{
    xtc::ComplexMatrix2x2 w;
    xtc::ComplexMatrix2x2 effectiveMatrix;
    XtcRawMetrics metrics;
    bool validity = true;
    juce::String invalidReason;
};
} // namespace xtc::design
