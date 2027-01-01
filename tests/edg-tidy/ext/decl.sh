# Sourced by tests/edg-tidy/run.sh.  Declarations, statements and the
# preprocessor.  The expected lines are clang-tidy 23's.

decl_expect() {
  local label="$1" checks="$2" file="$3" expected="$4" out
  out="$("$BIN" --semantic --checks="-*,$checks" "$file" -- -std=c++17 2>&1 |
    grep -E ':[0-9]+:[0-9]+: (warning|error):' | sed 's/^[^:]*://')" || true
  assert_eq "$label" "$out" "$expected"
}

echo "=== decl: calls in init-statements and instantiations ==="
cat > "$TMP/decl_cond.cpp" <<'EOF'
int get(int);
void f(int a) {
  if (int v = get(a); v > 0) get(v);
  switch (auto w = get(a); w) { default: break; }
}
template <class T> void t(T x) { get(x); }
void g() { t(1); }
EOF
decl_expect "decl calls in init-statements and instantiations" 'llvmlibc-callee-namespace' "$TMP/decl_cond.cpp" "$(cat <<'EOF'
3:15: warning: 'get' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
3:30: warning: 'get' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
4:20: warning: 'get' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
6:34: warning: 'get' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
7:12: warning: 't<int>' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
EOF
)"

echo "=== decl: goto in a macro, and out of nested loops ==="
cat > "$TMP/decl_goto.cpp" <<'EOF'
#define FAIL goto done
void f(int n) {
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j)
      if (j) goto done;
done:
  if (n) FAIL;
  if (n) goto done;
}
EOF
decl_expect "decl goto in a macro, and out of nested loops" 'cppcoreguidelines-avoid-goto' "$TMP/decl_goto.cpp" "$(cat <<'EOF'
7:10: warning: avoid using 'goto' for flow control [cppcoreguidelines-avoid-goto]
8:10: warning: avoid using 'goto' for flow control [cppcoreguidelines-avoid-goto]
EOF
)"

echo "=== decl: magic numbers: override bodies, bounds, dead branches ==="
cat > "$TMP/decl_magic.cpp" <<'EOF'
struct B { virtual bool f(int) const { return true; } };
struct D : B { bool r; bool f(int x) const override { return x > (r ? 8 : 16); } };
int g() noexcept { return 11; }
static const int tab[16] = {1, 2, 33};
const char *const names[17][4] = {{"a"}};
void h() { int a[19]; static const int b[21] = {22}; int c = 23; }
#ifdef NOT_DEFINED
int dead() { return 77; }
#else
int live() { return 78; }
#endif
EOF
decl_expect "decl magic numbers: override bodies, bounds, dead branches" 'readability-magic-numbers' "$TMP/decl_magic.cpp" "$(cat <<'EOF'
2:71: warning: 8 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
2:75: warning: 16 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
3:27: warning: 11 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
6:18: warning: 19 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
6:62: warning: 23 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
10:21: warning: 78 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
EOF
)"

echo "=== decl: short bindings and local extern parameters ==="
cat > "$TMP/decl_ids.cpp" <<'EOF'
struct P { int a, b; };
struct S { P data[3]; const P *begin() const { return data; } const P *end() const { return data + 3; } };
int f(S &val) {
  int sum = 0;
  for (auto &[id, v] : val.data) sum += id + v;
  extern int binop(int I, int op);
  return sum;
}
template <class T> int g(T &t) {
  for (auto &[k, w] : t.data) return k + w;
  return 0;
}
int h(S &s) { return g(s); }
EOF
decl_expect "decl short bindings and local extern parameters" 'readability-identifier-length' "$TMP/decl_ids.cpp" "$(cat <<'EOF'
5:19: warning: binding variable name 'v' is too short, expected at least 2 characters [readability-identifier-length]
6:24: warning: parameter name 'I' is too short, expected at least 3 characters [readability-identifier-length]
6:31: warning: parameter name 'op' is too short, expected at least 3 characters [readability-identifier-length]
9:29: warning: parameter name 't' is too short, expected at least 3 characters [readability-identifier-length]
10:15: warning: binding variable name 'k' is too short, expected at least 2 characters [readability-identifier-length]
10:18: warning: binding variable name 'w' is too short, expected at least 2 characters [readability-identifier-length]
13:10: warning: parameter name 's' is too short, expected at least 3 characters [readability-identifier-length]
EOF
)"

echo "=== decl: unchecked access in an instantiation ==="
cat > "$TMP/decl_access.cpp" <<'EOF'
struct V { int d[4]; int operator[](int i) const { return d[i]; } };
template <class T> int first(T, const V &v) { return v[0]; }
int f(const V &v) { return first(1, v); }
EOF
decl_expect "decl unchecked access in an instantiation" 'cppcoreguidelines-pro-bounds-avoid-unchecked-container-access' "$TMP/decl_access.cpp" "$(cat <<'EOF'
2:55: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives [cppcoreguidelines-pro-bounds-avoid-unchecked-container-access]
EOF
)"
