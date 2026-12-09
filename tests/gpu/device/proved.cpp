// Checks the range analysis proves (pathb-ptx-emit --check-prove, tools/pathb-ptx-emit/check_prove.cpp). A block of
// 32 x 4 threads (__launch_bounds__(128): __nfcxx_launch_bounds) reverses 128 floats through block-shared memory, as
// llama.cpp's flash_attn_ext_vec indexes its KQ tile: the flat thread index is 32 * y + x, and __builtin_assume(tid < 128)
// (__nfcxx_assume, the rewrite's spelling) bounds y by 3, so the tile indexes below are proved below 128 and their checks
// go; the assume itself is a check (a block of 16 x 8 threads fails it and traps). The device compile has no CUDA
// headers: the thread indices and the barrier are the intrinsic calls.
extern "C" unsigned __nfcxx_tid_x(void);
extern "C" unsigned __nfcxx_tid_y(void);
extern "C" void __nfcxx_launch_bounds(unsigned, unsigned);
extern "C" void __nfcxx_assume(bool);
extern "C" void __nfcxx_syncthreads(void);

static float tile[128];

void reverse_tile(const float *in, float *out) {
  __nfcxx_launch_bounds(128, 1);
  const unsigned x = __nfcxx_tid_x(), y = __nfcxx_tid_y();
  const int tid = 32 * y + x;
  __nfcxx_assume(tid < 128);
  tile[32 * y + (x & 31)] = in[tid];
  __nfcxx_syncthreads();
  out[tid] = tile[127 - (32 * y + (x & 31))];
}
