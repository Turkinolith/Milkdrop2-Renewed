// -----------------------------------------------------------------------------
// Local implementations of the D3DX matrix helpers MilkDrop uses.
//
// These were the easiest part of D3DX to shed: eight small, fully specified
// functions.  utility.cpp points its existing function pointers at these instead
// of at d3dx9_XX.dll, so every call site in the engine stays exactly as written.
//
// Conventions follow D3DX exactly, because the engine's matrices are handed
// straight to IDirect3DDevice9::SetTransform and to shader constants:
//   * row-major storage, row-vector convention (v * M)
//   * translation lives in _41.._43
//   * left-handed
// -----------------------------------------------------------------------------

#include <d3dx9.h>
#include <math.h>
#include <string.h>

extern "C" {

D3DXMATRIX* WINAPI MilkMatrixMultiply(D3DXMATRIX* pOut, const D3DXMATRIX* pM1, const D3DXMATRIX* pM2)
{
    if (!pOut || !pM1 || !pM2) return pOut;

    // Written through a temporary because the engine aliases the output with an
    // input -- e.g. pMatrixMultiply(&temp, &temp, &mz) in milkdropfs.cpp.
    D3DXMATRIX r;
    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            r.m[i][j] = pM1->m[i][0] * pM2->m[0][j]
                      + pM1->m[i][1] * pM2->m[1][j]
                      + pM1->m[i][2] * pM2->m[2][j]
                      + pM1->m[i][3] * pM2->m[3][j];
        }
    }
    *pOut = r;
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixTranslation(D3DXMATRIX* pOut, FLOAT x, FLOAT y, FLOAT z)
{
    if (!pOut) return pOut;
    D3DXMatrixIdentity(pOut);
    pOut->_41 = x;
    pOut->_42 = y;
    pOut->_43 = z;
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixScaling(D3DXMATRIX* pOut, FLOAT sx, FLOAT sy, FLOAT sz)
{
    if (!pOut) return pOut;
    D3DXMatrixIdentity(pOut);
    pOut->_11 = sx;
    pOut->_22 = sy;
    pOut->_33 = sz;
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixRotationX(D3DXMATRIX* pOut, FLOAT angle)
{
    if (!pOut) return pOut;
    const FLOAT c = cosf(angle), s = sinf(angle);
    D3DXMatrixIdentity(pOut);
    pOut->_22 =  c;  pOut->_23 = s;
    pOut->_32 = -s;  pOut->_33 = c;
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixRotationY(D3DXMATRIX* pOut, FLOAT angle)
{
    if (!pOut) return pOut;
    const FLOAT c = cosf(angle), s = sinf(angle);
    D3DXMatrixIdentity(pOut);
    pOut->_11 = c;  pOut->_13 = -s;
    pOut->_31 = s;  pOut->_33 =  c;
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixRotationZ(D3DXMATRIX* pOut, FLOAT angle)
{
    if (!pOut) return pOut;
    const FLOAT c = cosf(angle), s = sinf(angle);
    D3DXMatrixIdentity(pOut);
    pOut->_11 =  c;  pOut->_12 = s;
    pOut->_21 = -s;  pOut->_22 = c;
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixOrthoLH(D3DXMATRIX* pOut, FLOAT w, FLOAT h, FLOAT zn, FLOAT zf)
{
    if (!pOut) return pOut;
    D3DXMatrixIdentity(pOut);
    pOut->_11 = 2.0f / w;
    pOut->_22 = 2.0f / h;
    pOut->_33 = 1.0f / (zf - zn);
    pOut->_43 = zn / (zn - zf);
    return pOut;
}

D3DXMATRIX* WINAPI MilkMatrixLookAtLH(D3DXMATRIX* pOut, const D3DXVECTOR3* pEye,
                                      const D3DXVECTOR3* pAt, const D3DXVECTOR3* pUp)
{
    if (!pOut || !pEye || !pAt || !pUp) return pOut;

    // zaxis = normalize(At - Eye)
    D3DXVECTOR3 z(pAt->x - pEye->x, pAt->y - pEye->y, pAt->z - pEye->z);
    FLOAT len = sqrtf(z.x*z.x + z.y*z.y + z.z*z.z);
    if (len > 0.0f) { z.x /= len; z.y /= len; z.z /= len; }

    // xaxis = normalize(cross(Up, zaxis))
    D3DXVECTOR3 x(pUp->y * z.z - pUp->z * z.y,
                  pUp->z * z.x - pUp->x * z.z,
                  pUp->x * z.y - pUp->y * z.x);
    len = sqrtf(x.x*x.x + x.y*x.y + x.z*x.z);
    if (len > 0.0f) { x.x /= len; x.y /= len; x.z /= len; }

    // yaxis = cross(zaxis, xaxis)  (already unit length)
    D3DXVECTOR3 y(z.y * x.z - z.z * x.y,
                  z.z * x.x - z.x * x.z,
                  z.x * x.y - z.y * x.x);

    pOut->_11 = x.x;  pOut->_12 = y.x;  pOut->_13 = z.x;  pOut->_14 = 0.0f;
    pOut->_21 = x.y;  pOut->_22 = y.y;  pOut->_23 = z.y;  pOut->_24 = 0.0f;
    pOut->_31 = x.z;  pOut->_32 = y.z;  pOut->_33 = z.z;  pOut->_34 = 0.0f;
    pOut->_41 = -(x.x*pEye->x + x.y*pEye->y + x.z*pEye->z);
    pOut->_42 = -(y.x*pEye->x + y.y*pEye->y + y.z*pEye->z);
    pOut->_43 = -(z.x*pEye->x + z.y*pEye->y + z.z*pEye->z);
    pOut->_44 = 1.0f;
    return pOut;
}

} // extern "C"
