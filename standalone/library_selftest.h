// --library-selftest.  See library_selftest.cpp.
#ifndef __MILKDROP_STANDALONE_LIBRARY_SELFTEST_H__
#define __MILKDROP_STANDALONE_LIBRARY_SELFTEST_H__

#include <windows.h>

// Returns a process exit code: 0 if every check passed, 3 if any failed,
// 1 if the index could not be read at all.  cacheDir may be NULL for
// <exe dir>\Milkdrop2\cache.
int RunLibrarySelfTest(const wchar_t* cacheDir);

#endif // __MILKDROP_STANDALONE_LIBRARY_SELFTEST_H__
