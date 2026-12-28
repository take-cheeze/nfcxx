// Null checks inside inlined helpers (pathb-ptx-emit's Fn::null_root): a helper's pointer argument is an offset of the
// kernel's parameter x, so its check tests x, as the kernel's own read after the calls does, and the block tests x once.
// The thread index is the intrinsic call (the device compile has no CUDA headers).
extern "C" unsigned __nfcxx_tid_x(void);

static inline float load_at(const float *p) { return *p; }
static inline float at(const float *x, int i) { return load_at(x + i); }

void sum_column3(const float *x, float *out, int n) {
  const unsigned t = __nfcxx_tid_x();
  (void)n;
  const float a = at(x, t);
  const float b = *(x + 32 + t);
  out[t] = a + b;
}
