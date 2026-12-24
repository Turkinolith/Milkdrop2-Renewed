// Local replacement for D3DXCompileShader.  See d3dx9_compile_impl.cpp.
//
// Signature matches the D3DX original so utility.cpp can point its existing
// function pointer at this, leaving every call site in the engine untouched.
#ifndef __MILKDROP_COMPAT_D3DX9_COMPILE_IMPL_H__
#define __MILKDROP_COMPAT_D3DX9_COMPILE_IMPL_H__

#include <d3dx9.h>

extern "C" HRESULT WINAPI MilkCompileShader(LPCSTR pSrcData, UINT srcDataLen,
                                            const D3DXMACRO* pDefines,
                                            LPD3DXINCLUDE pInclude,
                                            LPCSTR pFunctionName, LPCSTR pProfile,
                                            DWORD Flags,
                                            LPD3DXBUFFER* ppShader,
                                            LPD3DXBUFFER* ppErrorMsgs,
                                            LPD3DXCONSTANTTABLE* ppConstantTable);

// Compiles the same shader ahead of time on a worker thread, so that asking
// MilkCompileShader for it later costs nothing.  'profiles' is the list the
// caller would try in turn; the worker stops at the first that compiles.  Jobs
// from an earlier call that have not been started yet are dropped when bFirst.
extern "C" void MilkPrecompileShader(LPCSTR pSrcData, UINT srcDataLen,
                                     LPCSTR pFunctionName,
                                     const char* const* profiles, int nProfiles,
                                     DWORD Flags, BOOL bFirst);

// TRUE while any of that is queued or running.
extern "C" BOOL MilkPrecompileBusy();

// Drops what is queued and gives the compile in progress a moment to finish.
extern "C" void MilkPrecompileShutdown();

#endif // __MILKDROP_COMPAT_D3DX9_COMPILE_IMPL_H__
