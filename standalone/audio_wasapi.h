// -----------------------------------------------------------------------------
// WASAPI loopback capture: the audio source that replaces Winamp.
//
// MilkDrop's engine consumes exactly what Winamp used to push at it -- 576
// samples per channel, signed 8-bit in an unsigned char array (Winamp's
// convention: silence is 0), nominally at 44100 Hz
// (see CPluginShell::AnalyzeNewSound).  This class produces that from whatever
// is currently playing on the Windows default render endpoint, and follows the
// user switching output devices while running.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_AUDIO_WASAPI_H__
#define __MILKDROP_STANDALONE_AUDIO_WASAPI_H__

#include <windows.h>

#define MILK_WAVEFORM_SAMPLES 576
#define MILK_TARGET_RATE      44100

class CLoopbackCapture
{
public:
    CLoopbackCapture();
    ~CLoopbackCapture();

    // Starts the capture thread.  Returns false only on unrecoverable failures
    // (no audio endpoint at all); transient problems are retried internally.
    bool Start();
    void Stop();

    // Copies the newest MILK_WAVEFORM_SAMPLES per channel into the caller's
    // buffers, resampled to MILK_TARGET_RATE.  Always fills both buffers --
    // silence yields a flat zero line rather than stale data -- so the caller can
    // ignore the return value and keep rendering.  Returns true if the window
    // contained any non-silent audio.
    bool GetWaveform(unsigned char* outL, unsigned char* outR);

    // The same 576 samples, at full precision instead of quantized to 8 bits.
    // Scaled to the -127..127 range the engine's waveform arrays already use, so
    // it is a drop-in for the 8-bit path with more resolution on quiet material.
    bool GetWaveformFloat(float* outL, float* outR);

    // Input gain applied before the 8-bit quantization.  The 8-bit path is the
    // precision bottleneck on quiet sources, so this is worth exposing.
    void  SetGain(float gain);
    float GetGain() const { return m_gain; }

    // Diagnostics for --selftest-audio and the on-screen status line.
    void GetStats(float* rmsL, float* rmsR, float* peak) const;
    void GetDeviceName(wchar_t* buf, int cchBuf) const;
    bool IsRunning() const { return m_running != 0; }

    // Set by the device-notification client; the capture thread acts on it.
    void RequestDeviceReset() { InterlockedExchange(&m_deviceChanged, 1); }

private:
    static DWORD WINAPI ThreadProc(void* self);
    void   Run();
    bool   OpenDevice();
    void   CloseDevice();
    void   PushFrames(const void* data, UINT32 frames, bool silent);
    void   PushSilence(UINT32 frames);
    void   WriteSample(float l, float r);

    struct Impl;
    Impl*  m_impl;

    HANDLE m_thread;
    HANDLE m_stopEvent;
    volatile LONG m_running;
    volatile LONG m_deviceChanged;
    float  m_gain;
};

#endif // __MILKDROP_STANDALONE_AUDIO_WASAPI_H__
