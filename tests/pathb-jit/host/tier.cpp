// A hot function compiled again (pathb_jit_tier): what it calls inlined, a test for the one callee of an indirect call, what is not inlined, and
// the old code back when an inlined function gets new code.
//   tier
#include <cstdarg>
#include <cstring>
#include <string>
#include "host.h"

typedef long Fn(long);
typedef long Fn2(long, long);

static const char il[] = R"(
data $own = { l 1000 }
thread data $tl = { l 5 }
export data $tab = { l $step, l $other }
# a function of the unit alone: its data, its thread's variable, a place in the frame and two ways out
function l $mix(l %x) {
@start
	%p =l alloc8 8
	storel %x, %p
	%o =l loadl $own
	%t =l loadl thread $tl
	%c =w csltl %x, 0
	jnz %c, @neg, @pos
@neg
	%r =l sub %o, %x
	ret %r
@pos
	%y =l loadl %p
	%r =l add %y, %o
	%r =l add %r, %t
	ret %r
}
export
function l $step(l %x) {
@start
	%r =l mul %x, 3
	%r =l add %r, 1
	ret %r
}
export
function l $other(l %x) {
@start
	%r =l sub %x, 7
	ret %r
}
# what is not inlined: variadic, room on the stack that depends on a value, and a parameter narrower than a word
function l $sum(l %n, ...) {
@start
	%ap =l alloc8 32
	vastart %ap
	%a =l vaarg %ap
	%b =l vaarg %ap
	%r =l add %a, %b
	ret %r
}
function l $room(l %n) {
@start
	jmp @in
@in
	%p =l alloc8 %n
	storel %n, %p
	%r =l loadl %p
	ret %r
}
function l $narrow(ub %c) {
@start
	%r =l extub %c
	ret %r
}
export
function l $hot(l %n) {
@start
	jmp @next
@next
	%i =l phi @start 0, @next %i1
	%s =l phi @start 0, @next %s3
	%a =l call $mix(l %i)
	%b =l call $step(l %a)
	%s1 =l add %s, %b
	%m =l sub 0, %i
	%c =l call $mix(l %m)
	%s3 =l add %s1, %c
	%i1 =l add %i, 1
	%d =w csltl %i1, %n
	jnz %d, @next, @done
@done
	ret %s3
}
export
function l $viatab(l %n, l %k) {
@start
	%q =l mul %k, 8
	%q =l add %q, $tab
	%f =l loadl %q
	jmp @next
@next
	%i =l phi @start 0, @next %i1
	%s =l phi @start 0, @next %s1
	%v =l call %f(l %i)
	%s1 =l add %s, %v
	%i1 =l add %i, 1
	%d =w csltl %i1, %n
	jnz %d, @next, @done
@done
	ret %s1
}
export
function l $refused(l %n) {
@start
	%a =l call $sum(l 2, ..., l %n, l 4)
	%b =l call $room(l 16)
	%c =l call $narrow(ub 300)
	%r =l add %a, %b
	%r =l add %r, %c
	ret %r
}
export
function l $fact(l %n) {
@start
	%c =w cslel %n, 1
	jnz %c, @one, @more
@one
	ret 1
@more
	%m =l sub %n, 1
	%r =l call $fact(l %m)
	%r =l mul %r, %n
	ret %r
}
)";

static const char step2[] = R"(
export
function l $step(l %x) {
@start
	%r =l add %x, 100
	ret %r
}
)";

static PathbJit *j;
static std::string hots;
static long long hot(void *, const char *name, const PathbJitSite *, size_t) {
  hots += name ? name : "?";
  hots += ' ';
  return 0;
}
static size_t stat(int which) {
  size_t v[3];
  pathb_jit_tier_stats(j, &v[0], &v[1], &v[2]);
  return v[which];
}

int main() {
  Checks check;
  j = pathb_jit_new();
  pathb_jit_slots(j, 1);
  pathb_jit_profile(j, 1ll << 40, PATHB_JIT_SITES, hot, nullptr);
  if (pathb_jit_add_il(j, "unit", il, sizeof il - 1) || pathb_jit_link(j)) return fprintf(stderr, "%s\n", pathb_jit_error(j)), 3;
  pathb_jit_init(j);
  Fn *hotf = sym<Fn>(j, "hot"), *refused = sym<Fn>(j, "refused"), *fact = sym<Fn>(j, "fact");
  Fn2 *viatab = sym<Fn2>(j, "viatab");
  const long h = hotf(50), r = refused(9), f = fact(12), v0 = viatab(40, 0), v1 = viatab(40, 1);

  // the calls of the unit's small functions
  check(pathb_jit_tier(j, "hot", 0) > 0 && stat(0) == 1 && stat(1) == 0, "a function is compiled again without its counts");
  check(hotf(50) == h, "which gives the same");
  check(pathb_jit_tier(j, "hot", 40) > 0 && stat(1) == 3, "its three calls of small functions are inlined");
  check(hotf(50) == h && hotf(1) == hotf(1), "which gives the same: the unit's data, its thread's variable, a place in the frame");
  check(sym<Fn>(j, "hot") == hotf, "under the address that it had");
  check(pathb_jit_tier(j, "hot", 2) > 0 && stat(1) == 3 && hotf(50) == h, "a function above the size is not inlined");

  // itself
  check(pathb_jit_tier(j, "fact", 40) > 0 && stat(1) > 3 && fact(12) == f && fact(1) == 1 && fact(20) == 2432902008176640000, "a function is inlined into itself");
  size_t before = stat(1);

  // what is refused stays a call
  check(pathb_jit_tier(j, "refused", 40) > 0 && stat(1) == before, "a variadic function, one that takes room on the stack, and one with a narrow parameter are not inlined");
  check(refused(9) == r && r == 13 + 16 + 44, "and are called as before");

  // the one callee of an indirect call
  check(pathb_jit_tier(j, "viatab", 40) > 0 && stat(2) == 0, "an indirect call that called two functions gets no test");
  check(viatab(40, 0) == v0 && viatab(40, 1) == v1, "and gives the same");
  {
    PathbJit *old = j;
    j = pathb_jit_new();
    pathb_jit_slots(j, 1);
    pathb_jit_profile(j, 1ll << 40, PATHB_JIT_SITES, hot, nullptr);
    if (pathb_jit_add_il(j, "unit", il, sizeof il - 1) || pathb_jit_link(j)) return fprintf(stderr, "%s\n", pathb_jit_error(j)), 3;
    pathb_jit_init(j);
    viatab = sym<Fn2>(j, "viatab"), hotf = sym<Fn>(j, "hot");
    viatab(40, 0);
    check(pathb_jit_tier(j, "viatab", 40) > 0 && stat(2) == 1 && stat(1) == 0, "an indirect call that called one function gets a test for it and its code");
    check(viatab(40, 0) == v0, "which gives the same for that function");
    check(viatab(40, 1) == v1, "and for another one");

    // new code for what was inlined
    check(pathb_jit_tier(j, "hot", 40) > 0 && hotf(50) == h, "(a function with an exported one inlined)");
    const size_t units = pathb_jit_units(j, nullptr);
    check(pathb_jit_update(j, "step2", step2, sizeof step2 - 1) > 0, "an inlined function gets new code");
    long want = 0;
    for (long i = 0; i < 50; i++) want += (i + 1005) + 100 + (i ? 1000 + i : 1005);
    check(hotf(50) == want, "and the function that it was inlined into calls that");
    long wantv = 0;
    for (long i = 0; i < 40; i++) wantv += i + 100;
    check(viatab(40, 0) == wantv, "and so does the one with the test");
    check(pathb_jit_tier(j, "hot", 40) > 0 && hotf(50) == want, "compiled again, the function has the other ones inlined and calls the new code");
    check(pathb_jit_tier(j, "viatab", 40) > 0 && viatab(40, 0) == wantv && viatab(40, 1) == v1, "and the test is not for code that is not the function's any more");
    pathb_jit_collect(j);
    check(pathb_jit_units(j, nullptr) <= units + 3, "the code that nothing reaches is freed");

    // again and again: the memory does not grow
    for (int k = 0; k < 20; k++) pathb_jit_tier(j, "hot", 40), pathb_jit_collect(j);
    size_t bytes0 = 0, bytes1 = 0;
    const size_t n0 = pathb_jit_units(j, &bytes0);
    bool same = true;
    for (int k = 0; k < 1500; k++) {
      same = pathb_jit_tier(j, k & 1 ? "hot" : "viatab", 40) > 0 && same;
      if (k % 8 == 0) pathb_jit_collect(j);
      if (k % 100 == 0) same = same && hotf(50) == want;
    }
    pathb_jit_collect(j);
    check(same && pathb_jit_units(j, &bytes1) <= n0 + 1 && bytes1 <= bytes0 + 4096, "1500 times compiled again, the units and the memory are what they were");
    pathb_jit_free(old);
  }

  // what cannot be compiled again
  check(pathb_jit_tier(j, "mix", 40) < 0 && strstr(pathb_jit_error(j), "no function mix with a slot"), "a function that is not exported is refused");
  check(pathb_jit_tier(j, "tab", 40) < 0, "and data");
  {
    PathbJit *k = pathb_jit_new();
    pathb_jit_slots(k, 1);
    if (pathb_jit_add_il(k, "unit", il, sizeof il - 1) || pathb_jit_link(k)) return 3;
    check(pathb_jit_tier(k, "hot", 40) < 0 && strstr(pathb_jit_error(k), "is not kept"), "and a function of a unit that was compiled without the profile: its IL is not kept");
    pathb_jit_free(k);
  }
  pathb_jit_free(j);
  return check.failed != 0;
}
