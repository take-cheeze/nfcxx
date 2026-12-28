// MSVC's __declspec(property), which AMP code uses: host and accelerator code, templates, indexed and compound forms.
#include <amp.h>
#include <cstdio>
using namespace concurrency;

struct vec {
  float x, y;
  float get_sum() const restrict(cpu, amp) { return x + y; }
  void set_sum(float s) restrict(cpu, amp) { x = s - y; }
  __declspec(property(get = get_sum, put = set_sum)) float sum;
};

template <class T> struct grid {
  T v[4];
  T get_cell(int i) const restrict(cpu, amp) { return v[i]; }
  void put_cell(int i, T a) restrict(cpu, amp) { v[i] = a; }
  __declspec(property(get = get_cell, put = put_cell)) T cell[];
  T get_first() const restrict(amp) { return v[0]; }
  T get_first() const restrict(cpu) { return v[0] + 1; }
  __declspec(property(get = get_first)) T first;
};

struct host_only {
  int n = 0;
  int get() const { return n; }
  void put(int a) { n = a; }
  __declspec(property(get = get, put = put)) int value;
};

static_assert(sizeof(vec) == 2 * sizeof(float), "a property takes no room");

template <class T> T bump(grid<T> &g) restrict(cpu, amp) {
  g.cell[1] += 2;
  return g.cell[1];
}

int main() {
  int errors = 0;
  host_only h;
  h.value = 3;
  h.value += 4;
  ++h.value;
  errors += h.value != 8 || h.n != 8;

  grid<int> hg = {{5, 6, 7, 8}};
  errors += hg.first != 6 || bump(hg) != 8;

  int out[8] = {};
  array_view<int, 1> av(8, out);
  parallel_for_each(av.extent, [=](index<1> i) restrict(amp) {
    vec p = {1.0f, 2.0f};
    p.sum = 10.0f;          // x = 8
    p.sum += 1.0f;          // x = 9
    grid<int> g = {{i[0], 1, 2, 3}};
    g.cell[1] = 4;
    av[i] = (int)p.sum * 1000 + g.first * 100 + bump(g);  // 11, i, 6
  });
  av.synchronize();
  for (int i = 0; i < 8; i++) errors += out[i] != 11000 + i * 100 + 6;

  if (errors) {
    printf("property: %d errors, out[1]=%d\n", errors, out[1]);
    return 1;
  }
  printf("property ok\n");
}
