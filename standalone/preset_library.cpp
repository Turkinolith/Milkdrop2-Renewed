// See preset_library.h.

#include "preset_library.h"

#include <algorithm>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

namespace PresetLibrary {

namespace {

struct Group
{
    std::wstring          name;
    std::vector<PresetId> members;
    // Ids found in groups.txt that are not in the current index.  Kept
    // verbatim and written back, so indexing a subset of the presets does not
    // quietly delete the rest of a group.
    std::vector<std::wstring> strangers;
};

std::vector<Entry>  s_entries;
std::vector<Group>  s_groups;
std::wstring        s_cacheDir;
bool                s_loaded = false;

// id -> index, sorted, so a group of thousands does not cost a linear scan each
// time it is consulted.
std::vector<std::pair<PresetId, int> > s_byId;

const std::vector<PresetId> s_noMembers;

bool ReadFileUtf8(const std::wstring& path, std::wstring& out)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(f, &size) || size.QuadPart > (LONGLONG)64 * 1024 * 1024)
    {
        CloseHandle(f);
        return false;
    }

    std::string bytes((size_t)size.QuadPart, '\0');
    DWORD got = 0;
    BOOL ok = bytes.empty() ? TRUE : ReadFile(f, &bytes[0], (DWORD)bytes.size(), &got, NULL);
    CloseHandle(f);
    if (!ok)
        return false;
    bytes.resize(got);

    int need = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), NULL, 0);
    out.assign((size_t)need, L'\0');
    if (need)
        MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), &out[0], need);
    return true;
}

bool WriteFileUtf8(const std::wstring& path, const std::wstring& text)
{
    int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), NULL, 0, NULL, NULL);
    std::string bytes((size_t)need, '\0');
    if (need)
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &bytes[0], need, NULL, NULL);

    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD wrote = 0;
    BOOL ok = bytes.empty() ? TRUE : WriteFile(f, bytes.data(), (DWORD)bytes.size(), &wrote, NULL);
    CloseHandle(f);
    return ok != FALSE;
}

void SplitLines(const std::wstring& text, std::vector<std::wstring>& lines)
{
    std::wstring cur;
    for (size_t i = 0; i < text.size(); i++)
    {
        const wchar_t c = text[i];
        if (c == L'\n')      { lines.push_back(cur); cur.clear(); }
        else if (c != L'\r') { cur += c; }
    }
    if (!cur.empty())
        lines.push_back(cur);
}

// The CSV dialect preset_scan writes: fields may be quoted, "" is a literal quote.
void SplitCsv(const std::wstring& line, std::vector<std::wstring>& out)
{
    out.clear();
    std::wstring cur;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); i++)
    {
        const wchar_t c = line[i];
        if (quoted)
        {
            if (c == L'"')
            {
                if (i + 1 < line.size() && line[i + 1] == L'"') { cur += L'"'; i++; }
                else quoted = false;
            }
            else cur += c;
        }
        else
        {
            if (c == L'"')      quoted = true;
            else if (c == L',') { out.push_back(cur); cur.clear(); }
            else                cur += c;
        }
    }
    out.push_back(cur);
}

std::wstring Trim(const std::wstring& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t')) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t')) b--;
    return s.substr(a, b - a);
}

// Where a value sits among all the others, 0..1.
float Rank(const std::vector<float>& sorted, float v)
{
    if (sorted.size() < 2)
        return 0.5f;
    const size_t at = std::lower_bound(sorted.begin(), sorted.end(), v) - sorted.begin();
    return (float)at / (float)(sorted.size() - 1);
}

// Turns the four measurements into one 0..1 number meaning "how energetic does
// this preset look".  Ranks rather than raw values, so it does not matter that
// busyness spans 0..0.3 while brightness spans 0..1.
//
// The weighting is a starting point, not a tuned result: motion is most of what
// reads as energetic, fine detail adds to it, and brightness contributes least
// -- a bright still image is not energetic.  Phase D can revisit this with
// actual music to judge against.
void ComputeEnergy()
{
    const size_t n = s_entries.size();
    if (n == 0)
        return;

    std::vector<float> mo, bu, br;
    mo.reserve(n); bu.reserve(n); br.reserve(n);
    for (size_t i = 0; i < n; i++)
    {
        mo.push_back(s_entries[i].motion);
        bu.push_back(s_entries[i].busyness);
        br.push_back(s_entries[i].brightness);
    }
    std::sort(mo.begin(), mo.end());
    std::sort(bu.begin(), bu.end());
    std::sort(br.begin(), br.end());

    for (size_t i = 0; i < n; i++)
    {
        float e = 0.60f * Rank(mo, s_entries[i].motion)
                + 0.25f * Rank(bu, s_entries[i].busyness)
                + 0.15f * Rank(br, s_entries[i].brightness);
        if (e < 0.0f) e = 0.0f;
        if (e > 1.0f) e = 1.0f;
        s_entries[i].energy = e;
    }
}

void BuildIdMap()
{
    s_byId.clear();
    s_byId.reserve(s_entries.size());
    for (size_t i = 0; i < s_entries.size(); i++)
        s_byId.push_back(std::make_pair(s_entries[i].id, (int)i));
    std::sort(s_byId.begin(), s_byId.end());
}

bool LoadGroupsFile()
{
    std::wstring text;
    if (!ReadFileUtf8(s_cacheDir + L"\\groups.txt", text))
        return true;              // no groups yet is not a failure

    std::vector<std::wstring> lines;
    SplitLines(text, lines);

    int cur = -1;
    for (size_t i = 0; i < lines.size(); i++)
    {
        const std::wstring ln = Trim(lines[i]);
        if (ln.empty() || ln[0] == L'#')
            continue;

        if (ln[0] == L'[' && ln[ln.size() - 1] == L']')
        {
            cur = CreateGroup(Trim(ln.substr(1, ln.size() - 2)).c_str());
            continue;
        }
        if (cur < 0)
            continue;

        const PresetId id = _wcstoui64(ln.c_str(), NULL, 16);
        if (id == 0)
            continue;
        if (IndexOf(id) >= 0)
            AddToGroup(cur, id);
        else
            s_groups[cur].strangers.push_back(ln);
    }
    return true;
}

unsigned int NextRand(unsigned int& state)
{
    if (state == 0)
        state = 0x9E3779B9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

float WeightFor(const Entry& e, float target, float spread)
{
    if (spread < 0.01f)
        spread = 0.01f;
    const float d = (e.energy - target) / spread;
    return expf(-0.5f * d * d);
}

// The indices Pick and Weights operate on: a group's members, or everything.
void Candidates(int group, std::vector<int>& out)
{
    out.clear();
    if (group < 0)
    {
        out.reserve(s_entries.size());
        for (size_t i = 0; i < s_entries.size(); i++)
            out.push_back((int)i);
        return;
    }
    if (group >= (int)s_groups.size())
        return;
    const std::vector<PresetId>& m = s_groups[group].members;
    out.reserve(m.size());
    for (size_t i = 0; i < m.size(); i++)
    {
        const int at = IndexOf(m[i]);
        if (at >= 0)
            out.push_back(at);
    }
}

} // namespace

bool Load(const wchar_t* cacheDir)
{
    s_entries.clear();
    s_groups.clear();
    s_byId.clear();
    s_loaded = false;

    if (!cacheDir || !*cacheDir)
        return false;

    s_cacheDir = cacheDir;
    while (!s_cacheDir.empty() &&
           (s_cacheDir[s_cacheDir.size() - 1] == L'\\' || s_cacheDir[s_cacheDir.size() - 1] == L'/'))
        s_cacheDir.erase(s_cacheDir.size() - 1);

    std::wstring text;
    if (!ReadFileUtf8(s_cacheDir + L"\\index.csv", text))
        return false;

    std::vector<std::wstring> lines;
    SplitLines(text, lines);

    std::vector<std::wstring> f;
    for (size_t i = 0; i < lines.size(); i++)
    {
        if (lines[i].empty() || lines[i][0] == L'#')
            continue;
        SplitCsv(lines[i], f);
        if (f.size() < 11 || f[1] != L"OK")     // the header row falls out here too
            continue;

        Entry e;
        e.id = _wcstoui64(f[0].c_str(), NULL, 16);
        if (e.id == 0)
            continue;
        e.brightness = (float)_wtof(f[2].c_str());
        e.motion     = (float)_wtof(f[3].c_str());
        e.busyness   = (float)_wtof(f[4].c_str());
        e.colour     = (float)_wtof(f[5].c_str());
        e.brightSd   = (float)_wtof(f[6].c_str());
        e.motionSd   = (float)_wtof(f[7].c_str());
        e.relPath    = f[9];
        e.energy     = 0.0f;
        s_entries.push_back(e);
    }

    ComputeEnergy();
    BuildIdMap();
    LoadGroupsFile();
    s_loaded = true;
    return true;
}

bool IsLoaded()            { return s_loaded; }
const wchar_t* CacheDir()  { return s_cacheDir.c_str(); }
int  Count()               { return (int)s_entries.size(); }

const Entry* At(int i)
{
    if (i < 0 || i >= (int)s_entries.size())
        return NULL;
    return &s_entries[i];
}

int IndexOf(PresetId id)
{
    std::pair<PresetId, int> probe(id, -1);
    std::vector<std::pair<PresetId, int> >::const_iterator it =
        std::lower_bound(s_byId.begin(), s_byId.end(), probe);
    if (it == s_byId.end() || it->first != id)
        return -1;
    return it->second;
}

const Entry* Find(PresetId id)
{
    const int at = IndexOf(id);
    return at < 0 ? NULL : &s_entries[at];
}

int GroupCount() { return (int)s_groups.size(); }

const wchar_t* GroupName(int group)
{
    if (group < 0 || group >= (int)s_groups.size())
        return NULL;
    return s_groups[group].name.c_str();
}

int FindGroup(const wchar_t* name)
{
    if (!name)
        return -1;
    for (size_t i = 0; i < s_groups.size(); i++)
        if (_wcsicmp(s_groups[i].name.c_str(), name) == 0)
            return (int)i;
    return -1;
}

int CreateGroup(const wchar_t* name)
{
    if (!name || !*name)
        return -1;
    const int at = FindGroup(name);
    if (at >= 0)
        return at;
    Group g;
    g.name = name;
    s_groups.push_back(g);
    return (int)s_groups.size() - 1;
}

bool DeleteGroup(int group)
{
    if (group < 0 || group >= (int)s_groups.size())
        return false;
    s_groups.erase(s_groups.begin() + group);
    return true;
}

bool RenameGroup(int group, const wchar_t* name)
{
    if (group < 0 || group >= (int)s_groups.size() || !name || !*name)
        return false;
    s_groups[group].name = name;
    return true;
}

bool AddToGroup(int group, PresetId id)
{
    if (group < 0 || group >= (int)s_groups.size())
        return false;
    if (InGroup(group, id))
        return false;
    s_groups[group].members.push_back(id);
    return true;
}

bool RemoveFromGroup(int group, PresetId id)
{
    if (group < 0 || group >= (int)s_groups.size())
        return false;
    std::vector<PresetId>& m = s_groups[group].members;
    for (size_t i = 0; i < m.size(); i++)
        if (m[i] == id)
        {
            m.erase(m.begin() + i);
            return true;
        }
    return false;
}

bool InGroup(int group, PresetId id)
{
    if (group < 0 || group >= (int)s_groups.size())
        return false;
    const std::vector<PresetId>& m = s_groups[group].members;
    for (size_t i = 0; i < m.size(); i++)
        if (m[i] == id)
            return true;
    return false;
}

const std::vector<PresetId>& GroupMembers(int group)
{
    if (group < 0 || group >= (int)s_groups.size())
        return s_noMembers;
    return s_groups[group].members;
}

bool SaveGroups()
{
    if (s_cacheDir.empty())
        return false;

    std::wstring text;
    text += L"# MilkDrop 2 preset groups.\r\n";
    text += L"# One [Group] per section; each line is a preset id, with its path\r\n";
    text += L"# after it so this file can be read and edited by hand.  The id is\r\n";
    text += L"# what is used -- it survives the library being re-indexed.\r\n";

    for (size_t g = 0; g < s_groups.size(); g++)
    {
        text += L"\r\n[";
        text += s_groups[g].name;
        text += L"]\r\n";

        for (size_t i = 0; i < s_groups[g].members.size(); i++)
        {
            wchar_t idbuf[24];
            swprintf_s(idbuf, L"%016llx", (unsigned long long)s_groups[g].members[i]);
            text += idbuf;
            const Entry* e = Find(s_groups[g].members[i]);
            if (e)
            {
                text += L"  ";
                text += e->relPath;
            }
            text += L"\r\n";
        }
        for (size_t i = 0; i < s_groups[g].strangers.size(); i++)
        {
            text += s_groups[g].strangers[i];
            text += L"\r\n";
        }
    }

    return WriteFileUtf8(s_cacheDir + L"\\groups.txt", text);
}

void Weights(int group, float target, float spread, std::vector<float>& out)
{
    out.assign(s_entries.size(), 0.0f);
    std::vector<int> cand;
    Candidates(group, cand);
    for (size_t i = 0; i < cand.size(); i++)
        out[cand[i]] = WeightFor(s_entries[cand[i]], target, spread);
}

int Pick(int group, float target, float spread, unsigned int& rngState)
{
    std::vector<int> cand;
    Candidates(group, cand);
    if (cand.empty())
        return -1;

    double total = 0.0;
    std::vector<double> cum;
    cum.reserve(cand.size());
    for (size_t i = 0; i < cand.size(); i++)
    {
        total += WeightFor(s_entries[cand[i]], target, spread);
        cum.push_back(total);
    }

    // Every weight underflowed: the target is far from anything in the group.
    // Fall back to a uniform choice rather than returning nothing.
    if (total <= 0.0)
        return cand[NextRand(rngState) % cand.size()];

    const double r = (double)(NextRand(rngState) >> 8) / (double)(1u << 24) * total;
    const size_t at = std::lower_bound(cum.begin(), cum.end(), r) - cum.begin();
    return cand[at < cand.size() ? at : cand.size() - 1];
}

} // namespace PresetLibrary
