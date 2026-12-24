// -----------------------------------------------------------------------------
// Offline preset index: --index.
//
// Renders every preset, and for each one writes a thumbnail and a handful of
// measurements of its visual character -- brightness, motion, busyness,
// colourfulness -- that runtime preset matching uses to pick presets that fit
// the music.  See docs/PLAN-preset-library.md.
//
// Each preset is sampled at several moments spread over time and the results
// averaged, because a preset measured once is measured at an arbitrary point in
// its own cycle: brightness alone varies by more than 40x between 2 and 10
// simulated seconds on some presets.  The standard deviations go into the index
// too, so matching can tell a steady preset from one that swings.
//
// Built on the same machinery as --soak, with three differences reached through
// HostBridge's index mode: a virtual clock, a synthetic audio signal, and a
// capture hook that sees the preset before any overlay is drawn on it.
//
// Output, by default under <Milkdrop2>\cache\:
//   index.csv            one row per preset
//   thumbs\<id>.jpg      named by a hash of the preset's relative path, since
//                        some preset paths are too long to reuse as file names
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_PRESET_INDEX_H__
#define __MILKDROP_STANDALONE_PRESET_INDEX_H__

#include <windows.h>

struct IndexOptions
{
    const wchar_t* dir;      // NULL = the engine's configured preset directory
    const wchar_t* outDir;   // NULL = <Milkdrop2>\cache
    int            frames;   // warm-up frames before the first sample
    int            samples;  // moments sampled per preset, averaged
    int            spacing;  // frames between samples (30 == 1s on the virtual clock)
    int            limit;    // stop after this many presets (0 = no limit)
};

// Returns a process exit code: 0 if every preset was indexed, 3 if any failed,
// 1 if the run could not start.
int RunPresetIndex(const IndexOptions& opt);

#endif // __MILKDROP_STANDALONE_PRESET_INDEX_H__
