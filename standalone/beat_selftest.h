// --beat-selftest.  See beat_selftest.cpp.
#ifndef __MILKDROP_STANDALONE_BEAT_SELFTEST_H__
#define __MILKDROP_STANDALONE_BEAT_SELFTEST_H__

// Returns a process exit code: 0 if every check passed, 3 if any failed.
// Needs no DirectX, no window and no audio device.
int RunBeatSelfTest();

#endif // __MILKDROP_STANDALONE_BEAT_SELFTEST_H__
