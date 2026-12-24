// -----------------------------------------------------------------------------
// Stubs for the three entry points MilkDrop imported from Winamp's
// vms_desktop.lib / vms_desktop.dll.
//
// Those functions injected a hook into explorer.exe's desktop ListView so
// MilkDrop's "desktop mode" could draw behind the real desktop icons and read
// their positions.  That is not something this port wants to do to a Windows 11
// machine, so DESKTOP screen mode is disabled (CPluginShell forces
// m_start_desktop = 0 and the config UI hides the option) and these stubs exist
// only to satisfy the linker.
//
// They are written to fail safely rather than to do nothing quietly: setHook
// reports failure, which is the same signal MilkDrop already handles when
// vms_desktop.dll is missing.
// -----------------------------------------------------------------------------

#include <windows.h>

int setHook(HWND hlv, HWND w, int version)
{
    (void)hlv; (void)w; (void)version;
    return 0;   // 0 == "could not hook"; MilkDrop falls back gracefully.
}

void removeHook()
{
}

void getItemData(int x)
{
    // Only ever reached from desktop mode, which cannot start.  Without the
    // hook there are no desktop icons to enumerate, so there is nothing to
    // report back.
    (void)x;
}
