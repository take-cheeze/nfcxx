// A global outside section "maps" is not a map: the emitter refuses it.
extern "C" unsigned int plain = 5;
extern "C" int map_prog(void) { return (int)plain; }
