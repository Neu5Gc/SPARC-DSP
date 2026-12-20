#pragma once
#include <string>
#include <string_view>
#include <cwctype>

namespace xtc::avr
{
inline std::wstring lowerDeviceName(std::wstring_view name)
{std::wstring s(name);for(auto& c:s)c=std::towlower(c);return s;}
inline bool virtualAvrOutputMatches(std::wstring_view selected,std::wstring_view friendly,
                                    std::wstring_view service,std::wstring_view interfaceName)
{
    const auto name=lowerDeviceName(selected),endpoint=lowerDeviceName(friendly);
    const bool ours=lowerDeviceName(service)==L"sparcacx" || lowerDeviceName(service)==L"sparcavr"
        || lowerDeviceName(interfaceName).find(L"sparc virtual avr")!=std::wstring::npos;
    return name.find(L"sparc virtual avr")!=std::wstring::npos
        || (ours&&!endpoint.empty()&&(name==endpoint||name.starts_with(endpoint+L" (")));
}
// Control/device-start path only. Resolves a renamed Windows endpoint back to
// its PnP service; audio callbacks use only the resulting cached boolean.
bool isVirtualAvrOutput(std::wstring_view selected);
}
