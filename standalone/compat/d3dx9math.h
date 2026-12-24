// -----------------------------------------------------------------------------
// Minimal stand-in for the legacy DirectX SDK <d3dx9math.h>.
//
// The MilkDrop sources use only a small slice of D3DX, and every D3DX *function*
// they call is already resolved at runtime via GetProcAddress (see
// vis_milk2/utility.cpp, FindD3DX9).  Only the *types* were needed at compile
// time, which is all this header supplies.  Layouts and vtable orders match the
// real d3dx9_43.dll so objects handed back by it can be used directly.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_COMPAT_D3DX9MATH_H__
#define __MILKDROP_COMPAT_D3DX9MATH_H__

#include <d3d9.h>
#include <math.h>

#ifndef D3DX_PI
#define D3DX_PI    (3.141592654f)
#endif

// --- vectors -----------------------------------------------------------------

typedef struct D3DXVECTOR2
{
    FLOAT x, y;

    D3DXVECTOR2() {}
    D3DXVECTOR2(FLOAT fx, FLOAT fy) : x(fx), y(fy) {}

    operator FLOAT* ()             { return &x; }
    operator const FLOAT* () const { return &x; }
} D3DXVECTOR2, *LPD3DXVECTOR2;

// Derives from D3DVECTOR, exactly as the SDK's does, so a D3DXVECTOR3* can be
// passed where a D3DVECTOR* is expected.
typedef struct D3DXVECTOR3 : public D3DVECTOR
{
    D3DXVECTOR3() {}
    D3DXVECTOR3(FLOAT fx, FLOAT fy, FLOAT fz) { x = fx; y = fy; z = fz; }
    D3DXVECTOR3(const D3DVECTOR& v)           { x = v.x; y = v.y; z = v.z; }

    operator FLOAT* ()             { return &x; }
    operator const FLOAT* () const { return &x; }
} D3DXVECTOR3, *LPD3DXVECTOR3;

typedef struct D3DXVECTOR4
{
    FLOAT x, y, z, w;

    D3DXVECTOR4() {}
    D3DXVECTOR4(FLOAT fx, FLOAT fy, FLOAT fz, FLOAT fw) : x(fx), y(fy), z(fz), w(fw) {}

    operator FLOAT* ()             { return &x; }
    operator const FLOAT* () const { return &x; }
} D3DXVECTOR4, *LPD3DXVECTOR4;

// --- matrix ------------------------------------------------------------------

// Derives from D3DMATRIX (which already supplies the _11.._44 / m[4][4] union),
// so it can be handed straight to IDirect3DDevice9::SetTransform.
typedef struct D3DXMATRIX : public D3DMATRIX
{
    D3DXMATRIX() {}
    D3DXMATRIX(const D3DMATRIX& m) { memcpy(this, &m, sizeof(D3DMATRIX)); }

    FLOAT& operator () (UINT row, UINT col)             { return m[row][col]; }
    FLOAT  operator () (UINT row, UINT col) const       { return m[row][col]; }

    operator FLOAT* ()             { return &_11; }
    operator const FLOAT* () const { return &_11; }
} D3DXMATRIX, *LPD3DXMATRIX;

// D3DXMatrixIdentity is an inline in the SDK header too -- it is never resolved
// from the DLL, which is why it is defined rather than declared here.
inline D3DXMATRIX* D3DXMatrixIdentity(D3DXMATRIX* pOut)
{
    if (!pOut) return NULL;
    pOut->_11 = 1.0f; pOut->_12 = 0.0f; pOut->_13 = 0.0f; pOut->_14 = 0.0f;
    pOut->_21 = 0.0f; pOut->_22 = 1.0f; pOut->_23 = 0.0f; pOut->_24 = 0.0f;
    pOut->_31 = 0.0f; pOut->_32 = 0.0f; pOut->_33 = 1.0f; pOut->_34 = 0.0f;
    pOut->_41 = 0.0f; pOut->_42 = 0.0f; pOut->_43 = 0.0f; pOut->_44 = 1.0f;
    return pOut;
}

#endif // __MILKDROP_COMPAT_D3DX9MATH_H__
