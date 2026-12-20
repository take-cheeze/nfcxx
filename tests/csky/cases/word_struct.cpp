// EXPECT: 0
// 4-byte structs (handles) copied, passed, returned and stored through pointers, inlined or not.
struct V { unsigned w; };
struct P { short a, b; };
static inline V make(unsigned w) { V v; v.w = w; return v; }
static inline int tag(const V *v) { return v->w & 7; }
__attribute__((noinline)) V add(V a, V b) { return make(a.w + b.w); }
__attribute__((noinline)) void put(V *p, V v) { *p = v; }
__attribute__((noinline)) P swap(P p) { P q = p; q.a = p.b; q.b = p.a; return q; }
int main() {
  volatile unsigned seed = 9;
  V a = make(seed), b = make(2), c = a;
  c = add(c, b);
  if (c.w != 11 || tag(&c) != 3 || a.w != 9) return 1;
  V m[3] = {a, b, c};
  put(&m[0], add(m[1], m[2]));
  if (m[0].w != 13) return 2;
  V *p = &m[2];
  V d = *p;
  p->w = 100;
  if (d.w != 11 || m[2].w != 100) return 3;
  P x = {(short)seed, 5};
  P y = swap(x);
  if (y.a != 5 || y.b != 9) return 4;
  return 0;
}
