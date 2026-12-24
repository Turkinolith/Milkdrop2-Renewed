// Implementation of the Wasabi language-service stand-in.  See wasabi_shim.h.

#include "wasabi_shim.h"
#include <stdio.h>

HINSTANCE g_hInstance    = NULL;
_locale_t g_use_C_locale = NULL;

// Rotating pool for the "temporary string" contract.  MilkDrop nests at most a
// couple of these per expression (e.g. a MessageBox title and body), so eight
// slots is comfortable headroom.
#define STR_POOL_SLOTS  8
#define STR_POOL_CHARS  1024

static wchar_t s_poolW[STR_POOL_SLOTS][STR_POOL_CHARS];
static char    s_poolA[STR_POOL_SLOTS][STR_POOL_CHARS];
static LONG    s_nextW = 0;
static LONG    s_nextA = 0;

void MilkCompatInit(HINSTANCE hInstance)
{
    g_hInstance = hInstance;
    if (!g_use_C_locale)
        g_use_C_locale = _create_locale(LC_ALL, "C");
}

void MilkCompatShutdown(void)
{
    if (g_use_C_locale)
    {
        _free_locale(g_use_C_locale);
        g_use_C_locale = NULL;
    }
}

wchar_t* MilkStringWBuf(UINT uID, wchar_t* buf, int cchBuf)
{
    if (!buf || cchBuf <= 0)
        return buf;

    buf[0] = 0;
    if (!LoadStringW(g_hInstance, uID, buf, cchBuf))
    {
        // Missing resource: show the id rather than an empty string, so a gap in
        // plugin.rc is visible instead of silently blank UI.
        _snwprintf(buf, cchBuf, L"<string %u>", uID);
        buf[cchBuf - 1] = 0;
    }
    return buf;
}

char* MilkStringABuf(UINT uID, char* buf, int cchBuf)
{
    if (!buf || cchBuf <= 0)
        return buf;

    buf[0] = 0;
    if (!LoadStringA(g_hInstance, uID, buf, cchBuf))
    {
        _snprintf(buf, cchBuf, "<string %u>", uID);
        buf[cchBuf - 1] = 0;
    }
    return buf;
}

wchar_t* MilkStringW(UINT uID)
{
    LONG slot = (InterlockedIncrement(&s_nextW) - 1) & (STR_POOL_SLOTS - 1);
    return MilkStringWBuf(uID, s_poolW[slot], STR_POOL_CHARS);
}

char* MilkStringA(UINT uID)
{
    LONG slot = (InterlockedIncrement(&s_nextA) - 1) & (STR_POOL_SLOTS - 1);
    return MilkStringABuf(uID, s_poolA[slot], STR_POOL_CHARS);
}
