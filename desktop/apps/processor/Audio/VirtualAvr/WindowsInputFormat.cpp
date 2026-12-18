#include "WindowsInputFormat.h"
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <wrl/client.h>
#include <winrt/Windows.Media.Audio.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <array>
#include <vector>
#include <sstream>
#include <stdexcept>
#include <cstring>
#include <chrono>
#include <thread>

namespace xtc::avr
{
namespace {
using Microsoft::WRL::ComPtr;
using Bytes=std::vector<unsigned char>;
void need(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
void check(HRESULT hr,const char* text){if(FAILED(hr)){std::ostringstream s;s<<text<<" (0x"<<std::hex<<unsigned(hr)<<")";throw std::runtime_error(s.str());}}
std::wstring idOf(IMMDevice* device);
bool owned(IMMDevice* device)
{
    // MMDevice property stores need not publish Device_InstanceId. Resolve the
    // exact SWD endpoint devnode, then verify its actual PnP ancestry.
    auto id=L"SWD\\MMDEVAPI\\"+idOf(device);
    DEVINST node=0;if(CM_Locate_DevNodeW(&node,id.data(),CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS)return false;
    for(int depth=0;depth<8;++depth)
    {
        std::array<wchar_t,256> service{};ULONG bytes=sizeof service;DEVPROPTYPE type=0;
        if(CM_Get_DevNode_PropertyW(node,&DEVPKEY_Device_Service,&type,reinterpret_cast<PBYTE>(service.data()),&bytes,0)==CR_SUCCESS
            &&type==DEVPROP_TYPE_STRING&&bytes<=sizeof service)
        {service.back()=0;if(!_wcsicmp(service.data(),L"SPARCACX")||!_wcsicmp(service.data(),L"SPARCAVR"))return true;}
        DEVINST parent=0;if(CM_Get_Parent(&parent,node,0)!=CR_SUCCESS)break;node=parent;
    }
    return false;
}
std::wstring idOf(IMMDevice* device)
{LPWSTR p=nullptr;check(device->GetId(&p),"Endpoint ID");std::wstring s=p;CoTaskMemFree(p);return s;}
// ABI prefix independently declared from project-owned Work A format lab.
// No default-device, registry, property, licensing or provider setters exposed.
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) FormatPolicy:IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR,WAVEFORMATEX**)=0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR,INT,WAVEFORMATEX**)=0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR)=0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR,WAVEFORMATEX*,WAVEFORMATEX*)=0;
};
constexpr GUID policyClass={0x870af99c,0x171d,0x4f9e,{0xaf,0x0d,0xe6,0x3d,0xf4,0x0c,0x2b,0xc9}};
constexpr GUID pcm={1,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
constexpr GUID fp={3,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
constexpr GUID mat21={0x30c,0x0cea,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
Bytes getFormat(FormatPolicy* policy,const std::wstring& id,bool mix)
{
    WAVEFORMATEX* raw=nullptr;const auto hr=mix?policy->GetMixFormat(id.c_str(),&raw):policy->GetDeviceFormat(id.c_str(),FALSE,&raw);
    struct Free{WAVEFORMATEX* p;~Free(){CoTaskMemFree(p);}} free{raw};check(hr,"Windows format read");
    need(raw&&raw->cbSize<=238,"Windows returned an invalid format");
    const auto* p=reinterpret_cast<const unsigned char*>(raw);return {p,p+sizeof(WAVEFORMATEX)+raw->cbSize};
}
WAVEFORMATEXTENSIBLE wave(int channels,bool floating,bool mat=false)
{
    WAVEFORMATEXTENSIBLE w{};w.Format.wFormatTag=WAVE_FORMAT_EXTENSIBLE;w.Format.nChannels=WORD(channels);
    w.Format.nSamplesPerSec=mat?192000:48000;w.Format.wBitsPerSample=floating?32:16;
    w.Format.nBlockAlign=WORD(channels*w.Format.wBitsPerSample/8);w.Format.nAvgBytesPerSec=w.Format.nSamplesPerSec*w.Format.nBlockAlign;
    w.Format.cbSize=22;w.Samples.wValidBitsPerSample=w.Format.wBitsPerSample;
    w.dwChannelMask=channels==2?3:channels==6?0x60f:0x63f;w.SubFormat=mat?mat21:floating?fp:pcm;return w;
}
bool isWave(const Bytes& bytes,const WAVEFORMATEXTENSIBLE& w)
{return bytes.size()==sizeof w&&std::memcmp(bytes.data(),&w,sizeof w)==0;}
GUID spatialGuid(const winrt::hstring& text)
{
    if(text.empty())return GUID_NULL;
    std::wstring value(text);if(value.front()!=L'{')value=L"{"+value+L"}";
    GUID g{};check(CLSIDFromString(value.c_str(),&g),"Invalid Windows spatial-format identifier");return g;
}
WindowsInputFormat classify(const Bytes& bytes,bool spatialOff,bool home)
{
    if(home&&isWave(bytes,wave(8,false,true)))return WindowsInputFormat::atmos;
    if(spatialOff)for(auto [ch,kind]:{std::pair{2,WindowsInputFormat::stereo},{6,WindowsInputFormat::surround51},{8,WindowsInputFormat::surround71}})
        if(isWave(bytes,wave(ch,false))||isWave(bytes,wave(ch,true)))return kind;
    return WindowsInputFormat::unknown;
}
}
WindowsInputState windowsInputFormat(WindowsInputFormat request,const std::wstring& expected,const std::atomic<bool>* cancelled)
{
    WindowsInputState result;bool attempted=false;
    try
    {
        check(RoInitialize(RO_INIT_MULTITHREADED),"Windows Runtime initialization");
        struct Uninit{~Uninit(){RoUninitialize();}} uninit;
        ComPtr<IMMDeviceEnumerator> enumerator;ComPtr<IMMDeviceCollection> devices;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&enumerator)),"Audio endpoints");
        check(enumerator->EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE,&devices),"Active render endpoints");
        UINT count=0;check(devices->GetCount(&count),"Endpoint count");ComPtr<IMMDevice> selected;
        for(UINT i=0;i<count;++i)
        {ComPtr<IMMDevice> d;check(devices->Item(i,&d),"Endpoint");if(!owned(d.Get()))continue;need(!selected,"Multiple SPARC endpoints; select a single installed device first");selected=d;}
        need(bool(selected),"SPARC Virtual AVR is not active. Select it as the input and connect it first.");
        result.endpoint=idOf(selected.Get());need(expected.empty()||expected==result.endpoint,"SPARC endpoint changed; refresh before applying");
        ComPtr<FormatPolicy> policy;check(CoCreateInstance(policyClass,nullptr,CLSCTX_ALL,IID_PPV_ARGS(&policy)),"Windows device-format interface unavailable");
        auto beforeDevice=getFormat(policy.Get(),result.endpoint,false),beforeMix=getFormat(policy.Get(),result.endpoint,true);
        // This is the documented MMDevice interface path for an audio render
        // endpoint, not an arbitrary friendly-name match or another default.
        const auto winrtId=L"\\\\?\\SWD#MMDEVAPI#"+result.endpoint+L"#{e6327cad-dcec-4949-ae8a-991e976a79d2}";
        winrt::hstring actualId;
        const auto listed=winrt::Windows::Devices::Enumeration::DeviceInformation::FindAllAsync(winrt::Windows::Devices::Enumeration::DeviceClass::AudioRender).get();
        for(const auto& item:listed)if(!_wcsicmp(item.Id().c_str(),winrtId.c_str())){actualId=item.Id();break;}
        need(!actualId.empty(),"SPARC endpoint is absent from Windows Runtime enumeration");
        const auto spatial=winrt::Windows::Media::Audio::SpatialAudioDeviceConfiguration::GetForDeviceId(actualId);
        need(bool(spatial),"Windows spatial configuration unavailable");
        const auto active=spatial.ActiveSpatialAudioFormat(),preferred=spatial.DefaultSpatialAudioFormat();
        const auto homeType=winrt::Windows::Media::Audio::SpatialAudioFormatSubtype::DolbyAtmosForHomeTheater();
        const auto activeId=spatialGuid(active),preferredId=spatialGuid(preferred),homeId=spatialGuid(homeType);
        const bool isOff=activeId==GUID_NULL&&preferredId==GUID_NULL,isHome=activeId==homeId&&preferredId==homeId;
        result.available=true;result.format=classify(beforeDevice,isOff,isHome);
        const auto describe=[&](const Bytes& b)
        {
            const auto* w=reinterpret_cast<const WAVEFORMATEX*>(b.data());
            const auto currentActive=spatial.ActiveSpatialAudioFormat(),currentPreferred=spatial.DefaultSpatialAudioFormat();
            const auto a=spatialGuid(currentActive),p=spatialGuid(currentPreferred);
            const bool offNow=a==GUID_NULL&&p==GUID_NULL,homeNow=a==homeId&&p==homeId;
            std::ostringstream s;s<<w->nChannels<<" ch / "<<w->nSamplesPerSec<<" Hz / "<<w->wBitsPerSample<<" bit; spatial "<<(offNow?"Off":homeNow?"Dolby Home Theater":"other/transitioning");return s.str();
        };
        result.description=describe(beforeDevice);
        if(request==WindowsInputFormat::unknown)return result;
        need(request>=WindowsInputFormat::stereo&&request<=WindowsInputFormat::atmos,"Invalid input format request");
        const bool atmos=request==WindowsInputFormat::atmos;
        need(isHome||isOff,"A different spatial provider is active. Select Off or Dolby Home Theater in Windows sound before changing SPARC format.");
        const int channels=request==WindowsInputFormat::stereo?2:request==WindowsInputFormat::surround51?6:8;
        auto deviceWave=wave(channels,false,atmos),mixWave=wave(channels,true);
        if(isWave(beforeDevice,deviceWave)&&isWave(beforeMix,mixWave)&&(atmos?isHome:isOff))
        {result.format=request;result.applied=true;return result;}
        ComPtr<IAudioClient> client;check(selected->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,&client),"SPARC audio client");
        need(client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE,&deviceWave.Format,nullptr)==S_OK,"SPARC did not accept the exact requested format; no change");
        need(!cancelled||!cancelled->load(),"Input format request cancelled");
        need(owned(selected.Get())&&getFormat(policy.Get(),result.endpoint,false)==beforeDevice&&getFormat(policy.Get(),result.endpoint,true)==beforeMix
            &&spatial.ActiveSpatialAudioFormat()==active&&spatial.DefaultSpatialAudioFormat()==preferred,"Windows audio configuration changed; refresh and retry");
        attempted=true;
        auto submittedDevice=deviceWave,submittedMix=mixWave; // Keep verification targets immutable.
        check(policy->SetDeviceFormat(result.endpoint.c_str(),&submittedDevice.Format,&submittedMix.Format),"Windows rejected SPARC input format");
        auto afterDevice=getFormat(policy.Get(),result.endpoint,false),afterMix=getFormat(policy.Get(),result.endpoint,true);
        auto afterActive=spatial.ActiveSpatialAudioFormat(),afterPreferred=spatial.DefaultSpatialAudioFormat();
        const auto providerMatches=[&]
        {const auto a=spatialGuid(afterActive),p=spatialGuid(afterPreferred);return atmos?(a==homeId&&p==homeId):(a==GUID_NULL&&p==GUID_NULL);};
        // Windows may coordinate its spatial provider as part of a format
        // change. Observe that outcome; never pretend setting MAT activated it.
        for(int n=0;n<20&&!providerMatches();++n)
        {
            if(cancelled&&cancelled->load())break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            afterActive=spatial.ActiveSpatialAudioFormat();afterPreferred=spatial.DefaultSpatialAudioFormat();
        }
        afterDevice=getFormat(policy.Get(),result.endpoint,false);afterMix=getFormat(policy.Get(),result.endpoint,true);
        const bool exact=isWave(afterDevice,deviceWave)&&isWave(afterMix,mixWave);
        if(!providerMatches()&&exact&&afterActive==active&&afterPreferred==preferred)
        {
            // Only the exact format pair just written, with an unchanged
            // provider and verified owner, is ours to restore. Never roll an
            // unexpected state back over another application's/user's edit.
            need(owned(selected.Get())&&getFormat(policy.Get(),result.endpoint,false)==afterDevice
                &&getFormat(policy.Get(),result.endpoint,true)==afterMix
                &&spatial.ActiveSpatialAudioFormat()==active&&spatial.DefaultSpatialAudioFormat()==preferred,
                "Concurrent Windows audio change; preserving actual state");
            auto restoreDevice=beforeDevice,restoreMix=beforeMix;
            check(policy->SetDeviceFormat(result.endpoint.c_str(),reinterpret_cast<WAVEFORMATEX*>(restoreDevice.data()),
                reinterpret_cast<WAVEFORMATEX*>(restoreMix.data())),"Original SPARC format restoration failed");
            need(getFormat(policy.Get(),result.endpoint,false)==beforeDevice&&getFormat(policy.Get(),result.endpoint,true)==beforeMix,
                "Original SPARC format restoration did not verify; inspect Windows sound");
            throw std::runtime_error(atmos?"Windows did not activate Dolby Home Theater. Original format restored. Enable Home Theater in Windows sound, then retry.":
                "Windows kept its spatial provider active. Original format restored. Select spatial sound Off in Windows sound, then retry PCM.");
        }
        need(exact&&providerMatches(),"Windows readback differs from requested format/provider. Actual state shown; no rollback over unexpected edits.");
        result.format=request;
        result.description=describe(afterDevice);
        result.applied=true;
    }
    catch(const winrt::hresult_error& e){std::ostringstream s;s<<"Windows spatial query failed (0x"<<std::hex<<unsigned(e.code())<<")";result.error=s.str();}
    catch(const std::exception& e){result.error=e.what();}
    if(attempted&&!result.error.empty())
    {
        const auto error=result.error;
        result=windowsInputFormat(WindowsInputFormat::unknown,{},nullptr);
        result.error=error+(result.error.empty()?std::string{}:" Readback: "+result.error);
        result.applied=false;
    }
    return result;
}
}
#else
namespace xtc::avr {WindowsInputState windowsInputFormat(WindowsInputFormat,const std::wstring&,const std::atomic<bool>*){WindowsInputState s;s.error="Windows input format control is available on Windows only.";return s;}}
#endif
