#include "shared.h"
#ifndef FROM_ALIAS
#error the alias target's definitions are missing
#endif
// <cstdio> comes from the precompiled header
extern "C" int extra_value();
int main() { std::printf("value %d\n", shared_value() + extra_value() - 1); }
