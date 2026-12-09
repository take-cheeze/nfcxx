// Merged checks across vector loads (pathb-ptx-emit --check-merge): each 16-byte row is one ld.global.v4.b32, as
// llama.cpp's flash_attn_ext_vec reads its K and V rows. The two index checks share one trap after both row loads, so
// ptxas can issue the loads together (a trap before each load kept them apart).
extern "C" unsigned __nfcxx_tid_x(void);
struct alignas(16) row { int v[4]; };
static int idx[8];
void sum_rows(const row *rows, int *out) {
  const unsigned t = __nfcxx_tid_x();
  const row a = rows[idx[t]];
  const row b = rows[idx[t + 1]];
  out[t] = a.v[0] + a.v[1] + a.v[2] + a.v[3] + b.v[0] + b.v[1] + b.v[2] + b.v[3];
}
