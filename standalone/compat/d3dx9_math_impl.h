// Local replacements for the D3DX matrix helpers.  See d3dx9_math_impl.cpp.
//
// Signatures match the D3DX originals exactly so utility.cpp can point its
// existing function pointers at these, leaving every call site in the engine
// untouched.
#ifndef __MILKDROP_COMPAT_D3DX9_MATH_IMPL_H__
#define __MILKDROP_COMPAT_D3DX9_MATH_IMPL_H__

#include <d3dx9.h>

extern "C" {

D3DXMATRIX* WINAPI MilkMatrixMultiply(D3DXMATRIX* pOut, const D3DXMATRIX* pM1, const D3DXMATRIX* pM2);
D3DXMATRIX* WINAPI MilkMatrixTranslation(D3DXMATRIX* pOut, FLOAT x, FLOAT y, FLOAT z);
D3DXMATRIX* WINAPI MilkMatrixScaling(D3DXMATRIX* pOut, FLOAT sx, FLOAT sy, FLOAT sz);
D3DXMATRIX* WINAPI MilkMatrixRotationX(D3DXMATRIX* pOut, FLOAT angle);
D3DXMATRIX* WINAPI MilkMatrixRotationY(D3DXMATRIX* pOut, FLOAT angle);
D3DXMATRIX* WINAPI MilkMatrixRotationZ(D3DXMATRIX* pOut, FLOAT angle);
D3DXMATRIX* WINAPI MilkMatrixOrthoLH(D3DXMATRIX* pOut, FLOAT w, FLOAT h, FLOAT zn, FLOAT zf);
D3DXMATRIX* WINAPI MilkMatrixLookAtLH(D3DXMATRIX* pOut, const D3DXVECTOR3* pEye,
                                      const D3DXVECTOR3* pAt, const D3DXVECTOR3* pUp);

} // extern "C"

#endif // __MILKDROP_COMPAT_D3DX9_MATH_IMPL_H__
