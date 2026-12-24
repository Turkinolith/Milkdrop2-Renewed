// -----------------------------------------------------------------------------
// Local replacement for D3DXCompileShader, built on D3DCompile from
// d3dcompiler_47.dll -- which ships with Windows, so nothing from the old
// DirectX SDK redistributable is needed at runtime.
//
// Two differences from D3DX had to be dealt with, and both were measured rather
// than guessed at before this was written:
//
//   * The legacy front end.  MilkDrop asked D3DX for
//     D3DXSHADER_USE_LEGACY_D3DX9_31_DLL and d3dcompiler_47 has no equivalent.
//     Instrumenting the engine showed 214 of 10,271 presets depended on it, all
//     for three specific things the old compiler did silently (double treated as
//     float, self-initialised variables read as zero, intrinsics resolved
//     through same-named variables).  Those presets were repaired at source with
//     tools/fix_presets.py, which took the count to 2.  So the flag is simply
//     dropped here rather than emulated.
//
//   * Shader model 1.  d3dcompiler_47 refuses vs_1_1, which the engine requests
//     for its vertex shaders.  It is raised to vs_2_0; MilkDrop's vertex shaders
//     are passthroughs and every device that runs the pixel shaders supports it.
//
// The signature matches D3DXCompileShader exactly so utility.cpp can point its
// existing pCompileShader at this and no call site changes.  ID3DBlob and
// ID3DXBuffer have identical layouts, so the output blobs pass straight through.
// -----------------------------------------------------------------------------

#include <d3dx9.h>
#include <d3dcommon.h>
#include <windows.h>
#include <string.h>
#include <deque>
#include <list>
#include <new>
#include <string>
#include <vector>

#include "d3dx9_compile_impl.h"

typedef HRESULT (WINAPI *PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                         ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                         ID3DBlob**, ID3DBlob**);

namespace {

PFN_D3DCompile g_compile = NULL;
INIT_ONCE      g_resolved = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK ResolveCompiler(PINIT_ONCE, PVOID, PVOID*)
{
    // Present on every supported Windows; loaded by name so a missing DLL
    // is a clean failure rather than a load-time crash.
    HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!m) m = LoadLibraryW(L"d3dcompiler_46.dll");
    if (m) g_compile = (PFN_D3DCompile)GetProcAddress(m, "D3DCompile");
    return TRUE;
}

// Called from the render thread and from the precompile worker.
PFN_D3DCompile Compiler()
{
    InitOnceExecuteOnce(&g_resolved, ResolveCompiler, NULL, NULL);
    return g_compile;
}

// Shader model 1 is gone from d3dcompiler_47.  MilkDrop only ever asks for
// vs_1_1, and only for passthrough vertex shaders.
const char* MapProfile(const char* profile)
{
    if (profile && strcmp(profile, "vs_1_1") == 0) return "vs_2_0";
    return profile;
}

// The D3DXSHADER_* and D3DCOMPILE_* flag words share bit positions for
// everything MilkDrop uses; the legacy-front-end bit is the one that has no
// counterpart and is deliberately not carried over.
UINT MapFlags(DWORD d3dxFlags)
{
    const DWORD kLegacyFrontEnd = (1 << 16);   // D3DXSHADER_USE_LEGACY_D3DX9_31_DLL
    UINT flags = (UINT)(d3dxFlags & ~kLegacyFrontEnd);

    // Closest thing the modern compiler offers: it relaxes a number of the
    // strictness rules introduced after the SM3 era.
    flags |= (1 << 12);   // D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY
    return flags;
}

// --- results kept, and results made early -------------------------------------
//
// Compiling is most of what loading a preset costs: 7 ms a shader on average over
// the community packs and past 100 ms for the worst, all of it on the render
// thread in the middle of an animation.  Two things take it off there:
//
//   * a blended switch hands both shaders to a worker as soon as the preset has
//     been read, and the engine waits, still drawing, until they are done;
//   * results are remembered for a while, which is how the worker's reach the
//     render thread, and makes stepping back to a recent preset free.
//
// Failures are remembered like successes: the engine climbs a ladder of profiles
// after one, and has to see the same answers the worker did.

struct Result
{
    std::string key;            // everything that determines the output
    bool        done;
    HRESULT     hr;
    ID3DBlob*   code;
    ID3DBlob*   errs;
};

struct Job
{
    std::string              src, fn;
    std::vector<std::string> profiles;
    DWORD                    flags;
};

const size_t kMaxResults = 64;  // about 30 KB of source each

struct Shared
{
    SRWLOCK            lock;
    CONDITION_VARIABLE changed;
    std::list<Result>  results;     // most recently used first
    std::deque<Job>    jobs;
    bool               working;     // the worker is on a job
    bool               quit;
    HANDLE             thread;
};

// Never destroyed: a compile cannot be interrupted, so the worker may still be
// inside one when the process exits.
Shared& State()
{
    static Shared* s = NULL;
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
        s = new Shared();
        InitializeSRWLock(&s->lock);
        InitializeConditionVariable(&s->changed);
        return TRUE;
    }, NULL, NULL);
    return *s;
}

struct Locked
{
    Locked()  { AcquireSRWLockExclusive(&State().lock); }
    ~Locked() { ReleaseSRWLockExclusive(&State().lock); }
};

HRESULT CompileNow(const char* src, size_t len, const char* fn, const char* profile,
                   DWORD flags, ID3DBlob** code, ID3DBlob** errs)
{
    return Compiler()(src, (SIZE_T)len, NULL, NULL, NULL, fn, MapProfile(profile),
                      MapFlags(flags), 0, code, errs);
}

// Compiles, or returns what an identical request already produced -- waiting for
// it if the other thread is part-way through.  The caller owns a reference to
// each blob.  May throw std::bad_alloc, before anything has been compiled.
HRESULT CompileOnce(const char* src, size_t len, const char* fn, const char* profile,
                    DWORD flags, ID3DBlob** code, ID3DBlob** errs)
{
    std::string key;
    key.reserve(len + 64);
    key.append(profile).append(1, '\0').append(fn ? fn : "").append(1, '\0');
    key.append((const char*)&flags, sizeof(flags)).append(src, len);

    Shared& s = State();
    std::list<Result>::iterator it;
    {
        Locked hold;
        for (it = s.results.begin(); it != s.results.end(); ++it)
            if (it->key == key)
                break;

        if (it != s.results.end())
        {
            // A result still being made is never evicted, so 'it' stays good.
            while (!it->done)
                SleepConditionVariableSRW(&s.changed, &s.lock, INFINITE, 0);
            s.results.splice(s.results.begin(), s.results, it);
            if ((*code = it->code) != NULL) (*code)->AddRef();
            if ((*errs = it->errs) != NULL) (*errs)->AddRef();
            return it->hr;
        }

        s.results.push_front(Result());
        it = s.results.begin();
        it->key.swap(key);
        it->done = false;
        it->code = it->errs = NULL;
    }

    HRESULT hr = CompileNow(src, len, fn, profile, flags, code, errs);

    {
        Locked hold;
        it->hr   = hr;
        it->code = *code;  if (*code) (*code)->AddRef();
        it->errs = *errs;  if (*errs) (*errs)->AddRef();
        it->done = true;

        std::list<Result>::iterator old = s.results.end();
        while (s.results.size() > kMaxResults && old != s.results.begin())
        {
            --old;
            if (!old->done || old == it)
                continue;
            if (old->code) old->code->Release();
            if (old->errs) old->errs->Release();
            old = s.results.erase(old);
        }
    }
    WakeAllConditionVariable(&s.changed);
    return hr;
}

DWORD WINAPI PrecompileThread(LPVOID)
{
    Shared& s = State();
    for (;;)
    {
        Job job;
        {
            Locked hold;
            s.working = false;
            while (s.jobs.empty() && !s.quit)
                SleepConditionVariableSRW(&s.changed, &s.lock, INFINITE, 0);
            if (s.quit)
                return 0;
            std::swap(job, s.jobs.front());
            s.jobs.pop_front();
            s.working = true;
        }

        try
        {
            for (size_t i = 0; i < job.profiles.size(); i++)
            {
                ID3DBlob* code = NULL;
                ID3DBlob* errs = NULL;
                HRESULT hr = CompileOnce(job.src.data(), job.src.size(), job.fn.c_str(),
                                         job.profiles[i].c_str(), job.flags, &code, &errs);
                if (code) code->Release();
                if (errs) errs->Release();
                if (SUCCEEDED(hr))
                    break;
            }
        }
        catch (const std::bad_alloc&)
        {
            // Nothing lost: the render thread will compile it itself.
        }
    }
}

} // namespace

extern "C" void MilkPrecompileShader(LPCSTR pSrcData, UINT srcDataLen,
                                     LPCSTR pFunctionName,
                                     const char* const* profiles, int nProfiles,
                                     DWORD Flags, BOOL bFirst)
{
    if (!pSrcData || !pFunctionName || !profiles || !Compiler())
        return;

    try
    {
        Job job;
        job.src.assign(pSrcData, srcDataLen);
        job.fn = pFunctionName;
        for (int i = 0; i < nProfiles; i++)
            job.profiles.push_back(profiles[i]);
        job.flags = Flags;

        Shared& s = State();
        Locked hold;
        if (bFirst)
            s.jobs.clear();
        if (s.quit)
            return;
        if (!s.thread)
            s.thread = CreateThread(NULL, 0, PrecompileThread, NULL, 0, NULL);
        if (!s.thread)
            return;
        s.jobs.push_back(job);
        WakeAllConditionVariable(&s.changed);
    }
    catch (const std::bad_alloc&)
    {
    }
}

extern "C" BOOL MilkPrecompileBusy()
{
    Locked hold;
    return State().working || !State().jobs.empty();
}

extern "C" void MilkPrecompileShutdown()
{
    HANDLE thread;
    {
        Locked hold;
        State().quit = true;
        State().jobs.clear();
        thread = State().thread;
        State().thread = NULL;
    }
    WakeAllConditionVariable(&State().changed);
    if (thread)
    {
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
    }
}

extern "C" HRESULT WINAPI MilkCompileShader(LPCSTR pSrcData, UINT srcDataLen,
                                            const D3DXMACRO* pDefines,
                                            LPD3DXINCLUDE pInclude,
                                            LPCSTR pFunctionName, LPCSTR pProfile,
                                            DWORD Flags,
                                            LPD3DXBUFFER* ppShader,
                                            LPD3DXBUFFER* ppErrorMsgs,
                                            LPD3DXCONSTANTTABLE* ppConstantTable)
{
    // The engine now builds its own constant table from the compiled bytecode
    // (see d3dx9_ctab_impl.cpp), so nothing is expected here.
    if (ppConstantTable)
        *ppConstantTable = NULL;

    if (ppShader)    *ppShader = NULL;
    if (ppErrorMsgs) *ppErrorMsgs = NULL;

    if (!Compiler())
        return E_FAIL;

    if (!pSrcData || !pProfile)
        return D3DERR_INVALIDCALL;

    // MilkDrop passes neither macros nor an include handler, and the two
    // interfaces are not layout-compatible with their D3DX equivalents, so
    // forwarding them would be unsound.  Refuse rather than silently ignore.
    if (pDefines || pInclude)
        return E_NOTIMPL;

    ID3DBlob* code = NULL;
    ID3DBlob* errs = NULL;

    HRESULT hr;
    try
    {
        hr = CompileOnce(pSrcData, srcDataLen, pFunctionName, pProfile, Flags, &code, &errs);
    }
    catch (const std::bad_alloc&)
    {
        hr = CompileNow(pSrcData, srcDataLen, pFunctionName, pProfile, Flags, &code, &errs);
    }

    // ID3DBlob and ID3DXBuffer declare the same three IUnknown methods followed
    // by GetBufferPointer and GetBufferSize, so the objects are interchangeable
    // and the caller can release them as it always did.
    if (ppShader)    *ppShader    = (LPD3DXBUFFER)code; else if (code) code->Release();
    if (ppErrorMsgs) *ppErrorMsgs = (LPD3DXBUFFER)errs; else if (errs) errs->Release();

    return hr;
}
