// Shared by the passes that walk the whole preset library: --soak and --index.
#ifndef __MILKDROP_STANDALONE_PRESET_SCAN_H__
#define __MILKDROP_STANDALONE_PRESET_SCAN_H__

#include <windows.h>
#include <string>
#include <vector>

namespace PresetScan
{
    // MilkDrop copies preset paths into MAX_PATH buffers in several places.  A
    // handful of community presets have names long enough to exceed that, and
    // feeding them in would corrupt the engine's stack partway through an
    // hour-long run.  They are skipped and reported rather than risked.
    const size_t kMaxSafePathChars = MAX_PATH - 1;

    // Every .milk file under dir, recursively.  Unsorted.
    void Collect(const std::wstring& dir, std::vector<std::wstring>& out);

    // CSV quoting: preset names contain commas and quotes freely.
    std::wstring Csv(const std::wstring& s);

    // Writes one line as UTF-8 with a CRLF.
    void WriteLine(HANDLE f, const std::wstring& line);
}

#endif // __MILKDROP_STANDALONE_PRESET_SCAN_H__
