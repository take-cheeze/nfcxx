// Null checks hoisted out of a loop (pathb-ptx-emit --check-hoist, on by default): *(x + i * 32 + t) is checked for null on
// each trip, and x is a kernel pointer parameter no statement changes, so the loop's check tests x once, before the loop,
// when the loop's entry test (0 < n) holds. A null x with n == 0 reads nothing and must not trap; with n > 0 it must.
// The thread index is the intrinsic call (the device compile has no CUDA headers).
extern "C" unsigned __nfcxx_tid_x(void);

void sum_column(const float *x, float *out, int n) {
  const unsigned t = __nfcxx_tid_x();
  float s = 0.0f;
  for (int i = 0; i < n; i++) s += *(x + i * 32 + t);
  out[t] = s;
}
