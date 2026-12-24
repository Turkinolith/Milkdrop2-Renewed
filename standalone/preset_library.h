// -----------------------------------------------------------------------------
// The preset library: what --index measured, plus the groups built on top of it.
//
// MilkDrop's own preset list is per-directory (CPlugin::m_presets holds only the
// folder you are looking at), so groups that span folders need a layer above it.
// This is that layer, and it is deliberately pure data: it loads index.csv,
// keeps named groups of presets, and picks presets out of a group.  Nothing here
// touches DirectX, which is what makes it testable without the renderer.
//
// Phase B of docs/PLAN-preset-library.md.  Phase C (the browser) edits groups
// through this; Phase D (beat matching) calls Pick() with an energy target
// derived from the music.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_PRESET_LIBRARY_H__
#define __MILKDROP_STANDALONE_PRESET_LIBRARY_H__

#include <windows.h>
#include <string>
#include <vector>

namespace PresetLibrary
{
    typedef unsigned long long PresetId;

    struct Entry
    {
        PresetId     id;
        std::wstring relPath;      // relative to the preset directory

        // As measured by --index, each the mean of several samples over time.
        float brightness, motion, busyness, colour;
        float brightSd, motionSd;  // how much the preset varies while it runs

        // Where this preset sits among all the others, 0..1, blended from the
        // measurements above.  A rank rather than a raw value, so the scale does
        // not depend on how the corpus happens to be distributed.
        float energy;
    };

    // Loads <cacheDir>\index.csv (only the rows that indexed cleanly) and then
    // <cacheDir>\groups.txt if it exists.  Replaces anything already loaded.
    bool Load(const wchar_t* cacheDir);
    bool IsLoaded();

    // Where the thumbnails live: <cacheDir>\thumbs\<id>.jpg.  Empty until Load().
    const wchar_t* CacheDir();

    int          Count();
    const Entry* At(int i);
    const Entry* Find(PresetId id);
    int          IndexOf(PresetId id);       // -1 if absent

    // --- groups --------------------------------------------------------------
    // A group is just a named set of preset ids.  Ids, not paths, because a
    // preset's id survives the library being re-indexed.

    int            GroupCount();
    const wchar_t* GroupName(int group);
    int            FindGroup(const wchar_t* name);     // -1 if absent
    int            CreateGroup(const wchar_t* name);   // existing index if it exists
    bool           DeleteGroup(int group);
    bool           RenameGroup(int group, const wchar_t* name);

    bool AddToGroup(int group, PresetId id);           // false if already there
    bool RemoveFromGroup(int group, PresetId id);
    bool InGroup(int group, PresetId id);
    const std::vector<PresetId>& GroupMembers(int group);

    // Written to <cacheDir>\groups.txt.  Ids in the file that are not in the
    // current index are kept and written back untouched, so re-indexing a
    // smaller preset folder does not quietly destroy a group.
    bool SaveGroups();

    // --- selection -----------------------------------------------------------

    // Picks a preset from a group (or the whole library when group is -1),
    // preferring presets whose energy is near target.  spread is the tolerance:
    // small values pick tightly around the target, large values approach a
    // uniform random choice.  Returns an index into the library, or -1 if there
    // is nothing to pick from.
    //
    // rngState is the caller's, so a sequence of picks is reproducible -- which
    // is what makes this testable, and lets a "shuffle" be repeatable.
    int Pick(int group, float target, float spread, unsigned int& rngState);

    // Same weighting, reported rather than sampled: fills weights for every
    // library entry.  Used by the self-test to show the distribution.
    void Weights(int group, float target, float spread, std::vector<float>& out);
}

#endif // __MILKDROP_STANDALONE_PRESET_LIBRARY_H__
