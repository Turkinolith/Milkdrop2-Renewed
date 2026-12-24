// Local replacements for the D3DX texture entry points.  See d3dx9_tex_impl.cpp.
//
// Signatures match the D3DX originals so utility.cpp can point its existing
// function pointers at these, leaving every call site in the engine untouched.
#ifndef __MILKDROP_COMPAT_D3DX9_TEX_IMPL_H__
#define __MILKDROP_COMPAT_D3DX9_TEX_IMPL_H__

#include <d3dx9.h>

extern "C" {

HRESULT WINAPI MilkCreateTexture(LPDIRECT3DDEVICE9 pDevice, UINT Width, UINT Height,
                                 UINT MipLevels, DWORD Usage, D3DFORMAT Format,
                                 D3DPOOL Pool, LPDIRECT3DTEXTURE9* ppTexture);

HRESULT WINAPI MilkCreateTextureFromFileExW(LPDIRECT3DDEVICE9 pDevice, LPCWSTR pSrcFile,
                                            UINT Width, UINT Height, UINT MipLevels,
                                            DWORD Usage, D3DFORMAT Format, D3DPOOL Pool,
                                            DWORD Filter, DWORD MipFilter, D3DCOLOR ColorKey,
                                            D3DXIMAGE_INFO* pSrcInfo, PALETTEENTRY* pPalette,
                                            LPDIRECT3DTEXTURE9* ppTexture);

} // extern "C"

#endif // __MILKDROP_COMPAT_D3DX9_TEX_IMPL_H__
