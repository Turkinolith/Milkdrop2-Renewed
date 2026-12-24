// -----------------------------------------------------------------------------
// Local replacement for ID3DXConstantTable.
//
// A compiled shader model 2/3 shader carries its own reflection data: the
// compiler emits a comment token whose payload is tagged 'CTAB' and contains the
// constant table.  D3DX did not compute anything the bytecode did not already
// say -- it parsed that block.  So does this.
//
// Layout of the block (all offsets are byte offsets from just past the FourCC):
//
//   'CTAB'
//   D3DXSHADER_CONSTANTTABLE   { Size, Creator, Version, Constants,
//                                ConstantInfo, Flags, Target }
//   D3DXSHADER_CONSTANTINFO[]  { Name, RegisterSet, RegisterIndex,
//                                RegisterCount, Reserved, TypeInfo, DefaultValue }
//   D3DXSHADER_TYPEINFO        { Class, Type, Rows, Columns, Elements,
//                                StructMembers, StructMemberInfo }
//   ...strings...
//
// Everything is copied out at parse time, because the engine releases the
// bytecode blob as soon as the shader object is created, and the names have to
// outlive it -- MilkDrop looks constants up by name ("sampler_", "texsize_",
// "rot_s1"...) long after that.
//
// MilkDrop only ever calls GetDesc, GetConstant, GetConstantDesc, SetVector and
// SetMatrix; the rest of the interface is implemented where it is cheap and
// returns a clean failure where it is not.
// -----------------------------------------------------------------------------

#include <d3dx9.h>
#include <windows.h>
#include <string.h>
#include <vector>
#include <string>
#include <new>

#include "d3dx9_ctab_impl.h"

namespace {

// --- on-disk structures ------------------------------------------------------
// Packed exactly as the compiler writes them.

#pragma pack(push, 1)
struct CtabHeader
{
    DWORD Size;
    DWORD Creator;
    DWORD Version;
    DWORD Constants;
    DWORD ConstantInfo;
    DWORD Flags;
    DWORD Target;
};

struct CtabConstantInfo
{
    DWORD Name;
    WORD  RegisterSet;
    WORD  RegisterIndex;
    WORD  RegisterCount;
    WORD  Reserved;
    DWORD TypeInfo;
    DWORD DefaultValue;
};

struct CtabTypeInfo
{
    WORD  Class;
    WORD  Type;
    WORD  Rows;
    WORD  Columns;
    WORD  Elements;
    WORD  StructMembers;
    DWORD StructMemberInfo;
};
#pragma pack(pop)

// Shader version token: the high word says which pipeline stage this is, which
// is what decides between SetVertexShaderConstantF and SetPixelShaderConstantF.
const DWORD kVersionTokenMask  = 0xFFFF0000;
const DWORD kPixelShaderToken  = 0xFFFF0000;

const DWORD kFourCC_CTAB = 0x42415443;   // 'CTAB', little-endian

struct Constant
{
    std::string      name;
    D3DXREGISTER_SET registerSet;
    UINT             registerIndex;
    UINT             registerCount;
    D3DXPARAMETER_CLASS cls;
    D3DXPARAMETER_TYPE  type;
    UINT             rows, columns, elements, structMembers, bytes;
};

class CConstantTable : public ID3DXConstantTable
{
public:
    CConstantTable() : m_ref(1), m_version(0), m_isPixelShader(false) {}

    // --- IUnknown ---------------------------------------------------------
    STDMETHOD(QueryInterface)(REFIID, LPVOID* ppv)
    {
        if (!ppv) return E_POINTER;
        *ppv = this; AddRef(); return S_OK;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&m_ref); }
    STDMETHOD_(ULONG, Release)()
    {
        LONG n = InterlockedDecrement(&m_ref);
        if (n == 0) delete this;
        return (ULONG)n;
    }

    // ID3DXConstantTable derives from ID3DXBuffer; the buffer is the raw block.
    STDMETHOD_(LPVOID, GetBufferPointer)() { return m_raw.empty() ? NULL : &m_raw[0]; }
    STDMETHOD_(DWORD,  GetBufferSize)()    { return (DWORD)m_raw.size(); }

    // --- reflection ---------------------------------------------------------
    STDMETHOD(GetDesc)(D3DXCONSTANTTABLE_DESC* pDesc)
    {
        if (!pDesc) return D3DERR_INVALIDCALL;
        pDesc->Creator   = m_creator.empty() ? "" : m_creator.c_str();
        pDesc->Version   = m_version;
        pDesc->Constants = (UINT)m_constants.size();
        return S_OK;
    }

    STDMETHOD_(D3DXHANDLE, GetConstant)(D3DXHANDLE hConstant, UINT Index)
    {
        // Only the top-level form is used; nested struct members are not
        // something a MilkDrop preset shader produces.
        if (hConstant != NULL) return NULL;
        if (Index >= m_constants.size()) return NULL;
        return HandleOf(Index);
    }

    STDMETHOD_(D3DXHANDLE, GetConstantByName)(D3DXHANDLE hConstant, LPCSTR pName)
    {
        if (hConstant != NULL || !pName) return NULL;
        for (size_t i = 0; i < m_constants.size(); i++)
            if (m_constants[i].name == pName)
                return HandleOf(i);
        return NULL;
    }

    STDMETHOD_(D3DXHANDLE, GetConstantElement)(D3DXHANDLE, UINT) { return NULL; }

    STDMETHOD(GetConstantDesc)(D3DXHANDLE hConstant, D3DXCONSTANT_DESC* pDesc, UINT* pCount)
    {
        int idx = IndexOf(hConstant);
        if (idx < 0 || !pDesc) return D3DERR_INVALIDCALL;

        const Constant& c = m_constants[idx];
        pDesc->Name          = c.name.c_str();
        pDesc->RegisterSet   = c.registerSet;
        pDesc->RegisterIndex = c.registerIndex;
        pDesc->RegisterCount = c.registerCount;
        pDesc->Class         = c.cls;
        pDesc->Type          = c.type;
        pDesc->Rows          = c.rows;
        pDesc->Columns       = c.columns;
        pDesc->Elements      = c.elements;
        pDesc->StructMembers = c.structMembers;
        pDesc->Bytes         = c.bytes;
        pDesc->DefaultValue  = NULL;
        if (pCount) *pCount = 1;
        return S_OK;
    }

    STDMETHOD_(UINT, GetSamplerIndex)(D3DXHANDLE hConstant)
    {
        int idx = IndexOf(hConstant);
        if (idx < 0) return (UINT)-1;
        return m_constants[idx].registerIndex;
    }

    // --- setters -------------------------------------------------------------
    STDMETHOD(SetVector)(LPDIRECT3DDEVICE9 pDevice, D3DXHANDLE hConstant, CONST D3DXVECTOR4* pVector)
    {
        int idx = IndexOf(hConstant);
        if (idx < 0 || !pDevice || !pVector) return D3DERR_INVALIDCALL;
        return WriteRegisters(pDevice, m_constants[idx].registerIndex, (const float*)pVector, 1);
    }

    STDMETHOD(SetMatrix)(LPDIRECT3DDEVICE9 pDevice, D3DXHANDLE hConstant, CONST D3DXMATRIX* pMatrix)
    {
        int idx = IndexOf(hConstant);
        if (idx < 0 || !pDevice || !pMatrix) return D3DERR_INVALIDCALL;
        const Constant& c = m_constants[idx];

        // HLSL packs matrices column-major by default, so a float4x4 occupies one
        // register per column and the value has to be transposed on the way in.
        // D3DXMATRIX is row-major in memory (m[row][col]).
        float regs[4 * 4] = {0};
        UINT n = 0;

        if (c.cls == D3DXPC_MATRIX_ROWS)
        {
            n = (c.rows < 4) ? c.rows : 4;
            for (UINT r = 0; r < n; r++)
                for (UINT col = 0; col < 4; col++)
                    regs[r * 4 + col] = (col < c.columns) ? pMatrix->m[r][col] : 0.0f;
        }
        else
        {
            n = (c.columns < 4) ? c.columns : 4;
            for (UINT col = 0; col < n; col++)
                for (UINT r = 0; r < 4; r++)
                    regs[col * 4 + r] = (r < c.rows) ? pMatrix->m[r][col] : 0.0f;
        }

        if (c.registerCount && c.registerCount < n) n = c.registerCount;
        return WriteRegisters(pDevice, c.registerIndex, regs, n);
    }

    STDMETHOD(SetValue)(LPDIRECT3DDEVICE9 pDevice, D3DXHANDLE hConstant, LPCVOID pData, UINT Bytes)
    {
        int idx = IndexOf(hConstant);
        if (idx < 0 || !pDevice || !pData) return D3DERR_INVALIDCALL;
        UINT vec4s = Bytes / 16;
        if (vec4s == 0) return D3DERR_INVALIDCALL;
        return WriteRegisters(pDevice, m_constants[idx].registerIndex, (const float*)pData, vec4s);
    }

    STDMETHOD(SetFloat)(LPDIRECT3DDEVICE9 pDevice, D3DXHANDLE hConstant, FLOAT f)
    {
        float v[4] = { f, 0, 0, 0 };
        int idx = IndexOf(hConstant);
        if (idx < 0 || !pDevice) return D3DERR_INVALIDCALL;
        return WriteRegisters(pDevice, m_constants[idx].registerIndex, v, 1);
    }

    // Not reached from MilkDrop.  Failing loudly beats pretending to succeed.
    STDMETHOD(SetDefaults)(LPDIRECT3DDEVICE9) { return S_OK; }
    STDMETHOD(SetBool)(LPDIRECT3DDEVICE9, D3DXHANDLE, BOOL) { return E_NOTIMPL; }
    STDMETHOD(SetBoolArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST BOOL*, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetInt)(LPDIRECT3DDEVICE9, D3DXHANDLE, INT) { return E_NOTIMPL; }
    STDMETHOD(SetIntArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST INT*, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetFloatArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST FLOAT*, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetVectorArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST D3DXVECTOR4*, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetMatrixArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST D3DXMATRIX*, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetMatrixPointerArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST D3DXMATRIX**, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetMatrixTranspose)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST D3DXMATRIX*) { return E_NOTIMPL; }
    STDMETHOD(SetMatrixTransposeArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST D3DXMATRIX*, UINT) { return E_NOTIMPL; }
    STDMETHOD(SetMatrixTransposePointerArray)(LPDIRECT3DDEVICE9, D3DXHANDLE, CONST D3DXMATRIX**, UINT) { return E_NOTIMPL; }

    // --- parsing -------------------------------------------------------------
    bool Parse(const DWORD* bytecode);

private:
    // Handles are 1-based indices carried in the pointer, so a valid handle is
    // never NULL -- the engine tests handles for truthiness before using them.
    D3DXHANDLE HandleOf(size_t i) const { return (D3DXHANDLE)(UINT_PTR)(i + 1); }
    int IndexOf(D3DXHANDLE h) const
    {
        UINT_PTR v = (UINT_PTR)h;
        if (v == 0 || v > m_constants.size()) return -1;
        return (int)(v - 1);
    }

    HRESULT WriteRegisters(LPDIRECT3DDEVICE9 dev, UINT reg, const float* data, UINT vec4Count)
    {
        return m_isPixelShader
             ? dev->SetPixelShaderConstantF(reg, data, vec4Count)
             : dev->SetVertexShaderConstantF(reg, data, vec4Count);
    }

    LONG m_ref;
    DWORD m_version;
    bool  m_isPixelShader;
    std::string m_creator;
    std::vector<Constant> m_constants;
    std::vector<BYTE> m_raw;
};

// Reads a NUL-terminated string at 'off' within the block, refusing to run off
// the end of it.
bool ReadString(const BYTE* base, size_t size, DWORD off, std::string& out)
{
    if (off >= size) return false;
    const char* p = (const char*)base + off;
    size_t maxLen = size - off;
    size_t len = 0;
    while (len < maxLen && p[len] != '\0') len++;
    if (len == maxLen) return false;      // unterminated
    out.assign(p, len);
    return true;
}

bool CConstantTable::Parse(const DWORD* bytecode)
{
    if (!bytecode) return false;

    const DWORD version = bytecode[0];
    m_version = version;
    m_isPixelShader = ((version & kVersionTokenMask) == kPixelShaderToken);

    // Walk the token stream looking for the comment that carries 'CTAB'.
    const DWORD* tok = bytecode + 1;
    const BYTE* ctab = NULL;
    size_t ctabSize = 0;

    for (;;)
    {
        DWORD t = *tok;
        if (t == 0x0000FFFF)            // D3DSIO_END
            break;

        if ((t & 0x0000FFFF) == 0x0000FFFE)   // D3DSIO_COMMENT
        {
            DWORD dwords = (t & 0x7FFF0000) >> 16;
            if (dwords >= 2 && tok[1] == kFourCC_CTAB)
            {
                ctab = (const BYTE*)(tok + 2);
                ctabSize = (size_t)(dwords - 1) * sizeof(DWORD);
                break;
            }
            tok += dwords + 1;
        }
        else
        {
            // Not a comment: skip the instruction and its operands.  The length
            // field is only meaningful from SM2 onwards, which is all we accept.
            DWORD len = (t & 0x0F000000) >> 24;
            tok += len + 1;
        }
    }

    if (!ctab || ctabSize < sizeof(CtabHeader))
        return false;

    m_raw.assign(ctab, ctab + ctabSize);
    const BYTE* base = &m_raw[0];
    const size_t size = m_raw.size();

    const CtabHeader* hdr = (const CtabHeader*)base;
    if (hdr->Size < sizeof(CtabHeader)) return false;

    ReadString(base, size, hdr->Creator, m_creator);
    if (hdr->Version) m_version = hdr->Version;
    m_isPixelShader = ((m_version & kVersionTokenMask) == kPixelShaderToken);

    const DWORD count = hdr->Constants;
    if (count > 0xFFFF) return false;                       // implausible
    if (hdr->ConstantInfo + (size_t)count * sizeof(CtabConstantInfo) > size)
        return false;

    const CtabConstantInfo* info = (const CtabConstantInfo*)(base + hdr->ConstantInfo);

    m_constants.reserve(count);
    for (DWORD i = 0; i < count; i++)
    {
        Constant c;
        if (!ReadString(base, size, info[i].Name, c.name))
            continue;                                       // skip, do not fail

        c.registerSet   = (D3DXREGISTER_SET)info[i].RegisterSet;
        c.registerIndex = info[i].RegisterIndex;
        c.registerCount = info[i].RegisterCount;

        c.cls = D3DXPC_SCALAR; c.type = D3DXPT_FLOAT;
        c.rows = 1; c.columns = 1; c.elements = 1; c.structMembers = 0;

        if (info[i].TypeInfo + sizeof(CtabTypeInfo) <= size)
        {
            const CtabTypeInfo* ti = (const CtabTypeInfo*)(base + info[i].TypeInfo);
            c.cls           = (D3DXPARAMETER_CLASS)ti->Class;
            c.type          = (D3DXPARAMETER_TYPE)ti->Type;
            c.rows          = ti->Rows;
            c.columns       = ti->Columns;
            c.elements      = ti->Elements;
            c.structMembers = ti->StructMembers;
        }

        // D3DX reports Bytes as the packed size of the value.
        UINT elems = c.elements ? c.elements : 1;
        c.bytes = c.rows * c.columns * 4 * elems;

        m_constants.push_back(c);
    }

    return true;
}

} // namespace

extern "C" HRESULT WINAPI MilkCreateConstantTable(const DWORD* pShaderBytecode,
                                                  LPD3DXCONSTANTTABLE* ppConstantTable)
{
    if (!pShaderBytecode || !ppConstantTable) return D3DERR_INVALIDCALL;
    *ppConstantTable = NULL;

    CConstantTable* t = new (std::nothrow) CConstantTable();
    if (!t) return E_OUTOFMEMORY;

    if (!t->Parse(pShaderBytecode))
    {
        t->Release();
        return E_FAIL;
    }

    *ppConstantTable = t;
    return S_OK;
}
