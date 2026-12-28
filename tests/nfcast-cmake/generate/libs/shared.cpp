#include <sys.h>
#include "shared.h"
#ifndef shared_EXPORTS
#error shared_EXPORTS is not defined
#endif
int obj();
int shared_value() { return obj() + SYS + FROM_GENEX + ALSO - NEWER - 1; }
