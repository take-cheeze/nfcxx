// pathb_jit_auto: hot functions get new code by themselves, those that no unit exports too, in the code's thread or in one of the library's; and
// what was compiled again comes from the code cache in a second context.
//   auto CACHE-DIR
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "host.h"

typedef long Fn(long);
typedef Fn *Get(void);

// Both units have a function $step of their own, which is hot and too large to be inlined. $keep holds its address: that is one address, whatever
// code it has. $scale is exported, small, and gets new code later.
static std::string unit(const char *tag, int k) {
  std::string s = R"(
data $seenTAG = { l 0 }
function l $step(l %x) {
@start
	%n =l loadl $seenTAG
	%n =l add %n, 1
	storel %n, $seenTAG
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%x =l mul %x, 3
	%x =l add %x, KKK
	%x =l xor %x, %i
	%x =l and %x, 1048575
	%y =l shr %x, 3
	%x =l add %x, %y
	%y =l shr %x, 5
	%x =l xor %x, %y
	%y =l mul %x, 7
	%x =l sub %y, %x
	%x =l and %x, 1048575
	%i1 =l add %i, 1
	%c =w csltl %i1, 3
	jnz %c, @loop, @end
@end
	ret %x
}
export
function l $keepTAG() {
@start
	ret $step
}
export
function l $stepsTAG() {
@start
	%n =l loadl $seenTAG
	ret %n
}
export
function l $runTAG(l %n) {
@start
	%f =l call $keepTAG()
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s2
	%a =l call $step(l %i)
	%b =l call %f(l %s)
	%s1 =l add %a, %b
	%s2 =l call $scale(l %s1)
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @end
@end
	ret %s2
}
)";
  for (size_t at; (at = s.find("TAG")) != s.npos;) s.replace(at, 3, tag);
  for (size_t at; (at = s.find("KKK")) != s.npos;) s.replace(at, 3, std::to_string(k));
  return s;
}
static std::string scale(int k) { return "export\nfunction l $scale(l %x) {\n@start\n\t%r =l add %x, " + std::to_string(k) + "\n\tret %r\n}\n"; }

static size_t stat(PathbJit *j, int which) {
  size_t v[3];
  pathb_jit_tier_stats(j, &v[0], &v[1], &v[2]);
  return v[which];
}
static size_t osr(PathbJit *j, int which) {
  size_t v[3];
  pathb_jit_osr_stats(j, &v[0], &v[1], &v[2]);
  return v[which];
}
static PathbJit *context(int mode, const char *cache = nullptr) {   // -1: plain; 0, 1: pathb_jit_auto's argument; 2: only slots, with a profile that never ends
  PathbJit *j = pathb_jit_new();
  if (cache && pathb_jit_cache(j, cache)) exit(3);
  if (mode == 0 || mode == 1) {
    if (pathb_jit_auto(j, mode)) exit(3);
    pathb_jit_profile(j, 1000, PATHB_JIT_LOOPS | PATHB_JIT_SITES, nullptr, nullptr);
  } else {
    pathb_jit_slots(j, 2);
    if (mode == 2) pathb_jit_profile(j, 1ll << 40, PATHB_JIT_LOOPS | PATHB_JIT_SITES, nullptr, nullptr);
  }
  const std::string a = unit("a", 11) + scale(5), b = unit("b", 13);
  if (pathb_jit_add_il(j, "a", a.data(), a.size()) || pathb_jit_add_il(j, "b", b.data(), b.size()) || pathb_jit_link(j)) fprintf(stderr, "%s\n", pathb_jit_error(j)), exit(3);
  pathb_jit_init(j);
  return j;
}
static long update(PathbJit *j, const std::string &il) { return pathb_jit_update(j, "later", il.data(), il.size()); }

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  Checks check;
  const long N = 20000;
  PathbJit *plain = context(-1);
  const long wanta = sym<Fn>(plain, "runa")(N), wantb = sym<Fn>(plain, "runb")(N);
  check(update(plain, scale(9)) > 0, "(new code for a function)");
  const long wanta9 = sym<Fn>(plain, "runa")(N);

  // a function that its unit does not export, by name
  {
    PathbJit *j = context(2);
    Fn *run = sym<Fn>(j, "runa"), *step = sym<Get>(j, "keepa")();
    check(run(N) == wanta && sym<Fn>(j, "runb")(N) == wantb, "with a slot for each function: two units' own functions of one name");
    const long s = step(77);
    check(step == sym<Fn>(j, "step") && !pathb_jit_name(j, (void *)step), "a unit's own function has one address, and is not exported");
    check(pathb_jit_tier(j, "step", 0) > 0 && step(77) == s && run(N) == wanta && sym<Get>(j, "keepa")() == step, "it is compiled again, under the address that it had");
    check(sym<Fn>(j, "stepsa")(0) == 4 * N + 2 && sym<Fn>(j, "stepsb")(0) == 2 * N, "with the data of its unit");
    // a later unit with a function of the same name, which goes with what was compiled again of it
    size_t bytes0 = 0, bytes1 = 0;
    const size_t units = pathb_jit_units(j, &bytes0);
    const std::string more = unit("c", 17);
    const long u = update(j, more);
    check(u > 0 && sym<Fn>(j, "runc")(N) != wanta, "(a later unit with its own one)");
    check(pathb_jit_tier(j, "runc", 24) > 0, "(whose exported function is compiled again)");
    check(run(N) == wanta && sym<Fn>(j, "runb")(N) == wantb, "the others have theirs still");
    check(pathb_jit_update(j, "again", "export\nfunction l $runc(l %n) {\n@start\n\tret %n\n}\n", 48) > 0 && sym<Fn>(j, "runc")(5) == 5 && pathb_jit_collect(j) == 1, "an update of that frees what was compiled again");
    check(pathb_jit_units(j, &bytes1) == units + 2 && bytes1 > bytes0, "and nothing else");
    pathb_jit_free(j);
  }

  for (int mode : {0, 1}) {
    const std::string how = mode ? " (in a thread)" : "";
    PathbJit *j = context(mode);
    Fn *runa = sym<Fn>(j, "runa"), *runb = sym<Fn>(j, "runb"), *step = sym<Get>(j, "keepa")();
    check(runa(N) == wanta && runb(N) == wantb, ("two functions that are entered once give the same" + how).c_str());
    for (int k = 0; k < 2000 && (stat(j, 0) < 4 || osr(j, 2) < 2); k++) {   // (the thread gets there when it does)
      if (runa(N) != wanta || runb(N) != wantb) check(false, "the same while it is compiled again");
    }
    check(stat(j, 0) >= 4 && osr(j, 0) >= 1 && osr(j, 2) >= 1 && !osr(j, 1), ("hot functions were compiled again, the units' own ones too, and frames left their code in a loop" + how).c_str());
    check(sym<Get>(j, "keepa")() == step && runa(N) == wanta, "and the addresses are the same");
    // new code for one that is inlined: the others go back, get hot again, and get its new code
    const size_t before = stat(j, 0);
    check(update(j, scale(9)) > 0 && runa(N) == wanta9, ("new code for an inlined function" + how).c_str());
    for (int k = 0; k < 2000 && stat(j, 0) == before; k++)
      if (runa(N) != wanta9) check(false, "the same while it is compiled again");
    check(stat(j, 0) > before && runa(N) == wanta9, "and what it was inlined into gets hot again");
    // threads
    std::vector<std::thread> t;
    std::vector<long> got(6);
    for (int k = 0; k < 6; k++) t.emplace_back([&, k] { for (int n = 0; n < 5; n++) got[k] = k & 1 ? runb(N) : runa(N); });
    for (std::thread &x : t) x.join();
    const long b9 = runb(N);
    bool all = true;
    for (int k = 0; k < 6; k++) all = all && got[k] == (k & 1 ? b9 : wanta9);
    check(all, "six threads");
    pathb_jit_free(j);
    // six threads in a new context, where all of it happens at once
    j = context(mode);
    runa = sym<Fn>(j, "runa"), runb = sym<Fn>(j, "runb");
    t.clear();
    for (int k = 0; k < 6; k++) t.emplace_back([&, k] { for (int n = 0; n < 5; n++) got[k] = k & 1 ? runb(N) : runa(N); });
    for (std::thread &x : t) x.join();
    all = true;
    for (int k = 0; k < 6; k++) all = all && got[k] == (k & 1 ? wantb : wanta);
    check(all, "and six at the first entries");
    pathb_jit_free(j);
  }

  // what was compiled again, from the cache
  {
    std::string log[2];
    size_t tiers[2], cached[2], conts[2];
    for (int k = 0; k < 2; k++) {
      PathbJit *j = context(0, argv[1]);
      bool same = true;
      for (int n = 0; n < 3; n++) same = same && sym<Fn>(j, "runa")(N) == wanta && sym<Fn>(j, "runb")(N) == wantb;
      check(same, k ? "a second context with a cache gives the same" : "a context with an empty cache");
      tiers[k] = stat(j, 0), cached[k] = pathb_jit_tier_cached(j), conts[k] = osr(j, 0);
      log[k] = std::to_string(stat(j, 1)) + " " + std::to_string(stat(j, 2));
      check(update(j, scale(9)) > 0 && sym<Fn>(j, "runa")(N) == wanta9, "(new code for what is inlined: known from the cache's file as well)");
      pathb_jit_free(j);
    }
    check(!cached[0] && tiers[0] == tiers[1] && conts[0] == conts[1] && cached[1] == tiers[1] + conts[1] && log[0] == log[1], "all of the second one's came from there, with what was inlined in it");
    // another size, and another function changed, is other code
    PathbJit *j = context(2, argv[1]);
    sym<Fn>(j, "runa")(3);
    check(pathb_jit_tier(j, "runa", 24) > 0 && pathb_jit_tier(j, "runa", 0) > 0 && sym<Fn>(j, "runa")(N) == wanta, "another size");
    const size_t c0 = pathb_jit_tier_cached(j);
    check(pathb_jit_tier(j, "runa", 24) > 0 && pathb_jit_tier_cached(j) == c0 + 1, "(the same again: from the cache)");
    check(update(j, scale(9)) > 0 && pathb_jit_tier(j, "runa", 24) > 0 && pathb_jit_tier_cached(j) == c0 + 1 && sym<Fn>(j, "runa")(N) == wanta9, "a function that has other code now is not inlined from there");
    pathb_jit_free(j);
  }

  {
    PathbJit *j = context(-1);
    check(pathb_jit_auto(j, 0) < 0 && strstr(pathb_jit_error(j), "after a unit"), "after a unit it is refused");
    pathb_jit_free(j);
  }
  pathb_jit_free(plain);
  // the process ends while the library's thread may be at work
  PathbJit *j = context(1);
  check(sym<Fn>(j, "runa")(N) == wanta, "a context that is not freed");
  return check.failed != 0;
}
