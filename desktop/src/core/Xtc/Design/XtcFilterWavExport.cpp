#include "XtcFilterWavExport.h"

namespace xtc
{
bool exportXtcFilterWav (const juce::File& target, const DesignedFilterSet& filters,
                         juce::String& error)
{
    return filters.saveToWavFile (target, error);
}
}
