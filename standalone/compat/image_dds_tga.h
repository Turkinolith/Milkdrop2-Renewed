// Decoders for .dds and .tga, the two formats MilkDrop advertises that WIC
// cannot handle.  See image_dds_tga.cpp.
#ifndef __MILKDROP_COMPAT_IMAGE_DDS_TGA_H__
#define __MILKDROP_COMPAT_IMAGE_DDS_TGA_H__

#include <d3dx9.h>

// Returns a texture in the requested pool, or a failure HRESULT if the file is
// neither a DDS nor a true-colour TGA.
extern "C" HRESULT MilkLoadDdsOrTga(LPDIRECT3DDEVICE9 pDevice, LPCWSTR pSrcFile,
                                    D3DPOOL Pool, LPDIRECT3DTEXTURE9* ppTexture,
                                    D3DXIMAGE_INFO* pSrcInfo);

#endif // __MILKDROP_COMPAT_IMAGE_DDS_TGA_H__
