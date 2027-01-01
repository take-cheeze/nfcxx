// Members AMP programs use on array and array_view: copy_to, sections and const access of an array, data() at rank 2,
// a view of a temporary array, and calls that fast_math and the host's libm must not make ambiguous.
#include <amp.h>
#include <amp_math.h>
#include <cmath>
#include <cstdio>
#include <vector>
using namespace concurrency;
using namespace concurrency::precise_math;

static double both(double x) restrict(cpu, amp) { return sqrt(x); }  // libm on the host, precise_math on the accelerator

int main() {
  int bad = 0;
  auto check = [&](const char *what, bool ok) {
    if (!ok) {
      std::printf("%s: FAIL\n", what);
      bad++;
    }
  };
  std::vector<int> src(24);
  for (int k = 0; k < 24; k++) src[k] = k;
  array<int, 1> line(24, src.begin());
  array<int, 2> grid(extent<2>(4, 6), src.begin());
  const array<int, 2> &cgrid = grid;

  std::vector<int> part(5);
  line.section(3, 5).copy_to(part.begin());
  check("section(i, n)", part[0] == 3 && part[4] == 7);
  check("section(index)", line.section(index<1>(20)).extent[0] == 4);
  array_view<const int, 2> csec = cgrid.section(index<2>(1, 2), extent<2>(2, 3));
  check("const section", csec(1, 2) == 16 && cgrid(3, 5) == 23);
  check("data at rank 2", grid.data()[7] == 7 && cgrid.data()[23] == 23);

  array<int, 2> other(4, 6);
  grid.copy_to(other);
  check("array copy_to array", other(2, 1) == 13);
  std::vector<int> flat(24);
  array_view<int, 2> fv(4, 6, flat);
  array_view<const int, 2>(other).copy_to(fv);
  check("view copy_to view", fv(3, 3) == 21);
  accelerator().default_view.wait();

  array_view<int, 2> temp = array<int, 2>(2, 2);
  temp(1, 1) = 9;
  check("view of a temporary array", temp(1, 1) == 9);

  std::vector<float> r(3);
  array_view<float, 1> rv(3, r);
  rv.discard_data();
  parallel_for_each(rv.extent, [=](index<1> i) restrict(amp) { rv[i] = sqrt((float)(i[0] * i[0] * 4)) + (float)both(16.0); });
  rv.synchronize();
  check("sqrt in a kernel", r[2] == 8.0f);
  check("sqrt on the host", sqrt(9.0f) == 3.0f && both(25.0) == 5.0);

  std::vector<double> d(6);
  array_view<double, 1> dv(6, d);
  dv.discard_data();
  parallel_for_each(extent<1>(1), [=](index<1>) restrict(amp) {
    dv[0] = sqrt(2.0);
    dv[1] = floor(-2.5) + 100.0 * ceil(-2.5);
    dv[2] = round(2.5) + 100.0 * trunc(-7.9);
    dv[3] = fmax(1.0, 3.0) + fabs(-0.25);
    dv[4] = sqrt(1e200) / 1e100;
    dv[5] = exp(1.0);
  });
  dv.synchronize();
  check("double sqrt", std::fabs(d[0] - 1.4142135623730951) < 1e-14 && std::fabs(d[4] - 1.0) < 1e-12);
  check("double rounding", d[1] == -203.0 && d[2] == -697.0 && d[3] == 3.25);
  check("double exp", std::fabs(d[5] - 2.718281828459045) < 1e-6);

  std::printf(bad ? "members FAIL %d\n" : "members ok\n", bad);
  return bad != 0;
}
