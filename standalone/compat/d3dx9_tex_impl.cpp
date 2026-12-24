// -----------------------------------------------------------------------------
// Local replacements for the two D3DX texture entry points MilkDrop uses.
//
//   D3DXCreateTexture          -> IDirect3DDevice9::CreateTexture
//   D3DXCreateTextureFromFileExW -> WIC decode + mip chain + optional colour key
//
// As with the matrix helpers, utility.cpp points its existing function pointers
// at these, so no call site in the engine changes.
//
// WIC covers jpg/png/bmp/dib/tiff/gif, which is everything the preset corpus
// actually ships.  MilkDrop also advertises .dds and .tga, which WIC has no
// codec for; those go to our own decoders in image_dds_tga.cpp, so the legacy
// DirectX runtime is not needed for any format the engine accepts.
// -----------------------------------------------------------------------------

#include <d3dx9.h>
#include <wincodec.h>
#include <windows.h>
#include <math.h>
#include <new>

#include "d3dx9_tex_impl.h"
#include "image_dds_tga.h"

#pragma comment(lib, "windowscodecs.lib")

namespace {

IWICImagingFactory* g_wic = NULL;

IWICImagingFactory* Wic()
{
    if (!g_wic)
    {
        // The engine's preset loader runs on a worker thread that has already
        // initialized COM, so this only ever needs the factory itself.
        CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(&g_wic));
    }
    return g_wic;
}

UINT NextPow2(UINT v)
{
    UINT p = 1;
    while (p < v) p <<= 1;
    return p;
}

UINT FullMipCount(UINT w, UINT h)
{
    UINT levels = 1;
    while (w > 1 || h > 1)
    {
        if (w > 1) w >>= 1;
        if (h > 1) h >>= 1;
        levels++;
    }
    return levels;
}

// Box-filters one level into the next, matching what D3DX's default filter does
// closely enough that presets cannot tell the difference.
void DownsampleHalf(const BYTE* src, UINT srcW, UINT srcH, UINT srcPitch,
                    BYTE* dst, UINT dstW, UINT dstH, UINT dstPitch)
{
    for (UINT y = 0; y < dstH; y++)
    {
        const BYTE* r0 = src + (size_t)(y * 2) * srcPitch;
        const BYTE* r1 = (y * 2 + 1 < srcH) ? r0 + srcPitch : r0;
        BYTE* out = dst + (size_t)y * dstPitch;

        for (UINT x = 0; x < dstW; x++)
        {
            UINT x0 = x * 2;
            UINT x1 = (x0 + 1 < srcW) ? x0 + 1 : x0;
            const BYTE* a = r0 + x0 * 4;
            const BYTE* b = r0 + x1 * 4;
            const BYTE* c = r1 + x0 * 4;
            const BYTE* d = r1 + x1 * 4;

            for (int ch = 0; ch < 4; ch++)
                out[x * 4 + ch] = (BYTE)((a[ch] + b[ch] + c[ch] + d[ch] + 2) >> 2);
        }
    }
}

} // namespace

extern "C" {

HRESULT WINAPI MilkCreateTexture(LPDIRECT3DDEVICE9 pDevice, UINT Width, UINT Height,
                                 UINT MipLevels, DWORD Usage, D3DFORMAT Format,
                                 D3DPOOL Pool, LPDIRECT3DTEXTURE9* ppTexture)
{
    if (!pDevice || !ppTexture)
        return D3DERR_INVALIDCALL;

    // Every MilkDrop call site passes explicit dimensions, one mip level and an
    // explicit format, so there is nothing for D3DX's requirement-fixing to do;
    // this is the passthrough it would have ended in anyway.
    return pDevice->CreateTexture(Width, Height, MipLevels, Usage, Format, Pool,
                                  ppTexture, NULL);
}

HRESULT WINAPI MilkCreateTextureFromFileExW(LPDIRECT3DDEVICE9 pDevice, LPCWSTR pSrcFile,
                                            UINT Width, UINT Height, UINT MipLevels,
                                            DWORD Usage, D3DFORMAT Format, D3DPOOL Pool,
                                            DWORD Filter, DWORD MipFilter, D3DCOLOR ColorKey,
                                            D3DXIMAGE_INFO* pSrcInfo, PALETTEENTRY* pPalette,
                                            LPDIRECT3DTEXTURE9* ppTexture)
{
    if (!pDevice || !pSrcFile || !ppTexture)
        return D3DERR_INVALIDCALL;

    *ppTexture = NULL;

    IWICImagingFactory* factory = Wic();
    if (!factory)
        return E_FAIL;

    IWICBitmapDecoder* decoder = NULL;
    HRESULT hr = factory->CreateDecoderFromFilename(pSrcFile, NULL, GENERIC_READ,
                                                    WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr))
    {
        // Almost always .dds or .tga, which WIC has no codec for.  Handled by
        // our own decoders rather than by D3DX, so no part of the legacy
        // DirectX runtime is needed.
        return MilkLoadDdsOrTga(pDevice, pSrcFile, Pool, ppTexture, pSrcInfo);
    }

    IWICBitmapFrameDecode* frame = NULL;
    IWICFormatConverter* converter = NULL;
    IWICBitmapScaler* scaler = NULL;
    IDirect3DTexture9* sysTex = NULL;
    IDirect3DTexture9* dstTex = NULL;
    BYTE* pixels = NULL;

    UINT srcW = 0, srcH = 0;

    hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = frame->GetSize(&srcW, &srcH);

    // --- target dimensions -----------------------------------------------
    //
    // D3DX_DEFAULT_NONPOW2 keeps the source size; D3DX_DEFAULT rounds up to a
    // power of two.  MilkDrop uses the first for preset textures and the second
    // for sprites, and the difference is visible, so both are honoured.
    UINT dstW = srcW, dstH = srcH;
    if (SUCCEEDED(hr))
    {
        if (Width == D3DX_DEFAULT)              dstW = NextPow2(srcW);
        else if (Width == D3DX_DEFAULT_NONPOW2) dstW = srcW;
        else if (Width != 0)                    dstW = Width;

        if (Height == D3DX_DEFAULT)              dstH = NextPow2(srcH);
        else if (Height == D3DX_DEFAULT_NONPOW2) dstH = srcH;
        else if (Height != 0)                    dstH = Height;

        D3DCAPS9 caps;
        if (SUCCEEDED(pDevice->GetDeviceCaps(&caps)))
        {
            if (caps.MaxTextureWidth  && dstW > caps.MaxTextureWidth)  dstW = caps.MaxTextureWidth;
            if (caps.MaxTextureHeight && dstH > caps.MaxTextureHeight) dstH = caps.MaxTextureHeight;
        }
        if (dstW == 0) dstW = 1;
        if (dstH == 0) dstH = 1;
    }

    UINT levels = MipLevels;
    if (levels == D3DX_DEFAULT || levels == 0)
        levels = FullMipCount(dstW, dstH);

    const D3DFORMAT fmt = (Format == D3DFMT_UNKNOWN) ? D3DFMT_A8R8G8B8 : Format;

    // --- decode to 32-bit BGRA, scaling if the target size differs ---------
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr))
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, NULL, 0.0,
                                   WICBitmapPaletteTypeCustom);

    IWICBitmapSource* source = converter;
    if (SUCCEEDED(hr) && (dstW != srcW || dstH != srcH))
    {
        hr = factory->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr))
            hr = scaler->Initialize(converter, dstW, dstH, WICBitmapInterpolationModeFant);
        if (SUCCEEDED(hr))
            source = scaler;
    }

    const UINT stride = dstW * 4;
    if (SUCCEEDED(hr))
    {
        pixels = new (std::nothrow) BYTE[(size_t)stride * dstH];
        if (!pixels) hr = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(hr))
        hr = source->CopyPixels(NULL, stride, stride * dstH, pixels);

    // --- colour key --------------------------------------------------------
    //
    // D3DX replaces exact matches with transparent black.  32bppBGRA in memory
    // reads back as 0xAARRGGBB, the same layout as D3DFMT_A8R8G8B8, so the key
    // compares directly.
    if (SUCCEEDED(hr) && ColorKey != 0)
    {
        DWORD* p = (DWORD*)pixels;
        const size_t count = (size_t)dstW * dstH;
        for (size_t i = 0; i < count; i++)
            if (p[i] == (DWORD)ColorKey)
                p[i] = 0;
    }

    // --- upload ------------------------------------------------------------
    //
    // The engine asks for D3DPOOL_DEFAULT, which cannot be locked, so the mip
    // chain is built in a scratch SYSTEMMEM texture and copied across.
    if (SUCCEEDED(hr))
        hr = pDevice->CreateTexture(dstW, dstH, levels, 0, fmt, D3DPOOL_SYSTEMMEM,
                                    &sysTex, NULL);

    if (SUCCEEDED(hr))
    {
        D3DLOCKED_RECT lr;
        hr = sysTex->LockRect(0, &lr, NULL, 0);
        if (SUCCEEDED(hr))
        {
            for (UINT y = 0; y < dstH; y++)
                memcpy((BYTE*)lr.pBits + (size_t)y * lr.Pitch,
                       pixels + (size_t)y * stride, stride);
            sysTex->UnlockRect(0);
        }
    }

    // Successive halvings, each filtered from the level above.
    for (UINT level = 1; SUCCEEDED(hr) && level < levels; level++)
    {
        D3DLOCKED_RECT prev, cur;
        if (FAILED(sysTex->LockRect(level - 1, &prev, NULL, D3DLOCK_READONLY)))
            break;
        if (FAILED(sysTex->LockRect(level, &cur, NULL, 0)))
        {
            sysTex->UnlockRect(level - 1);
            break;
        }

        UINT pw = dstW >> (level - 1); if (!pw) pw = 1;
        UINT ph = dstH >> (level - 1); if (!ph) ph = 1;
        UINT cw = dstW >> level;       if (!cw) cw = 1;
        UINT ch = dstH >> level;       if (!ch) ch = 1;

        DownsampleHalf((const BYTE*)prev.pBits, pw, ph, prev.Pitch,
                       (BYTE*)cur.pBits, cw, ch, cur.Pitch);

        sysTex->UnlockRect(level);
        sysTex->UnlockRect(level - 1);
    }

    if (SUCCEEDED(hr))
        hr = pDevice->CreateTexture(dstW, dstH, levels, Usage, fmt, Pool, &dstTex, NULL);
    if (SUCCEEDED(hr))
        hr = pDevice->UpdateTexture(sysTex, dstTex);

    if (SUCCEEDED(hr) && pSrcInfo)
    {
        pSrcInfo->Width           = srcW;
        pSrcInfo->Height          = srcH;
        pSrcInfo->Depth           = 1;
        pSrcInfo->MipLevels       = levels;
        pSrcInfo->Format          = fmt;
        pSrcInfo->ResourceType    = D3DRTYPE_TEXTURE;
        pSrcInfo->ImageFileFormat = D3DXIFF_JPG;   // only used for logging
    }

    if (SUCCEEDED(hr))
    {
        *ppTexture = dstTex;
        dstTex = NULL;
    }

    delete[] pixels;
    if (dstTex)    dstTex->Release();
    if (sysTex)    sysTex->Release();
    if (scaler)    scaler->Release();
    if (converter) converter->Release();
    if (frame)     frame->Release();
    if (decoder)   decoder->Release();

    return hr;
}

} // extern "C"
