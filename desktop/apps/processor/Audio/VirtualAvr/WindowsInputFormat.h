#pragma once
#include <atomic>
#include <string>

namespace xtc::avr
{
enum class WindowsInputFormat { unknown=0,stereo=1,surround51=2,surround71=3,atmos=4 };
struct WindowsInputState
{
    WindowsInputFormat format=WindowsInputFormat::unknown;
    std::wstring endpoint;
    std::string description,error;
    bool available=false,applied=false;
};
// Worker/control thread only. A change is restricted to one active endpoint
// whose PnP ancestor is SPARCACX/SPARCAVR. Never changes default roles.
// PCM device-format setting uses the undocumented Windows IPolicyConfig ABI.
// Spatial provider queries use public WinRT; this app does not own Dolby's
// provider and cannot promise to activate it with the public provider setter.
WindowsInputState windowsInputFormat(WindowsInputFormat request=WindowsInputFormat::unknown,
                                     const std::wstring& expectedEndpoint={},
                                     const std::atomic<bool>* cancelled=nullptr);
}
