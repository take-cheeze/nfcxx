# Cases met in tests/**/*.cpp; the expected lines are clang-tidy 23's.
# corpus_expect <label> <checks> <file> <expected> [flags]: the whole output.
corpus_expect() {
  local label="$1" checks="$2" file="$3" expected="$4" out
  shift 4
  out="$("$BIN" --semantic --checks="-*,$checks" "$file" -- -std=c++17 "$@" 2>&1 |
    grep -E ':[0-9]+:[0-9]+: (warning|error):' | sed 's/^[^:]*://')" || true
  assert_eq "$label" "$out" "$expected"
}

echo "=== corpus: const correctness ==="
cat > "$TMP/corpus_const.cpp" <<'EOF'
struct S { int x; int get() const { return x; } void set(int v) { x = v; } };
struct A { int a; int *b; };
struct D { int a; D(); D(const D &); };
void take(int *);
void takec(const int *);
void vp(const void *);
void val(int);
void locals(int n) {
  int v[5] = {1, 2, 3, 4, 5};
  val(v[0]);
  char d[8] = {'4', 0};
  takec(&n);
  const char *s = d;
  val(*s);
  A o1{1, nullptr}, o2{2, &o1.a};
  val(o2.a);
  int m = 1, k = 2;
  m = n;
  val(m + k);
  static int t = 4;
  takec(&t);
  int w = 4;
  vp(&w);
}
void pointees(int n) {
  int *p = &n;
  val(*p);
  int *q = new int(n);
  delete q;
  int *r = &n;
  *r = 1;
  int *s = &n;
  take(s);
  int *t = &n;
  takec(t);
  int *u = &n;
  int *u2 = u;
  val(*u2);
  int *x = &n;
  x++;
  val(*x);
  int *y = nullptr;
  val(y != nullptr);
  int *z;
  z = &n;
  val(*z);
  S so{1};
  S *sp = &so;
  val(sp->get());
  S *sp2 = &so;
  sp2->set(1);
  auto *ap = &n;
  val(*ap);
  auto au = &n;
  val(*au);
}
static int p1(int *p, int i) { return p[i]; }
static int p2(int &a, int &b) { return a + b; }
static int p3(int a, int b) { return a + b; }
static void p4(int &a) { a = 1; }
static int p5(int *const __restrict__ tile, int i) { return tile[i]; }
static int p6(S &s) { return s.get(); }
static void p7(S &s) { s.set(1); }
static const int &p8(int &a) { return a; }
static void p9(int &&a) { val(a); }
static int p10(int a[], int b[3]) { return a[0] + b[0]; }
struct W { int m(int &r) { return r; } W(int i) { int *p = new int(i); delete p; } };
template <class T> int tp(int &t, T) { return t; }
int unused_ref(int &a) { return 0; }
D ret() { D d; return d; }
int main(int argc, char **argv) { return argv[0][0]; }
EOF
corpus_expect "corpus const correctness" 'misc-const-correctness' "$TMP/corpus_const.cpp" "$(cat <<'EOF'
9:3: warning: variable 'v' of type 'int[5]' can be declared 'const' [misc-const-correctness]
20:3: warning: variable 't' of type 'int' can be declared 'const' [misc-const-correctness]
26:3: warning: pointee of variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
28:3: warning: pointee of variable 'q' of type 'int *' can be declared 'const' [misc-const-correctness]
34:3: warning: pointee of variable 't' of type 'int *' can be declared 'const' [misc-const-correctness]
37:3: warning: pointee of variable 'u2' of type 'int *' can be declared 'const' [misc-const-correctness]
39:3: warning: pointee of variable 'x' of type 'int *' can be declared 'const' [misc-const-correctness]
42:3: warning: pointee of variable 'y' of type 'int *' can be declared 'const' [misc-const-correctness]
48:3: warning: pointee of variable 'sp' of type 'S *' can be declared 'const' [misc-const-correctness]
52:3: warning: pointee of variable 'ap' of type 'int *' can be declared 'const' [misc-const-correctness]
57:15: warning: pointee of variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
58:15: warning: variable 'a' of type 'int &' can be declared 'const' [misc-const-correctness]
58:23: warning: variable 'b' of type 'int &' can be declared 'const' [misc-const-correctness]
61:15: warning: pointee of variable 'tile' of type 'int *const __restrict' can be declared 'const' [misc-const-correctness]
62:15: warning: variable 's' of type 'S &' can be declared 'const' [misc-const-correctness]
64:22: warning: variable 'a' of type 'int &' can be declared 'const' [misc-const-correctness]
67:51: warning: pointee of variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
69:16: warning: variable 'a' of type 'int &' can be declared 'const' [misc-const-correctness]
70:11: warning: variable 'd' of type 'D' can be declared 'const' [misc-const-correctness]
71:20: warning: pointee of variable 'argv' of type 'char **' can be declared 'const' [misc-const-correctness]
EOF
)"
