// A class that the program's link does not see
#include "dv.h"
struct Plugin : Fn { long at(long x) const override { return x + 1000; } };
extern "C" Fn *make_plugin() { return new Plugin; }
