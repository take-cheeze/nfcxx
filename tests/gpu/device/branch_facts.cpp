// Checks the branches before them decide (pathb-ptx-emit --check-branch-facts, on by default), and a warp's trap for a
// check after a barrier (--check-vote, on by default). As in llama.cpp's flash_attn_ext_vec: a loop over j = j0 + y that
// breaks once j >= 1 indexes acc[j] (acc has one element), `if (t < 64)` guards tile[t], `n != 1 && tid < 1` guards
// acc[tid], so those checks go. red[x] after the barrier cannot be proved (nothing bounds the block's x), and its check
// stays, but as the warp's trap (activemask, vote.sync.any), since a shuffle follows. A block of 32 x 4 threads gives
// out[0] = in[0] + (in[0] + in[16]) + in[63] and out[1 + tid] = in[tid] for tid < 64; a block of 64 x 2 reads red[x]
// with x >= 32 and must trap. The device compile has no CUDA headers: the intrinsic calls stand for them.
extern "C" unsigned __nfcxx_tid_x(void);
extern "C" unsigned __nfcxx_tid_y(void);
extern "C" void __nfcxx_launch_bounds(unsigned, unsigned);
extern "C" void __nfcxx_syncthreads(void);
extern "C" float __nfcxx_shfl_xor_sync_f(unsigned mask, float v, int lane);

static float tile[64];
static float red[32];

void bfacts(const float *in, float *out, int n) {
  __nfcxx_launch_bounds(128, 1);
  const unsigned x = __nfcxx_tid_x(), y = __nfcxx_tid_y();
  const int tid = 32 * y + x;
  float acc[1] = {0.0f};
  do {  // flash_attn_ext_vec's sinks loop, unrolled: its one trip has j0 == 0
    const int j = 0 + (int)y;
    if (j >= 1) break;
    acc[j] = in[x];
  } while (0);
  int t = tid;
  if (t < 64) tile[t] = in[t];
  if (tid < 32) red[tid] = acc[0];
  __nfcxx_syncthreads();
  float v = red[x];
  v += __nfcxx_shfl_xor_sync_f(0xffffffffu, v, 16);
  if (n != 1 && tid < 1) out[0] = acc[tid] + v + tile[63];
  if (tid < 64) out[1 + tid] = tile[tid];
}
