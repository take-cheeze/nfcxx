// Checks a passed check makes redundant (pathb-ptx-emit --check-prove): tile[y - 1][x] is checked at each access, y - 1
// against 3 and x against 32, and the values are the thread's own (special registers), so once the first access's
// checks have passed, those of the accesses they dominate cannot fail and go (as llama.cpp's mul_mat_vec_q stores its
// partial sums to tmp_shared[threadIdx.y - 1][j][i][threadIdx.x] row by row). The y == 0 branch is not dominated by
// them and keeps one check of x. A block of 32 x 4 threads gives out[x] = 3 * in[x] + 3; a block of 32 x 5 fails the
// first check (y - 1 == 3) and must trap. The device compile has no CUDA headers: the intrinsic calls stand for them.
extern "C" unsigned __nfcxx_tid_x(void);
extern "C" unsigned __nfcxx_tid_y(void);
extern "C" void __nfcxx_syncthreads(void);

static float tile[3][32];

void stage(const float *in, float *out) {
  const unsigned x = __nfcxx_tid_x(), y = __nfcxx_tid_y();
  if (y > 0) {
    tile[y - 1][x] = in[x];
    tile[y - 1][x] += 1.0f;
  }
  __nfcxx_syncthreads();
  if (y == 0) out[x] = tile[0][x] + tile[1][x] + tile[2][x];
}
