// What lanes_ops gives with lanes.h's plain loops (this file is compiled for the host, without a vector unit).
#include "lanes_ops.h"
#ifdef __HVX__
#error "lanes_expect.c is the host's side"
#endif
void lanes_expect(const unsigned short *a, const unsigned short *b, const unsigned short *c, const unsigned *w, unsigned short *out, float *fout) {
  lanes_ops(a, b, c, w, out, fout, 0, 0);
}
