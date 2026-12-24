// -----------------------------------------------------------------------------
// Decoders for the two image formats MilkDrop advertises that WIC has no codec
// for: .dds and .tga.  With these, the D3DX texture entry point is no longer
// needed as a fallback and nothing from the legacy DirectX runtime is required.
//
// Neither format needs much:
//
//   DDS  is a 128-byte header followed by the surface data in exactly the
//        layout D3D9 wants.  For the block-compressed formats the bytes go
//        straight to the GPU untouched; DXT1/3/5 are native D3D9 formats.
//
//   TGA  is a 18-byte header followed by pixels, either raw or run-length
//        encoded.  Only the 24- and 32-bit true-colour types are handled,
//        which is all the format is ever used for here.
//
// Both produce a D3DPOOL_DEFAULT texture the same way the WIC path does: build
// it in a SYSTEMMEM scratch texture and UpdateTexture across, because a DEFAULT
// texture cannot be locked.
// -----------------------------------------------------------------------------

#include <d3dx9.h>
#include <windows.h>
#include <string.h>
#include <vector>
#include <new>

#include "image_dds_tga.h"

namespace {

bool ReadWholeFile(const wchar_t* path, std::vector<BYTE>& out)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(f, &size) || size.QuadPart <= 0 || size.QuadPart > (64 << 20))
    {
        CloseHandle(f);
        return false;
    }

    out.resize((size_t)size.QuadPart);
    DWORD read = 0;
    BOOL ok = ReadFile(f, &out[0], (DWORD)out.size(), &read, NULL);
    CloseHandle(f);
    return ok && read == out.size();
}

// --- DDS ---------------------------------------------------------------------

#pragma pack(push, 1)
struct DdsPixelFormat
{
    DWORD size, flags, fourCC, rgbBitCount, rMask, gMask, bMask, aMask;
};
struct DdsHeader
{
    DWORD size, flags, height, width, pitchOrLinearSize, depth, mipMapCount;
    DWORD reserved1[11];
    DdsPixelFormat ddspf;
    DWORD caps, caps2, caps3, caps4, reserved2;
};
#pragma pack(pop)

const DWORD kDDPF_FOURCC = 0x4;
const DWORD kDDPF_RGB    = 0x40;

DWORD MakeFourCC(char a, char b, char c, char d)
{
    return (DWORD)a | ((DWORD)b << 8) | ((DWORD)c << 16) | ((DWORD)d << 24);
}

// Bytes for one mip level of a block-compressed or linear surface.
UINT LevelBytes(D3DFORMAT fmt, UINT w, UINT h)
{
    if (fmt == D3DFMT_DXT1)
        return ((w + 3) / 4) * ((h + 3) / 4) * 8;
    if (fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3 ||
        fmt == D3DFMT_DXT4 || fmt == D3DFMT_DXT5)
        return ((w + 3) / 4) * ((h + 3) / 4) * 16;
    if (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8)
        return w * h * 4;
    if (fmt == D3DFMT_R8G8B8)
        return w * h * 3;
    return 0;
}

D3DFORMAT DdsFormat(const DdsPixelFormat& pf)
{
    if (pf.flags & kDDPF_FOURCC)
    {
        if (pf.fourCC == MakeFourCC('D','X','T','1')) return D3DFMT_DXT1;
        if (pf.fourCC == MakeFourCC('D','X','T','2')) return D3DFMT_DXT2;
        if (pf.fourCC == MakeFourCC('D','X','T','3')) return D3DFMT_DXT3;
        if (pf.fourCC == MakeFourCC('D','X','T','4')) return D3DFMT_DXT4;
        if (pf.fourCC == MakeFourCC('D','X','T','5')) return D3DFMT_DXT5;
        return D3DFMT_UNKNOWN;
    }
    if (pf.flags & kDDPF_RGB)
    {
        if (pf.rgbBitCount == 32) return (pf.aMask ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8);
        if (pf.rgbBitCount == 24) return D3DFMT_R8G8B8;
    }
    return D3DFMT_UNKNOWN;
}

HRESULT LoadDds(LPDIRECT3DDEVICE9 dev, const std::vector<BYTE>& file,
                D3DPOOL pool, LPDIRECT3DTEXTURE9* out, D3DXIMAGE_INFO* info)
{
    if (file.size() < 4 + sizeof(DdsHeader)) return E_FAIL;
    if (memcmp(&file[0], "DDS ", 4) != 0)    return E_FAIL;

    const DdsHeader* h = (const DdsHeader*)&file[4];
    const D3DFORMAT fmt = DdsFormat(h->ddspf);
    if (fmt == D3DFMT_UNKNOWN || h->width == 0 || h->height == 0)
        return E_FAIL;

    UINT levels = h->mipMapCount ? h->mipMapCount : 1;
    const BYTE* src = &file[0] + 4 + sizeof(DdsHeader);
    const BYTE* end = &file[0] + file.size();

    IDirect3DTexture9* sys = NULL;
    HRESULT hr = dev->CreateTexture(h->width, h->height, levels, 0, fmt,
                                    D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (FAILED(hr)) return hr;

    for (UINT i = 0; i < levels; i++)
    {
        UINT w = h->width  >> i; if (!w) w = 1;
        UINT ht = h->height >> i; if (!ht) ht = 1;
        UINT bytes = LevelBytes(fmt, w, ht);
        if (!bytes || bytes > (size_t)(end - src)) { levels = i; break; }

        D3DLOCKED_RECT lr;
        if (FAILED(sys->LockRect(i, &lr, NULL, 0))) break;

        // Rows are contiguous in the file but the surface may be padded, so
        // copy row by row (a block row for the compressed formats).
        UINT rows = (fmt >= D3DFMT_DXT1 && fmt <= D3DFMT_DXT5) ? (ht + 3) / 4 : ht;
        UINT rowBytes = bytes / (rows ? rows : 1);
        for (UINT r = 0; r < rows; r++)
            memcpy((BYTE*)lr.pBits + (size_t)r * lr.Pitch, src + (size_t)r * rowBytes, rowBytes);

        sys->UnlockRect(i);
        src += bytes;
    }

    // Not even the top level was there.  Zero would mean "a full mip chain" to
    // CreateTexture, not "nothing".
    if (levels == 0) { sys->Release(); return E_FAIL; }

    IDirect3DTexture9* dst = NULL;
    hr = dev->CreateTexture(h->width, h->height, levels, 0, fmt, pool, &dst, NULL);
    if (SUCCEEDED(hr)) hr = dev->UpdateTexture(sys, dst);

    if (SUCCEEDED(hr) && info)
    {
        info->Width = h->width; info->Height = h->height; info->Depth = 1;
        info->MipLevels = levels; info->Format = fmt;
        info->ResourceType = D3DRTYPE_TEXTURE; info->ImageFileFormat = D3DXIFF_DDS;
    }

    if (SUCCEEDED(hr)) { *out = dst; dst = NULL; }
    if (dst) dst->Release();
    sys->Release();
    return hr;
}

// --- TGA ---------------------------------------------------------------------

// Largest decoded image accepted: 8192 x 8192 at 32 bits.  This is a 32-bit
// process, so a bigger single allocation is not safe to count on.
const ULONGLONG kMaxDecodedBytes = 256ull << 20;

#pragma pack(push, 1)
struct TgaHeader
{
    BYTE  idLength, colorMapType, imageType;
    WORD  cmapFirst, cmapLength;
    BYTE  cmapEntrySize;
    WORD  xOrigin, yOrigin, width, height;
    BYTE  bitsPerPixel, descriptor;
};
#pragma pack(pop)

HRESULT LoadTga(LPDIRECT3DDEVICE9 dev, const std::vector<BYTE>& file,
                D3DPOOL pool, LPDIRECT3DTEXTURE9* out, D3DXIMAGE_INFO* info)
{
    if (file.size() < sizeof(TgaHeader)) return E_FAIL;
    const TgaHeader* h = (const TgaHeader*)&file[0];

    // 2 = uncompressed true-colour, 10 = run-length encoded true-colour.
    const bool rle = (h->imageType == 10);
    if (h->imageType != 2 && !rle) return E_FAIL;
    if (h->bitsPerPixel != 24 && h->bitsPerPixel != 32) return E_FAIL;
    if (!h->width || !h->height) return E_FAIL;

    const UINT w = h->width, ht = h->height;
    const UINT bpp = h->bitsPerPixel / 8;

    // The header is whatever the file says it is, and at up to 65535 x 65535
    // the byte count does not fit in a 32-bit size_t: it wraps, the buffer comes
    // out tiny, and the decode loop below writes far past it.  So refuse what
    // the device could not hold anyway, then size the buffer in 64 bits.
    D3DCAPS9 caps;
    if (SUCCEEDED(dev->GetDeviceCaps(&caps)) &&
        ((caps.MaxTextureWidth  && w  > caps.MaxTextureWidth) ||
         (caps.MaxTextureHeight && ht > caps.MaxTextureHeight)))
        return E_FAIL;
    const ULONGLONG bytesNeeded = (ULONGLONG)w * ht * 4;
    if (bytesNeeded > kMaxDecodedBytes)
        return E_FAIL;

    if (file.size() < sizeof(TgaHeader) + h->idLength) return E_FAIL;
    const BYTE* p = &file[0] + sizeof(TgaHeader) + h->idLength;
    const BYTE* end = &file[0] + file.size();

    std::vector<BYTE> pixels((size_t)bytesNeeded);
    size_t written = 0;
    const size_t total = (size_t)w * ht;

    // A file that stops part-way through a pixel ends the decode; the rest of
    // the image stays black.  It has to end the outer loop as well: p does not
    // move on a partial pixel, so breaking out of only the run spins forever.
    bool truncated = false;

    while (!truncated && written < total && p < end)
    {
        UINT run = 1;
        bool raw = true;
        if (rle)
        {
            BYTE packet = *p++;
            run = (packet & 0x7F) + 1;
            raw = (packet & 0x80) == 0;
        }

        for (UINT i = 0; i < run && written < total; i++)
        {
            if ((size_t)(end - p) < bpp) { truncated = true; break; }
            BYTE b = p[0], g = p[1], r = p[2];
            BYTE a = (bpp == 4) ? p[3] : 255;
            BYTE* d = &pixels[written * 4];
            d[0] = b; d[1] = g; d[2] = r; d[3] = a;   // BGRA, matching A8R8G8B8
            written++;
            if (raw || !rle) p += bpp;
        }
        if (rle && !raw && !truncated) p += bpp;       // one pixel for the whole run
    }

    IDirect3DTexture9* sys = NULL;
    HRESULT hr = dev->CreateTexture(w, ht, 1, 0, D3DFMT_A8R8G8B8,
                                    D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (FAILED(hr)) return hr;

    // Bit 5 of the descriptor set means the first row in the file is the top
    // one; otherwise TGA stores bottom-up and the rows need flipping.
    const bool topDown = (h->descriptor & 0x20) != 0;

    D3DLOCKED_RECT lr;
    if (SUCCEEDED(sys->LockRect(0, &lr, NULL, 0)))
    {
        for (UINT y = 0; y < ht; y++)
        {
            const BYTE* srcRow = &pixels[(size_t)(topDown ? y : (ht - 1 - y)) * w * 4];
            memcpy((BYTE*)lr.pBits + (size_t)y * lr.Pitch, srcRow, (size_t)w * 4);
        }
        sys->UnlockRect(0);
    }

    IDirect3DTexture9* dst = NULL;
    hr = dev->CreateTexture(w, ht, 1, 0, D3DFMT_A8R8G8B8, pool, &dst, NULL);
    if (SUCCEEDED(hr)) hr = dev->UpdateTexture(sys, dst);

    if (SUCCEEDED(hr) && info)
    {
        info->Width = w; info->Height = ht; info->Depth = 1;
        info->MipLevels = 1; info->Format = D3DFMT_A8R8G8B8;
        info->ResourceType = D3DRTYPE_TEXTURE; info->ImageFileFormat = D3DXIFF_TGA;
    }

    if (SUCCEEDED(hr)) { *out = dst; dst = NULL; }
    if (dst) dst->Release();
    sys->Release();
    return hr;
}

} // namespace

extern "C" HRESULT MilkLoadDdsOrTga(LPDIRECT3DDEVICE9 pDevice, LPCWSTR pSrcFile,
                                    D3DPOOL Pool, LPDIRECT3DTEXTURE9* ppTexture,
                                    D3DXIMAGE_INFO* pSrcInfo)
{
    if (!pDevice || !pSrcFile || !ppTexture) return D3DERR_INVALIDCALL;
    *ppTexture = NULL;

    // The buffers here are sized by the file, so running out of memory is an
    // ordinary result.  The caller answers E_OUTOFMEMORY by evicting a cached
    // texture and trying again.
    try
    {
        std::vector<BYTE> file;
        if (!ReadWholeFile(pSrcFile, file) || file.size() < 20)
            return E_FAIL;

        if (file.size() >= 4 && memcmp(&file[0], "DDS ", 4) == 0)
            return LoadDds(pDevice, file, Pool, ppTexture, pSrcInfo);

        return LoadTga(pDevice, file, Pool, ppTexture, pSrcInfo);
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
}
