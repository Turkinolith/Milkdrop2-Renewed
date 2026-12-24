// Implementation of the engine-to-host bridge.  See host_bridge.h.

#include "host_bridge.h"
#include "audio_wasapi.h"

#include <windows.h>
#include <d3d9.h>
#include <string.h>
#include <math.h>
#include <cstdint>

namespace HostBridge {

const float kGainLevels[]  = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
const int   kNumGainLevels = (int)(sizeof(kGainLevels) / sizeof(kGainLevels[0]));

namespace {
    // Set from the engine's UI thread, cleared by the render loop.  Both run on
    // the same thread today, but the interlocked pair keeps that from being a
    // silent assumption.
    volatile LONG s_configRequested = 0;
    volatile LONG s_restarting      = 0;
}

CLoopbackCapture& Audio()
{
    // Function-local so construction order is defined no matter which
    // translation unit reaches it first.
    static CLoopbackCapture s_audio;
    return s_audio;
}

void BeginRestart()
{
    InterlockedExchange(&s_restarting, 1);
}

void EndRestart()
{
    InterlockedExchange(&s_restarting, 0);
}

bool IsRestarting()
{
    return InterlockedCompareExchange(&s_restarting, 0, 0) != 0;
}

void RequestConfigPanel()
{
    InterlockedExchange(&s_configRequested, 1);
}

bool ConsumeConfigPanelRequest()
{
    return InterlockedExchange(&s_configRequested, 0) != 0;
}

namespace {
    StartupOverrides s_startup = { -1, -1, NULL, NULL };
}

const StartupOverrides& Startup()
{
    return s_startup;
}

void SetStartup(const StartupOverrides& o)
{
    s_startup = o;
}

void ApplyMonitorOverride(int ordinal,
                          GUID* fsGuid, char* fsDeviceName,
                          GUID* wGuid,  char* wDeviceName)
{
    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return;

    D3DADAPTER_IDENTIFIER9 id;
    if (ordinal >= 0 && (UINT)ordinal < d3d->GetAdapterCount() &&
        d3d->GetAdapterIdentifier((UINT)ordinal, 0, &id) == D3D_OK)
    {
        // The engine picks its adapter by matching both of these, so writing
        // them is enough -- no engine-side change needed.
        if (fsGuid) *fsGuid = id.DeviceIdentifier;
        if (wGuid)  *wGuid  = id.DeviceIdentifier;
        if (fsDeviceName) strncpy_s(fsDeviceName, 256, id.DeviceName, _TRUNCATE);
        if (wDeviceName)  strncpy_s(wDeviceName,  256, id.DeviceName, _TRUNCATE);
    }

    d3d->Release();
}

// --- index mode --------------------------------------------------------------

namespace {
    float           s_indexFps  = 0.0f;
    uint64_t        s_synthPos  = 0;      // absolute sample index of the next window
    PresetDrawnHook s_hook      = NULL;
    void*           s_hookCtx   = NULL;

    const double kRate = 44100.0;         // the rate the engine's FFT assumes
    const double kBeat = 0.5;             // seconds per beat: 120 bpm
    const double kPi   = 3.14159265358979323846;

    // Deterministic noise keyed by absolute sample index (a splitmix64 hash),
    // so the signal is a pure function of time and does not depend on how
    // often, or in what size windows, it is sampled.
    double Noise(uint64_t n)
    {
        uint64_t x = n * 0x9E3779B97F4A7C15ull;
        x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
        x ^= x >> 27; x *= 0x94D049BB133111EBull;
        x ^= x >> 31;
        return (double)(x >> 11) / (double)(1ull << 53) * 2.0 - 1.0;   // [-1, 1)
    }

    // A plain four-on-the-floor pattern: kick on every beat, snare on 2 and 4,
    // a closed hat on every eighth, and a quiet sustained chord so the mid band
    // is never empty.  It is not meant to sound good.  It is meant to put
    // energy into all three of MilkDrop's bands with a clear pulse, identically
    // for every preset.
    double SynthSample(uint64_t n)
    {
        const double t       = (double)n / kRate;
        const double beatT   = fmod(t, kBeat);          // time since the last beat
        const double eighthT = fmod(t, kBeat * 0.5);
        const int    beatNum = (int)fmod(floor(t / kBeat), 4.0);

        // kick: pitch falls from 120 to 45 Hz as it decays.  The phase is the
        // integral of that frequency curve, so the sweep has no clicks.
        const double kickPhase = 2.0 * kPi * (45.0 * beatT + 75.0 * 0.03 * (1.0 - exp(-beatT / 0.03)));
        const double kick      = 0.60 * exp(-beatT / 0.12) * sin(kickPhase);

        // snare: noise plus a 190 Hz body, on beats 2 and 4
        double snare = 0.0;
        if (beatNum == 1 || beatNum == 3)
            snare = exp(-beatT / 0.08) * (0.28 * Noise(n) + 0.12 * sin(2.0 * kPi * 190.0 * beatT));

        // hat: differenced noise is a crude but adequate high-pass
        const double hat = 0.10 * exp(-eighthT / 0.02) * (Noise(n) - Noise(n - 1));

        // pad: an A minor triad, quiet
        const double pad = 0.04 * (sin(2.0 * kPi * 220.00 * t) +
                                   sin(2.0 * kPi * 261.63 * t) +
                                   sin(2.0 * kPi * 329.63 * t));

        double v = kick + snare + hat + pad;
        if (v >  1.0) v =  1.0;
        if (v < -1.0) v = -1.0;
        return v;
    }
}

void SetIndexMode(float virtualFps)
{
    s_indexFps = virtualFps > 0.0f ? virtualFps : 0.0f;
    s_synthPos = 0;
}

float IndexVirtualFps()
{
    return s_indexFps;
}

void ResetSyntheticAudio()
{
    s_synthPos = 0;
}

void SetPresetDrawnHook(PresetDrawnHook hook, void* context)
{
    s_hook    = hook;
    s_hookCtx = context;
}

void OnPresetDrawn(IDirect3DDevice9* device, int left, int top, int width, int height)
{
    if (s_hook)
        s_hook(device, left, top, width, height, s_hookCtx);
}

bool FetchWaveformFloat(float* outL, float* outR)
{
    if (!outL || !outR) return false;

    if (s_indexFps > 0.0f)
    {
        // Mono: both channels identical.  Presets that draw the stereo
        // difference will show a flat line for it, which is honest -- the
        // alternative is inventing a stereo image for a synthetic signal.
        for (int i = 0; i < 576; i++)
            outL[i] = outR[i] = (float)(SynthSample(s_synthPos + i) * 127.0);

        // One frame's worth of audio on the virtual clock.
        s_synthPos += (uint64_t)(kRate / s_indexFps + 0.5);
        return true;
    }

    // Deliberately ignoring GetWaveformFloat's "was there sound" result.  That
    // flag is false for audio merely below its threshold, and quiet audio is
    // precisely what the full-precision path exists to serve -- gating on it
    // would drop back to 8 bits in the one case that matters.  The buffer is
    // valid either way; silence simply reads as zeros, exactly as the 8-bit
    // path would give.
    Audio().GetWaveformFloat(outL, outR);
    return true;
}

float GetAudioGain()
{
    return Audio().GetGain();
}

void SetAudioGain(float gain)
{
    Audio().SetGain(gain);
}

namespace {
    FrameFn s_frameFn = NULL;
}

void SetFramePump(FrameFn fn)
{
    s_frameFn = fn;
}

bool PumpFrame()
{
    return s_frameFn && s_frameFn();
}

void PumpFramesWhileIdle()
{
    MSG msg;
    while (PumpFrame() && !PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE))
        ;
}

static void CALLBACK NestedLoopTimer(HWND, UINT, UINT_PTR, DWORD)
{
    PumpFramesWhileIdle();
}

NestedLoopFrames::NestedLoopFrames()
    : m_timer(SetTimer(NULL, 0, USER_TIMER_MINIMUM, NestedLoopTimer))
{
}

NestedLoopFrames::~NestedLoopFrames()
{
    if (m_timer)
        KillTimer(NULL, m_timer);
}

} // namespace HostBridge
