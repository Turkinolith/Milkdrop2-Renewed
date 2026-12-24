// -----------------------------------------------------------------------------
// Stand-in for Winamp's Wasabi language service.
//
// MilkDrop pulled every user-visible string through WASABI_API_LNGSTRING*, which
// asked Winamp's language service for a (possibly localized) resource string.
// The English originals already live in vis_milk2/plugin.rc, so the whole
// service reduces to LoadString against our own module.
//
// vis_milk2/api.h includes this instead of the Agave/Wasabi headers.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_COMPAT_WASABI_SHIM_H__
#define __MILKDROP_COMPAT_WASABI_SHIM_H__

#include <windows.h>
#include <locale.h>

#ifdef __cplusplus
extern "C" {
#endif

// Set once at startup by the host (standalone/main.cpp).
extern HINSTANCE g_hInstance;

// The "C" numeric locale used for all preset float parsing, so a user running
// under a comma-decimal locale still reads presets correctly.  Winamp used to
// hand this over; we create it ourselves.  Initialized by MilkCompatInit().
extern _locale_t g_use_C_locale;

void MilkCompatInit(HINSTANCE hInstance);
void MilkCompatShutdown(void);

// Resource-string loaders.
//
// The *NoBuf variants return a pointer into a small rotating pool of static
// buffers, matching the lifetime contract of Winamp's GetString/GetStringW:
// the result is valid until several more calls have been made.  Callers that
// need to hold a string use the _BUF forms instead.
wchar_t*       MilkStringW(UINT uID);
wchar_t*       MilkStringWBuf(UINT uID, wchar_t* buf, int cchBuf);
char*          MilkStringA(UINT uID);
char*          MilkStringABuf(UINT uID, char* buf, int cchBuf);

#ifdef __cplusplus
}
#endif

// --- the macros vis_milk2 actually uses --------------------------------------

#define WASABI_API_ORIG_HINST   g_hInstance
#define WASABI_API_LNG_HINST    g_hInstance

#define WASABI_API_LNGSTRINGW(uID)                  MilkStringW(uID)
#define WASABI_API_LNGSTRINGW_BUF(uID, buf, len)    MilkStringWBuf(uID, buf, len)
#define WASABI_API_LNGSTRING(uID)                   MilkStringA(uID)
#define WASABI_API_LNGSTRING_BUF(uID, buf, len)     MilkStringABuf(uID, buf, len)

#define WASABI_API_DIALOGBOXPARAMW(id, parent, proc, param) \
        DialogBoxParamW(g_hInstance, MAKEINTRESOURCEW(id), parent, (DLGPROC)(proc), (LPARAM)(param))
#define WASABI_API_DIALOGBOXW(id, parent, proc) \
        DialogBoxParamW(g_hInstance, MAKEINTRESOURCEW(id), parent, (DLGPROC)(proc), 0)
#define WASABI_API_CREATEDIALOGPARAMW(id, parent, proc, param) \
        CreateDialogParamW(g_hInstance, MAKEINTRESOURCEW(id), parent, (DLGPROC)(proc), (LPARAM)(param))
#define WASABI_API_LOADMENU(id) \
        LoadMenu(g_hInstance, MAKEINTRESOURCE(id))
#define WASABI_API_LOADMENUW(id) \
        LoadMenuW(g_hInstance, MAKEINTRESOURCEW(id))

// No language DLL to start; resources come from our own module.
#define WASABI_API_START_LANG(orig_hinst, guid)     ((void)0)

#endif // __MILKDROP_COMPAT_WASABI_SHIM_H__
