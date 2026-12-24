// -----------------------------------------------------------------------------
// milkdrop2.exe -- standalone host for the MilkDrop 2 engine.
//
// Winamp used to own three things the engine needs: a parent window speaking
// WM_WA_IPC, a message pump, and 576 waveform samples per frame.  This file
// supplies the pump and the audio; winamp_shim.cpp supplies the window.
//
// The engine itself is driven through exactly the entry points Winamp used --
// init() / render1() / quit() on the mod1 module in vis_milk2/vis.cpp -- so the
// 2013 sources keep working as written.
// -----------------------------------------------------------------------------

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>

#include "audio_wasapi.h"
#include "host_bridge.h"
#include "soak.h"
#include "beat_selftest.h"
#include "preset_index.h"
#include "preset_browser.h"
#include "library_selftest.h"
#include "winamp_shim.h"
#include "compat/wasabi_shim.h"
#include "../Winamp/vis.h"
#include "../vis_milk2/plugin.h"

// Defined in vis_milk2/vis.cpp.
extern CPlugin g_plugin;
extern winampVisModule mod1;
extern void config(struct winampVisModule* this_mod);
extern int  init(struct winampVisModule* this_mod);
extern int  render1(struct winampVisModule* this_mod);
extern void quit(struct winampVisModule* this_mod);
extern void MilkLoadKeyMappings();

// --- diagnostics, shared with soak.cpp -------------------------------------

// This is a GUI-subsystem binary, so CRT stdio is not reliably wired to
// anything.  Diagnostics therefore go straight to the standard output HANDLE:
// WriteConsoleW when that is a console, UTF-8 through WriteFile when it has been
// redirected to a file or pipe.  If there is no handle at all (launched from a
// terminal without redirection), borrow the parent's console first.
static HANDLE g_out = NULL;

void OpenDiagnosticOutput()
{
    if (g_out) return;

    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_out && g_out != INVALID_HANDLE_VALUE)
        return;

    g_out = NULL;
    if (AttachConsole(ATTACH_PARENT_PROCESS))
    {
        HANDLE h = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE)
            g_out = h;
    }
}

void Out(const wchar_t* fmt, ...)
{
    if (!g_out) return;

    wchar_t buf[2048];
    va_list args;
    va_start(args, fmt);
    int n = _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, args);
    va_end(args);
    if (n <= 0) return;

    DWORD mode = 0, written = 0;
    if (GetConsoleMode(g_out, &mode))
    {
        WriteConsoleW(g_out, buf, (DWORD)n, &written, NULL);
    }
    else
    {
        char utf8[8192];
        int bytes = WideCharToMultiByte(CP_UTF8, 0, buf, n, utf8, sizeof(utf8), NULL, NULL);
        if (bytes > 0)
            WriteFile(g_out, utf8, (DWORD)bytes, &written, NULL);
    }
}

namespace {

// The capture lives in host_bridge.cpp; both this loop and MilkDrop's Audio Gain
// menu need to reach it.
CLoopbackCapture& g_audio = HostBridge::Audio();

// --- DPI ---------------------------------------------------------------------

// SetProcessDpiAwarenessContext is Windows 10 1703+; resolved dynamically so the
// exe still starts on older builds rather than failing to load.
void MakeDpiAware()
{
    typedef BOOL (WINAPI *PFN_SetCtx)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32)
    {
        PFN_SetCtx p = (PFN_SetCtx)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
        if (p && p((HANDLE)-4))
            return;
    }
    SetProcessDPIAware();
}

// Captures for a couple of seconds and reports levels, so an audio problem can
// be diagnosed without the renderer in the way.
int RunAudioSelfTest()
{
    OpenDiagnosticOutput();

    if (!g_audio.Start())
    {
        Out(L"FAILED: could not start loopback capture.\r\n");
        return 1;
    }

    // Give the capture thread a moment to open the endpoint.
    Sleep(300);

    wchar_t name[256];
    g_audio.GetDeviceName(name, 256);
    Out(L"Capturing from: %s\r\n", name);
    Out(L"gain: %.2f\r\n\r\n", g_audio.GetGain());
    Out(L"%-8s %-10s %-10s %-10s\r\n", L"t", L"rmsL", L"rmsR", L"peak");

    bool heardAnything = false;
    for (int i = 0; i < 20; i++)
    {
        Sleep(100);
        float rmsL = 0, rmsR = 0, peak = 0;
        g_audio.GetStats(&rmsL, &rmsR, &peak);
        if (peak > 0.002f) heardAnything = true;
        Out(L"%-8.1f %-10.5f %-10.5f %-10.5f\r\n", (i + 1) * 0.1f, rmsL, rmsR, peak);
    }

    // How much the old 8-bit path was actually throwing away, on this signal.
    // The engine now reads full-precision samples; this quantifies the
    // difference rather than asserting it.
    {
        float fl[576], fr[576];
        unsigned char bl[576], br[576];
        g_audio.GetWaveformFloat(fl, fr);
        g_audio.GetWaveform(bl, br);

        double err = 0.0, sig = 0.0;
        int distinct[256] = {0};
        int nDistinct = 0;
        for (int i = 0; i < 576; i++)
        {
            float quantized = (float)((bl[i] ^ 128) - 128);
            double d = fl[i] - quantized;
            err += d * d;
            sig += (double)fl[i] * fl[i];
            if (!distinct[bl[i]]) { distinct[bl[i]] = 1; nDistinct++; }
        }
        Out(L"\r\n8-bit quantization on this signal:\r\n");
        Out(L"  distinct levels used : %d of 256\r\n", nDistinct);
        if (sig > 0.0)
            Out(L"  error vs full precision: %.1f%% of signal RMS\r\n",
                100.0 * sqrt(err / 576.0) / sqrt(sig / 576.0));
        Out(L"  (the engine now reads the full-precision samples)\r\n");
    }

    g_audio.Stop();

    if (!heardAnything)
    {
        Out(L"\r\nNo signal detected. Loopback only sees audio that is actually\r\n"
            L"playing on the default output device -- start playback and retry.\r\n");
        return 2;
    }
    Out(L"\r\nOK: signal present on the default output device.\r\n");
    return 0;
}

// --- fatal errors ------------------------------------------------------------

void Fatal(const wchar_t* msg)
{
    MessageBoxW(NULL, msg, L"MilkDrop 2", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

// MilkDrop refuses to initialize without data\*.fx, and its own error message
// points at a plug-in folder that does not exist here.  Detect the common case
// up front and say something actionable instead.
bool CheckAssets(const wchar_t* exeDir)
{
    wchar_t probe[MAX_PATH];
    swprintf_s(probe, L"%s\\Milkdrop2\\data\\include.fx", exeDir);
    if (GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES)
        return true;

    wchar_t msg[1024];
    swprintf_s(msg,
        L"MilkDrop's shader templates are missing.\n\n"
        L"Expected:\n    %s\n\n"
        L"The engine cannot start without the eight data\\*.fx files "
        L"(include.fx, warp_vs.fx, warp_ps.fx, comp_vs.fx, comp_ps.fx, "
        L"blur_vs.fx, blur1_ps.fx, blur2_ps.fx).\n\n"
        L"They are part of this program.  Building it again puts them back.",
        probe);
    Fatal(msg);
    return false;
}

// --- drawing -----------------------------------------------------------------

bool g_stopRequested = false;

// Draws one frame.  Called by the main loop, and through HostBridge::PumpFrame
// by handlers that are stuck in a nested message loop.
bool DrawFrame()
{
    static bool s_drawing = false;
    if (s_drawing || g_stopRequested)
        return false;

    s_drawing = true;
    g_audio.GetWaveform(mod1.waveformData[0], mod1.waveformData[1]);

    // render1() returns non-zero when the engine wants to stop -- the user
    // closed the window, or the device was lost unrecoverably.
    if (render1(&mod1) != 0)
        g_stopRequested = true;
    s_drawing = false;

    if (g_stopRequested)
        EndMenu();      // so an open menu cannot hold up the exit
    return !g_stopRequested;
}

} // namespace

// -----------------------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR lpCmdLine, int)
{
    MakeDpiAware();

    // The engine's preset loader runs on a worker thread and touches COM, so
    // apartment-threaded would be wrong here.
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    MilkCompatInit(hInstance);

    // --- command line ---
    bool selfTestAudio = false;
    bool showConfig    = false;
    bool soak          = false;
    bool index         = false;
    bool libTest       = false;
    bool beatTest      = false;
    SoakOptions soakOpt = { NULL, NULL, 4, 0 };
    static wchar_t soakDir[MAX_PATH], soakOut[MAX_PATH];
    IndexOptions indexOpt = { NULL, NULL, 30, 5, 30, 0 };
    static wchar_t indexDir[MAX_PATH], indexOut[MAX_PATH];
    static wchar_t presetDir[MAX_PATH], presetFile[MAX_PATH];
    HostBridge::StartupOverrides startup = { -1, -1, NULL, NULL };
    float gain = 1.0f;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(lpCmdLine, &argc);
        if (argv)
        {
            for (int i = 0; i < argc; i++)
            {
                if (!_wcsicmp(argv[i], L"--selftest-audio"))
                    selfTestAudio = true;
                else if (!_wcsicmp(argv[i], L"--library-selftest"))
                    libTest = true;
                else if (!_wcsicmp(argv[i], L"--beat-selftest"))
                    beatTest = true;
                else if (!_wcsicmp(argv[i], L"--config"))
                    showConfig = true;
                else if (!_wcsicmp(argv[i], L"--soak"))
                {
                    soak = true;
                    // An optional directory may follow; anything starting with
                    // '-' is the next flag, not a path.
                    if (i + 1 < argc && argv[i + 1][0] != L'-')
                    {
                        wcsncpy_s(soakDir, argv[++i], _TRUNCATE);
                        soakOpt.dir = soakDir;
                    }
                }
                else if (!_wcsicmp(argv[i], L"--soak-frames") && i + 1 < argc)
                    soakOpt.frames = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--soak-limit") && i + 1 < argc)
                    soakOpt.limit = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--soak-out") && i + 1 < argc)
                {
                    wcsncpy_s(soakOut, argv[++i], _TRUNCATE);
                    soakOpt.outPath = soakOut;
                }
                else if (!_wcsicmp(argv[i], L"--index"))
                {
                    index = true;
                    if (i + 1 < argc && argv[i + 1][0] != L'-')
                    {
                        wcsncpy_s(indexDir, argv[++i], _TRUNCATE);
                        indexOpt.dir = indexDir;
                    }
                }
                else if (!_wcsicmp(argv[i], L"--index-frames") && i + 1 < argc)
                    indexOpt.frames = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--index-samples") && i + 1 < argc)
                    indexOpt.samples = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--index-spacing") && i + 1 < argc)
                    indexOpt.spacing = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--index-limit") && i + 1 < argc)
                    indexOpt.limit = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--index-out") && i + 1 < argc)
                {
                    wcsncpy_s(indexOut, argv[++i], _TRUNCATE);
                    indexOpt.outDir = indexOut;
                }
                else if (!_wcsicmp(argv[i], L"--gain") && i + 1 < argc)
                    gain = (float)_wtof(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--fullscreen"))
                    startup.fullscreen = 1;
                else if (!_wcsicmp(argv[i], L"--windowed"))
                    startup.fullscreen = 0;
                else if (!_wcsicmp(argv[i], L"--monitor") && i + 1 < argc)
                    startup.monitor = _wtoi(argv[++i]);
                else if (!_wcsicmp(argv[i], L"--presetdir") && i + 1 < argc)
                {
                    wcsncpy_s(presetDir, argv[++i], _TRUNCATE);
                    startup.presetDir = presetDir;
                }
                else if (!_wcsicmp(argv[i], L"--preset") && i + 1 < argc)
                {
                    wcsncpy_s(presetFile, argv[++i], _TRUNCATE);
                    startup.preset = presetFile;
                }
            }
            LocalFree(argv);
        }
    }
    g_audio.SetGain(gain);
    HostBridge::SetStartup(startup);

    // Has to be set before init(): the engine reads it while choosing the
    // screen mode, and on every frame to drive its clock.  30fps is the rate
    // presets were authored against.
    if (index)
        HostBridge::SetIndexMode(30.0f);

    // Pure signal processing, driven by synthetic onsets: no window, no
    // DirectX, no audio device.
    if (beatTest)
    {
        int rc = RunBeatSelfTest();
        MilkCompatShutdown();
        CoUninitialize();
        return rc;
    }

    // Pure data: no window, no DirectX, nothing to tear down.
    if (libTest)
    {
        int rc = RunLibrarySelfTest(indexOpt.outDir);
        MilkCompatShutdown();
        CoUninitialize();
        return rc;
    }

    if (selfTestAudio)
    {
        int rc = RunAudioSelfTest();
        MilkCompatShutdown();
        CoUninitialize();
        return rc;
    }

    // --- assets ---
    wchar_t exeDir[MAX_PATH];
    GetModuleFileNameW(hInstance, exeDir, MAX_PATH);
    {
        wchar_t* slash = wcsrchr(exeDir, L'\\');
        if (slash) *slash = 0;
    }
    if (!CheckAssets(exeDir))
    {
        MilkCompatShutdown();
        CoUninitialize();
        return 1;
    }

    // --- host window ---
    HWND hShim = WinampShim::Create(hInstance);
    if (!hShim)
    {
        Fatal(L"Could not create the host window.");
        MilkCompatShutdown();
        CoUninitialize();
        return 1;
    }

    // --- config panel, straight to the dialog ---
    //
    // Optional shortcut; the same dialog is reachable at runtime from the
    // context menu or Alt+K, which routes through ShowConfigPanel() below.
    if (showConfig)
    {
        mod1.hwndParent   = hShim;
        mod1.hDllInstance = hInstance;
        MilkLoadKeyMappings();
        config(&mod1);
        WinampShim::Destroy();
        MilkCompatShutdown();
        CoUninitialize();
        return 0;
    }

    // --- audio ---
    //
    // The soak deliberately renders every preset against silence, so it has no
    // use for a capture at all.  Opening one is not free: starting a stream on
    // an idle endpoint wakes it, and plenty of hardware announces that with a
    // pop -- onboard analog outputs unmute their headphone amp, Bluetooth
    // switches profile.  Unpleasant once, worse on every test run, and for no
    // benefit.
    if (!soak && !index && !g_audio.Start())
    {
        // Not fatal: the capture thread retries, and MilkDrop renders a flat
        // waveform meanwhile.  Better to show the visualizer than to refuse.
        Fatal(L"Could not start audio capture. MilkDrop will run silently and "
              L"keep retrying the default output device.");
    }

    // --- engine ---
    mod1.hwndParent    = hShim;
    mod1.hDllInstance  = hInstance;
    MilkLoadKeyMappings();

    if (init(&mod1) != 0)
    {
        // init() has already shown its own message box explaining what failed.
        g_audio.Stop();
        WinampShim::Destroy();
        MilkCompatShutdown();
        CoUninitialize();
        return 1;
    }

    // --preset can only be honoured once DirectX is up, because loading one
    // compiles its shaders.  Overrides the random preset init() just picked.
    if (startup.preset)
        g_plugin.LoadPreset(startup.preset, 0.0f);

    if (soak)
    {
        int rc = RunPresetSoak(soakOpt);
        quit(&mod1);
        g_audio.Stop();
        WinampShim::Destroy();
        MilkCompatShutdown();
        CoUninitialize();
        return rc;
    }

    if (index)
    {
        int rc = RunPresetIndex(indexOpt);
        quit(&mod1);
        g_audio.Stop();
        WinampShim::Destroy();
        MilkCompatShutdown();
        CoUninitialize();
        return rc;
    }

    // --- main loop ---
    //
    // The settings dialog chooses the display adapter and resolution, so it
    // cannot run with a live D3D device.  When the engine asks for it we shut
    // MilkDrop down, show the dialog, and bring it back up with the new
    // settings -- the same quit/configure/restart cycle a Winamp user did by
    // hand, minus the hand.
    //
    // MilkDrop paces itself (CPluginShell honours max_fps_w / max_fps_fs and
    // calls timeBeginPeriod(1) for it), so this loop renders back to back and
    // does not add a sleep of its own.
    bool running = true;
    HostBridge::SetFramePump(DrawFrame);
    while (running)
    {
        // Bounded, so that a steady stream of messages -- a fast mouse wheel
        // over the preset browser, say -- cannot keep the next frame waiting.
        MSG msg;
        const DWORD drainStart = timeGetTime();
        while (timeGetTime() - drainStart < 4 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        if (!DrawFrame())
            running = false;

        if (running && HostBridge::ConsumeConfigPanelRequest())
        {
            // Tearing the render window down makes the shell post WM_QUIT, which
            // is right when Winamp is ending its visualizer thread and fatal
            // here.  The flag tells it this teardown is temporary.
            HostBridge::BeginRestart();
            PresetBrowser::Close();             // init() reloads what it lists
            HostBridge::SetFramePump(NULL);     // nothing to draw with until init()
            quit(&mod1);            // releases the device and the window
            config(&mod1);          // modal; writes milk2.ini on OK
            int rc = init(&mod1);
            HostBridge::EndRestart();
            HostBridge::SetFramePump(DrawFrame);

            if (rc != 0)
            {
                // Most likely the user picked an adapter or mode this machine
                // cannot do.  init() has already explained itself.
                return 1;
            }
        }
    }

    HostBridge::SetFramePump(NULL);
    PresetBrowser::Close();     // stops its worker threads
    quit(&mod1);
    g_audio.Stop();
    WinampShim::Destroy();
    MilkCompatShutdown();
    CoUninitialize();
    return 0;
}
