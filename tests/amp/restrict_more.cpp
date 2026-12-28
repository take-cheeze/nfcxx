// Diagnostics of restrict(amp) code beyond one function body: recursion through other functions, volatile, reference
// captures, character literals, signatures of functions that are only declared, and the restriction in the types that
// a diagnostic prints. tests/amp/run.sh checks each "ERR:" line.
#include <amp.h>
#include <amp_graphics.h>
using namespace concurrency;
using namespace concurrency::graphics;

// Recursion through another function.
int ping(int n) restrict(amp);
int pong(int n) restrict(amp) { return n ? ping(n - 1) : 0; }
int ping(int n) restrict(amp) { return n ? pong(n - 1) : 1; }  // ERR: recursion through another function

template <class T> T even(T n) restrict(cpu, amp);
template <class T> T odd(T n) restrict(cpu, amp) { return n ? even<T>(n - 1) : 0; }
template <class T> T even(T n) restrict(cpu, amp) { return n ? odd<T>(n - 1) : 1; }  // ERR: recursion through another function
int instantiate(int n) { return even(n); }

struct walker {
  int down(int n) const restrict(amp);
  int up(int n) const restrict(amp) { return n ? down(n - 1) : 0; }
};
int walker::down(int n) const restrict(amp) { return n ? up(n - 1) : 1; }  // ERR: recursion through another function

// Not recursion: different instantiations, a cycle among cpu functions, an uninstantiated template, a shared callee.
template <int N> int depth() restrict(amp) { return depth<N - 1>() + 1; }
template <> int depth<0>() restrict(amp) { return 0; }
int three() restrict(amp) { return depth<3>(); }
int host_pong(int n);
int host_ping(int n) { return n ? host_pong(n - 1) : 1; }
int host_pong(int n) { return n ? host_ping(n - 1) : 0; }
template <class T> T never2(T n) restrict(amp);
template <class T> T never1(T n) restrict(amp) { return never2(n); }
template <class T> T never2(T n) restrict(amp) { return never1(n); }
int leaf() restrict(amp) { return 1; }
int left() restrict(amp) { return leaf(); }
int right() restrict(amp) { return leaf() + left(); }

// volatile
volatile int host_flag;
int read_flag() restrict(amp) { return host_flag; }  // ERR: volatile
void vlocal() restrict(amp) { volatile int v = 0; }  // ERR: volatile
int vparam(volatile int v) restrict(amp) { return 0; }  // ERR: volatile
int vpointee(volatile int *p) restrict(amp) { return 0; }  // ERR: volatile
struct vmember {
  volatile int v;
};
int vuse(vmember &m) restrict(amp) { return m.v; }  // ERR: volatile
int host_volatile() {
  volatile int ok = 1;
  return ok;
}

// A character literal, even one that is converted at once.
int letter() restrict(amp) { return 'a'; }  // ERR: character literal
int host_letter() { return 'a'; }

// A function that is only declared: its signature is looked at where it is called.
int narrow(short) restrict(amp);
int use_narrow() restrict(amp) { return narrow(1); }  // ERR: cannot be used

// Reference captures: only arrays and textures.
void captures(accelerator_view av) {
  int total = 0, data[4] = {};
  array_view<int, 1> view(4, data);
  array<int, 1> arr(4);
  texture<int, 1> tex(4);
  extent<1> e(4);
  parallel_for_each(e, [&](index<1> i) restrict(amp) { total += 1; });  // ERR: not "total"
  parallel_for_each(e, [=, &view](index<1> i) restrict(amp) { view[i] = 1; });  // ERR: not "view"
  parallel_for_each(e, [&](index<1> i) restrict(amp) { view[i] = 1; });  // ERR: not "view"
  parallel_for_each(e, [&ref = total](index<1> i) restrict(amp) { ref = 1; });  // ERR: not "ref"
  auto both = [&total](int x) restrict(cpu, amp) { return x + total; };  // ERR: not "total"
  // Accepted: the two that may be, values, and references taken inside accelerator code or by host lambdas.
  parallel_for_each(e, [&arr, &tex, view](index<1> i) restrict(amp) { view[i] = arr[i] + tex[i]; });
  parallel_for_each(e, [view, total](index<1> i) restrict(amp) {
    int local = total;
    auto add = [&](int x) { local += x; };
    auto add2 = [&local](int x) restrict(amp) { local += x; };
    add(1);
    add2(2);
    view[i] = local;
  });
  auto host = [&] { total++; };
  host();
}

// The restriction is part of a function pointer's type, and printed.
void target() restrict(cpu, amp) {}
void pointers() {
  int a = (void (*)() restrict(amp))0;  // ERR: void (*)() restrict(amp)
  void (walker::*m)(int) restrict(amp) = 0;
  int b = m;  // ERR: restrict(amp)
  int c = target;  // ERR: restrict(cpu, amp)
}

int main() {}
