// REFUSE: floating point
// Floating point is not lowered yet: the emitter refuses the program, naming it.
static volatile double d = 1.5;
int main() { return (int)(d * 2); }
