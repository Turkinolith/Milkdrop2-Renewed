// -----------------------------------------------------------------------------
// Local replacement for ID3DXFont.
//
// D3DXCreateFontW's parameters map one-for-one onto a LOGFONT, so the GDI font
// we build here is the same font D3DX would have built.  Layout is then done by
// GDI's own DrawText, which is what D3DX used too -- that is what keeps the
// DT_* flags (centring, word break, tabs, prefixes, clipping) behaving exactly
// as before, rather than reimplementing text layout and getting it subtly wrong.
//
// The only part that has to be rebuilt is getting the result onto the device:
//
//   1. GDI draws the string white-on-black into a DIB
//   2. that coverage becomes the alpha channel, RGB is the requested colour
//   3. the DIB is uploaded and drawn as one screen-space quad
//
// which is how D3DXFont worked internally as well, just with a glyph atlas
// instead of a per-call bitmap.  MilkDrop draws a handful of strings per frame
// into a cached text surface, so the simpler approach costs nothing measurable.
//
// Note the engine calls this *while a render target is bound* (CTextManager
// redirects to its own texture), so the quad has to go through the device and
// leave every render state exactly as it found it.
// -----------------------------------------------------------------------------

#include <d3dx9.h>
#include <windows.h>
#include <string.h>
#include <new>

#include "d3dx9_font_impl.h"

namespace {

// Screen-space quad; XYZRHW means the pipeline does no transform, which is what
// text wants.
struct FontVertex
{
    float x, y, z, rhw;
    float u, v;
};
const DWORD kFontFVF = D3DFVF_XYZRHW | D3DFVF_TEX1;

class CGdiFont : public ID3DXFont
{
public:
    CGdiFont(IDirect3DDevice9* dev, const D3DXFONT_DESCW& desc, HFONT font)
        : m_ref(1), m_dev(dev), m_font(font), m_desc(desc),
          m_dc(NULL), m_dib(NULL), m_bits(NULL), m_dibW(0), m_dibH(0),
          m_tex(NULL), m_texW(0), m_texH(0)
    {
        m_dev->AddRef();
        m_dc = CreateCompatibleDC(NULL);
        if (m_dc)
        {
            SelectObject(m_dc, m_font);
            SetBkMode(m_dc, TRANSPARENT);
        }
    }

    ~CGdiFont()
    {
        if (m_tex) m_tex->Release();
        if (m_dc)  DeleteDC(m_dc);
        if (m_dib) DeleteObject(m_dib);
        if (m_font) DeleteObject(m_font);
        if (m_dev) m_dev->Release();
    }

    // --- IUnknown ---------------------------------------------------------
    STDMETHOD(QueryInterface)(REFIID, LPVOID* ppv)
    {
        if (!ppv) return E_POINTER;
        *ppv = this;
        AddRef();
        return S_OK;
    }
    STDMETHOD_(ULONG, AddRef)()  { return (ULONG)InterlockedIncrement(&m_ref); }
    STDMETHOD_(ULONG, Release)()
    {
        LONG n = InterlockedDecrement(&m_ref);
        if (n == 0) delete this;
        return (ULONG)n;
    }

    // --- trivia the engine may ask for -------------------------------------
    STDMETHOD(GetDevice)(LPDIRECT3DDEVICE9* ppDevice)
    {
        if (!ppDevice) return D3DERR_INVALIDCALL;
        *ppDevice = m_dev;
        m_dev->AddRef();
        return S_OK;
    }
    STDMETHOD(GetDescW)(D3DXFONT_DESCW* p) { if (!p) return D3DERR_INVALIDCALL; *p = m_desc; return S_OK; }
    STDMETHOD(GetDescA)(D3DXFONT_DESCA* p)
    {
        if (!p) return D3DERR_INVALIDCALL;
        p->Height = m_desc.Height; p->Width = m_desc.Width; p->Weight = m_desc.Weight;
        p->MipLevels = m_desc.MipLevels; p->Italic = m_desc.Italic; p->CharSet = m_desc.CharSet;
        p->OutputPrecision = m_desc.OutputPrecision; p->Quality = m_desc.Quality;
        p->PitchAndFamily = m_desc.PitchAndFamily;
        WideCharToMultiByte(CP_ACP, 0, m_desc.FaceName, -1, p->FaceName, LF_FACESIZE, NULL, NULL);
        return S_OK;
    }
    STDMETHOD_(BOOL, GetTextMetricsA)(TEXTMETRICA* p) { return m_dc ? ::GetTextMetricsA(m_dc, p) : FALSE; }
    STDMETHOD_(BOOL, GetTextMetricsW)(TEXTMETRICW* p) { return m_dc ? ::GetTextMetricsW(m_dc, p) : FALSE; }
    STDMETHOD_(HDC, GetDC)() { return m_dc; }

    STDMETHOD(GetGlyphData)(UINT, LPDIRECT3DTEXTURE9*, RECT*, POINT*) { return E_NOTIMPL; }
    STDMETHOD(PreloadCharacters)(UINT, UINT) { return S_OK; }
    STDMETHOD(PreloadGlyphs)(UINT, UINT)     { return S_OK; }
    STDMETHOD(PreloadTextA)(LPCSTR, INT)     { return S_OK; }
    STDMETHOD(PreloadTextW)(LPCWSTR, INT)    { return S_OK; }

    // The glyph bitmap lives in MANAGED memory, so a device reset does not
    // invalidate it and these have nothing to do.
    STDMETHOD(OnLostDevice)()  { return S_OK; }
    STDMETHOD(OnResetDevice)() { return S_OK; }

    // --- the actual work ----------------------------------------------------
    STDMETHOD_(INT, DrawTextA)(LPD3DXSPRITE, LPCSTR str, INT count, LPRECT pRect, DWORD format, D3DCOLOR color)
    {
        if (!str) return 0;
        int n = (count < 0) ? (int)strlen(str) : count;
        if (n <= 0) return 0;

        // One conversion, then a single wide path -- GDI lays both out the same
        // way and this keeps the two entry points from drifting apart.
        int wide = MultiByteToWideChar(CP_ACP, 0, str, n, NULL, 0);
        if (wide <= 0) return 0;
        wchar_t* buf = new (std::nothrow) wchar_t[wide + 1];
        if (!buf) return 0;
        MultiByteToWideChar(CP_ACP, 0, str, n, buf, wide);
        buf[wide] = 0;
        INT h = DrawTextW(NULL, buf, wide, pRect, format, color);
        delete[] buf;
        return h;
    }

    STDMETHOD_(INT, DrawTextW)(LPD3DXSPRITE, LPCWSTR str, INT count, LPRECT pRect, DWORD format, D3DCOLOR color)
    {
        if (!str || !m_dc) return 0;
        int n = (count < 0) ? (int)wcslen(str) : count;
        if (n <= 0) return 0;

        RECT rect = pRect ? *pRect : RECT();
        if (!pRect) SetRect(&rect, 0, 0, 0, 0);

        // Measurement is pure GDI, and is also the DT_CALCRECT contract.
        if (format & DT_CALCRECT)
        {
            INT h = ::DrawTextW(m_dc, str, n, &rect, format);
            if (pRect) *pRect = rect;
            return h;
        }

        const int w = rect.right - rect.left;
        const int hgt = rect.bottom - rect.top;
        if (w <= 0 || hgt <= 0) return 0;

        if (!EnsureDib(w, hgt)) return 0;

        // GDI renders white on black; the coverage becomes alpha below.
        memset(m_bits, 0, (size_t)m_dibW * m_dibH * 4);
        SetTextColor(m_dc, RGB(255, 255, 255));
        RECT local; SetRect(&local, 0, 0, w, hgt);
        INT drawn = ::DrawTextW(m_dc, str, n, &local, format);
        GdiFlush();

        if (!EnsureTexture(w, hgt)) return drawn;
        if (!Upload(w, hgt, color)) return drawn;

        DrawQuad(rect, w, hgt);
        return drawn;
    }

private:
    bool EnsureDib(int w, int h)
    {
        if (m_dib && w <= m_dibW && h <= m_dibH) return true;

        int nw = (w > m_dibW) ? w : m_dibW;
        int nh = (h > m_dibH) ? h : m_dibH;

        BITMAPINFO bi;
        memset(&bi, 0, sizeof(bi));
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = nw;
        bi.bmiHeader.biHeight      = -nh;      // top-down
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        void* bits = NULL;
        HBITMAP dib = CreateDIBSection(m_dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!dib) return false;

        SelectObject(m_dc, dib);
        if (m_dib) DeleteObject(m_dib);
        m_dib = dib; m_bits = bits; m_dibW = nw; m_dibH = nh;

        // Re-select after swapping the bitmap; the DC forgets on SelectObject.
        SelectObject(m_dc, m_font);
        SetBkMode(m_dc, TRANSPARENT);
        return true;
    }

    bool EnsureTexture(int w, int h)
    {
        if (m_tex && w <= m_texW && h <= m_texH) return true;
        int nw = (w > m_texW) ? w : m_texW;
        int nh = (h > m_texH) ? h : m_texH;
        if (m_tex) { m_tex->Release(); m_tex = NULL; }
        if (FAILED(m_dev->CreateTexture(nw, nh, 1, 0, D3DFMT_A8R8G8B8,
                                        D3DPOOL_MANAGED, &m_tex, NULL)))
            return false;
        m_texW = nw; m_texH = nh;
        return true;
    }

    // Turns the white-on-black coverage into (requested colour, coverage alpha).
    bool Upload(int w, int h, D3DCOLOR color)
    {
        D3DLOCKED_RECT lr;
        if (FAILED(m_tex->LockRect(0, &lr, NULL, 0))) return false;

        const DWORD rgb = color & 0x00FFFFFF;
        const DWORD ca  = (color >> 24) & 0xFF;

        for (int y = 0; y < h; y++)
        {
            const BYTE* src = (const BYTE*)m_bits + (size_t)y * m_dibW * 4;
            DWORD* dst = (DWORD*)((BYTE*)lr.pBits + (size_t)y * lr.Pitch);
            for (int x = 0; x < w; x++)
            {
                // White text, so any channel is the coverage; take the max so a
                // hinted or subpixel-ish edge still reads sensibly.
                BYTE b = src[x * 4 + 0], g = src[x * 4 + 1], r = src[x * 4 + 2];
                BYTE cov = (r > g) ? (r > b ? r : b) : (g > b ? g : b);
                DWORD a = (cov * ca) / 255;
                dst[x] = (a << 24) | rgb;
            }
        }
        m_tex->UnlockRect(0);
        return true;
    }

    void DrawQuad(const RECT& rect, int w, int h)
    {
        // Save exactly what we touch.  A full state block per string would be
        // heavier than the draw itself.
        DWORD oldAlpha, oldSrc, oldDst, oldZ, oldZW, oldCull, oldLight, oldFog, oldFVFSet = 0;
        DWORD oldC0, oldC1, oldCOP, oldA0, oldAOP, oldMinF, oldMagF, oldAddrU, oldAddrV;
        IDirect3DBaseTexture9* oldTex = NULL;
        DWORD oldFVF = 0;

        m_dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldAlpha);
        m_dev->GetRenderState(D3DRS_SRCBLEND,  &oldSrc);
        m_dev->GetRenderState(D3DRS_DESTBLEND, &oldDst);
        m_dev->GetRenderState(D3DRS_ZENABLE,   &oldZ);
        m_dev->GetRenderState(D3DRS_ZWRITEENABLE, &oldZW);
        m_dev->GetRenderState(D3DRS_CULLMODE,  &oldCull);
        m_dev->GetRenderState(D3DRS_LIGHTING,  &oldLight);
        m_dev->GetRenderState(D3DRS_FOGENABLE, &oldFog);
        m_dev->GetTextureStageState(0, D3DTSS_COLORARG1, &oldC0);
        m_dev->GetTextureStageState(0, D3DTSS_COLORARG2, &oldC1);
        m_dev->GetTextureStageState(0, D3DTSS_COLOROP,   &oldCOP);
        m_dev->GetTextureStageState(0, D3DTSS_ALPHAARG1, &oldA0);
        m_dev->GetTextureStageState(0, D3DTSS_ALPHAOP,   &oldAOP);
        m_dev->GetSamplerState(0, D3DSAMP_MINFILTER, &oldMinF);
        m_dev->GetSamplerState(0, D3DSAMP_MAGFILTER, &oldMagF);
        m_dev->GetSamplerState(0, D3DSAMP_ADDRESSU,  &oldAddrU);
        m_dev->GetSamplerState(0, D3DSAMP_ADDRESSV,  &oldAddrV);
        m_dev->GetTexture(0, &oldTex);
        m_dev->GetFVF(&oldFVF);

        m_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        m_dev->SetRenderState(D3DRS_SRCBLEND,  D3DBLEND_SRCALPHA);
        m_dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        m_dev->SetRenderState(D3DRS_ZENABLE,   FALSE);
        m_dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        m_dev->SetRenderState(D3DRS_CULLMODE,  D3DCULL_NONE);
        m_dev->SetRenderState(D3DRS_LIGHTING,  FALSE);
        m_dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
        m_dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        m_dev->SetTextureStageState(0, D3DTSS_COLOROP,   D3DTOP_SELECTARG1);
        m_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        m_dev->SetTextureStageState(0, D3DTSS_ALPHAOP,   D3DTOP_SELECTARG1);
        // Point sampling: the bitmap is already at final size, so filtering
        // would only blur glyph edges.
        m_dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        m_dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        m_dev->SetSamplerState(0, D3DSAMP_ADDRESSU,  D3DTADDRESS_CLAMP);
        m_dev->SetSamplerState(0, D3DSAMP_ADDRESSV,  D3DTADDRESS_CLAMP);
        m_dev->SetTexture(0, m_tex);
        m_dev->SetFVF(kFontFVF);

        // -0.5 texel shift: the D3D9 raster samples at pixel centres.
        const float L = (float)rect.left  - 0.5f;
        const float T = (float)rect.top   - 0.5f;
        const float R = L + (float)w;
        const float B = T + (float)h;
        const float u = (float)w / (float)m_texW;
        const float v = (float)h / (float)m_texH;

        FontVertex quad[4] = {
            { L, T, 0.0f, 1.0f, 0.0f, 0.0f },
            { R, T, 0.0f, 1.0f, u,    0.0f },
            { L, B, 0.0f, 1.0f, 0.0f, v    },
            { R, B, 0.0f, 1.0f, u,    v    },
        };
        m_dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(FontVertex));

        m_dev->SetTexture(0, oldTex);
        if (oldTex) oldTex->Release();
        m_dev->SetFVF(oldFVF);
        m_dev->SetSamplerState(0, D3DSAMP_ADDRESSV,  oldAddrV);
        m_dev->SetSamplerState(0, D3DSAMP_ADDRESSU,  oldAddrU);
        m_dev->SetSamplerState(0, D3DSAMP_MAGFILTER, oldMagF);
        m_dev->SetSamplerState(0, D3DSAMP_MINFILTER, oldMinF);
        m_dev->SetTextureStageState(0, D3DTSS_ALPHAOP,   oldAOP);
        m_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, oldA0);
        m_dev->SetTextureStageState(0, D3DTSS_COLOROP,   oldCOP);
        m_dev->SetTextureStageState(0, D3DTSS_COLORARG2, oldC1);
        m_dev->SetTextureStageState(0, D3DTSS_COLORARG1, oldC0);
        m_dev->SetRenderState(D3DRS_FOGENABLE, oldFog);
        m_dev->SetRenderState(D3DRS_LIGHTING,  oldLight);
        m_dev->SetRenderState(D3DRS_CULLMODE,  oldCull);
        m_dev->SetRenderState(D3DRS_ZWRITEENABLE, oldZW);
        m_dev->SetRenderState(D3DRS_ZENABLE,   oldZ);
        m_dev->SetRenderState(D3DRS_DESTBLEND, oldDst);
        m_dev->SetRenderState(D3DRS_SRCBLEND,  oldSrc);
        m_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, oldAlpha);
    }

    LONG m_ref;
    IDirect3DDevice9* m_dev;
    HFONT m_font;
    D3DXFONT_DESCW m_desc;

    HDC     m_dc;
    HBITMAP m_dib;
    void*   m_bits;
    int     m_dibW, m_dibH;

    IDirect3DTexture9* m_tex;
    int m_texW, m_texH;
};

} // namespace

extern "C" HRESULT WINAPI MilkCreateFontW(LPDIRECT3DDEVICE9 pDevice, INT Height, UINT Width,
                                          UINT Weight, UINT MipLevels, BOOL Italic, DWORD CharSet,
                                          DWORD OutputPrecision, DWORD Quality, DWORD PitchAndFamily,
                                          LPCWSTR pFaceName, LPD3DXFONT* ppFont)
{
    if (!pDevice || !ppFont) return D3DERR_INVALIDCALL;
    *ppFont = NULL;

    // D3DXCreateFontW is documented as filling a D3DXFONT_DESC from these
    // parameters and building the matching GDI font, so this mapping is not an
    // approximation -- it is the same font.
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight         = Height;
    lf.lfWidth          = Width;
    lf.lfWeight         = Weight;
    lf.lfItalic         = (BYTE)(Italic ? TRUE : FALSE);
    lf.lfCharSet        = (BYTE)CharSet;
    lf.lfOutPrecision   = (BYTE)OutputPrecision;
    lf.lfQuality        = (BYTE)Quality;
    lf.lfPitchAndFamily = (BYTE)PitchAndFamily;
    if (pFaceName)
        wcsncpy_s(lf.lfFaceName, LF_FACESIZE, pFaceName, _TRUNCATE);

    HFONT font = CreateFontIndirectW(&lf);
    if (!font) return E_FAIL;

    D3DXFONT_DESCW desc;
    memset(&desc, 0, sizeof(desc));
    desc.Height = Height; desc.Width = Width; desc.Weight = Weight;
    desc.MipLevels = MipLevels; desc.Italic = Italic; desc.CharSet = (BYTE)CharSet;
    desc.OutputPrecision = (BYTE)OutputPrecision; desc.Quality = (BYTE)Quality;
    desc.PitchAndFamily = (BYTE)PitchAndFamily;
    if (pFaceName)
        wcsncpy_s(desc.FaceName, LF_FACESIZE, pFaceName, _TRUNCATE);

    CGdiFont* f = new (std::nothrow) CGdiFont(pDevice, desc, font);
    if (!f) { DeleteObject(font); return E_OUTOFMEMORY; }

    *ppFont = f;
    return S_OK;
}
