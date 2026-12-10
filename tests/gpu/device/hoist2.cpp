// A pointer local set to null and then to a kernel parameter before anything reads it (llama.cpp's mul_mat_vec_q: vgate =
// nullptr, then vgate = fusion.gate): the null store is never read, so the pointer's root is the parameter
// (pathb-ptx-emit's Fn::addr_facts leaves out a store that a later store overwrites first), and the loop's null check
// is hoisted as hoist.cpp's.
extern "C" unsigned __nfcxx_tid_x(void);

void sum_column2(const float *x, float *out, int n) {
  const unsigned t = __nfcxx_tid_x();
  const float *p = nullptr;
  float s = 0.0f;
  p = x;
  for (int i = 0; i < n; i++) s += *(p + i * 32 + t);
  out[t] = s;
}
