// Local replacement for ID3DXConstantTable.  See d3dx9_ctab_impl.cpp.
//
// Unlike the other compat pieces this is not a drop-in for a D3DX function
// pointer: D3DX handed the constant table back as an out-parameter of
// D3DXCompileShader, so there is nothing to repoint.  Instead the caller builds
// the table from the compiled bytecode, which is where the data lived all along.
#ifndef __MILKDROP_COMPAT_D3DX9_CTAB_IMPL_H__
#define __MILKDROP_COMPAT_D3DX9_CTAB_IMPL_H__

#include <d3dx9.h>

extern "C" HRESULT WINAPI MilkCreateConstantTable(const DWORD* pShaderBytecode,
                                                  LPD3DXCONSTANTTABLE* ppConstantTable);

#endif // __MILKDROP_COMPAT_D3DX9_CTAB_IMPL_H__
