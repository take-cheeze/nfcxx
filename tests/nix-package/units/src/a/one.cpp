#include "../inc/all.h"
#ifdef __EDG__
#include "edg.h"
#endif
#define HAS(x) __has_include(x)
#define HAS2(f) HAS(f)
#if __has_include("there.h") && !HAS2("absent.h")
int one() { return EDG_ONLY; }
#else
int one() { return 100; }
#endif
