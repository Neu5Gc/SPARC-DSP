#pragma once
#include <windows.h>
#include <cfgmgr32.h>
#include <new>
#include <string>
#include <vector>

namespace sparc_acx {
// Dedicated raw PDO interface; never falls back to the held PortCls backend.
inline constexpr GUID rawInterface={0x977d5218,0x5881,0x40db,{0xa8,0xed,0x36,0x86,0x58,0x0e,0xa1,0xbb}};
struct InterfaceApi {
    static CONFIGRET size(ULONG& chars) {
        auto id=rawInterface;
        return CM_Get_Device_Interface_List_SizeW(&chars,&id,nullptr,CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    }
    static CONFIGRET list(wchar_t* buffer,ULONG chars) {
        auto id=rawInterface;
        return CM_Get_Device_Interface_ListW(&id,nullptr,buffer,chars,CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    }
    static DWORD error(CONFIGRET value) {return CM_MapCrToWin32Err(value,ERROR_GEN_FAILURE);}
};
template<class Api=InterfaceApi> DWORD discoverRawInterface(std::wstring& path) {
    path.clear();
    // Control-thread discovery only. Bound both memory and enumeration races.
    try {
        for(unsigned attempt=0;attempt<3;++attempt) {
            ULONG chars=0;auto result=Api::size(chars);
            if(result!=CR_SUCCESS)return Api::error(result);
            if(!chars)return ERROR_DEVICE_NOT_CONNECTED;
            if(chars>32768)return ERROR_BUFFER_OVERFLOW;
            std::vector<wchar_t> list(chars,wchar_t(0xffff));
            result=Api::list(list.data(),chars);
            if(result==CR_BUFFER_SMALL)continue;
            if(result!=CR_SUCCESS)return Api::error(result);
            if(!list[0])return ERROR_DEVICE_NOT_CONNECTED;
            size_t end=0;
            while(end<list.size()&&list[end])++end;
            if(end+1>=list.size())return ERROR_INVALID_DATA;
            if(list[end+1])return ERROR_DUP_NAME; // Never choose an arbitrary device.
            path.assign(list.data(),end);return ERROR_SUCCESS;
        }
    } catch(const std::bad_alloc&) {return ERROR_NOT_ENOUGH_MEMORY;}
    return ERROR_RETRY;
}
inline HANDLE openRawInterface() {
    std::wstring path;const DWORD result=discoverRawInterface(path);
    if(result!=ERROR_SUCCESS){SetLastError(result);return INVALID_HANDLE_VALUE;}
    // Removal after enumeration is an ordinary open failure handled by reconnect.
    return CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
}
}
