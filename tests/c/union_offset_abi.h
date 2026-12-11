/* a 1-aligned union at offset 2 of a 16-byte struct passed in two INTEGER eightbytes (mrustc's C: memchr's Prefilter) */
#include <stdint.h>
struct UoF { uint8_t a, b, c, d; };
union UoK { struct UoF f; };
struct UoP { uint8_t x, y; union UoK k; void *fn; };
struct UoP uo_mk_gcc(uint8_t s);
int uo_sum_gcc(struct UoP p);
struct UoP uo_mk(uint8_t s);
int uo_sum(struct UoP p);
