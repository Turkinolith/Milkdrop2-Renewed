// The hidden Winamp stand-in window.  See winamp_shim.h.

#include "winamp_shim.h"
#include <stdlib.h>
#include <string.h>

// WM_WA_IPC is just WM_USER; the IPC id travels in lParam.
#define WM_WA_IPC WM_USER

// The subset of Winamp's IPC ids MilkDrop actually sends.  Values are from
// Winamp/wa_ipc.h; they are repeated here so this file stands on its own.
#define IPC_GETVERSION              0
#define IPC_ISPLAYING             104
#define IPC_GETOUTPUTTIME         105
#define IPC_SETPLAYLISTPOS        121
#define IPC_GETLISTLENGTH         124
#define IPC_GETLISTPOS            125
#define IPC_GETPLAYLISTTITLE      212
#define IPC_GETPLAYLISTTITLEW     213
#define IPC_GET_SHUFFLE           250
#define IPC_GETDIALOGBOXPARENT    365
#define IPC_IS_PLAYING_VIDEO      501
#define IPC_GET_EMBEDIF           505
#define IPC_SETVISWND             611
#define IPC_CB_VISRANDOM          628
#define IPC_SET_VIS_FS_FLAG       631
#define IPC_GETINIDIRECTORYW     1335
#define IPC_GETPLUGINDIRECTORYW  1336
#define IPC_GET_RANDFUNC         3015
#define IPC_USE_UXTHEME_FUNC     3033
#define IPC_GET_D3DX9            3044

// Winamp WM_COMMAND ids MilkDrop posts for transport control.
#define WACMD_PREV        40044
#define WACMD_PLAY        40045
#define WACMD_PAUSE       40046
#define WACMD_STOP        40047
#define WACMD_NEXT        40048
#define WACMD_VOL_UP      40058
#define WACMD_VOL_DOWN    40059

// Reported to the engine as the host version.  MilkDrop gates a few behaviours
// on this: >= 0x2900 selects the modern config layout, and >= 0x4000 skips the
// "this plugin needs music to run" check in vis.cpp -- which must be skipped,
// since there is no playlist to be playing from.
#define SHIM_WINAMP_VERSION  0x5900

namespace {

const wchar_t* kClassName = L"Winamp v1.x";

HWND    s_hwnd = NULL;
wchar_t s_dataDir[MAX_PATH]   = L"";
wchar_t s_songTitle[512]      = L"";
char    s_songTitleA[512]     = "";
CRITICAL_SECTION s_lock;
bool    s_lockReady = false;

// MilkDrop asks Winamp for its RNG so visuals stay in step with the player's
// shuffle.  Nothing to stay in step with here, so hand back the CRT's.
int __cdecl ShimRand(void)
{
    return rand();
}

// Translate a Winamp transport command into the equivalent system media key.
// Because we visualize the system mix rather than our own playlist, this makes
// MilkDrop's transport keys control whichever app is actually producing sound.
void SendMediaKey(WORD vk)
{
    INPUT in[2];
    memset(in, 0, sizeof(in));
    in[0].type           = INPUT_KEYBOARD;
    in[0].ki.wVk         = vk;
    in[1].type           = INPUT_KEYBOARD;
    in[1].ki.wVk         = vk;
    in[1].ki.dwFlags     = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

bool HandleTransportCommand(WPARAM wParam)
{
    switch (LOWORD(wParam))
    {
    case WACMD_PREV:     SendMediaKey(VK_MEDIA_PREV_TRACK); return true;
    case WACMD_NEXT:     SendMediaKey(VK_MEDIA_NEXT_TRACK); return true;
    case WACMD_PLAY:
    case WACMD_PAUSE:    SendMediaKey(VK_MEDIA_PLAY_PAUSE); return true;
    case WACMD_STOP:     SendMediaKey(VK_MEDIA_STOP);       return true;
    case WACMD_VOL_UP:   SendMediaKey(VK_VOLUME_UP);        return true;
    case WACMD_VOL_DOWN: SendMediaKey(VK_VOLUME_DOWN);      return true;
    default:
        // Everything else (shuffle, repeat, open-file, jump-to-file...) is a
        // playlist concept with no standalone equivalent.  Absorb it.
        return false;
    }
}

LRESULT CALLBACK ShimWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_WA_IPC:
        switch (lParam)
        {
        case IPC_GETVERSION:
            return SHIM_WINAMP_VERSION;

        // 1 == playing.  MilkDrop stops animating and dims the display when the
        // host reports anything else, so this is always "playing": the system
        // mix is our stream, and silence is handled as a flat waveform rather
        // than as a stopped player.
        case IPC_ISPLAYING:
            return 1;

        // Position and length are unknowable for a system-wide mix.  0 makes
        // MilkDrop skip the elapsed/remaining time overlay entirely.
        case IPC_GETOUTPUTTIME:
            return 0;

        case IPC_GETLISTLENGTH:
        case IPC_GETLISTPOS:
        case IPC_GET_SHUFFLE:
        case IPC_SETPLAYLISTPOS:
            return 0;

        case IPC_GETPLAYLISTTITLEW:
            return (LRESULT)s_songTitle;

        case IPC_GETPLAYLISTTITLE:
            return (LRESULT)s_songTitleA;

        // MilkDrop appends "Milkdrop2\" to this to find data\, presets\ and
        // textures\.
        case IPC_GETPLUGINDIRECTORYW:
            return (LRESULT)s_dataDir;

        // Deliberately unanswered.  When Winamp supplied an ini directory,
        // CPluginShell built "<inidir>\Plugins\Milkdrop2\milk2.ini" and created
        // that folder with a single CreateDirectory call -- which cannot work
        // here, because the intermediate "Plugins" level does not exist.  The
        // failure was silent and cost every saved setting, and it also broke the
        // config panel's display-adapter list (that enumeration is nested inside
        // the write of milk2_adapters.txt, next to the ini).
        //
        // Returning 0 makes CPluginShell take its no-host fallback and put
        // milk2.ini beside the executable, which is the right layout standalone.
        case IPC_GETINIDIRECTORYW:
            return 0;

        case IPC_GETDIALOGBOXPARENT:
            return (LRESULT)hwnd;

        case IPC_GET_RANDFUNC:
            return (LRESULT)&ShimRand;

        // Returning 0 for IPC_GET_D3DX9 makes FindD3DX9() fall through to its
        // own LoadLibrary search, which is what we want.
        case IPC_GET_D3DX9:
            return 0;

        // Winamp-only concerns: video playback interlock, the embed-window
        // interface, visualiser window registration, fullscreen notification,
        // the random-preset callback, and uxtheme delegation.
        case IPC_IS_PLAYING_VIDEO:
        case IPC_GET_EMBEDIF:
        case IPC_SETVISWND:
        case IPC_SET_VIS_FS_FLAG:
        case IPC_CB_VISRANDOM:
        case IPC_USE_UXTHEME_FUNC:
            return 0;

        default:
            // Playlist-title-by-index (wParam = index, lParam = 213) arrives
            // here too when MilkDrop draws its playlist overlay; there is no
            // playlist, so every entry is blank.
            return 0;
        }

    case WM_COMMAND:
        HandleTransportCommand(wParam);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

namespace WinampShim {

HWND Create(HINSTANCE hInstance)
{
    if (s_hwnd) return s_hwnd;

    if (!s_lockReady)
    {
        InitializeCriticalSection(&s_lock);
        s_lockReady = true;
    }

    if (!s_dataDir[0])
    {
        // Default: the directory holding milkdrop2.exe.  MilkDrop appends
        // "Milkdrop2\" to this to locate data\, presets\ and textures\.
        GetModuleFileNameW(hInstance, s_dataDir, MAX_PATH);
        wchar_t* slash = wcsrchr(s_dataDir, L'\\');
        if (slash) *slash = 0;
    }

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = ShimWndProc;
    wc.hInstance     = hInstance;
    wc.lpszClassName = kClassName;

    // The class name matches Winamp's on purpose: some MilkDrop paths look the
    // host window up by class.  Registration failing because a real Winamp is
    // running is fine -- we only need the window, not the name.
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return NULL;

    s_hwnd = CreateWindowExW(0, kClassName, L"MilkDrop2 host",
                             WS_POPUP, 0, 0, 0, 0,
                             NULL, NULL, hInstance, NULL);
    return s_hwnd;
}

void Destroy()
{
    if (s_hwnd)
    {
        DestroyWindow(s_hwnd);
        s_hwnd = NULL;
    }
    if (s_lockReady)
    {
        DeleteCriticalSection(&s_lock);
        s_lockReady = false;
    }
}

HWND Get()
{
    return s_hwnd;
}

void SetDataDirectory(const wchar_t* path)
{
    if (!path) return;
    wcsncpy_s(s_dataDir, path, _TRUNCATE);

    // MilkDrop appends a backslash itself, so strip any trailing one.
    size_t n = wcslen(s_dataDir);
    while (n > 0 && (s_dataDir[n - 1] == L'\\' || s_dataDir[n - 1] == L'/'))
        s_dataDir[--n] = 0;
}

void SetSongTitle(const wchar_t* title)
{
    if (!s_lockReady) return;
    EnterCriticalSection(&s_lock);
    if (title)
    {
        wcsncpy_s(s_songTitle, title, _TRUNCATE);
        WideCharToMultiByte(CP_ACP, 0, s_songTitle, -1,
                            s_songTitleA, (int)sizeof(s_songTitleA), NULL, NULL);
    }
    else
    {
        s_songTitle[0]  = 0;
        s_songTitleA[0] = 0;
    }
    LeaveCriticalSection(&s_lock);
}

} // namespace WinampShim
