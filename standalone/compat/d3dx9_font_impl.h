// Local replacement for D3DXCreateFontW.  See d3dx9_font_impl.cpp.
//
// Signature matches the D3DX original so utility.cpp can point its existing
// function pointer at this, leaving every call site in the engine untouched.
#ifndef __MILKDROP_COMPAT_D3DX9_FONT_IMPL_H__
#define __MILKDROP_COMPAT_D3DX9_FONT_IMPL_H__

#include <d3dx9.h>

extern "C" HRESULT WINAPI MilkCreateFontW(LPDIRECT3DDEVICE9 pDevice, INT Height, UINT Width,
                                          UINT Weight, UINT MipLevels, BOOL Italic, DWORD CharSet,
                                          DWORD OutputPrecision, DWORD Quality, DWORD PitchAndFamily,
                                          LPCWSTR pFaceName, LPD3DXFONT* ppFont);

#endif // __MILKDROP_COMPAT_D3DX9_FONT_IMPL_H__
