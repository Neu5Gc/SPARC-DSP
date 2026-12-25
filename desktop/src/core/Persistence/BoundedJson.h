// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>

namespace xtc::persistence::detail
{
// Bound nesting before JUCE recursively constructs the value tree.
inline bool boundedJson(const char* p,std::size_t n)
{
    char stack[32]{};int depth=0;char quote=0;bool escape=false;
    for(std::size_t i=0;i<n;++i)
    {
        const char c=p[i];if(c==0)return false;
        if(quote){if(escape)escape=false;else if(c=='\\')escape=true;else if(c==quote)quote=0;continue;}
        if(c=='"'||c=='\''){quote=c;continue;}
        if(c=='{'||c=='['){if(depth==32)return false;stack[depth++]=c;}
        if(c=='}'||c==']'){if(depth==0||stack[--depth]!=(c=='}'?'{':'['))return false;}
    }
    return quote==0&&depth==0;
}
}
