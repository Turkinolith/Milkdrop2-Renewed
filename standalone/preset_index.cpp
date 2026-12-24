// Offline preset index.  See preset_index.h.

#include "preset_index.h"
#include "preset_scan.h"
#include "host_bridge.h"
#include "../Winamp/vis.h"
#include "../vis_milk2/plugin.h"
#include "../ns-eel2/ns-eel.h"

#include <d3d9.h>
#include <wincodec.h>
#include <wctype.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cstdlib>

#pragma comment(lib, "windowscodecs.lib")

// Defined in vis_milk2/vis.cpp.
extern CPlugin g_plugin;
extern winampVisModule mod1;
extern int render1(struct winampVisModule* this_mod);

// Provided by main.cpp.
void OpenDiagnosticOutput();
void Out(const wchar_t* fmt, ...);


namespace {

const int kThumbW = 256, kThumbH = 144;   // 16:9, the shape most people watch in
const int kGridW  = 160, kGridH  = 90;    // resolution the measurements are taken at
const int kGap    = 5;                    // frames between the two captures of a sample

// A captured frame: 8-bit BGRA rows of just the visible region.
struct Frame
{
    int w = 0, h = 0;
    std::vector<uint8_t> bgra;
};

struct CaptureState
{
    bool               requested = false;
    Frame*             target    = nullptr;
    HRESULT            hr        = S_OK;

    // Reused between captures; recreated only if the back buffer changes.
    IDirect3DSurface9* sys       = nullptr;   // system-memory copy we can lock
    IDirect3DSurface9* resolve   = nullptr;   // only used if the back buffer is multisampled
    UINT               w = 0, h = 0;
    D3DFORMAT          fmt = D3DFMT_UNKNOWN;
};

void Release(IDirect3DSurface9*& s)
{
    if (s) { s->Release(); s = nullptr; }
}

HRESULT CaptureBackBuffer(IDirect3DDevice9* dev, int l, int t, int w, int h, CaptureState& cs)
{
    IDirect3DSurface9* bb = nullptr;
    HRESULT hr = dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (FAILED(hr))
        return hr;

    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    if (d.Format != D3DFMT_X8R8G8B8 && d.Format != D3DFMT_A8R8G8B8)
    {
        bb->Release();
        return E_NOTIMPL;
    }

    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (l + w > (int)d.Width)  w = (int)d.Width  - l;
    if (t + h > (int)d.Height) h = (int)d.Height - t;
    if (w <= 0 || h <= 0)
    {
        bb->Release();
        return E_FAIL;
    }

    if (!cs.sys || cs.w != d.Width || cs.h != d.Height || cs.fmt != d.Format)
    {
        Release(cs.sys);
        Release(cs.resolve);
        hr = dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &cs.sys, NULL);
        if (FAILED(hr))
        {
            bb->Release();
            return hr;
        }
        cs.w = d.Width; cs.h = d.Height; cs.fmt = d.Format;
    }

    IDirect3DSurface9* src = bb;
    if (d.MultiSampleType != D3DMULTISAMPLE_NONE)
    {
        // GetRenderTargetData cannot read a multisampled surface; resolve it
        // into a plain render target first.
        if (!cs.resolve)
            hr = dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &cs.resolve, NULL);
        if (SUCCEEDED(hr))
            hr = dev->StretchRect(bb, NULL, cs.resolve, NULL, D3DTEXF_NONE);
        if (FAILED(hr))
        {
            bb->Release();
            return hr;
        }
        src = cs.resolve;
    }

    hr = dev->GetRenderTargetData(src, cs.sys);
    bb->Release();
    if (FAILED(hr))
        return hr;

    D3DLOCKED_RECT lr;
    hr = cs.sys->LockRect(&lr, NULL, D3DLOCK_READONLY);
    if (FAILED(hr))
        return hr;

    Frame& f = *cs.target;
    f.w = w;
    f.h = h;
    f.bgra.resize((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
    {
        const uint8_t* row = (const uint8_t*)lr.pBits + (size_t)(t + y) * lr.Pitch + (size_t)l * 4;
        memcpy(&f.bgra[(size_t)y * w * 4], row, (size_t)w * 4);
    }
    cs.sys->UnlockRect();
    return S_OK;
}

// HostBridge calls this after every preset draw.  It only acts when a capture
// has been asked for, so the frames between captures cost nothing.
void OnPresetDrawn(IDirect3DDevice9* dev, int l, int t, int w, int h, void* ctx)
{
    CaptureState* cs = (CaptureState*)ctx;
    if (!cs->requested || !dev)
        return;
    cs->requested = false;
    cs->hr = CaptureBackBuffer(dev, l, t, w, h, *cs);
}

// Renders n frames through the normal path.  Returns false if the app is
// being closed.
bool RenderFrames(int n)
{
    for (int i = 0; i < n; i++)
    {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
                return false;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        render1(&mod1);
    }
    return true;
}

// Renders one frame with a capture requested.  The request is only cleared
// if the hook actually ran, which is how a draw path that bypasses it would
// show up -- as a failure, rather than as a thumbnail of stale memory.
bool CaptureFrame(CaptureState& cs, Frame& into)
{
    cs.target    = &into;
    cs.requested = true;
    cs.hr        = E_PENDING;
    if (!RenderFrames(1))
        return false;
    if (cs.requested)
    {
        cs.requested = false;
        cs.hr = E_UNEXPECTED;     // hook never fired
        return false;
    }
    return SUCCEEDED(cs.hr);
}

// Area-averaged resample of the largest centred region of src that has the
// destination's aspect ratio.  Output is RGB floats in 0..1.
void CropResize(const Frame& src, int dw, int dh, std::vector<float>& rgb)
{
    const double srcAspect = (double)src.w / src.h;
    const double dstAspect = (double)dw / dh;
    int cw = src.w, ch = src.h;
    if (srcAspect > dstAspect) cw = (int)(src.h * dstAspect + 0.5);
    else                       ch = (int)(src.w / dstAspect + 0.5);
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    const int cx = (src.w - cw) / 2;
    const int cy = (src.h - ch) / 2;

    rgb.assign((size_t)dw * dh * 3, 0.0f);
    for (int y = 0; y < dh; y++)
    {
        int y0 = cy + (int)((int64_t)y * ch / dh);
        int y1 = cy + (int)((int64_t)(y + 1) * ch / dh);
        if (y1 <= y0) y1 = y0 + 1;

        for (int x = 0; x < dw; x++)
        {
            int x0 = cx + (int)((int64_t)x * cw / dw);
            int x1 = cx + (int)((int64_t)(x + 1) * cw / dw);
            if (x1 <= x0) x1 = x0 + 1;

            uint64_t sb = 0, sg = 0, sr = 0, n = 0;
            for (int yy = y0; yy < y1; yy++)
            {
                const uint8_t* p = &src.bgra[(size_t)yy * src.w * 4 + (size_t)x0 * 4];
                for (int xx = x0; xx < x1; xx++, p += 4)
                {
                    sb += p[0]; sg += p[1]; sr += p[2]; n++;
                }
            }
            float* o = &rgb[((size_t)y * dw + x) * 3];
            o[0] = (float)sr / (255.0f * n);
            o[1] = (float)sg / (255.0f * n);
            o[2] = (float)sb / (255.0f * n);
        }
    }
}

float Luma(const float* p)
{
    return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
}

struct Still
{
    float brightness;   // mean luma
    float busyness;     // mean absolute luma gradient: fine detail
    float colour;       // mean chroma, max(rgb) - min(rgb)
};

Still MeasureStill(const std::vector<float>& g)
{
    const int n = kGridW * kGridH;
    const float* px = g.data();
    double bright = 0, busy = 0, col = 0;
    for (int y = 0; y < kGridH; y++)
    {
        for (int x = 0; x < kGridW; x++)
        {
            const float* p = &px[((size_t)y * kGridW + x) * 3];
            const float  L = Luma(p);
            bright += L;

            const float* r = (x + 1 < kGridW) ? p + 3 : p;
            const float* d = (y + 1 < kGridH) ? p + (size_t)kGridW * 3 : p;
            busy += 0.5f * (fabsf(Luma(r) - L) + fabsf(Luma(d) - L));

            float mx = p[0], mn = p[0];
            if (p[1] > mx) mx = p[1];
            if (p[1] < mn) mn = p[1];
            if (p[2] > mx) mx = p[2];
            if (p[2] < mn) mn = p[2];
            col += mx - mn;
        }
    }
    Still st;
    st.brightness = (float)(bright / n);
    st.busyness   = (float)(busy   / n);
    st.colour     = (float)(col    / n);
    return st;
}

// Mean absolute luma change between two captures kGap frames apart.
float MeasureMotion(const std::vector<float>& a, const std::vector<float>& b)
{
    const int n = kGridW * kGridH;
    double diff = 0;
    for (int i = 0; i < n; i++)
        diff += fabsf(Luma(&a[(size_t)i * 3]) - Luma(&b[(size_t)i * 3]));
    return (float)(diff / n);
}

// One moment in a preset's life: the still measurements, plus how much moved.
struct Sample
{
    float brightness, busyness, colour, motion;
};

void MeanAndSd(const std::vector<float>& xs, float& mean, float& sd)
{
    if (xs.empty()) { mean = 0; sd = 0; return; }
    double m = 0;
    for (size_t i = 0; i < xs.size(); i++) m += xs[i];
    m /= xs.size();
    double v = 0;
    for (size_t i = 0; i < xs.size(); i++) v += (xs[i] - m) * (xs[i] - m);
    mean = (float)m;
    sd   = (float)sqrt(v / xs.size());
}

HRESULT WriteJpeg(IWICImagingFactory* wic, const std::wstring& path,
                  const std::vector<float>& rgb, int w, int h)
{
    IWICStream*            stream = nullptr;
    IWICBitmapEncoder*     enc    = nullptr;
    IWICBitmapFrameEncode* frame  = nullptr;
    IPropertyBag2*         props  = nullptr;

    HRESULT hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatJpeg, NULL, &enc);
    if (SUCCEEDED(hr)) hr = enc->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&frame, &props);
    if (SUCCEEDED(hr))
    {
        PROPBAG2 opt = {};
        opt.pstrName = (LPOLESTR)L"ImageQuality";
        VARIANT v;
        VariantInit(&v);
        v.vt     = VT_R4;
        v.fltVal = 0.85f;
        props->Write(1, &opt, &v);     // advisory; the encoder default is fine too
        hr = frame->Initialize(props);
    }
    if (SUCCEEDED(hr)) hr = frame->SetSize(w, h);

    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&fmt);
    if (SUCCEEDED(hr) && !IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR))
        hr = E_NOTIMPL;                // the encoder wants something we do not produce

    if (SUCCEEDED(hr))
    {
        std::vector<BYTE> px((size_t)w * h * 3);
        for (size_t i = 0, n = (size_t)w * h; i < n; i++)
        {
            for (int c = 0; c < 3; c++)
            {
                float v = rgb[i * 3 + (2 - c)] * 255.0f + 0.5f;    // RGB in, BGR out
                px[i * 3 + c] = (BYTE)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
        hr = frame->WritePixels(h, w * 3, (UINT)px.size(), px.data());
    }
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = enc->Commit();

    if (props)  props->Release();
    if (frame)  frame->Release();
    if (enc)    enc->Release();
    if (stream) stream->Release();
    return hr;
}

// FNV-1a over the lower-cased relative path.  Lower-cased because the file
// system is not case-sensitive, and the id must not change if a folder is
// renamed only in case.
uint64_t PresetId(const std::wstring& relPath)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < relPath.size(); i++)
    {
        const wchar_t c = (wchar_t)towlower(relPath[i]);
        h ^= (uint8_t)(c & 0xFF);  h *= 0x100000001b3ull;
        h ^= (uint8_t)(c >> 8);    h *= 0x100000001b3ull;
    }
    return h;
}

std::wstring Hex(uint64_t v)
{
    wchar_t buf[17];
    swprintf_s(buf, L"%016llx", (unsigned long long)v);
    return buf;
}

std::wstring Fixed(float v)
{
    wchar_t buf[32];
    swprintf_s(buf, L"%.5f", v);
    return buf;
}

std::wstring StripTrailingSlashes(std::wstring s)
{
    while (!s.empty() && (s[s.size() - 1] == L'\\' || s[s.size() - 1] == L'/'))
        s.erase(s.size() - 1);
    return s;
}

} // namespace

int RunPresetIndex(const IndexOptions& opt)
{
    OpenDiagnosticOutput();

    const std::wstring dir    = StripTrailingSlashes(opt.dir ? opt.dir : g_plugin.m_szPresetDir);
    const std::wstring outDir = StripTrailingSlashes(opt.outDir ? std::wstring(opt.outDir)
                                                                : std::wstring(g_plugin.m_szMilkdrop2Path) + L"cache");
    const std::wstring thumbDir = outDir + L"\\thumbs";

    std::vector<std::wstring> files;
    PresetScan::Collect(dir, files);
    std::sort(files.begin(), files.end());
    if (files.empty())
    {
        Out(L"index: no .milk files under %s\r\n", dir.c_str());
        return 1;
    }
    const bool partial = (opt.limit > 0 && (int)files.size() > opt.limit);
    if (partial)
        files.resize(opt.limit);

    // One level at a time: CreateDirectory will not make a nested path.
    CreateDirectoryW(outDir.c_str(), NULL);
    CreateDirectoryW(thumbDir.c_str(), NULL);

    // A run that was cut short by --index-limit must not be allowed to replace
    // the real index.  It is the obvious way to probe this code -- three
    // presets instead of forty minutes -- and doing so destroyed a complete
    // 10,234-preset index, which the browser, the groups and matching all read.
    // Nothing else recomputes those metrics, so the only recovery was to index
    // the whole corpus again.  A partial run therefore writes its own file
    // unless an output directory was named explicitly.
    const std::wstring csvPath = outDir +
        ((partial && !opt.outDir) ? L"\\index_partial.csv" : L"\\index.csv");
    HANDLE f = CreateFileW(csvPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
    {
        Out(L"index: could not create %s\r\n", csvPath.c_str());
        return 1;
    }

    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
    {
        Out(L"index: WIC is unavailable, cannot write thumbnails\r\n");
        CloseHandle(f);
        return 1;
    }

    Out(L"index: %d presets under %s\r\n", (int)files.size(), dir.c_str());
    Out(L"index: writing %s\r\n", csvPath.c_str());
    if (partial && !opt.outDir)
        Out(L"index: this run is limited to %d presets, so it is NOT replacing "
            L"index.csv\r\n", opt.limit);
    PresetScan::WriteLine(f, L"id,result,brightness,motion,busyness,colour,bright_sd,motion_sd,ms,path,detail");

    // A long run is exactly long enough for the display to go to sleep, and a
    // sleeping display loses the D3D device: BeginScene fails, so the capture
    // hook never runs, and every remaining preset fails while still paying for
    // its shader compile.  Measured once: 8,827 failures over 2.5 hours.
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

    CaptureState cs;
    HostBridge::SetPresetDrawnHook(OnPresetDrawn, &cs);

    // Hold each preset where the pass puts it.  MilkDrop's beat-driven hard cut
    // would otherwise fire on the synthetic kick drum and swap in a random
    // preset mid-capture.  It is the *user* lock that has to be set:
    // m_bPresetLockedByCode is recomputed from the UI mode on every frame.
    const bool prevLock = g_plugin.m_bPresetLockedByUser;
    g_plugin.m_bPresetLockedByUser = true;

    Frame fa, fb;
    std::vector<float> ga, gb;
    std::vector<Sample> samples;
    std::vector<std::vector<float> > thumbGrids;
    int nOk = 0, nFail = 0, nSkip = 0;
    int consecutiveCaptureFails = 0;
    DWORD tStart = GetTickCount();
    bool quitting = false;

    for (size_t i = 0; i < files.size() && !quitting; i++)
    {
        const std::wstring& path = files[i];
        const std::wstring  rel  = path.size() > dir.size() + 1 && _wcsnicmp(path.c_str(), dir.c_str(), dir.size()) == 0
                                   ? path.substr(dir.size() + 1) : path;
        const std::wstring  id   = Hex(PresetId(rel));

        if (path.size() > PresetScan::kMaxSafePathChars)
        {
            nSkip++;
            PresetScan::WriteLine(f, id + L",SKIP_LONG_PATH,,,,,,,0," + PresetScan::Csv(rel) + L",\"path exceeds MAX_PATH\"");
            continue;
        }

        g_plugin.ClearErrors(ERR_PRESET);

        // Restart both random number generators from a seed derived from the
        // preset itself, and do it before loading: preset init code and random
        // texture selection draw from them during the load.  Without this a
        // preset's thumbnail and metrics would depend on how many numbers every
        // earlier preset drew -- and on which random preset the app started on.
        {
            const uint64_t pid  = PresetId(rel);
            const unsigned seed = (unsigned)(pid ^ (pid >> 32));
            srand(seed);             // C rand(): MilkDrop's warand, via the Winamp shim
            NSEEL_seed_rand(seed);   // the expression engine's own rand()
        }

        DWORD t0 = GetTickCount();
        g_plugin.LoadPreset(path.c_str(), 0.0f);    // 0 blend == load and compile now
        HostBridge::ResetSyntheticAudio();          // every preset hears the same audio

        // Collect load errors now, before sampling.  MilkDrop expires an error
        // six seconds after it is raised (plugin.cpp, where the UI draws them),
        // and on the virtual clock a sampled preset now runs longer than that --
        // so a preset that failed to compile would look clean by the time the
        // samples were finished.  Measured: the index reported 4 failures where
        // the soak reports 31.
        std::wstring detail;
        for (int e = 0; e < g_plugin.m_errors.size(); e++)
        {
            if (g_plugin.m_errors[e].category != ERR_PRESET)
                continue;
            if (!detail.empty()) detail += L" | ";
            detail += g_plugin.m_errors[e].msg.c_str();
        }

        // A preset is not one image.  Measured at a single moment, brightness
        // alone swings by more than 40x between 2 and 10 simulated seconds on
        // some presets, in both directions -- they build up, cycle and decay.
        // So sample several moments spread over time, average them, and keep
        // the spread so matching knows how settled a preset is.
        samples.clear();
        thumbGrids.clear();
        bool captured = RenderFrames(opt.frames);          // warm-up
        for (int k = 0; k < opt.samples && captured; k++)
        {
            if (k > 0)
                captured = RenderFrames(opt.spacing);
            captured = captured && CaptureFrame(cs, fa)
                                && RenderFrames(kGap)
                                && CaptureFrame(cs, fb);
            if (!captured)
                break;

            CropResize(fa, kGridW, kGridH, ga);
            CropResize(fb, kGridW, kGridH, gb);
            const Still st = MeasureStill(gb);

            Sample sm;
            sm.brightness = st.brightness;
            sm.busyness   = st.busyness;
            sm.colour     = st.colour;
            sm.motion     = MeasureMotion(ga, gb);
            samples.push_back(sm);

            thumbGrids.push_back(std::vector<float>());
            CropResize(fb, kThumbW, kThumbH, thumbGrids.back());

            // Once per run: what resolution this index was actually taken at,
            // since the measurements depend on it.
            static bool reportedSize = false;
            if (!reportedSize)
            {
                reportedSize = true;
                Out(L"index: capturing %dx%d\r\n", fb.w, fb.h);
            }
        }
        captured = captured && !samples.empty();

        std::wstring result = L"OK";
        if (!detail.empty())
            result = L"FAIL";
        else if (_wcsicmp(g_plugin.m_szCurrentPresetFile, path.c_str()) != 0)
        {
            // The lock above should make this impossible; checked anyway,
            // because the failure it guards against is a silently wrong
            // thumbnail, not a crash.
            result = L"SWITCHED";
            detail = L"a different preset was loaded during capture";
        }
        else if (!captured)
        {
            wchar_t buf[64];
            swprintf_s(buf, L"capture failed, hr=0x%08x", (unsigned)cs.hr);
            result = L"CAPTURE_FAIL";
            detail = buf;
        }

        std::wstring metrics = L",,,,,";
        if (result == L"OK")
        {
            std::vector<float> bs, ms, busys, cols;
            for (size_t k = 0; k < samples.size(); k++)
            {
                bs.push_back(samples[k].brightness);
                ms.push_back(samples[k].motion);
                busys.push_back(samples[k].busyness);
                cols.push_back(samples[k].colour);
            }
            float bMean, bSd, mMean, mSd, busyMean, busySd, colMean, colSd;
            MeanAndSd(bs,    bMean,    bSd);
            MeanAndSd(ms,    mMean,    mSd);
            MeanAndSd(busys, busyMean, busySd);
            MeanAndSd(cols,  colMean,  colSd);
            metrics = Fixed(bMean)    + L"," + Fixed(mMean)   + L"," +
                      Fixed(busyMean) + L"," + Fixed(colMean) + L"," +
                      Fixed(bSd)      + L"," + Fixed(mSd);

            // Thumbnail from the sample with the median brightness: a preset
            // caught mid-flash or mid-fade is not what it usually looks like.
            size_t med = 0;
            {
                std::vector<size_t> order;
                for (size_t k = 0; k < bs.size(); k++) order.push_back(k);
                std::sort(order.begin(), order.end(),
                          [&bs](size_t x, size_t y) { return bs[x] < bs[y]; });
                med = order[order.size() / 2];
            }
            HRESULT hr = WriteJpeg(wic, thumbDir + L"\\" + id + L".jpg", thumbGrids[med], kThumbW, kThumbH);
            if (FAILED(hr))
            {
                wchar_t buf[64];
                swprintf_s(buf, L"thumbnail write failed, hr=0x%08x", (unsigned)hr);
                result = L"THUMB_FAIL";
                detail = buf;
            }
        }

        if (result == L"OK") nOk++; else nFail++;
        consecutiveCaptureFails = (result == L"CAPTURE_FAIL") ? consecutiveCaptureFails + 1 : 0;

        wchar_t msbuf[32];
        swprintf_s(msbuf, L"%u", GetTickCount() - t0);
        PresetScan::WriteLine(f, id + L"," + result + L"," + metrics + L"," + msbuf + L"," +
                                 PresetScan::Csv(rel) + L"," + (detail.empty() ? L"" : PresetScan::Csv(detail)));

        if (!captured && cs.hr == E_PENDING)
            quitting = true;      // RenderFrames saw WM_QUIT

        // Capturing has stopped working altogether -- almost certainly a lost
        // device.  Stop: every remaining preset would fail the same way, and
        // each still costs its shader compile on the way there.
        if (consecutiveCaptureFails >= 20)
        {
            Out(L"\r\nindex: capture has failed %d times in a row (hr=0x%08x).  Stopping.\r\n",
                consecutiveCaptureFails, (unsigned)cs.hr);
            Out(L"index: if the display went to sleep, wake it and run again.\r\n");
            quitting = true;
        }

        if (((int)i + 1) % 100 == 0 || i + 1 == files.size())
        {
            DWORD elapsed = GetTickCount() - tStart;
            Out(L"  %5d/%d   ok=%d fail=%d skip=%d   %us elapsed\r\n",
                (int)i + 1, (int)files.size(), nOk, nFail, nSkip, elapsed / 1000);
        }
    }

    SetThreadExecutionState(ES_CONTINUOUS);
    g_plugin.m_bPresetLockedByUser = prevLock;
    HostBridge::SetPresetDrawnHook(NULL, NULL);
    Release(cs.sys);
    Release(cs.resolve);
    wic->Release();

    DWORD total = GetTickCount() - tStart;
    PresetScan::WriteLine(f, L"");
    {
        wchar_t sum[256];
        swprintf_s(sum, L"# total=%d ok=%d fail=%d skip=%d seconds=%u warmup=%d samples=%d spacing=%d",
                   (int)files.size(), nOk, nFail, nSkip, total / 1000,
                   opt.frames, opt.samples, opt.spacing);
        PresetScan::WriteLine(f, sum);
    }
    CloseHandle(f);

    Out(L"\r\nindex complete: %d presets, %d ok, %d failed, %d skipped, %u seconds\r\n",
        (int)files.size(), nOk, nFail, nSkip, total / 1000);
    Out(L"index: %s\r\n", csvPath.c_str());

    return nFail > 0 ? 3 : 0;
}
