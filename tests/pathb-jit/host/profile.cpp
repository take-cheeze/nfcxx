// The profile (pathb_jit_profile): the counts of entries and loops, what the indirect calls called, and the same results with it.
//   profile KERNELS.ssa CACHE
#include <cstring>
#include <map>
#include <string>
#include "host.h"

typedef long Fn(long);

static const char il[] = R"(
export
function l $add1(l %x) {
@start
	%r =l add %x, 1
	ret %r
}
export
function l $add2(l %x) {
@start
	%r =l add %x, 2
	ret %r
}
# what the count's call has to keep: integers, floats, more than the registers hold, and a parameter that is assigned to
export
function d $many(l %a, d %b, w %c, s %d, l %e, l %f, l %g, l %h, l %i, d %j) {
@start
	%a =l add %a, %e
	%a =l add %a, %f
	%a =l add %a, %g
	%a =l add %a, %h
	%a =l add %a, %i
	%cl =l extsw %c
	%a =l add %a, %cl
	%x =d sltof %a
	%y =d exts %d
	%x =d add %x, %b
	%x =d add %x, %y
	%x =d add %x, %j
	ret %x
}
export
function l $loop(l %n) {
@start
	jmp @next
@next
	%i =l phi @start 0, @next %i1
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @next, @done
@done
	ret %i1
}
# two indirect calls: the first always of one function, the second of two in turn
export
function l $calls(l %f, l %g, l %h, l %n) {
@start
	jmp @next
@next
	%i =l phi @start 0, @call %i1
	%s =l phi @start 0, @call %s2
	%s1 =l call %f(l %s)
	%odd =l and %i, 1
	%c =w ceql %odd, 0
	jnz %c, @even, @odd
@even
	jmp @call
@odd
	jmp @call
@call
	%t =l phi @even %g, @odd %h
	%s2 =l call %t(l %s1)
	%i1 =l add %i, 1
	%d =w csltl %i1, %n
	jnz %d, @next, @done
@done
	ret %s2
}
)";

struct Seen {
  std::map<std::string, int> hot;
  PathbJitSite sites[2];
  size_t nsites = 0;
  long long next = 0;
};
static long long hot(void *user, const char *name, const PathbJitSite *sites, size_t n) {
  Seen &s = *(Seen *)user;
  s.hot[name]++;
  if (!strcmp(name, "calls") && n == 2) s.sites[0] = sites[0], s.sites[1] = sites[1], s.nsites = n;
  return s.next;
}

static PathbJit *profiled(const std::string &text, long long period, int what, Seen *seen, const char *cache = nullptr) {
  PathbJit *j = pathb_jit_new();
  if (cache) pathb_jit_cache(j, cache);
  pathb_jit_profile(j, period, what, hot, seen);
  if (pathb_jit_add_il(j, "unit", text.data(), text.size()) || pathb_jit_link(j)) fprintf(stderr, "%s\n", pathb_jit_error(j)), exit(3);
  pathb_jit_init(j);
  return j;
}

int main(int, char **argv) {
  Checks check;
  typedef double Many(long, double, int, float, long, long, long, long, long, double);
  typedef long Calls(Fn *, Fn *, Fn *, long);
  {
    Seen seen;
    seen.next = 10;
    PathbJit *j = profiled(il, 10, 0, &seen);
    Fn *add1 = sym<Fn>(j, "add1");
    long s = 0;
    for (int k = 0; k < 95; k++) s += add1(k);
    check(s == 95 * 94 / 2 + 95 && seen.hot["add1"] == 9 && seen.hot.size() == 1, "a count runs out at every tenth entry");
    Many *many = sym<Many>(j, "many");
    bool ok = true;
    for (int k = 0; k < 40; k++) ok = ok && many(k, 0.5, -3, 0.25f, 1, 2, 3, 4, 5, 100.0) == k + 15 - 3 + 100.75;
    check(ok && seen.hot["many"] == 4, "the call keeps the parameters: integers, floats and those on the stack");
    check(sym<Fn>(j, "loop")(1000) == 1000 && !seen.hot.count("loop"), "without PATHB_JIT_LOOPS a loop does not count");
    seen.next = 0;
    for (int k = 0; k < 100; k++) add1(k);
    check(seen.hot["add1"] == 10, "and none again when the host returns 0");
    pathb_jit_free(j);
  }
  {
    Seen seen;
    seen.next = 1000;
    PathbJit *j = profiled(il, 1000, PATHB_JIT_LOOPS | PATHB_JIT_SITES, &seen);
    Fn *loop = sym<Fn>(j, "loop"), *add1 = sym<Fn>(j, "add1"), *add2 = sym<Fn>(j, "add2");
    check(loop(5000) == 5000 && !seen.hot.count("loop"), "a loop counts down");
    check(loop(1) == 1 && seen.hot["loop"] == 1, "and the next entry says that the count ran out");
    Calls *calls = sym<Calls>(j, "calls");
    check(calls(add1, add2, add2, 10) == 30 && calls(add1, add1, add2, 2000) == 5000 && calls(add1, add1, add2, 2) == 5 && seen.nsites == 2,
          "indirect calls");
    check(seen.sites[0].callee == (void *)add1 && seen.sites[0].changes == 1, "a site that calls one function says which");
    check(seen.sites[1].changes > 100, "a site that calls two says that it changed");
    const char *name = pathb_jit_name(j, seen.sites[0].callee);
    check(name && !strcmp(name, "add1") && !pathb_jit_name(j, (void *)&seen), "the name of an address");
    pathb_jit_free(j);
  }
  {   // the kernels count and give what they give without; the cache has both codes
    const std::string k = slurp(argv[1]);
    static const struct {
      const char *name;
      long arg;
    } ks[] = {{"kfib", 18}, {"kcollatz", 2}, {"kdot", 4}, {"kmatmul", 1}, {"kinl", 3}, {"kind", 3}};
    Seen seen;
    seen.next = 50;
    PathbJit *plain = jit_of(k, "kernels", argv[2]);
    PathbJit *a = profiled(k, 50, PATHB_JIT_LOOPS | PATHB_JIT_SITES, &seen, argv[2]);
    int cached = 1;
    pathb_jit_functions(a, &cached);
    bool same = true;
    for (const auto &x : ks) same = same && sym<Fn>(plain, x.name)(x.arg) == sym<Fn>(a, x.name)(x.arg);
    check(same && seen.hot["fib"] > 100 && seen.hot["kinl_mix"] > 10, "the kernels with counts");
    check(!cached, "the cache has the code with counts under another key");
    PathbJit *b = profiled(k, 50, PATHB_JIT_LOOPS | PATHB_JIT_SITES, &seen, argv[2]);
    PathbJit *c = profiled(k, 60, PATHB_JIT_LOOPS | PATHB_JIT_SITES, &seen, argv[2]);
    pathb_jit_functions(b, &cached);
    check(cached && sym<Fn>(b, "kfib")(18) == 2584, "and gives it back");
    pathb_jit_functions(c, &cached);
    check(!cached, "but not for another count");
    for (PathbJit *j : {plain, a, b, c}) pathb_jit_free(j);
  }
  return check.failed != 0;
}
