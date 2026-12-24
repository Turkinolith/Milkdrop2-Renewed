// Minimal stand-in for the legacy DirectX SDK <d3dx9.h>.
//
// MilkDrop resolves every D3DX entry point it calls at runtime through
// GetProcAddress (vis_milk2/utility.cpp, FindD3DX9), so only declarations were
// ever needed from the SDK.  These headers supply exactly the slice this
// codebase uses, which removes the June 2010 DirectX SDK from the build.
#ifndef __MILKDROP_COMPAT_D3DX9_H__
#define __MILKDROP_COMPAT_D3DX9_H__

#include "d3dx9math.h"
#include "d3dx9core.h"
#include "d3dx9shader.h"
#include "d3dx9tex.h"

#endif // __MILKDROP_COMPAT_D3DX9_H__
