// accelerator, accelerator_view, completion_future and the constructors that take them, as AMP programs use them.
#include <amp.h>
#include <cstdio>
#include <vector>
using namespace concurrency;

int main() {
  int bad = 0;
  auto check = [&](const char *what, bool ok) {
    if (!ok) {
      std::printf("%s: FAIL\n", what);
      bad++;
    }
  };
  std::vector<accelerator> all = accelerator::get_all();
  accelerator acc(accelerator::default_accelerator);
  check("one accelerator", all.size() == 1 && all[0] == acc && !acc.description.empty());
#ifdef AMP_CPU
  check("the host", acc.is_emulated && acc.supports_double_precision && acc.dedicated_memory == 0);
#else
  std::printf("accelerator: %ls, %zu KB, double %d\n", acc.description.c_str(), acc.dedicated_memory,
              (int)acc.supports_double_precision);
  check("a device", !acc.is_emulated && acc.dedicated_memory > 0);
#endif
  accelerator_view av = acc.create_view(queuing_mode_immediate);
  check("view", av.get_queuing_mode() == queuing_mode_immediate && av.get_accelerator() == acc && av == acc.default_view);

  std::vector<int> src(16, 3);
  array<int, 1> a(16, av);
  array<int, 1> b(extent<1>(16), src.begin(), src.end(), av);
  array<int, 1> staging(extent<1>(16), av, acc.get_default_view());
  check("array's view", a.accelerator_view == av && b.get_accelerator_view().get_queuing_mode() == queuing_mode_immediate);
  parallel_for_each(av, a.extent, [&](index<1> i) restrict(amp) { a[i] = b[i] + i[0]; });
  completion_future f = copy_async(a, array_view<int, 1>(staging));
  int thens = 0;
  f.then([&] { thens++; });
  check("future", f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready && thens == 1);
  av.create_marker().wait();
  check("data", staging[15] == 18 && staging[1] == 4);

  parallel_for_each(extent<1>(16).tile<4>(), [&](tiled_index<4> t) restrict(amp) {
    tile_static int s[4];
    s[t.local[0]] = a[t.global];
    all_memory_fence(t.barrier);
    a[t.global] = s[3 - t.local[0]];
  });
  check("fence", a(0) == 6 && a(3) == 3);

  int threw = 0;
  try {
    parallel_for_each(extent<1>(0), [](index<1>) restrict(amp) {});
  } catch (const runtime_exception &) { threw = 1; }
  check("exception", threw);

  std::printf(bad ? "host_api FAIL %d\n" : "host_api ok\n", bad);
  return bad != 0;
}
