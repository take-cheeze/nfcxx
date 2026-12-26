// On-stack replacement (pathb_jit_osr): a frame whose count runs out in a loop goes over to the function's continuation there, with what was
// live; what cannot be left stays; exceptions, recursion, threads, new code for what a continuation has inside, and the code cache.
//   osr CACHE-DIR
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "host.h"

typedef long Fn(long);
typedef long Fn2(long, long);
typedef double Mixed(long, int, float, double);
typedef void Fill(long *, long);

static long limit = -1;
extern "C" void osr_maythrow(long i) {
  if (i == limit) throw i;
}

static const char il[] = R"(
data $own = { l 7 }
thread data $tl = { l 5 }
export data $tab = { l $inc }
function l $inc(l %x) {
@start
	%r =l add %x, 1
	ret %r
}
# values of every class live at the start of a round, places in the frame, the unit's data, its thread's variable, a call through a pointer
export
function d $mixed(l %n, w %k, s %fs, d %fd) {
@start
	%p =l alloc8 16
	storel 3, %p
	%p8 =l add %p, 8
	storel %n, %p8
	%f =l loadl $tab
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%acc =d phi @start d_0, @loop %acc1
	%w =w phi @start %k, @loop %w1
	%sv =s phi @start %fs, @loop %sv1
	%t =l loadl %p
	%t1 =l call %f(l %t)
	storel %t1, %p
	%o =l loadl $own
	%tv =l loadl thread $tl
	%x =l add %t1, %o
	%x =l add %x, %tv
	%xd =d sltof %x
	%acc1 =d add %acc, %xd
	%acc1 =d add %acc1, %fd
	%w1 =w add %w, 3
	%wl =l extsw %w1
	%wd =d sltof %wl
	%acc1 =d add %acc1, %wd
	%sv1 =s add %sv, s_0.5
	%sd =d exts %sv1
	%acc1 =d add %acc1, %sd
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	%m =l loadl %p8
	%md =d sltof %m
	%r =d add %acc1, %md
	ret %r
}
# a loop in a loop, with two jumps back
export
function l $nest(l %n) {
@start
	jmp @outer
@outer
	%i =l phi @start 0, @onext %i1
	%s =l phi @start 0, @onext %s2
	jmp @inner
@inner
	%j =l phi @outer 0, @odd %j1, @even %j1
	%s0 =l phi @outer %s, @odd %sa, @even %sb
	%j1 =l add %j, 1
	%b =l and %j, 1
	%c =w cnel %b, 0
	%e =w csltl %j1, 100
	jnz %c, @odd, @even
@odd
	%sa =l add %s0, %j
	jnz %e, @inner, @onext
@even
	%m =l mul %j, %i
	%sb =l sub %s0, %m
	jnz %e, @inner, @onext
@onext
	%s2 =l phi @odd %sa, @even %sb
	%i1 =l add %i, 1
	%d =w csltl %i1, %n
	jnz %d, @outer, @done
@done
	ret %s2
}
# temporaries that are assigned in several places, and a loop that is entered at two blocks
export
function l $vars(l %n) {
@start
	%s =l copy 0
	%i =l copy 0
	%c =w cslel %n, 10
	jnz %c, @a, @b
@a
	%s =l add %s, 1
	%i =l add %i, 1
	jmp @b
@b
	%s =l add %s, %i
	%i =l add %i, 2
	%c =w csltl %i, %n
	jnz %c, @a, @done
@done
	ret %s
}
# the frames of a recursion: the outer ones are in a round of their loops
export
function l $rec(l %d, l %n) {
@start
	%c =w cslel %d, 0
	jnz %c, @leaf, @first
@leaf
	ret 1
@first
	%m =l sub %d, 1
	jmp @loop
@loop
	%i =l phi @first 0, @loop %i1
	%s =l phi @first 0, @loop %s1
	%r =l call $rec(l %m, l %n)
	%s1 =l add %s, %r
	%s1 =l add %s1, %i
	%i1 =l add %i, 1
	%e =w csltl %i1, %n
	jnz %e, @loop, @after
@after
	ret %s1
}
# a function of the unit alone
function l $squares(l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%q =l mul %i, %i
	%s1 =l add %s, %q
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %s1
}
export
function l $local(l %n) {
@start
	%r =l call $squares(l %n)
	ret %r
}
# without a result
export
function $fill(l %p, l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%q =l mul %i, 8
	%q =l add %q, %p
	storel %i, %q
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret
}
# an exception out of the continuation, through the frame that called it
export
function l $throws(l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	call $osr_maythrow(l %i)
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %i1
}
# landing pads: one that catches what the loop's call throws and reads a value of the loop, and a cleanup
export
function l $catches(l %n) {
@start
	ehtype 1 $_ZTIl
	jmp @loop
@loop
	%i =l phi @start 0, @next %i1
	%s =l phi @start 0, @next %s1
	jmp @body
@body
	ehunwind @pad
	call $osr_maythrow(l %i)
	jmp @next
@next
	%s1 =l add %s, %i
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %s1
@pad
	ehpad 0 1
	%e =l ehptr
	%p =l call $__cxa_begin_catch(l %e)
	%v =l loadl %p
	call $__cxa_end_catch()
	%r =l add %v, %s
	%r =l add %r, 1000000
	ret %r
}
export data $cleanups = { l 0 }
export
function l $cleans(l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @next %i1
	jmp @body
@body
	ehunwind @pad
	call $osr_maythrow(l %i)
	jmp @next
@next
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %i1
@pad
	ehpad 1
	%e =l ehptr
	%c0 =l loadl $cleanups
	%c1 =l add %c0, %i
	storel %c1, $cleanups
	jmp @resume
@resume
	call $_Unwind_Resume(l %e)
	hlt
}
# a small exported function that a continuation has inside
export
function l $scale(l %x) {
@start
	%r =l mul %x, 2
	ret %r
}
export
function l $uses(l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%v =l call $scale(l %i)
	%s1 =l add %s, %v
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %s1
}
# what stays in its code: a variadic function, room on the stack that depends on a value, a function that asks for its frame
function l $vsum(l %n, ...) {
@start
	%ap =l alloc8 32
	vastart %ap
	%a =l vaarg %ap
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%s1 =l add %s, %a
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %s1
}
export
function l $variadic(l %n) {
@start
	%r =l call $vsum(l %n, ..., l 3)
	ret %r
}
export
function l $room(l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%p =l alloc8 8
	storel %i, %p
	%v =l loadl %p
	%s1 =l add %s, %v
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %s1
}
export
function l $framed(l %n) {
@start
	%fp =l call $__pathb_frameaddr()
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%s1 =l add %s, %i
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	%z =w ceql %fp, 0
	%zl =l extuw %z
	%r =l add %s1, %zl
	ret %r
}
)";

static const char scale3[] = R"(
export
function l $scale(l %x) {
@start
	%r =l mul %x, 3
	ret %r
}
)";

static std::string hots;
static std::mutex hotlock;   // (each thread of the code calls hot)
static long long again = 0;
static long long hot(void *, const char *name, const PathbJitSite *, size_t) {
  std::lock_guard<std::mutex> g(hotlock);
  hots += name ? name : "?";
  hots += ' ';
  return again;
}
static bool told(const char *name) { return hots.find(std::string(name) + " ") != hots.npos; }
static PathbJit *j;
static size_t stat(int which) {
  size_t v[3];
  pathb_jit_osr_stats(j, &v[0], &v[1], &v[2]);
  return v[which];
}
static PathbJit *counting(const char *cache, int size) {
  PathbJit *k = pathb_jit_new();
  if (cache) pathb_jit_cache(k, cache);
  pathb_jit_slots(k, 1);
  pathb_jit_profile(k, 1000, PATHB_JIT_LOOPS | PATHB_JIT_SITES, hot, nullptr);
  pathb_jit_osr(k, size);
  if (pathb_jit_add_il(k, "unit", il, sizeof il - 1) || pathb_jit_link(k)) fprintf(stderr, "%s\n", pathb_jit_error(k)), exit(3);
  pathb_jit_init(k);
  return k;
}

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  Checks check;
  PathbJit *plain = jit_of(il);
#define BOTH(type, name) type *name##0 = sym<type>(plain, #name), *name = sym<type>(j, #name)
  j = counting(nullptr, 24);
  BOTH(Mixed, mixed);
  BOTH(Fn, nest);
  BOTH(Fn, vars);
  BOTH(Fn2, rec);
  BOTH(Fn, local);
  BOTH(Fill, fill);
  BOTH(Fn, throws);
  BOTH(Fn, catches);
  Fn *cleans = sym<Fn>(j, "cleans");
  BOTH(Fn, uses);
  BOTH(Fn, variadic);
  BOTH(Fn, room);
  BOTH(Fn, framed);

  // a function that is entered once
  check(mixed(600, -7, 1.5f, 0.25) == mixed0(600, -7, 1.5f, 0.25) && stat(0) == 0, "a loop that ends before its count stays in its code");
  check(mixed(5000, -7, 1.5f, 0.25) == mixed0(5000, -7, 1.5f, 0.25), "a frame that leaves its code in a loop gives the same: every class, the frame's places, a call through a pointer");
  check(stat(0) == 1 && stat(2) == 1 && stat(1) == 0, "one continuation was made, and one frame left");
  check(!told("mixed"), "the host is not told there");
  again = 1000;
  check(mixed(5000, 9, -2.5f, 1e9) == mixed0(5000, 9, -2.5f, 1e9) && told("mixed"), "but at the function's next entry");
  check(stat(0) == 1 && stat(2) == 2, "and the next frame takes the continuation that there is");
  {
    size_t f, calls, guards;
    pathb_jit_tier_stats(j, &f, &calls, &guards);
    check(f == 0 && guards == 1, "the continuation has a test for the one callee of its indirect call, and its code");
  }

  // loops in loops, several jumps back, temporaries with several definitions
  check(nest(3) == nest0(3) && nest(400) == nest0(400) && nest(77) == nest0(77), "a loop in a loop, with two jumps back");
  check(stat(0) >= 2, "(which has a continuation)");
  bool same = true;
  for (long n = 0; n < 3000; n += 7) same = same && vars(n) == vars0(n);
  check(same && vars(100000) == vars0(100000), "temporaries with several definitions, and a loop that is entered at two blocks");
  size_t made = stat(0);
  check(rec(3, 40) == rec0(3, 40) && rec(2, 3000) == rec0(2, 3000) && stat(0) > made, "the frames of a recursion, each in a round of its loop");
  made = stat(0);
  check(local(3000) == local0(3000) && stat(0) == made + 1, "a function that the unit does not export");
  {
    std::vector<long> a(4000, -1), b(4000, -1);
    fill(a.data(), 3999), fill0(b.data(), 3999);
    check(a == b && a[3998] == 3998 && a[3999] == -1, "a function without a result");
  }

  // exceptions
  {
    const size_t left = stat(2);
    limit = 4000;
    long got = -1;
    try {
      throws(5000);
    } catch (long v) {
      got = v;
    }
    check(got == 4000 && stat(2) == left + 1, "an exception that leaves the continuation passes the frame that called it");
    made = stat(0);
    const long caught0 = catches0(5000), caught = catches(5000);
    check(caught == caught0 && caught == 4000 + 3999 * 4000 / 2 + 1000000 && stat(0) == made + 1, "a landing pad of the continuation catches what its loop's call throws, with the loop's values");
    got = -1;
    try {
      cleans(5000);
    } catch (long v) {
      got = v;
    }
    check(got == 4000 && *sym<long>(j, "cleanups") == 4000 && stat(0) == made + 2, "a cleanup runs once, in the continuation, and the exception goes on to the host");
    limit = -1;
    check(throws(5000) == throws0(5000) && catches(5000) == catches0(5000), "and the functions run to their ends afterwards");
  }

  // what stays in its code
  {
    const size_t made0 = stat(0), left = stat(2);
    hots.clear();
    check(variadic(5000) == variadic0(5000) && room(5000) == room0(5000) && framed(5000) == framed0(5000), "a variadic function, room on the stack in a loop, and a function that asks for its frame give the same");
    check(stat(2) == left && stat(0) == made0 && !told("vsum"), "none of their frames left");
    check(variadic(50) == variadic0(50) && room(50) == room0(50) && framed(50) == framed0(50) && told("vsum") && told("room") && told("framed"), "the host is told of them at their next entry");
  }

  // new code for what a continuation has inside
  {
    const long u = uses0(5000);
    check(uses(5000) == u, "(a function with an exported one inlined)");
    made = stat(0);
    check(uses(5000) == u && stat(0) == made, "(its next frame takes the continuation)");
    const size_t units = pathb_jit_units(j, nullptr);
    check(pathb_jit_update(j, "scale3", scale3, sizeof scale3 - 1) > 0, "an inlined function gets new code");
    check(uses(5000) == u / 2 * 3 && stat(0) == made + 1, "and a frame that leaves afterwards gets a continuation with the new code");
    pathb_jit_collect(j);
    check(pathb_jit_units(j, nullptr) == units + 1, "the old continuation is freed, and the others stay");
    check(nest(400) == nest0(400) && uses(5000) == u / 2 * 3, "(which run)");
  }

  // threads
  {
    PathbJit *old = j;
    j = counting(nullptr, 24);
    Fn *n = sym<Fn>(j, "nest");
    Fn2 *r = sym<Fn2>(j, "rec");
    const long want = nest0(900), wantr = rec0(2, 3000);
    std::vector<long> got(8, 0);
    std::vector<std::thread> t;
    for (int k = 0; k < 8; k++) t.emplace_back([&, k] { got[k] = k & 1 ? r(2, 3000) : n(900); });
    for (std::thread &x : t) x.join();
    bool all = true;
    for (int k = 0; k < 8; k++) all = all && got[k] == (k & 1 ? wantr : want);
    check(all && stat(2) >= 2, "eight threads at once, whose frames leave their code");
    pathb_jit_free(j);
    j = old;
  }

  // without inlining, and from the code cache
  {
    PathbJit *old = j;
    j = counting(argv[1], 0);
    check(sym<Fn>(j, "uses")(5000) == uses0(5000) && sym<Mixed>(j, "mixed")(5000, 1, 2, 3) == mixed0(5000, 1, 2, 3) && stat(2) == 2, "continuations without anything inlined");
    pathb_jit_free(j);
    j = counting(argv[1], 24);
    int cached = 0;
    pathb_jit_functions(j, &cached);
    check(cached && sym<Fn>(j, "nest")(400) == nest0(400) && stat(2) == 1, "the counting code from the cache: its frames leave it as well");
    pathb_jit_free(j);
    j = old;
  }

  // off
  {
    PathbJit *k = pathb_jit_new();
    pathb_jit_slots(k, 1);
    pathb_jit_profile(k, 1000, PATHB_JIT_LOOPS, hot, nullptr);
    if (pathb_jit_add_il(k, "unit", il, sizeof il - 1) || pathb_jit_link(k)) return 3;
    pathb_jit_init(k);
    size_t v[3];
    check(sym<Fn>(k, "nest")(400) == nest0(400) && (pathb_jit_osr_stats(k, &v[0], &v[1], &v[2]), v[0] + v[1] + v[2] == 0), "without pathb_jit_osr no frame leaves");
    pathb_jit_free(k);
  }
  pathb_jit_free(j);
  pathb_jit_free(plain);
  return check.failed != 0;
}
