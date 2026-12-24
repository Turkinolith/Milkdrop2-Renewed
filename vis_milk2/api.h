#ifndef NULLSOFT_APIH
#define NULLSOFT_APIH

// Standalone port: the Winamp/Wasabi service headers are replaced by a shim that
// serves resource strings out of our own module.  Every .cpp in vis_milk2
// includes this header, so it is the single chokepoint for the substitution.
//
// Original contents (Wasabi api_service / api_language / api_syscb /
// api_application wiring) are preserved in git history.
#include "../standalone/compat/wasabi_shim.h"

#endif
