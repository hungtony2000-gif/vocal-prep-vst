#include "SystemBeatInput.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <wrl.h>
#include <algorithm>

namespace karaoke {
using namespace Microsoft::WRL;
namespace {
struct Activation final : RuntimeClass<RuntimeClassFlags<ClassicCom>, IActivateAudioInterfaceCompletionHandler, FtmBase> {
    HANDLE done=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    ComPtr<IAudioClient> client;
    ~Activation() { if(done) CloseHandle(done); }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT result=E_FAIL;
        ComPtr<IUnknown> unknown;
        if(SUCCEEDED(op->GetActivateResult(&result,&unknown)) && SUCCEEDED(result) && unknown)
            unknown.As(&client);
        SetEvent(done);
        return S_OK;
    }
};
}
SystemBeatInput::SystemBeatInput() : Thread("Karaoke system input"), ring(65536) {}
SystemBeatInput::~SystemBeatInput() { stop(); }
void SystemBeatInput::stop() { stopThread(-1); enabled=false; }
void SystemBeatInput::prepare(double sr) {
    stop();
    rate=int(sr);
    fifo.reset(); remaining=0; primed=false; unavailable=false;
    startThread(Priority::normal);
}
void SystemBeatInput::run() {
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) { unavailable=true; return; }
    while(!threadShouldExit()) {
        if(!enabled) { wait(50); continue; }
        capture();
        if(enabled && !threadShouldExit()) { unavailable=true; wait(1000); }
    }
    CoUninitialize();
}
void SystemBeatInput::capture() {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType=AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId=GetCurrentProcessId();
    params.ProcessLoopbackParams.ProcessLoopbackMode=PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT value{};
    value.vt=VT_BLOB;
    value.blob={sizeof(params),reinterpret_cast<BYTE*>(&params)};
    auto handler=Make<Activation>();
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    if(!handler || !handler->done || FAILED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),&value,handler.Get(),&operation))) return;
    if(WaitForSingleObject(handler->done,1500)!=WAIT_OBJECT_0 || !handler->client) return;
    auto& client=handler->client;
    WAVEFORMATEX format{WAVE_FORMAT_PCM,2,DWORD(rate),DWORD(4*rate),4,16,0};
    const auto flags=AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                     AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if(FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,flags,1000000,0,&format,nullptr))) return;
    ComPtr<IAudioCaptureClient> stream;
    if(FAILED(client->GetService(IID_PPV_ARGS(&stream))) || FAILED(client->Start())) return;
    unavailable=false;
    auto lastPacket=juce::Time::getMillisecondCounter();
    bool received=false;
    while(enabled && !threadShouldExit()) {
        UINT32 count=0;
        if(FAILED(stream->GetNextPacketSize(&count))) break;
        if(!count) {
            // Silent packets are healthy. No packets at all can mean an
            // invalidated endpoint, even when GetNextPacketSize succeeds.
            // Process loopback can be idle before the first player starts.
            const auto timeout=received ? 2500u : 10000u;
            if(juce::Time::getMillisecondCounter()-lastPacket>timeout) break;
            wait(2);
            continue;
        }
        received=true;
        lastPacket=juce::Time::getMillisecondCounter();
        BYTE* bytes=nullptr;
        DWORD state=0;
        if(FAILED(stream->GetBuffer(&bytes,&count,&state,nullptr,nullptr))) break;
        const auto* data=reinterpret_cast<const int16_t*>(bytes);
        int a,n,b,m;
        fifo.prepareToWrite(int(count),a,n,b,m);
        for(int i=0;i<n+m;++i) {
            auto& dest=ring[i<n?a+i:b+i-n];
            dest=(!data || (state&AUDCLNT_BUFFERFLAGS_SILENT)) ? Stereo{} :
                Stereo{data[2*i]/32768.f,data[2*i+1]/32768.f};
        }
        fifo.finishedWrite(n+m);
        if(FAILED(stream->ReleaseBuffer(count))) break;
    }
    client->Stop();
}
void SystemBeatInput::beginBlock(int frames,bool selected) noexcept {
    enabled.store(selected,std::memory_order_relaxed);
    remaining=0;
    int ready=fifo.getNumReady();
    if(!selected || unavailable.load()) { fifo.finishedRead(ready); primed=false; return; }
    const int target=std::max(rate/40,frames*2);
    if(ready>target*3) { fifo.finishedRead(ready-target); ready=target; }
    if(ready<frames) primed=false;
    if(!primed && ready<target) return;
    primed=true;
    int n,b,m;
    fifo.prepareToRead(frames,cursor,n,b,m);
    remaining=n+m; reserved=remaining;
}
Stereo SystemBeatInput::read() noexcept {
    if(remaining==0) return {};
    auto x=ring[cursor];
    if(++cursor==int(ring.size())) cursor=0;
    if(--remaining==0) fifo.finishedRead(reserved);
    return x;
}
}
