/* A field compared for a branch alone is compared in memory, a byte of it when that decides, and bits are tested there
   (selcmpmem in scripts/qbe-amd64.patch): signed and unsigned bytes against constants in and out of their range, a value
   that is stored to between its load and the test, a volatile field, and words of which only some bits count.  EXPECT: 0 */
struct T { long pad; unsigned char u; signed char s; unsigned short h; int i; unsigned w; long l; volatile unsigned char v; };
int n;
__attribute__((noinline)) void hit(int k) { n = n * 3 + k; }
/* name reads the field plainly; name_v reads all of it into a variable first (a volatile object), and is what is right */
#define F(name, cond) __attribute__((noinline)) void name(struct T *t) { if (cond) hit(1); else hit(2); } \
                      __attribute__((noinline)) void name##_v(volatile struct T *t) { volatile int r = (cond) ? 1 : 2; hit(r); }
#define ALL F(u0, t->u == 0) F(u200, t->u == 200) F(ult200, t->u < 200) F(ugt127, t->u > 127) F(u256, t->u < 256) \
  F(uneg, t->u > -1) F(sm1, t->s == -1) F(slt, t->s < -5) F(sge, t->s >= 100) F(s200, t->s < 200) \
  F(bit7, t->u & 0x80) F(sbit7, t->s & 0x80) F(sbit6, t->s & 0x40) F(low4, (t->u & 0xf) == 4) F(nolow4, !(t->u & 0xf)) \
  F(h1, t->h == 0x1234) F(hb, t->h & 0x100) F(hl, t->h & 0x34) F(i3, t->i > 3) F(ibit, t->i & 0x40000000) F(ilow, t->i & 0x82) \
  F(w5, t->w > 0x80000000u) F(l7, t->l == 7) F(lbig, t->l > 0x100000000L) F(lbit, t->l & 0x10) F(vv, t->v == 3) F(vb, t->v & 2)
ALL
__attribute__((noinline)) int swap0(struct T *t) { int o = t->u; t->u = 9; if (o == 9) return 1; return 0; }
__attribute__((noinline)) int swap1(struct T *t) { int o = t->i & 4; t->i = 4; if (o) return 1; return 0; }
__attribute__((noinline)) int swap2(struct T *t) { int o = t->w; hit(0); t->w = 1; if (o == 1) return 1; return 0; }
typedef void fn(struct T *); typedef void fnv(volatile struct T *);
int main(void) {
#undef F
#define F(name, cond) { name, name##_v },
  static const struct { fn *f; fnv *v; } f[] = { ALL };
  static const struct T c[] = {
    { 0, 0, -1, 0x1234, 4, 0x80000001u, 7, 3 }, { 0, 200, 100, 0x100, -1, 0x80000000u, 0x100000001L, 2 },
    { 0, 0x74, -128, 0x34, 3, 0, 16, 1 }, { 0, 127, -5, 0xff00, 0x40000000, 5, -1, 0 }, { 0, 255, -6, 0xffff, 0x82, -1u, 0x100000000L, 255 },
  };
  for (unsigned k = 0; k < sizeof c / sizeof *c; k++)
    for (unsigned j = 0; j < sizeof f / sizeof *f; j++) {
      struct T t = c[k];
      int a;
      n = 0; f[j].f(&t); a = n;
      n = 0; f[j].v(&t);
      if (a != n || (n != 1 && n != 2)) return (int)(k * 30 + j) + 1;
    }
  { struct T t = c[0]; n = 0; u0(&t); low4(&t); ugt127(&t); hb(&t); w5(&t); if (n != ((((1 * 3) + 2) * 3 + 2) * 3 + 2) * 3 + 1) return 199; }
  { struct T t = { 0 }; if (swap0(&t) || !swap0(&t) || swap1(&t) || !swap1(&t) || swap2(&t) || !swap2(&t)) return 200; }
  return 0;
}
