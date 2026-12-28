// Coherence and shapes: host writes between launches, refresh, sections, rows, aliasing views, the write-back of the last
// view, ranks 3 and 4.
#include <amp.h>
#include <cstdio>
#include <vector>
using namespace concurrency;

static int bad = 0;
#define CHECK(c) do { if (!(c)) { std::printf("line %d failed\n", __LINE__); bad++; } } while (0)

// views inside a struct, and a view passed by value to a function inside the kernel
struct pair_views { array_view<int, 1> a, b; };
static int twice(array_view<int, 1> v, index<1> i) restrict(cpu, amp) { return v[i] * 2; }

static void add_one(array_view<int, 1> v) {
  parallel_for_each(v.extent, [=](index<1> i) restrict(amp) { v[i] += 1; });
}

int main() {
  std::vector<int> d(64, 0);
  {
    array_view<int, 1> v(64, d);
    add_one(v);
    add_one(v);
    CHECK(v[5] == 2);
    v[5] = 100;          // a host write through the view reaches the next kernel
    add_one(v);
    v.synchronize();
    CHECK(d[5] == 101 && d[6] == 3);
    d[7] = 1000;         // a write behind the view needs refresh()
    v.refresh();
    add_one(v);
    v.synchronize();
    CHECK(d[7] == 1001);
    add_one(v);
  }
  CHECK(d[6] == 5);      // the last view wrote back when it died

  std::vector<int> m(24, 0);
  array_view<int, 2> mv(4, 6, m);
  array_view<int, 2> sub = mv.section(1, 2, 2, 3);
  parallel_for_each(sub.extent, [=](index<2> i) restrict(amp) { sub[i] = 10 * i[0] + i[1] + 1; });
  array_view<int, 1> row = mv[2];
  parallel_for_each(row.extent, [=](index<1> i) restrict(amp) { row[i] += 500; });
  CHECK(mv(1, 2) == 1 && mv(1, 4) == 3 && mv(2, 2) == 511 && mv(2, 0) == 500 && mv(0, 0) == 0);
  CHECK(mv[1][3] == 2);

  std::vector<int> w(16, 1);
  array_view<int, 1> whole(16, w);
  array_view<int, 1> half(8, w.data() + 8);       // the same data source
  parallel_for_each(half.extent, [=](index<1> i) restrict(amp) { half[i] += whole[i]; });
  CHECK(whole[8] == 2 && whole[7] == 1);

  std::vector<int> c(2 * 3 * 4), q(2 * 3 * 4 * 5);
  array_view<int, 3> cv(2, 3, 4, c);
  parallel_for_each(cv.extent, [=](index<3> i) restrict(amp) { cv[i] = i[0] * 100 + i[1] * 10 + i[2]; });
  CHECK(cv(1, 2, 3) == 123);
  int e4[4] = {2, 3, 4, 5};
  extent<4> ex(e4);
  array_view<int, 4> qv(ex, q);
  parallel_for_each(qv.extent, [=](index<4> i) restrict(amp) { qv[i] = i[0] * 1000 + i[1] * 100 + i[2] * 10 + i[3]; });
  int at4[4] = {1, 2, 3, 4};
  CHECK(qv[index<4>(at4)] == 1234);

  std::vector<int> pa(32, 21), pb(32, 0);
  pair_views pv{array_view<int, 1>(32, pa), array_view<int, 1>(32, pb)};
  parallel_for_each(pv.a.extent, [=](index<1> i) restrict(amp) { pv.b[i] = twice(pv.a, i); });
  pv.b.synchronize();
  CHECK(pb[31] == 42);

  // reinterpret_as: the bits of floats seen by a kernel as unsigned
  std::vector<float> fl(8, 1.0f), back(8);
  array_view<float, 1> flv(8, fl);
  array_view<unsigned, 1> bits = flv.section(4, 4).reinterpret_as<unsigned>();
  CHECK(bits.extent[0] == 4);
  parallel_for_each(bits.extent, [=](index<1> i) restrict(amp) { bits[i] += 0x00800000u; });
  copy_async(flv, back.begin()).get();
  CHECK(back[3] == 1.0f && back[4] == 2.0f && back[7] == 2.0f);

  std::printf(bad ? "views FAIL %d\n" : "views ok\n", bad);
  return bad != 0;
}
