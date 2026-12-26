// EXPECT: 0
// A function inlined at a call that returns from its middle: its own locals named ret and done are not the inliner's result
// slot and done flag. (gobject-introspection's write_all: the size_t ret was stored over the int result and a saved register.)
int errors;
__attribute__((noinline)) unsigned long wr(const char *p, unsigned long n) { __asm__ volatile("" : "+r"(p)); return n; }
static int write_all(const char *p, unsigned long count, unsigned long *written) {
  unsigned long ret;
  ret = wr(p, count);
  if (written) *written = ret;
  if (ret < count) { errors++; return 0; }
  return 1;
}
__attribute__((noinline)) static void put(const char *s, unsigned long n) {
  unsigned long written;
  if (!write_all(s, n, &written)) errors += 100;
}

__attribute__((noinline)) int at(const int *a, int i) { __asm__ volatile("" : "+r"(a)); return a[i]; }
// done is set in the loop, which goes on; the returns are inside a loop
static int scan(const int *a, int n, int *seen) {
  bool done = false;
  int count = 0;
  for (int i = 0; i < n; i++) {
    int v = at(a, i);
    if (v == 0) done = true;
    if (v < 0) return -v;
    count += v;
  }
  *seen = done;
  return count + 100;
}
static int scan_int(const int *a, int n, int *seen) {
  int done = 0;
  for (int i = 0; i < n; i++) {
    int v = at(a, i);
    done += v << 10;
    if (v < 0) return v;
  }
  *seen = done;
  return 5;
}

volatile int one = 1;
int main() {
  int argc = one;
  const char *s = "text";
  unsigned long n = argc + (unsigned long)0x100000003ULL;
  const char *t = s;
  put(s, n);
  if (t != s || n != argc + (unsigned long)0x100000003ULL || errors) return 1;
  int a[5] = {1, 0, 2, 3, 0}, b[3] = {0, -7, 1}, seen = 9;
  if (scan(a, 5, &seen) != 106 || seen != 1) return 2;
  if (scan(b, 3, &seen) != 7) return 3;
  if (scan_int(a, 5, &seen) != 5 || seen != 6 << 10) return 4;
  if (scan_int(b, 3, &seen) != -7) return 5;
  return 0;
}
