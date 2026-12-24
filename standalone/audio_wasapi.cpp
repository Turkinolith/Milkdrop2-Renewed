// WASAPI loopback capture.  See audio_wasapi.h.

#include "audio_wasapi.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <math.h>
#include <string.h>

// Ring holds ~370 ms at 44100 Hz -- far more than the 13 ms window MilkDrop
// reads each frame, so a late render never starves.
#define RING_FRAMES 16384
#define RING_MASK   (RING_FRAMES - 1)

// How long to wait on the capture event before assuming silence.  Loopback
// stops signalling entirely when nothing is rendering on the endpoint, so this
// timeout is what keeps the visuals alive during a pause.
#define CAPTURE_WAIT_MS 30

namespace {

void SafeRelease(IUnknown** p)
{
    if (*p) { (*p)->Release(); *p = NULL; }
}

// Watches for the user changing the default output device in Windows Settings.
class CDeviceNotifier : public IMMNotificationClient
{
public:
    explicit CDeviceNotifier(CLoopbackCapture* owner) : m_ref(1), m_owner(owner) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv)
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient))
        {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef()  { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release()
    {
        LONG n = InterlockedDecrement(&m_ref);
        if (n == 0) delete this;
        return n;
    }

    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR)
    {
        // eConsole is the role GetDefaultAudioEndpoint asks for below; ignoring
        // the others avoids three resets for one user-visible change.
        if (flow == eRender && role == eConsole)
            m_owner->RequestDeviceReset();
        return S_OK;
    }
    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) { return S_OK; }
    STDMETHODIMP OnDeviceAdded(LPCWSTR)              { return S_OK; }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR)            { return S_OK; }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) { return S_OK; }

private:
    LONG              m_ref;
    CLoopbackCapture* m_owner;
};

} // namespace

struct CLoopbackCapture::Impl
{
    IMMDeviceEnumerator* enumerator;
    CDeviceNotifier*     notifier;
    IMMDevice*           device;
    IAudioClient*        client;
    IAudioCaptureClient* capture;
    WAVEFORMATEX*        mixFormat;
    HANDLE               bufferEvent;

    // Source format, decoded once per device open.
    UINT32 srcRate;
    UINT32 srcChannels;
    bool   srcIsFloat;
    UINT32 srcBits;

    // Linear-resampler state (source rate -> MILK_TARGET_RATE).
    double resamplePos;      // fractional position between prev and current frame
    float  prevL, prevR;     // last source frame, for interpolation across packets
    bool   havePrev;

    // Ring buffer, written by the capture thread, read by the render thread.
    float     ringL[RING_FRAMES];
    float     ringR[RING_FRAMES];
    LONG      ringWrite;
    SRWLOCK   lock;

    wchar_t   deviceName[256];
};

CLoopbackCapture::CLoopbackCapture()
    : m_impl(new Impl)
    , m_thread(NULL)
    , m_stopEvent(NULL)
    , m_running(0)
    , m_deviceChanged(0)
    , m_gain(1.0f)
{
    memset(m_impl, 0, sizeof(Impl));
    InitializeSRWLock(&m_impl->lock);
    wcscpy_s(m_impl->deviceName, L"(no device)");
}

CLoopbackCapture::~CLoopbackCapture()
{
    Stop();
    if (m_impl->enumerator && m_impl->notifier)
        m_impl->enumerator->UnregisterEndpointNotificationCallback(m_impl->notifier);
    if (m_impl->notifier) m_impl->notifier->Release();
    SafeRelease((IUnknown**)&m_impl->enumerator);
    delete m_impl;
}

void CLoopbackCapture::SetGain(float gain)
{
    if (gain < 0.05f)  gain = 0.05f;
    if (gain > 64.0f)  gain = 64.0f;
    m_gain = gain;
}

// --- device lifecycle --------------------------------------------------------

bool CLoopbackCapture::OpenDevice()
{
    Impl* d = m_impl;
    CloseDevice();

    if (!d->enumerator)
    {
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator), (void**)&d->enumerator);
        if (FAILED(hr)) return false;

        d->notifier = new CDeviceNotifier(this);
        d->enumerator->RegisterEndpointNotificationCallback(d->notifier);
    }

    // eRender + eConsole is exactly "whatever the user picked as the output
    // device in Windows", which is what we want to visualize.
    HRESULT hr = d->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &d->device);
    if (FAILED(hr)) return false;

    // Friendly name, for diagnostics.
    {
        IPropertyStore* props = NULL;
        if (SUCCEEDED(d->device->OpenPropertyStore(STGM_READ, &props)))
        {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            {
                AcquireSRWLockExclusive(&d->lock);
                wcsncpy_s(d->deviceName, v.pwszVal, _TRUNCATE);
                ReleaseSRWLockExclusive(&d->lock);
            }
            PropVariantClear(&v);
            props->Release();
        }
    }

    hr = d->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&d->client);
    if (FAILED(hr)) return false;

    hr = d->client->GetMixFormat(&d->mixFormat);
    if (FAILED(hr)) return false;

    // Decode the mix format.  Shared mode gives float32 on every modern system,
    // but 16-bit PCM is handled too rather than assumed away.
    const WAVEFORMATEX* wf = d->mixFormat;
    d->srcRate     = wf->nSamplesPerSec;
    d->srcChannels = wf->nChannels;
    d->srcBits     = wf->wBitsPerSample;
    d->srcIsFloat  = (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        const WAVEFORMATEXTENSIBLE* we = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        d->srcIsFloat = (we->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }
    if (!d->srcIsFloat && d->srcBits != 16)
        return false;   // neither float32 nor s16: not something we can read.

    d->bufferEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!d->bufferEvent) return false;

    // 200 ms buffer; the value only bounds how far we could fall behind.
    const REFERENCE_TIME kBuffer = 2000000;
    hr = d->client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                               AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                               kBuffer, 0, d->mixFormat, NULL);
    if (FAILED(hr))
    {
        // Some endpoints reject event-driven loopback; fall back to polling,
        // which the capture loop already tolerates via its wait timeout.
        SafeRelease((IUnknown**)&d->client);
        CloseHandle(d->bufferEvent);
        d->bufferEvent = NULL;

        hr = d->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&d->client);
        if (FAILED(hr)) return false;
        hr = d->client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                   kBuffer, 0, d->mixFormat, NULL);
        if (FAILED(hr)) return false;
    }
    else
    {
        d->client->SetEventHandle(d->bufferEvent);
    }

    hr = d->client->GetService(__uuidof(IAudioCaptureClient), (void**)&d->capture);
    if (FAILED(hr)) return false;

    d->resamplePos = 0.0;
    d->havePrev    = false;
    d->prevL = d->prevR = 0.0f;

    hr = d->client->Start();
    return SUCCEEDED(hr);
}

void CLoopbackCapture::CloseDevice()
{
    Impl* d = m_impl;
    if (d->client) d->client->Stop();
    SafeRelease((IUnknown**)&d->capture);
    SafeRelease((IUnknown**)&d->client);
    SafeRelease((IUnknown**)&d->device);
    if (d->mixFormat) { CoTaskMemFree(d->mixFormat); d->mixFormat = NULL; }
    if (d->bufferEvent) { CloseHandle(d->bufferEvent); d->bufferEvent = NULL; }
}

// --- capture thread ----------------------------------------------------------

bool CLoopbackCapture::Start()
{
    if (m_running) return true;

    m_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!m_stopEvent) return false;

    InterlockedExchange(&m_running, 1);
    m_thread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
    if (!m_thread)
    {
        InterlockedExchange(&m_running, 0);
        CloseHandle(m_stopEvent);
        m_stopEvent = NULL;
        return false;
    }
    return true;
}

void CLoopbackCapture::Stop()
{
    if (!m_running) return;
    InterlockedExchange(&m_running, 0);
    if (m_stopEvent) SetEvent(m_stopEvent);
    if (m_thread)
    {
        WaitForSingleObject(m_thread, 2000);
        CloseHandle(m_thread);
        m_thread = NULL;
    }
    if (m_stopEvent) { CloseHandle(m_stopEvent); m_stopEvent = NULL; }
}

DWORD WINAPI CLoopbackCapture::ThreadProc(void* self)
{
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    static_cast<CLoopbackCapture*>(self)->Run();
    CoUninitialize();
    return 0;
}

void CLoopbackCapture::Run()
{
    Impl* d = m_impl;

    // Audio capture is deadline work; MMCSS keeps it off the general scheduler.
    DWORD mmcssIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssIndex);

    bool  open      = OpenDevice();
    DWORD lastRetry = GetTickCount();

    while (m_running)
    {
        if (InterlockedExchange(&m_deviceChanged, 0))
        {
            open = OpenDevice();
            lastRetry = GetTickCount();
        }

        if (!open)
        {
            // No usable endpoint: keep the ring moving with silence so the
            // renderer sees a flat line instead of a frozen last frame, and
            // retry at a rate that will not spin the CPU.
            if (WaitForSingleObject(m_stopEvent, 200) == WAIT_OBJECT_0) break;
            PushSilence(MILK_TARGET_RATE / 5);
            if (GetTickCount() - lastRetry > 1000)
            {
                open = OpenDevice();
                lastRetry = GetTickCount();
            }
            continue;
        }

        // Wait for data.  The timeout is what carries us through silence: with
        // nothing rendering, loopback signals no events at all.
        if (d->bufferEvent)
        {
            HANDLE waits[2] = { m_stopEvent, d->bufferEvent };
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, CAPTURE_WAIT_MS);
            if (w == WAIT_OBJECT_0) break;
        }
        else
        {
            if (WaitForSingleObject(m_stopEvent, 10) == WAIT_OBJECT_0) break;
        }

        bool gotAny = false;
        for (;;)
        {
            UINT32 packet = 0;
            HRESULT hr = d->capture->GetNextPacketSize(&packet);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED)
            {
                open = OpenDevice();
                break;
            }
            if (FAILED(hr) || packet == 0)
                break;

            BYTE*  data   = NULL;
            UINT32 frames = 0;
            DWORD  flags  = 0;
            hr = d->capture->GetBuffer(&data, &frames, &flags, NULL, NULL);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED)
            {
                open = OpenDevice();
                break;
            }
            if (FAILED(hr)) break;

            PushFrames(data, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
            d->capture->ReleaseBuffer(frames);
            gotAny = true;
        }

        // Nothing arrived this tick: the endpoint is idle.  Advance the ring
        // with silence so the waveform decays to flat rather than holding the
        // last audible frame forever.
        if (!gotAny && open)
            PushSilence((MILK_TARGET_RATE * CAPTURE_WAIT_MS) / 1000);
    }

    CloseDevice();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

// --- resampling and the ring -------------------------------------------------

void CLoopbackCapture::WriteSample(float l, float r)
{
    Impl* d = m_impl;
    LONG w = d->ringWrite & RING_MASK;
    d->ringL[w] = l;
    d->ringR[w] = r;
    d->ringWrite++;
}

void CLoopbackCapture::PushSilence(UINT32 frames)
{
    AcquireSRWLockExclusive(&m_impl->lock);
    for (UINT32 i = 0; i < frames; i++)
        WriteSample(0.0f, 0.0f);
    ReleaseSRWLockExclusive(&m_impl->lock);
}

void CLoopbackCapture::PushFrames(const void* data, UINT32 frames, bool silent)
{
    Impl* d = m_impl;
    if (frames == 0) return;

    if (silent || !data)
    {
        // Resample the silence too, so the ring advances at the rate the audio
        // would have.
        PushSilence((UINT32)((double)frames * MILK_TARGET_RATE / d->srcRate));
        return;
    }

    // How far to advance through the source per output sample.  At the usual
    // 48000 -> 44100 this is ~1.088.
    const double step = (double)d->srcRate / (double)MILK_TARGET_RATE;
    const UINT32 ch   = d->srcChannels;

    AcquireSRWLockExclusive(&d->lock);

    for (UINT32 i = 0; i < frames; i++)
    {
        float l, r;
        if (d->srcIsFloat)
        {
            const float* f = (const float*)data + (size_t)i * ch;
            l = f[0];
            r = (ch > 1) ? f[1] : f[0];
        }
        else
        {
            const short* p = (const short*)data + (size_t)i * ch;
            l = p[0] * (1.0f / 32768.0f);
            r = (ch > 1) ? p[1] * (1.0f / 32768.0f) : l;
        }

        if (!d->havePrev)
        {
            d->prevL = l;
            d->prevR = r;
            d->havePrev = true;
        }

        // Emit every output sample whose position falls between the previous
        // source frame and this one, interpolating linearly between them.
        while (d->resamplePos < 1.0)
        {
            float t = (float)d->resamplePos;
            WriteSample(d->prevL + (l - d->prevL) * t,
                        d->prevR + (r - d->prevR) * t);
            d->resamplePos += step;
        }
        d->resamplePos -= 1.0;

        d->prevL = l;
        d->prevR = r;
    }

    ReleaseSRWLockExclusive(&d->lock);
}

// --- consumer ----------------------------------------------------------------

// Full-precision twin of GetWaveform.  Winamp's visualization API only ever
// carried 8-bit samples, so the engine was built around them; on quiet passages
// that quantization throws away most of the signal the beat detection has to
// work with.  Nothing else differs -- same ring buffer, same gain, same range.
bool CLoopbackCapture::GetWaveformFloat(float* outL, float* outR)
{
    Impl* d = m_impl;
    const float gain = m_gain;
    bool anySound = false;

    AcquireSRWLockShared(&d->lock);
    LONG w = d->ringWrite;
    for (int i = 0; i < MILK_WAVEFORM_SAMPLES; i++)
    {
        LONG idx = (w - MILK_WAVEFORM_SAMPLES + i) & RING_MASK;
        float l = d->ringL[idx] * gain;
        float r = d->ringR[idx] * gain;

        if (l > 0.002f || l < -0.002f || r > 0.002f || r < -0.002f)
            anySound = true;

        // Same scale the 8-bit path lands on, just without the rounding.
        if (l > 1.0f) l = 1.0f; else if (l < -1.0f) l = -1.0f;
        if (r > 1.0f) r = 1.0f; else if (r < -1.0f) r = -1.0f;
        outL[i] = l * 127.0f;
        outR[i] = r * 127.0f;
    }
    ReleaseSRWLockShared(&d->lock);

    return anySound;
}

bool CLoopbackCapture::GetWaveform(unsigned char* outL, unsigned char* outR)
{
    Impl* d = m_impl;
    const float gain = m_gain;
    bool anySound = false;

    AcquireSRWLockShared(&d->lock);
    LONG w = d->ringWrite;
    for (int i = 0; i < MILK_WAVEFORM_SAMPLES; i++)
    {
        LONG idx = (w - MILK_WAVEFORM_SAMPLES + i) & RING_MASK;
        float l = d->ringL[idx] * gain;
        float r = d->ringR[idx] * gain;

        if (l > 0.002f || l < -0.002f || r > 0.002f || r < -0.002f)
            anySound = true;

        // Winamp's vis API carries *signed* 8-bit samples in an unsigned char
        // array: silence is 0, not 128.  MilkDrop's ((v ^ 128) - 128) at
        // pluginshell.cpp:2075 is the round trip for that -- flipping the top
        // bit turns signed into offset-binary, and the subtraction turns it
        // back.  Centring on 128 here instead would make the engine read
        // silence as -128 and invert the sign of every sample.
        int li = (int)(l * 127.0f);
        int ri = (int)(r * 127.0f);
        if (li < -127) li = -127; else if (li > 127) li = 127;
        if (ri < -127) ri = -127; else if (ri > 127) ri = 127;
        outL[i] = (unsigned char)(signed char)li;
        outR[i] = (unsigned char)(signed char)ri;
    }
    ReleaseSRWLockShared(&d->lock);

    return anySound;
}

void CLoopbackCapture::GetStats(float* rmsL, float* rmsR, float* peak) const
{
    Impl* d = m_impl;
    double sl = 0, sr = 0;
    float  pk = 0;

    AcquireSRWLockShared(&d->lock);
    LONG w = d->ringWrite;
    for (int i = 0; i < MILK_WAVEFORM_SAMPLES; i++)
    {
        LONG idx = (w - MILK_WAVEFORM_SAMPLES + i) & RING_MASK;
        float l = d->ringL[idx], r = d->ringR[idx];
        sl += (double)l * l;
        sr += (double)r * r;
        if (fabsf(l) > pk) pk = fabsf(l);
        if (fabsf(r) > pk) pk = fabsf(r);
    }
    ReleaseSRWLockShared(&d->lock);

    if (rmsL) *rmsL = (float)sqrt(sl / MILK_WAVEFORM_SAMPLES);
    if (rmsR) *rmsR = (float)sqrt(sr / MILK_WAVEFORM_SAMPLES);
    if (peak) *peak = pk;
}

void CLoopbackCapture::GetDeviceName(wchar_t* buf, int cchBuf) const
{
    if (!buf || cchBuf <= 0) return;
    AcquireSRWLockShared(&m_impl->lock);
    wcsncpy_s(buf, cchBuf, m_impl->deviceName, _TRUNCATE);
    ReleaseSRWLockShared(&m_impl->lock);
}
