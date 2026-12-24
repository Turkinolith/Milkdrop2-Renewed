// Preset soak test.  See soak.h.

#include "soak.h"
#include "preset_scan.h"
#include "../Winamp/vis.h"
#include "../vis_milk2/plugin.h"

#include <stdio.h>
#include <vector>
#include <string>
#include <algorithm>

// Defined in vis_milk2/vis.cpp.
extern CPlugin g_plugin;
extern winampVisModule mod1;
extern int render1(struct winampVisModule* this_mod);

// Provided by main.cpp.
void OpenDiagnosticOutput();
void Out(const wchar_t* fmt, ...);


namespace {

// Renders n frames through the normal path, so the preset is actually drawn and
// not merely parsed.  Messages are pumped so the window stays responsive.
void RenderFrames(int n)
{
    for (int i = 0; i < n; i++)
    {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
                return;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        // Silence: the soak is about compiling and drawing presets, not about
        // how they react.  waveformData is left as-is (zeroed).
        render1(&mod1);
    }
}

} // namespace

int RunPresetSoak(const SoakOptions& opt)
{
    OpenDiagnosticOutput();

    std::wstring dir = opt.dir ? opt.dir : g_plugin.m_szPresetDir;
    while (!dir.empty() && (dir[dir.size() - 1] == L'\\' || dir[dir.size() - 1] == L'/'))
        dir.erase(dir.size() - 1);

    std::vector<std::wstring> files;
    PresetScan::Collect(dir, files);
    std::sort(files.begin(), files.end());

    if (files.empty())
    {
        Out(L"soak: no .milk files under %s\r\n", dir.c_str());
        return 1;
    }

    if (opt.limit > 0 && (int)files.size() > opt.limit)
        files.resize(opt.limit);

    std::wstring outPath;
    if (opt.outPath)
    {
        outPath = opt.outPath;
    }
    else
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        wchar_t* slash = wcsrchr(exe, L'\\');
        if (slash) *(slash + 1) = 0;
        outPath = std::wstring(exe) + L"milkdrop2_soak.csv";
    }

    HANDLE f = CreateFileW(outPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
    {
        Out(L"soak: could not create %s\r\n", outPath.c_str());
        return 1;
    }

    Out(L"soak: %d presets under %s\r\n", (int)files.size(), dir.c_str());
    Out(L"soak: writing %s\r\n", outPath.c_str());
    PresetScan::WriteLine(f, L"result,ms,path,detail");

    int nOk = 0, nFail = 0, nSkip = 0;
    DWORD tStart = GetTickCount();

    for (size_t i = 0; i < files.size(); i++)
    {
        const std::wstring& path = files[i];

        if (path.size() > PresetScan::kMaxSafePathChars)
        {
            nSkip++;
            PresetScan::WriteLine(f, L"SKIP_LONG_PATH,0," + PresetScan::Csv(path) + L",\"path exceeds MAX_PATH\"");
            continue;
        }

        g_plugin.ClearErrors(ERR_PRESET);

        DWORD t0 = GetTickCount();
        g_plugin.LoadPreset(path.c_str(), 0.0f);   // 0 blend == load and compile now
        RenderFrames(opt.frames);
        DWORD ms = GetTickCount() - t0;

        // Any ERR_PRESET raised between the clear and here belongs to this
        // preset: a shader that would not compile, a texture that would not
        // load, or a preset the parser rejected.
        std::wstring detail;
        for (int e = 0; e < g_plugin.m_errors.size(); e++)
        {
            if (g_plugin.m_errors[e].category != ERR_PRESET)
                continue;
            if (!detail.empty()) detail += L" | ";
            detail += g_plugin.m_errors[e].msg.c_str();
        }

        wchar_t msbuf[32];
        swprintf_s(msbuf, L"%u", ms);

        if (detail.empty())
        {
            nOk++;
            PresetScan::WriteLine(f, std::wstring(L"OK,") + msbuf + L"," + PresetScan::Csv(path) + L",");
        }
        else
        {
            nFail++;
            PresetScan::WriteLine(f, std::wstring(L"FAIL,") + msbuf + L"," + PresetScan::Csv(path) + L"," + PresetScan::Csv(detail));
        }

        // Progress, so a long run is watchable and a hang is obvious.
        if (((int)i + 1) % 250 == 0 || i + 1 == files.size())
        {
            DWORD elapsed = GetTickCount() - tStart;
            Out(L"  %5d/%d   ok=%d fail=%d skip=%d   %us elapsed\r\n",
                (int)i + 1, (int)files.size(), nOk, nFail, nSkip, elapsed / 1000);
        }
    }

    DWORD total = GetTickCount() - tStart;
    PresetScan::WriteLine(f, L"");
    {
        wchar_t sum[256];
        swprintf_s(sum, L"# total=%d ok=%d fail=%d skip=%d seconds=%u",
                   (int)files.size(), nOk, nFail, nSkip, total / 1000);
        PresetScan::WriteLine(f, sum);
    }
    CloseHandle(f);

    Out(L"\r\nsoak complete: %d presets, %d ok, %d failed, %d skipped, %u seconds\r\n",
        (int)files.size(), nOk, nFail, nSkip, total / 1000);
    Out(L"report: %s\r\n", outPath.c_str());

    return nFail > 0 ? 3 : 0;
}
