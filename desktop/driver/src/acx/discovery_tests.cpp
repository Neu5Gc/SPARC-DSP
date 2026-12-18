#include "../../../apps/processor/Audio/VirtualAvr/AcxDiscovery.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
struct Fake {
    static inline std::vector<wchar_t> payload;
    static inline ULONG count=0;
    static inline unsigned calls=0,retries=0;
    static inline CONFIGRET sizeResult=CR_SUCCESS,listResult=CR_SUCCESS;
    static CONFIGRET size(ULONG& chars){chars=count;return sizeResult;}
    static CONFIGRET list(wchar_t* buffer,ULONG chars){
        ++calls;if(retries){--retries;return CR_BUFFER_SMALL;}
        if(listResult!=CR_SUCCESS)return listResult;
        std::copy_n(payload.data(),(std::min)(payload.size(),size_t(chars)),buffer);return CR_SUCCESS;
    }
    static DWORD error(CONFIGRET){return ERROR_ACCESS_DENIED;}
    static void reset(std::vector<wchar_t> value){
        payload=std::move(value);count=ULONG(payload.size());calls=retries=0;sizeResult=listResult=CR_SUCCESS;
    }
};
void need(bool value){if(!value)throw std::runtime_error("interface discovery contract failed");}
int main(){
    std::wstring path=L"stale";
    Fake::reset({0});need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_DEVICE_NOT_CONNECTED&&path.empty());
    Fake::reset({L'a',0,0});need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_SUCCESS&&path==L"a");
    Fake::reset({L'a',0,L'b',0,0});need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_DUP_NAME&&path.empty());
    Fake::reset({L'a',0});need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_INVALID_DATA);
    Fake::reset({L'a',L'b'});need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_INVALID_DATA);
    Fake::reset({L'a',0,0});Fake::retries=2;
    need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_SUCCESS&&Fake::calls==3&&path==L"a");
    Fake::reset({L'a',0,0});Fake::retries=3;
    need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_RETRY&&Fake::calls==3&&path.empty());
    Fake::reset({});Fake::count=32769;
    need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_BUFFER_OVERFLOW&&Fake::calls==0);
    Fake::reset({});Fake::sizeResult=CR_ACCESS_DENIED;
    need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_ACCESS_DENIED&&Fake::calls==0);
    Fake::reset({0});Fake::listResult=CR_ACCESS_DENIED;
    need(sparc_acx::discoverRawInterface<Fake>(path)==ERROR_ACCESS_DENIED);
    std::cout<<"PASS bounded raw interface discovery, ambiguity, malformed data and arrival races\n";
}
