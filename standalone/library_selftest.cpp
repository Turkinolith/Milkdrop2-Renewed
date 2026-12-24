// --library-selftest: exercises the preset library without starting DirectX.
//
// The library is pure data by design, so it can be checked on its own: that the
// index parses, that groups round-trip, and -- the part that actually matters
// for Phase D -- that asking for a given energy really does bias the choice.
// See docs/PLAN-preset-library.md.

#include "library_selftest.h"
#include "preset_library.h"

#include <string>
#include <vector>
#include <algorithm>
#include <math.h>
#include <string.h>

// Provided by main.cpp.
void OpenDiagnosticOutput();
void Out(const wchar_t* fmt, ...);

namespace {

std::wstring DefaultCacheDir()
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash)
        *(slash + 1) = 0;
    return std::wstring(exe) + L"Milkdrop2\\cache";
}

float Pct(std::vector<float>& sorted, float p)
{
    if (sorted.empty())
        return 0.0f;
    size_t at = (size_t)(p * (sorted.size() - 1));
    return sorted[at];
}

} // namespace

int RunLibrarySelfTest(const wchar_t* cacheDir)
{
    OpenDiagnosticOutput();

    const std::wstring cache = cacheDir ? std::wstring(cacheDir) : DefaultCacheDir();
    Out(L"library: loading %s\r\n", cache.c_str());

    if (!PresetLibrary::Load(cache.c_str()))
    {
        Out(L"FAILED: could not read index.csv.  Run --index first.\r\n");
        return 1;
    }

    const int n = PresetLibrary::Count();
    Out(L"loaded %d presets, %d groups\r\n\r\n", n, PresetLibrary::GroupCount());
    if (n == 0)
    {
        Out(L"FAILED: the index contained no usable rows.\r\n");
        return 3;
    }

    int failures = 0;

    // --- energy distribution -------------------------------------------------
    {
        std::vector<float> e;
        e.reserve(n);
        for (int i = 0; i < n; i++)
            e.push_back(PresetLibrary::At(i)->energy);
        std::sort(e.begin(), e.end());
        Out(L"energy    p10=%.3f  p50=%.3f  p90=%.3f  min=%.3f  max=%.3f\r\n",
            Pct(e, 0.10f), Pct(e, 0.50f), Pct(e, 0.90f), e.front(), e.back());

        // A rank-blend should spread across the range; if it collapsed, the
        // measurements behind it are not discriminating.
        if (e.back() - e.front() < 0.5f)
        {
            Out(L"  FAILED: energy barely varies across the corpus\r\n");
            failures++;
        }
    }

    // --- the calmest and most energetic presets ------------------------------
    {
        std::vector<int> order;
        for (int i = 0; i < n; i++)
            order.push_back(i);
        std::sort(order.begin(), order.end(), [](int a, int b) {
            return PresetLibrary::At(a)->energy < PresetLibrary::At(b)->energy;
        });
        Out(L"\r\ncalmest:\r\n");
        for (int i = 0; i < 3 && i < n; i++)
        {
            const PresetLibrary::Entry* p = PresetLibrary::At(order[i]);
            Out(L"  %.3f  m=%.4f b=%.4f  %s\r\n", p->energy, p->motion, p->brightness, p->relPath.c_str());
        }
        Out(L"most energetic:\r\n");
        for (int i = 0; i < 3 && i < n; i++)
        {
            const PresetLibrary::Entry* p = PresetLibrary::At(order[n - 1 - i]);
            Out(L"  %.3f  m=%.4f b=%.4f  %s\r\n", p->energy, p->motion, p->brightness, p->relPath.c_str());
        }
    }

    // --- groups round-trip, in memory only -----------------------------------
    // Deliberately not saved: a self-test must not rewrite the user's groups.
    {
        const wchar_t* kName = L"__selftest__";
        const int g = PresetLibrary::CreateGroup(kName);
        bool ok = (g >= 0) && (PresetLibrary::FindGroup(kName) == g);

        const PresetLibrary::PresetId a = PresetLibrary::At(0)->id;
        const PresetLibrary::PresetId b = PresetLibrary::At(n / 2)->id;
        ok = ok && PresetLibrary::AddToGroup(g, a);
        ok = ok && PresetLibrary::AddToGroup(g, b);
        ok = ok && !PresetLibrary::AddToGroup(g, a);          // no duplicates
        ok = ok && PresetLibrary::InGroup(g, a);
        ok = ok && (PresetLibrary::GroupMembers(g).size() == 2);
        ok = ok && PresetLibrary::RemoveFromGroup(g, a);
        ok = ok && !PresetLibrary::InGroup(g, a);
        ok = ok && (PresetLibrary::GroupMembers(g).size() == 1);

        // Picking from a one-member group must return that member.
        unsigned int rng = 12345;
        const int only = PresetLibrary::Pick(g, 0.5f, 0.2f, rng);
        ok = ok && (only >= 0) && (PresetLibrary::At(only)->id == b);

        ok = ok && PresetLibrary::DeleteGroup(g);
        ok = ok && (PresetLibrary::FindGroup(kName) < 0);

        Out(L"\r\ngroups round-trip: %s\r\n", ok ? L"OK" : L"FAILED");
        if (!ok) failures++;
    }

    // --- the part Phase D depends on: does asking for an energy work? --------
    {
        const float targets[] = { 0.15f, 0.50f, 0.85f };
        Out(L"\r\nweighted picking, 5000 draws per target (spread 0.15):\r\n");
        Out(L"  %-8s %-12s %-12s\r\n", L"target", L"mean energy", L"within 0.1");

        float meanAt[3] = { 0, 0, 0 };
        for (int t = 0; t < 3; t++)
        {
            unsigned int rng = 99991;
            double sum = 0;
            int nNear = 0, draws = 5000;
            for (int i = 0; i < draws; i++)
            {
                const int at = PresetLibrary::Pick(-1, targets[t], 0.15f, rng);
                if (at < 0) { failures++; break; }
                const float e = PresetLibrary::At(at)->energy;
                sum += e;
                if (fabsf(e - targets[t]) <= 0.1f)
                    nNear++;
            }
            meanAt[t] = (float)(sum / draws);
            Out(L"  %-8.2f %-12.3f %-11.1f%%\r\n", targets[t], meanAt[t], 100.0 * nNear / draws);
        }

        // The mean of the draws should track the target, and low/high must not
        // come out the same -- that would mean the target is being ignored.
        if (!(meanAt[0] < meanAt[1] && meanAt[1] < meanAt[2]))
        {
            Out(L"  FAILED: picks do not follow the requested energy\r\n");
            failures++;
        }
        if (meanAt[2] - meanAt[0] < 0.3f)
        {
            Out(L"  FAILED: low and high targets pick too similarly\r\n");
            failures++;
        }
    }

    // --- reproducibility: same seed, same sequence ---------------------------
    {
        unsigned int r1 = 2024, r2 = 2024;
        bool same = true;
        for (int i = 0; i < 200; i++)
            if (PresetLibrary::Pick(-1, 0.5f, 0.2f, r1) != PresetLibrary::Pick(-1, 0.5f, 0.2f, r2))
                same = false;
        Out(L"\r\nsame seed gives the same picks: %s\r\n", same ? L"OK" : L"FAILED");
        if (!same) failures++;
    }

    Out(L"\r\n%s\r\n", failures ? L"SELF-TEST FAILED" : L"self-test passed");
    return failures ? 3 : 0;
}
