// -----------------------------------------------------------------------------
// Preset soak test -- the regression gate for removing D3DX.
//
// Loads every .milk under a directory in turn and records whether the engine
// raised a preset error (which is how a failed shader compile, a missing
// texture, or a malformed preset surfaces).  The point is not the absolute
// number of failures: old community presets fail for their own reasons.  The
// point is the *diff* against a baseline captured while D3DX was still doing
// the work, so each step of the replacement can be checked for collateral
// damage.
//
// Runs against the live engine, so it exercises the real compile path.
// -----------------------------------------------------------------------------
#ifndef __MILKDROP_STANDALONE_SOAK_H__
#define __MILKDROP_STANDALONE_SOAK_H__

#include <windows.h>

struct SoakOptions
{
    const wchar_t* dir;         // NULL = the engine's configured preset directory
    const wchar_t* outPath;     // NULL = milkdrop2_soak.csv beside the executable
    int            frames;      // frames to render per preset after loading
    int            limit;       // stop after this many presets (0 = no limit)
};

// Returns a process exit code: 0 if every preset loaded cleanly, 3 if any
// failed, 1 if the run could not start.  Progress and the summary go to the
// diagnostic output; per-preset results go to the CSV.
int RunPresetSoak(const SoakOptions& opt);

#endif // __MILKDROP_STANDALONE_SOAK_H__
