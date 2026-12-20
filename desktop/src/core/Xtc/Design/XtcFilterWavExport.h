#pragma once

#include "FilterDesignTypes.h"

namespace xtc
{
/** Export an immutable installed-filter snapshot from a control/background thread.

    The WAV contains four 48 kHz float32 channels in source-first
    FLL, FLR, FRL, FRR order: Input L -> Speaker L, Input L -> Speaker R,
    Input R -> Speaker L, Input R -> Speaker R. This transposes the two
    off-diagonal paths from DesignedFilterSet's output-row storage order.

    Writes the impulseResponses exactly, including their existing delay and full
    tail. No output trim, input gain, normalisation or truncation is applied.
    Validation and a closed-file coefficient verification precede replacement
    of the target, so a failed export preserves an existing file. The caller
    supplies the exact target path and an existing parent directory.
*/
bool exportXtcFilterWav (const juce::File& target, const DesignedFilterSet& filters,
                         juce::String& error);
} // namespace xtc
