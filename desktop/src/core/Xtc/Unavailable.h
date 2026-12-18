#pragma once

// The public desktop build reads existing settings without attempting a new
// inverse, silently substituting a different algorithm, or exporting old FIRs.
namespace xtc
{
inline constexpr char xtcUnavailable[] = "This build does not include XTC filter design or playback.";
}
