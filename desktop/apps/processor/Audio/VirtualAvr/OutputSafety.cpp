#include "OutputSafety.h"
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <wrl/client.h>
#include <array>

namespace xtc::avr
{
namespace {
std::wstring property(IPropertyStore* store,const PROPERTYKEY& key)
{
    PROPVARIANT value{};std::wstring result;
    if(SUCCEEDED(store->GetValue(key,&value))&&value.vt==VT_LPWSTR&&value.pwszVal)result=value.pwszVal;
    PropVariantClear(&value);return result;
}
std::wstring ownerService(std::wstring id)
{
    if(id.empty())return {};
    DEVINST node=0;
    if(CM_Locate_DevNodeW(&node,id.data(),CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS)return {};
    for(int depth=0;depth<8;++depth)
    {
        std::array<wchar_t,256> value{};ULONG bytes=sizeof value;DEVPROPTYPE type=0;
        if(CM_Get_DevNode_PropertyW(node,&DEVPKEY_Device_Service,&type,reinterpret_cast<PBYTE>(value.data()),&bytes,0)==CR_SUCCESS
            &&type==DEVPROP_TYPE_STRING&&bytes<=sizeof value)
        {
            value.back()=0;auto service=lowerDeviceName(value.data());
            if(service==L"sparcacx"||service==L"sparcavr")return service;
        }
        DEVINST parent=0;if(CM_Get_Parent(&parent,node,0)!=CR_SUCCESS)break;node=parent;
    }
    return {};
}
}
bool isVirtualAvrOutput(std::wstring_view selected)
{
    if(virtualAvrOutputMatches(selected,{},{},{}))return true;
    const auto init=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    struct Uninit {bool needed;~Uninit(){if(needed)CoUninitialize();}} uninit{SUCCEEDED(init)};
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;ComPtr<IMMDeviceCollection> devices;
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&enumerator)))
        ||FAILED(enumerator->EnumAudioEndpoints(eRender,DEVICE_STATEMASK_ALL,&devices)))return false;
    UINT count=0;if(FAILED(devices->GetCount(&count)))return false;
    for(UINT i=0;i<count;++i)
    {
        ComPtr<IMMDevice> device;ComPtr<IPropertyStore> store;
        if(FAILED(devices->Item(i,&device))||FAILED(device->OpenPropertyStore(STGM_READ,&store)))continue;
        const auto friendly=property(store.Get(),PKEY_Device_FriendlyName);
        const auto service=ownerService(property(store.Get(),PKEY_Device_InstanceId));
        if(virtualAvrOutputMatches(selected,friendly,service,property(store.Get(),PKEY_DeviceInterface_FriendlyName)))return true;
    }
    return false;
}
}
#else
namespace xtc::avr {bool isVirtualAvrOutput(std::wstring_view selected){return virtualAvrOutputMatches(selected,{},{},{});}}
#endif
