// See preset_scan.h.

#include "preset_scan.h"

namespace PresetScan {

void Collect(const std::wstring& dir, std::vector<std::wstring>& out)
{
    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))
            continue;

        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            Collect(full, out);
        }
        else
        {
            size_t n = wcslen(fd.cFileName);
            if (n > 5 && _wcsicmp(fd.cFileName + n - 5, L".milk") == 0)
                out.push_back(full);
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

std::wstring Csv(const std::wstring& s)
{
    std::wstring r = L"\"";
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == L'"') r += L"\"\"";
        else if (s[i] == L'\r' || s[i] == L'\n') r += L' ';
        else r += s[i];
    }
    r += L'"';
    return r;
}

void WriteLine(HANDLE f, const std::wstring& line)
{
    std::string utf8;
    int need = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), NULL, 0, NULL, NULL);
    utf8.resize(need);
    if (need)
        WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), &utf8[0], need, NULL, NULL);
    utf8 += "\r\n";

    DWORD w = 0;
    WriteFile(f, utf8.data(), (DWORD)utf8.size(), &w, NULL);
}

} // namespace PresetScan
