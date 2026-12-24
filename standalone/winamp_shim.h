// -----------------------------------------------------------------------------
// A hidden window that answers the WM_WA_IPC messages MilkDrop sends to Winamp.
//
// The engine talks to its host through ~40 SendMessage/PostMessage call sites
// scattered across vis_milk2.  Standing up a window that speaks that protocol
// lets every one of those sites stay exactly as written, which keeps the port's
// diff against the 2013 sources small and reviewable.
//
// Transport commands (next/prev/play/pause/volume) are translated into system
// media keys, so MilkDrop's P/B/V keys drive whatever app is actually playing.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_WINAMP_SHIM_H__
#define __MILKDROP_STANDALONE_WINAMP_SHIM_H__

#include <windows.h>

namespace WinampShim
{
    // Creates the hidden window.  Returns NULL on failure.
    HWND Create(HINSTANCE hInstance);
    void Destroy();
    HWND Get();

    // Directory reported for IPC_GETPLUGINDIRECTORYW / IPC_GETINIDIRECTORYW.
    // Defaults to the executable's own directory; MilkDrop appends "Milkdrop2\"
    // to it to find data\, presets\ and textures\.
    void SetDataDirectory(const wchar_t* path);

    // Title reported for IPC_GETPLAYLISTTITLEW, shown by MilkDrop's song-title
    // overlay.  Empty until something sets it.
    void SetSongTitle(const wchar_t* title);
}

#endif // __MILKDROP_STANDALONE_WINAMP_SHIM_H__
