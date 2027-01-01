// thread_local variables in a kernel are shared by the work-group (C++ AMP's tile_static is `static thread_local`), and
// atomics reach them. Each group of 16 adds its local ids plus the group number into one int, and 0.5 per work-item into
// one float; a device-global counter checks that atomics on global memory still go to global memory in the same kernel.
// Expected output: "wgs_thread ok".
#include <sycl/sycl.hpp>
#include <cstdio>
using namespace sycl;
int main() {
  queue q;
  int *out = malloc_shared<int>(4, q);
  float *fout = malloc_shared<float>(4, q);
  unsigned *global = malloc_shared<unsigned>(1, q);
  *global = 0;
  q.parallel_for(nd_range<1>(64, 16), [=](nd_item<1> it) {
    static thread_local int count;
    static thread_local float sum;
    int i = it.get_local_id(0), g = it.get_group(0);
    if (i == 0) { count = 0; sum = 0; }
    group_barrier(it.get_group());
    atomic_ref<int, memory_order::relaxed, memory_scope::work_group, access::address_space::local_space> a(count);
    a.fetch_add(i + g);
    atomic_ref<float, memory_order::relaxed, memory_scope::work_group, access::address_space::local_space> f(sum);
    f.fetch_add(0.5f);
    atomic_ref<unsigned, memory_order::relaxed, memory_scope::device> gl(*global);
    gl.fetch_add(1);
    group_barrier(it.get_group());
    if (i == 0) { out[g] = count; fout[g] = sum; }
  }).wait();
  int bad = 0;
  for (int g = 0; g < 4; g++)
    if (out[g] != 120 + 16 * g || fout[g] != 8.0f) {
      printf("group %d: %d %g, want %d 8\n", g, out[g], fout[g], 120 + 16 * g);
      bad++;
    }
  if (*global != 64) {
    printf("global %u, want 64\n", *global);
    bad++;
  }
  printf(bad ? "wgs_thread FAIL %d\n" : "wgs_thread ok\n", bad);
  return bad != 0;
}
