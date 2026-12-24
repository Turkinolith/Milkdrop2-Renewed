// -----------------------------------------------------------------------------
// The one place the MilkDrop engine is allowed to call back into the standalone
// host.
//
// Two things the engine's UI needs that Winamp used to provide:
//
//   * the settings dialog.  It picks the display adapter and resolution, so it
//     has to run with DirectX torn down -- which under Winamp meant quitting the
//     visualizer and opening Preferences.  Here the host can do that cycle
//     itself, so a menu item just asks for it and the render loop obliges.
//
//   * the input gain.  There is no mixer to lean on: the engine reads a
//     system-wide loopback capture that the host owns.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_HOST_BRIDGE_H__
#define __MILKDROP_STANDALONE_HOST_BRIDGE_H__

#include <guiddef.h>   // GUID, for the --monitor override below

class CLoopbackCapture;
#include <stdint.h>

struct IDirect3DDevice9;

namespace HostBridge
{
    // The audio source, owned here so both the host loop and the engine's menu
    // can reach it.
    CLoopbackCapture& Audio();

    // Settings dialog.  The engine sets the request; the host's render loop
    // consumes it, tears DirectX down, shows the dialog, and restarts.
    void RequestConfigPanel();
    bool ConsumeConfigPanelRequest();

    // True while the host is tearing MilkDrop down and building it back up
    // around the settings dialog.  The shell's WM_DESTROY handler answers a
    // destroyed render window with PostQuitMessage(0) -- correct when Winamp's
    // visualizer thread is ending, fatal here, where that WM_QUIT would end the
    // host's message loop.  This flag tells it the teardown is temporary.
    void BeginRestart();
    void EndRestart();
    bool IsRestarting();

    // Fills 576 samples per channel at full precision, in the same -127..127
    // range the engine's waveform arrays use.  Returns false only when the
    // buffers are unusable; the caller then keeps the 8-bit data it was handed.
    // Silence reads as zeros, which is what the 8-bit path produces too.
    // In index mode this returns the synthetic signal instead; see below.
    bool FetchWaveformFloat(float* outL, float* outR);

    // Input gain applied before the engine's 8-bit waveform quantization.
    float GetAudioGain();
    void  SetAudioGain(float gain);

    // Command-line overrides.  These have to reach the engine at three
    // different moments -- the screen mode is decided inside
    // PluginPreInitialize, the preset directory is only known after the
    // plugin's own config read, and a specific preset can only be loaded once
    // DirectX is up -- so they are parked here rather than threaded through
    // several signatures.  Unset fields keep whatever the ini says.
    struct StartupOverrides
    {
        int            fullscreen;   // -1 unset, 0 windowed, 1 fullscreen
        int            monitor;      // -1 unset, else adapter ordinal
        const wchar_t* presetDir;    // NULL unset
        const wchar_t* preset;       // NULL unset
    };

    const StartupOverrides& Startup();
    void SetStartup(const StartupOverrides& o);

    // Fills in the adapter identity the engine matches on, for --monitor N.
    // Done by enumerating D3D9 adapters the same way the settings dialog does,
    // so the engine's existing "find the adapter whose GUID and DeviceName
    // match" logic selects it without any change.
    void ApplyMonitorOverride(int ordinal,
                              GUID* fsGuid, char* fsDeviceName,
                              GUID* wGuid,  char* wDeviceName);

    // The gain levels offered in the context menu, coarse enough to be useful
    // by ear and few enough to fit a submenu.
    extern const float kGainLevels[];
    extern const int   kNumGainLevels;

    // --- Drawing during nested message loops ----------------------------------
    // An open menu, or a scroll bar being dragged, makes Windows run a message
    // loop of its own inside whichever handler started it, and the main loop --
    // which does the drawing -- waits until that ends.  These let such a handler
    // draw frames meanwhile.
    //
    // PumpFrame draws one frame.  False if there is nothing to draw: no main
    // loop, a frame already being drawn, or the engine asked to stop.
    bool PumpFrame();

    // Draws frames until a message is waiting for the nested loop.
    void PumpFramesWhileIdle();

    // Keeps frames coming for as long as it exists.  Put one on the stack around
    // the call that runs the nested loop.  (It is a timer that calls
    // PumpFramesWhileIdle, so the loop has to dispatch messages, as menu and
    // scroll-bar loops do.)
    class NestedLoopFrames
    {
    public:
        NestedLoopFrames();
        ~NestedLoopFrames();
    private:
        uintptr_t m_timer;
        NestedLoopFrames(const NestedLoopFrames&);
        void operator=(const NestedLoopFrames&);
    };

    // How the main loop supplies the drawing.  Returns false to stop.
    typedef bool (*FrameFn)();
    void SetFramePump(FrameFn fn);           // NULL turns it off

    // --- Index mode (--index) ------------------------------------------------
    // An offline pass renders every preset to produce a thumbnail and a set of
    // character metrics.  Three things have to differ from a live run, and the
    // engine reaches them from three different places, so -- like the startup
    // overrides -- they are parked here:
    //
    //   * A virtual clock.  Each frame advances exactly 1/fps seconds, so a
    //     preset develops identically however fast the GPU is, and the run
    //     need not wait for vsync.  (CPluginShell::DoTime)
    //
    //   * A synthetic, deterministic audio signal.  Indexed in silence, an
    //     audio-reactive preset would be thumbnailed sitting idle and measured
    //     as calm.  (FetchWaveformFloat)
    //
    //   * A hook called once the preset has been drawn but before any overlay,
    //     menu or text, so a capture shows the preset and nothing else.
    //     (CPluginShell::DrawAndDisplay)

    void  SetIndexMode(float virtualFps);    // 0 turns it off
    float IndexVirtualFps();                 // 0 when not indexing

    // Restarts the synthetic signal from its first sample, so every preset is
    // measured against exactly the same audio.
    void  ResetSyntheticAudio();

    // Called with the device and the region of the back buffer that is actually
    // shown.  In windowed mode the back buffer is an oversized canvas and only
    // its centre is presented.
    typedef void (*PresetDrawnHook)(IDirect3DDevice9* device,
                                    int left, int top, int width, int height,
                                    void* context);
    void SetPresetDrawnHook(PresetDrawnHook hook, void* context);
    void OnPresetDrawn(IDirect3DDevice9* device, int left, int top, int width, int height);
}

#endif // __MILKDROP_STANDALONE_HOST_BRIDGE_H__
