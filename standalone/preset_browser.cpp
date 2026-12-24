// See preset_browser.h.

#include "preset_browser.h"
#include "preset_library.h"
#include "host_bridge.h"

#include <wincodec.h>
#include <commctrl.h>
#include <windowsx.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <list>
#include <map>
#include <set>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "comctl32.lib")

namespace PresetBrowser {

namespace {

const wchar_t* kClassName = L"MilkdropPresetBrowser";

// Cell geometry.  Thumbnails are stored at 256x144; drawn smaller so a useful
// number fit on screen, with room under each for its name.
const int kThumbW   = 192;
const int kThumbH   = 108;
const int kLabelH   = 30;
const int kPadX     = 10;
const int kPadY     = 10;
const int kCellW    = kThumbW + kPadX;
const int kCellH    = kThumbH + kLabelH + kPadY;
const int kFilterH  = 26;
const int kComboW   = 190;
const int kStatusH  = 18;

// How many decoded thumbnails to keep.  Each is kThumbW*kThumbH*4 bytes, so 400
// is about 33 MB -- enough for several screens either side of the view.
const size_t kCacheLimit = 400;

HWND        s_hwnd    = NULL;
HWND        s_filter  = NULL;
HINSTANCE   s_inst    = NULL;
HFONT       s_font    = NULL;
WNDPROC     s_editProc = NULL;

LoadPresetFn s_onLoad = NULL;
std::wstring s_presetDir;

HWND s_combo = NULL;

std::vector<int> s_shown;        // library indices currently listed
std::set<int>    s_selected;     // library indices, so a selection survives filtering
int              s_groupFilter = -1;   // -1 == the whole library
std::wstring     s_query;
int s_sel       = -1;
int s_scrollPx  = 0;
int s_cols      = 1;

// Set while Windows runs a scroll-bar, move or size loop of its own.  See
// TrackWithFrames.
bool s_tracking = false;

struct Cached { HBITMAP bmp; };
std::map<unsigned long long, Cached>            s_cache;
std::list<unsigned long long>                   s_lru;      // front == most recent
std::map<unsigned long long, bool>              s_missing;  // thumbnails that failed once

// --- thumbnails -------------------------------------------------------------

// Decodes one thumbnail into a 32-bit DIB we can blit.  NULL if it is not there
// -- a preset indexed on another machine, or a cache half-built.
HBITMAP DecodeThumb(IWICImagingFactory* wic, const wchar_t* cacheDir, unsigned long long id)
{
    if (!wic)
        return NULL;

    wchar_t path[MAX_PATH];
    if (_snwprintf_s(path, _countof(path), _TRUNCATE, L"%s\\thumbs\\%016llx.jpg",
                     cacheDir, id) < 0)
        return NULL;

    IWICBitmapDecoder*     dec   = NULL;
    IWICBitmapFrameDecode* frame = NULL;
    IWICFormatConverter*   conv  = NULL;
    HBITMAP                out   = NULL;

    HRESULT hr = wic->CreateDecoderFromFilename(path, NULL, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &dec);
    if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr)) hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGR,
                                             WICBitmapDitherTypeNone, NULL, 0.0,
                                             WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr))
    {
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = kThumbW;
        bi.bmiHeader.biHeight      = -kThumbH;      // top-down
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        void* bits = NULL;
        out = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (out && bits)
        {
            // Scale to the cell as part of the decode, so nothing larger is ever
            // held in memory.
            IWICBitmapScaler* scaler = NULL;
            if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(conv, kThumbW, kThumbH, WICBitmapInterpolationModeFant)))
            {
                scaler->CopyPixels(NULL, kThumbW * 4, kThumbW * kThumbH * 4, (BYTE*)bits);
            }
            else
            {
                DeleteObject(out);
                out = NULL;
            }
            if (scaler) scaler->Release();
        }
        else if (out)
        {
            DeleteObject(out);
            out = NULL;
        }
    }

    if (conv)  conv->Release();
    if (frame) frame->Release();
    if (dec)   dec->Release();
    return out;
}

// Reading and decoding happens on worker threads, because this window shares its
// thread with the visualizer: a screenful of new thumbnails decoded while
// painting is a visible hitch in the main picture.  A cell whose thumbnail is
// not ready is painted blank, and again when it arrives.
//
// Each paint replaces s_want outright, so thumbnails that were scrolled past
// before their turn came are never decoded.
const UINT kThumbsReady  = WM_APP + 1;
const int  kThumbThreads = 2;

struct Decoded { unsigned long long id; HBITMAP bmp; };

std::vector<std::thread>        s_workers;
std::mutex                      s_lock;         // guards everything below
std::condition_variable         s_wake;
std::vector<unsigned long long> s_want;         // next one last
std::set<unsigned long long>    s_busy;         // being decoded, or in s_done
std::vector<Decoded>            s_done;
bool                            s_quit = false;

void ThumbWorker(HWND notify, std::wstring cacheDir)
{
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    IWICImagingFactory* wic = NULL;
    CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    for (;;)
    {
        Decoded d;
        {
            std::unique_lock<std::mutex> hold(s_lock);
            s_wake.wait(hold, [] { return s_quit || !s_want.empty(); });
            if (s_quit)
                break;
            d.id = s_want.back();
            s_want.pop_back();
            s_busy.insert(d.id);
        }

        d.bmp = DecodeThumb(wic, cacheDir.c_str(), d.id);

        bool first;
        {
            std::lock_guard<std::mutex> hold(s_lock);
            first = s_done.empty();
            s_done.push_back(d);
        }
        if (first)          // otherwise a message is already on its way
            PostMessageW(notify, kThumbsReady, 0, 0);
    }

    if (wic) wic->Release();
    CoUninitialize();
}

void StartWorkers(HWND notify)
{
    s_quit = false;
    for (int i = 0; i < kThumbThreads; i++)
        s_workers.push_back(std::thread(ThumbWorker, notify, std::wstring(PresetLibrary::CacheDir())));
}

void StopWorkers()
{
    {
        std::lock_guard<std::mutex> hold(s_lock);
        s_quit = true;
        s_want.clear();
    }
    s_wake.notify_all();
    for (size_t i = 0; i < s_workers.size(); i++)
        s_workers[i].join();
    s_workers.clear();
    for (size_t i = 0; i < s_done.size(); i++)
        if (s_done[i].bmp) DeleteObject(s_done[i].bmp);
    s_done.clear();
    s_busy.clear();
}

// s_cacheLimit never goes below what one paint shows, or the visible thumbnails
// would keep pushing each other out.
size_t s_cacheLimit = kCacheLimit;

void Evict()
{
    while (s_cache.size() > s_cacheLimit && !s_lru.empty())
    {
        const unsigned long long id = s_lru.back();
        s_lru.pop_back();
        std::map<unsigned long long, Cached>::iterator it = s_cache.find(id);
        if (it != s_cache.end())
        {
            if (it->second.bmp) DeleteObject(it->second.bmp);
            s_cache.erase(it);
        }
    }
}

HBITMAP Thumb(unsigned long long id)
{
    std::map<unsigned long long, Cached>::iterator it = s_cache.find(id);
    if (it != s_cache.end())
    {
        s_lru.remove(id);
        s_lru.push_front(id);
        return it->second.bmp;
    }
    return NULL;
}

// Asks the workers for these, first one first, in place of anything still
// waiting from the previous paint.
void RequestThumbs(const std::vector<unsigned long long>& ids)
{
    {
        std::lock_guard<std::mutex> hold(s_lock);
        s_want.clear();
        for (size_t i = ids.size(); i-- > 0; )
            if (!s_cache.count(ids[i]) && !s_missing.count(ids[i]) && !s_busy.count(ids[i]))
                s_want.push_back(ids[i]);
        if (s_want.empty())
            return;
    }
    s_wake.notify_all();
}

// Moves finished thumbnails into the cache.
void CollectThumbs(std::set<unsigned long long>& arrived)
{
    std::vector<Decoded> done;
    {
        std::lock_guard<std::mutex> hold(s_lock);
        done.swap(s_done);
        for (size_t i = 0; i < done.size(); i++)
            s_busy.erase(done[i].id);
    }
    for (size_t i = 0; i < done.size(); i++)
    {
        if (!done[i].bmp)
        {
            s_missing[done[i].id] = true;
            continue;
        }
        Cached c;
        c.bmp = done[i].bmp;
        s_cache[done[i].id] = c;
        s_lru.push_front(done[i].id);
        arrived.insert(done[i].id);
    }
    Evict();
}

void DropCache()
{
    for (std::map<unsigned long long, Cached>::iterator it = s_cache.begin(); it != s_cache.end(); ++it)
        if (it->second.bmp) DeleteObject(it->second.bmp);
    s_cache.clear();
    s_lru.clear();
    s_missing.clear();
}

// --- the list ---------------------------------------------------------------

bool Matches(const PresetLibrary::Entry* e, const std::wstring& q)
{
    if (q.empty())
        return true;
    std::wstring hay = e->relPath;
    for (size_t i = 0; i < hay.size(); i++) hay[i] = (wchar_t)towlower(hay[i]);
    return hay.find(q) != std::wstring::npos;
}

bool InAnyGroup(PresetLibrary::PresetId id)
{
    for (int g = 0; g < PresetLibrary::GroupCount(); g++)
        if (PresetLibrary::InGroup(g, id))
            return true;
    return false;
}

void Rebuild()
{
    s_shown.clear();
    for (int i = 0; i < PresetLibrary::Count(); i++)
    {
        const PresetLibrary::Entry* e = PresetLibrary::At(i);
        if (!Matches(e, s_query))
            continue;
        if (s_groupFilter >= 0 && !PresetLibrary::InGroup(s_groupFilter, e->id))
            continue;
        s_shown.push_back(i);
    }
    if (s_sel >= (int)s_shown.size())
        s_sel = s_shown.empty() ? -1 : (int)s_shown.size() - 1;
    s_scrollPx = 0;
}

int RowCount()
{
    if (s_cols < 1) return 0;
    return ((int)s_shown.size() + s_cols - 1) / s_cols;
}

void UpdateScrollBar(HWND hwnd)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int viewH = rc.bottom - kFilterH - kStatusH;
    const int total = RowCount() * kCellH;

    SCROLLINFO si = {};
    si.cbSize = sizeof(si);
    si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin   = 0;
    si.nMax   = total > 0 ? total - 1 : 0;
    si.nPage  = viewH > 0 ? viewH : 1;
    if (s_scrollPx > total - viewH) s_scrollPx = total - viewH;
    if (s_scrollPx < 0) s_scrollPx = 0;
    si.nPos = s_scrollPx;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
}

void RefreshGroupCombo()
{
    if (!s_combo)
        return;
    const int keep = s_groupFilter;
    SendMessageW(s_combo, CB_RESETCONTENT, 0, 0);
    SendMessageW(s_combo, CB_ADDSTRING, 0, (LPARAM)L"All presets");
    for (int g = 0; g < PresetLibrary::GroupCount(); g++)
        SendMessageW(s_combo, CB_ADDSTRING, 0, (LPARAM)PresetLibrary::GroupName(g));
    SendMessageW(s_combo, CB_SETCURSEL, (WPARAM)(keep + 1), 0);
}

void Relayout(HWND hwnd)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    s_cols = (rc.right - kPadX) / kCellW;
    if (s_cols < 1) s_cols = 1;
    if (s_filter)
        MoveWindow(s_filter, kPadX, 3, rc.right - kPadX * 2 - kComboW - 6, kFilterH - 6, TRUE);
    if (s_combo)
        MoveWindow(s_combo, rc.right - kPadX - kComboW, 2, kComboW, 300, TRUE);
    UpdateScrollBar(hwnd);
}

RECT CellRect(int i)
{
    RECT cell;
    cell.left   = kPadX + (i % s_cols) * kCellW;
    cell.top    = kFilterH + (i / s_cols) * kCellH - s_scrollPx;
    cell.right  = cell.left + kThumbW;
    cell.bottom = cell.top + kThumbH + kLabelH;
    return cell;
}

void InvalidateCell(HWND hwnd, int i)
{
    if (i < 0 || i >= (int)s_shown.size())
        return;
    const RECT cell = CellRect(i);
    InvalidateRect(hwnd, &cell, FALSE);
}

// Moves what is already on screen and repaints only the strip that exposes.
// Repainting a large window whole takes longer than one visualizer frame.
void ScrollTo(HWND hwnd, int px)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    rc.top     = kFilterH;
    rc.bottom -= kStatusH;

    UpdateWindow(hwnd);             // anything pending belongs to the old position
    const int before = s_scrollPx;
    s_scrollPx = px;
    UpdateScrollBar(hwnd);          // clamps it
    const int dy = before - s_scrollPx;
    if (dy)
        ScrollWindowEx(hwnd, 0, dy, &rc, &rc, NULL, NULL, SW_INVALIDATE);
}

void EnsureVisible(HWND hwnd)
{
    if (s_sel < 0) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int viewH = rc.bottom - kFilterH - kStatusH;
    const int top   = s_sel / s_cols * kCellH;
    if (top < s_scrollPx)
        ScrollTo(hwnd, top);
    else if (top + kCellH > s_scrollPx + viewH)
        ScrollTo(hwnd, top + kCellH - viewH);
}

void SelectCell(HWND hwnd, int i)
{
    InvalidateCell(hwnd, s_sel);
    s_sel = i;
    EnsureVisible(hwnd);
    InvalidateCell(hwnd, s_sel);
}

void LoadSelected()
{
    if (s_sel < 0 || s_sel >= (int)s_shown.size() || !s_onLoad)
        return;
    const PresetLibrary::Entry* e = PresetLibrary::At(s_shown[s_sel]);
    if (!e) return;

    wchar_t full[1024];         // as long as LoadPreset accepts
    if (_snwprintf_s(full, _countof(full), _TRUNCATE, L"%s%s",
                     s_presetDir.c_str(), e->relPath.c_str()) < 0)
        return;
    s_onLoad(full);
}

// --- painting ---------------------------------------------------------------

void PaintCell(HDC dc, const RECT& cell, int shownIndex, bool selected)
{
    const PresetLibrary::Entry* e = PresetLibrary::At(s_shown[shownIndex]);
    if (!e) return;

    RECT img = cell;
    img.bottom = img.top + kThumbH;

    HBITMAP bmp = Thumb(e->id);
    if (bmp)
    {
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, bmp);
        BitBlt(dc, img.left, img.top, kThumbW, kThumbH, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
    }
    else
    {
        HBRUSH b = CreateSolidBrush(RGB(32, 32, 36));
        FillRect(dc, &img, b);
        DeleteObject(b);
    }

    const bool picked = s_selected.count(s_shown[shownIndex]) != 0;
    if (picked || selected)
    {
        // Picked (part of the selection) is solid; the focused cell is brighter,
        // so arrowing around a multi-selection stays legible.
        HBRUSH frame = CreateSolidBrush(selected ? RGB(130, 200, 255) : RGB(70, 120, 180));
        RECT r = cell;
        r.bottom = r.top + kThumbH;
        FrameRect(dc, &r, frame);
        InflateRect(&r, -1, -1);
        FrameRect(dc, &r, frame);
        if (selected)
        {
            InflateRect(&r, -1, -1);
            FrameRect(dc, &r, frame);
        }
        DeleteObject(frame);
    }

    // A corner mark on presets that already belong to a group, so curating
    // against the whole library shows what has been filed already.
    if (s_groupFilter < 0 && InAnyGroup(e->id))
    {
        RECT dot;
        SetRect(&dot, cell.left + 4, cell.top + 4, cell.left + 12, cell.top + 12);
        HBRUSH b = CreateSolidBrush(RGB(120, 220, 140));
        FillRect(dc, &dot, b);
        DeleteObject(b);
    }

    // Name under the thumbnail: the file name alone, since the folder is mostly
    // shared and the name is what distinguishes them.
    const wchar_t* slash = wcsrchr(e->relPath.c_str(), L'\\');
    const wchar_t* name  = slash ? slash + 1 : e->relPath.c_str();

    RECT txt = cell;
    txt.top    = cell.top + kThumbH + 2;
    txt.bottom = txt.top + kLabelH - 4;
    SetTextColor(dc, selected ? RGB(210, 230, 255) : RGB(170, 170, 175));
    DrawTextW(dc, name, -1, &txt, DT_LEFT | DT_TOP | DT_WORD_ELLIPSIS | DT_NOPREFIX | DT_EDITCONTROL);
}

void OnPaint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);

    RECT rc;
    GetClientRect(hwnd, &rc);

    // Only the part that needs it, both in the buffer and in what is drawn.
    const RECT up = ps.rcPaint;
    if (IsRectEmpty(&up))
    {
        EndPaint(hwnd, &ps);
        return;
    }
    HDC     mem = CreateCompatibleDC(dc);
    HBITMAP buf = CreateCompatibleBitmap(dc, up.right - up.left, up.bottom - up.top);
    HGDIOBJ oldBuf = SelectObject(mem, buf);
    SetViewportOrgEx(mem, -up.left, -up.top, NULL);

    HBRUSH bg = CreateSolidBrush(RGB(18, 18, 20));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(mem, s_font);

    const int viewTop = kFilterH;
    const int first   = (s_scrollPx / kCellH) * s_cols;
    const int visible = ((rc.bottom - viewTop) / kCellH + 2) * s_cols;

    for (int i = first; i < first + visible && i < (int)s_shown.size(); i++)
    {
        const RECT cell = CellRect(i);
        if (!RectVisible(dc, &cell))        // dc is clipped to what needs painting
            continue;
        PaintCell(mem, cell, i, i == s_sel);
    }

    // The strip behind the filter box, over any row that has scrolled under it.
    {
        RECT strip;
        SetRect(&strip, 0, 0, rc.right, kFilterH);
        HBRUSH b = CreateSolidBrush(RGB(18, 18, 20));
        FillRect(mem, &strip, b);
        DeleteObject(b);
    }

    // What is on screen first, then a screen either side for scrolling into.
    {
        std::vector<unsigned long long> ids;
        const int n = (int)s_shown.size();
        for (int pass = 0; pass < 3; pass++)
        {
            const int from = first + (pass == 1 ? visible : pass == 2 ? -visible : 0);
            for (int i = max(from, 0); i < from + visible && i < n; i++)
                if (const PresetLibrary::Entry* e = PresetLibrary::At(s_shown[i]))
                    ids.push_back(e->id);
        }
        s_cacheLimit = max(kCacheLimit, (size_t)visible * 4);
        RequestThumbs(ids);
    }

    // Status line, bottom-left: how much of the library is listed.
    {
        wchar_t buf2[160];
        wchar_t sel[64] = L"";
        if (!s_selected.empty())
            _snwprintf_s(sel, _countof(sel), _TRUNCATE, L"   %d selected  (right-click to group)",
                         (int)s_selected.size());
        _snwprintf_s(buf2, _countof(buf2), _TRUNCATE, L"  %d of %d presets%s%s",
                     (int)s_shown.size(), PresetLibrary::Count(),
                     s_query.empty() ? L"" : L"  (filtered)", sel);
        RECT sr;
        SetRect(&sr, 0, rc.bottom - kStatusH, rc.right, rc.bottom);
        HBRUSH sb = CreateSolidBrush(RGB(26, 26, 30));
        FillRect(mem, &sr, sb);
        DeleteObject(sb);
        SetTextColor(mem, RGB(150, 150, 155));
        DrawTextW(mem, buf2, -1, &sr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }

    SelectObject(mem, oldFont);
    BitBlt(dc, up.left, up.top, up.right - up.left, up.bottom - up.top, mem, up.left, up.top, SRCCOPY);
    SelectObject(mem, oldBuf);
    DeleteObject(buf);
    DeleteDC(mem);

    EndPaint(hwnd, &ps);
}

int HitTest(HWND hwnd, int x, int y)
{
    if (y < kFilterH) return -1;
    const int col = (x - kPadX) / kCellW;
    if (col < 0 || col >= s_cols) return -1;
    const int row = (y - kFilterH + s_scrollPx) / kCellH;
    const int i   = row * s_cols + col;
    return (i >= 0 && i < (int)s_shown.size()) ? i : -1;
}

void ScrollBy(HWND hwnd, int dy)
{
    ScrollTo(hwnd, s_scrollPx + dy);
}

void MoveSel(HWND hwnd, int delta)
{
    if (s_shown.empty()) return;
    int i = (s_sel < 0) ? 0 : s_sel + delta;
    if (i < 0) i = 0;
    if (i >= (int)s_shown.size()) i = (int)s_shown.size() - 1;
    SelectCell(hwnd, i);
}

// Dragging the scroll bar, the title bar or an edge makes DefWindowProc run a
// message loop of its own until the button comes up, with the visualizer
// waiting behind it.  Keep it drawing: from a timer while the mouse is still,
// and after each scroll step, since a moving mouse can crowd the timer out.
LRESULT TrackWithFrames(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    HostBridge::NestedLoopFrames frames;
    s_tracking = true;
    const LRESULT r = DefWindowProcW(hwnd, msg, wp, lp);
    s_tracking = false;
    return r;
}

// The filter box swallows arrow keys and Enter by default; forward them so the
// grid stays usable while typing.
LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN)
    {
        switch (wp)
        {
        case VK_DOWN: case VK_UP: case VK_PRIOR: case VK_NEXT: case VK_RETURN:
            SendMessageW(GetParent(hwnd), WM_KEYDOWN, wp, lp);
            return 0;
        case VK_ESCAPE:
            SetWindowTextW(hwnd, L"");
            SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(1, EN_CHANGE), (LPARAM)hwnd);
            return 0;
        }
    }
    return CallWindowProcW(s_editProc, hwnd, msg, wp, lp);
}

// --- groups -----------------------------------------------------------------

const int kMenuNewGroup   = 100;
const int kMenuSelectAll  = 101;
const int kMenuClearSel   = 102;
const int kMenuAddBase    = 200;   // + group index
const int kMenuRemoveBase = 400;   // + group index

// Win32 has no input box, so naming a group is a small modal window of its own:
// an edit, Enter to accept, Escape to cancel.
std::wstring s_promptText;
bool         s_promptOk       = false;
HWND         s_promptEdit     = NULL;
WNDPROC      s_promptEditProc = NULL;

LRESULT CALLBACK PromptEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE))
    {
        if (w == VK_RETURN)
        {
            wchar_t buf[128] = {0};
            GetWindowTextW(h, buf, 127);
            s_promptText = buf;
            s_promptOk   = true;
        }
        DestroyWindow(GetParent(h));
        return 0;
    }
    return CallWindowProcW(s_promptEditProc, h, m, w, l);
}

LRESULT CALLBACK PromptProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE) { DestroyWindow(h); return 0; }
    return DefWindowProcW(h, m, w, l);
}

bool PromptForName(HWND parent, std::wstring& out)
{
    static bool registered = false;
    if (!registered)
    {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = PromptProc;
        wc.hInstance     = s_inst;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"MilkdropNamePrompt";
        if (!RegisterClassExW(&wc))
            return false;
        registered = true;
    }

    RECT pr;
    GetWindowRect(parent, &pr);
    const int w = 340, h = 96;

    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"MilkdropNamePrompt",
                               L"New group name (Enter to create)",
                               WS_POPUPWINDOW | WS_CAPTION,
                               pr.left + 90, pr.top + 90, w, h, parent, NULL, s_inst, NULL);
    if (!dlg)
        return false;

    s_promptOk = false;
    s_promptText.clear();

    s_promptEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                   WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                   12, 16, w - 40, 24, dlg, (HMENU)1, s_inst, NULL);
    SendMessageW(s_promptEdit, WM_SETFONT, (WPARAM)s_font, TRUE);
    s_promptEditProc = (WNDPROC)SetWindowLongPtrW(s_promptEdit, GWLP_WNDPROC, (LONG_PTR)PromptEditProc);

    ShowWindow(dlg, SW_SHOW);
    SetFocus(s_promptEdit);
    EnableWindow(parent, FALSE);

    MSG msg;
    while (IsWindow(dlg))
    {
        // the visualizer carries on behind the prompt
        if (!PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE))
            HostBridge::PumpFramesWhileIdle();

        const BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got == 0)
        {
            // The host is shutting down: put the quit back and get out, rather
            // than swallowing it in this little loop.
            PostQuitMessage((int)msg.wParam);
            break;
        }
        if (got == -1)
            break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);

    out = s_promptText;
    return s_promptOk && !out.empty();
}

void AddSelectionTo(int group)
{
    if (group < 0)
        return;
    for (std::set<int>::const_iterator it = s_selected.begin(); it != s_selected.end(); ++it)
    {
        const PresetLibrary::Entry* e = PresetLibrary::At(*it);
        if (e) PresetLibrary::AddToGroup(group, e->id);
    }
    PresetLibrary::SaveGroups();
}

void RemoveSelectionFrom(int group)
{
    if (group < 0)
        return;
    for (std::set<int>::const_iterator it = s_selected.begin(); it != s_selected.end(); ++it)
    {
        const PresetLibrary::Entry* e = PresetLibrary::At(*it);
        if (e) PresetLibrary::RemoveFromGroup(group, e->id);
    }
    PresetLibrary::SaveGroups();
}

void ShowGroupMenu(HWND hwnd, POINT pt)
{
    HMENU menu = CreatePopupMenu();
    HMENU add  = CreatePopupMenu();
    HMENU rem  = CreatePopupMenu();

    const int groups = PresetLibrary::GroupCount();
    for (int g = 0; g < groups; g++)
    {
        AppendMenuW(add, MF_STRING, kMenuAddBase + g, PresetLibrary::GroupName(g));
        AppendMenuW(rem, MF_STRING, kMenuRemoveBase + g, PresetLibrary::GroupName(g));
    }
    if (groups)
        AppendMenuW(add, MF_SEPARATOR, 0, NULL);
    AppendMenuW(add, MF_STRING, kMenuNewGroup, L"New group...");

    const UINT any = s_selected.empty() ? MF_GRAYED : MF_ENABLED;

    wchar_t caption[128];
    _snwprintf_s(caption, _countof(caption), _TRUNCATE, L"Add %d preset%s to group",
                 (int)s_selected.size(), s_selected.size() == 1 ? L"" : L"s");

    AppendMenuW(menu, MF_POPUP | any, (UINT_PTR)add, caption);
    AppendMenuW(menu, MF_POPUP | (groups ? any : MF_GRAYED), (UINT_PTR)rem, L"Remove from group");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, kMenuSelectAll, L"Select all listed\tCtrl+A");
    AppendMenuW(menu, MF_STRING | any, kMenuClearSel, L"Clear selection");

    {
        HostBridge::NestedLoopFrames frames;    // the visualizer carries on behind it
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    }
    DestroyMenu(menu);
}

// Returns true if the id belonged to the group menu.
bool HandleGroupCommand(HWND hwnd, int id)
{
    const int groups = PresetLibrary::GroupCount();

    if (id == kMenuSelectAll)
    {
        for (size_t k = 0; k < s_shown.size(); k++)
            s_selected.insert(s_shown[k]);
    }
    else if (id == kMenuClearSel)
    {
        s_selected.clear();
    }
    else if (id == kMenuNewGroup)
    {
        std::wstring name;
        if (!PromptForName(hwnd, name))
            return true;
        const int g = PresetLibrary::CreateGroup(name.c_str());
        if (g >= 0)
        {
            AddSelectionTo(g);
            RefreshGroupCombo();
        }
    }
    else if (id >= kMenuAddBase && id < kMenuAddBase + groups)
    {
        AddSelectionTo(id - kMenuAddBase);
    }
    else if (id >= kMenuRemoveBase && id < kMenuRemoveBase + groups)
    {
        RemoveSelectionFrom(id - kMenuRemoveBase);
        if (s_groupFilter == id - kMenuRemoveBase)
            Rebuild();          // they are no longer in the group being viewed
    }
    else
    {
        return false;
    }

    UpdateScrollBar(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
    return true;
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE:
        Relayout(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_PAINT:
        OnPaint(hwnd);
        return 0;

    case kThumbsReady:
    {
        std::set<unsigned long long> arrived;
        CollectThumbs(arrived);

        RECT rc;
        GetClientRect(hwnd, &rc);
        const int first = (s_scrollPx / kCellH) * s_cols;
        const int count = ((rc.bottom - kFilterH) / kCellH + 2) * s_cols;
        for (int i = first; i < first + count && i < (int)s_shown.size(); i++)
        {
            const PresetLibrary::Entry* e = PresetLibrary::At(s_shown[i]);
            if (e && arrived.count(e->id))
                InvalidateCell(hwnd, i);
        }
        return 0;
    }

    case WM_NCLBUTTONDOWN:
        return TrackWithFrames(hwnd, msg, wp, lp);

    case WM_ERASEBKGND:
        return 1;                      // painted whole, double-buffered

    case WM_VSCROLL:
    {
        RECT rc; GetClientRect(hwnd, &rc);
        const int page = rc.bottom - kFilterH;
        switch (LOWORD(wp))
        {
        case SB_LINEUP:   ScrollBy(hwnd, -kCellH / 2); break;
        case SB_LINEDOWN: ScrollBy(hwnd,  kCellH / 2); break;
        case SB_PAGEUP:   ScrollBy(hwnd, -page); break;
        case SB_PAGEDOWN: ScrollBy(hwnd,  page); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION:
        {
            SCROLLINFO si = {};
            si.cbSize = sizeof(si);
            si.fMask  = SIF_TRACKPOS;
            GetScrollInfo(hwnd, SB_VERT, &si);
            ScrollBy(hwnd, si.nTrackPos - s_scrollPx);
            break;
        }
        }
        if (s_tracking)
            HostBridge::PumpFrame();
        return 0;
    }

    case WM_MOUSEWHEEL:
        ScrollBy(hwnd, -GET_WHEEL_DELTA_WPARAM(wp) * kCellH / 120);
        return 0;

    case WM_LBUTTONDOWN:
    {
        const int i = HitTest(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i >= 0)
        {
            const bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT)   & 0x8000) != 0;
            if (shift && s_sel >= 0)
            {
                const int a = (s_sel < i) ? s_sel : i, b = (s_sel < i) ? i : s_sel;
                for (int k = a; k <= b && k < (int)s_shown.size(); k++)
                    s_selected.insert(s_shown[k]);
            }
            else if (ctrl)
            {
                const int lib = s_shown[i];
                if (s_selected.count(lib)) s_selected.erase(lib);
                else                       s_selected.insert(lib);
            }
            else
            {
                s_selected.clear();
                s_selected.insert(s_shown[i]);
            }
            s_sel = i;
            InvalidateRect(hwnd, NULL, FALSE);
            SetFocus(hwnd);
        }
        return 0;
    }

    case WM_RBUTTONUP:
    {
        const int i = HitTest(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i >= 0 && !s_selected.count(s_shown[i]))
        {
            // Right-clicking outside the selection acts on what was clicked,
            // which is what every file manager does.
            s_selected.clear();
            s_selected.insert(s_shown[i]);
            s_sel = i;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        POINT pt;
        pt.x = GET_X_LPARAM(lp);
        pt.y = GET_Y_LPARAM(lp);
        ClientToScreen(hwnd, &pt);
        ShowGroupMenu(hwnd, pt);
        return 0;
    }

    case WM_LBUTTONDBLCLK:
    {
        const int i = HitTest(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i >= 0) { s_sel = i; InvalidateRect(hwnd, NULL, FALSE); LoadSelected(); }
        return 0;
    }

    case WM_KEYDOWN:
        switch (wp)
        {
        case VK_LEFT:   MoveSel(hwnd, -1); return 0;
        case VK_RIGHT:  MoveSel(hwnd,  1); return 0;
        case VK_UP:     MoveSel(hwnd, -s_cols); return 0;
        case VK_DOWN:   MoveSel(hwnd,  s_cols); return 0;
        case VK_PRIOR:  MoveSel(hwnd, -s_cols * 3); return 0;
        case VK_NEXT:   MoveSel(hwnd,  s_cols * 3); return 0;
        case VK_HOME:   SelectCell(hwnd, s_shown.empty() ? -1 : 0); return 0;
        case VK_END:    SelectCell(hwnd, (int)s_shown.size() - 1); return 0;
        case VK_RETURN: LoadSelected(); return 0;
        case VK_ESCAPE: Close(); return 0;
        case 'A':
            if (GetKeyState(VK_CONTROL) & 0x8000)
            {
                for (size_t k = 0; k < s_shown.size(); k++)
                    s_selected.insert(s_shown[k]);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        return 0;

    case WM_COMMAND:
        if (HIWORD(wp) == CBN_SELCHANGE && (HWND)lp == s_combo)
        {
            const int sel = (int)SendMessageW(s_combo, CB_GETCURSEL, 0, 0);
            s_groupFilter = (sel <= 0) ? -1 : sel - 1;
            Rebuild();
            UpdateScrollBar(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            SetFocus(hwnd);
            return 0;
        }
        if (lp == 0 && HandleGroupCommand(hwnd, LOWORD(wp)))
            return 0;
        if (HIWORD(wp) == EN_CHANGE && (HWND)lp == s_filter)
        {
            wchar_t buf[256] = {0};
            GetWindowTextW(s_filter, buf, 255);
            s_query = buf;
            for (size_t i = 0; i < s_query.size(); i++)
                s_query[i] = (wchar_t)towlower(s_query[i]);
            Rebuild();
            UpdateScrollBar(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        StopWorkers();
        DropCache();
        s_hwnd   = NULL;
        s_filter = NULL;
        s_combo  = NULL;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void SetLoadHandler(LoadPresetFn fn, const wchar_t* presetDir)
{
    s_onLoad    = fn;
    s_presetDir = presetDir ? presetDir : L"";
}

bool IsOpen() { return s_hwnd != NULL; }

void Close()
{
    if (s_hwnd)
        DestroyWindow(s_hwnd);
}

bool Open(HINSTANCE hInstance, HWND hOwner)
{
    if (!PresetLibrary::IsLoaded() || PresetLibrary::Count() == 0)
        return false;

    if (s_hwnd)
    {
        SetForegroundWindow(s_hwnd);
        return true;
    }

    s_inst = hInstance;

    static bool registered = false;
    if (!registered)
    {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_DBLCLKS | CS_HREDRAW;
        wc.lpfnWndProc   = Proc;
        wc.hInstance     = hInstance;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = kClassName;
        if (!RegisterClassExW(&wc))
            return false;
        registered = true;
    }

    if (!s_font)
        s_font = CreateFontW(13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH, L"Segoe UI");

    s_query.clear();
    s_sel = -1;
    s_selected.clear();
    s_groupFilter = -1;
    Rebuild();

    s_hwnd = CreateWindowExW(0, kClassName, L"MilkDrop presets",
                             WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 1000, 700,
                             NULL,            // not owned: it should not sit on top of the visualizer
                             NULL, hInstance, NULL);
    if (!s_hwnd)
        return false;

    StartWorkers(s_hwnd);

    s_filter = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                               WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                               0, 0, 10, 10, s_hwnd, (HMENU)1, hInstance, NULL);
    if (s_filter)
    {
        SendMessageW(s_filter, WM_SETFONT, (WPARAM)s_font, TRUE);
        SendMessageW(s_filter, EM_SETCUEBANNER, TRUE, (LPARAM)L"Type to filter by name...");
        s_editProc = (WNDPROC)SetWindowLongPtrW(s_filter, GWLP_WNDPROC, (LONG_PTR)EditProc);
    }

    s_combo = CreateWindowExW(0, L"COMBOBOX", L"",
                              WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                              0, 0, kComboW, 300, s_hwnd, (HMENU)2, hInstance, NULL);
    if (s_combo)
    {
        SendMessageW(s_combo, WM_SETFONT, (WPARAM)s_font, TRUE);
        RefreshGroupCombo();
    }

    Relayout(s_hwnd);
    ShowWindow(s_hwnd, SW_SHOW);
    UpdateWindow(s_hwnd);
    SetFocus(s_hwnd);
    return true;
}

} // namespace PresetBrowser
