// EXPECT: 0
// A thrown aggregate with a member that needs a constructor call and members given constants, `throw U{s, true, 7}`:
// the constants have no variable to be the static initializer of (the object is built in the runtime's storage), and
// the front end's lowering failed an assertion in lower_dynamic_init (tools/cmake/presets.cpp throws such a struct
// with a std::string). Each constant is now assigned, and the members a shorter list omits are zeroed.
static int live;
struct S {
  int v;
  S(int x) : v(x) { live++; }
  S(const S &o) : v(o.v) { live++; }
  ~S() { live--; }
};
struct U { S w; bool y; int z; };
struct V { S w; int n; int m; int a[3]; };
static int f(const S &t, int k) {
  if (k == 0) throw U{t, true, 7};
  if (k == 1) throw V{S(t.v + 1)};
  throw V{t, 3, 0, {4, 5}};
}
int main() {
  int bad = 0;
  for (int k = 0; k < 3; k++) {
    try { f(S(10), k); bad |= 64; }
    catch (const U &u) { if (k != 0 || u.w.v != 10 || !u.y || u.z != 7) bad |= 1; }
    catch (const V &v) {
      if (k == 1 && (v.w.v != 11 || v.n != 0 || v.m != 0 || v.a[0] != 0 || v.a[2] != 0)) bad |= 2;
      if (k == 2 && (v.w.v != 10 || v.n != 3 || v.m != 0 || v.a[0] != 4 || v.a[1] != 5 || v.a[2] != 0)) bad |= 4;
      if (k == 0) bad |= 8;
    }
  }
  if (live != 0) bad |= 16;
  return bad;
}
