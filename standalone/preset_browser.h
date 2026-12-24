// -----------------------------------------------------------------------------
// The preset browser: a scrollable grid of thumbnails over the whole library.
//
// Phase C of docs/PLAN-preset-library.md.  The plan called for a ListView in
// LVS_ICON mode, which does not survive this corpus: an image list holds every
// bitmap at once, and 10,234 thumbnails at 256x144 is about 1.5 GB.  So this is
// a plain window that draws its own grid, decodes thumbnails only for the rows
// on screen, and keeps a bounded cache of them.
//
// It runs on the host's existing message loop -- a modeless window in the same
// thread -- so clicking a preset can call straight into the engine.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_PRESET_BROWSER_H__
#define __MILKDROP_STANDALONE_PRESET_BROWSER_H__

#include <windows.h>

namespace PresetBrowser
{
    // Shows the browser, or brings it to the front if it is already up.
    // Returns false if the library has not been indexed yet.
    bool Open(HINSTANCE hInstance, HWND hOwner);

    void Close();
    bool IsOpen();

    // The browser loads presets by calling back, so this file stays free of the
    // engine and can be reasoned about on its own.
    typedef void (*LoadPresetFn)(const wchar_t* fullPath);
    void SetLoadHandler(LoadPresetFn fn, const wchar_t* presetDir);
}

#endif // __MILKDROP_STANDALONE_PRESET_BROWSER_H__
