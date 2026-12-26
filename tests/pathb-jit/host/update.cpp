// Units after the link (pathb_jit_update): new code for a function that has a slot, units that are removed again, and memory that does not grow.
//   update KERNELS.ssa [CACHE]
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>
#include "host.h"

static long resident() {
  long all = 0, r = 0;
  std::ifstream("/proc/self/statm") >> all >> r;
  return r * 4;   // KB
}

static const char base[] = R"(
export
data $tab = { l $f, l 0 }
export
function l $f(l %x) {
@start
	%r =l add %x, 1
	ret %r
}
export
function l $caller(l %x) {
@start
	%a =l call $f(l %x)
	%r =l mul %a, 2
	ret %r
}
export
function l $tail(l %x) {
@start
	%r =l call $f(l %x)
	ret %r
}
export
function l $addr() {
@start
	ret $f
}
export
function l $table(l %x) {
@start
	%p =l loadl $tab
	%r =l call %p(l %x)
	ret %r
}
function l $own(l %x) {
@start
	%r =l add %x, 7
	ret %r
}
export
function l $viaown(l %x) {
@start
	%r =l call $own(l %x)
	ret %r
}
export
function l $during(l %x) {
@start
	%a =l call $host_update(l %x)
	%r =l add %a, 1000
	ret %r
}
export
function l $sum(l %n) {
@start
	jnz %n, @more, @done
@more
	%m =l sub %n, 1
	%a =l call $sum(l %m)
	%r =l add %a, %n
	ret %r
@done
	ret 0
}
export
function l $spin(l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%v =l call $f(l 0)
	%s1 =l add %s, %v
	%i1 =l add %i, 1
	%c =w csltl %i1, %n
	jnz %c, @loop, @done
@done
	ret %s1
}
)";

static std::string f_plus(long k, const char *more = "") {
  return "export\nfunction l $f(l %x) {\n@start\n\t%r =l add %x, " + std::to_string(k) + "\n\tret %r\n}\n" + more;
}

static PathbJit *ctx;
extern "C" long host_update(long x) {   // called by $during: new code for the function that is running
  const std::string il = "export\nfunction l $during(l %x) {\n@start\n\tret 5\n}\n";
  return pathb_jit_update(ctx, "during2", il.data(), il.size()) > 0 ? x : -1;
}

static int update(PathbJit *j, const std::string &il, const char *name = "more") { return pathb_jit_update(j, name, il.data(), il.size()); }
static bool says(PathbJit *j, const char *what) { return strstr(pathb_jit_error(j), what) != nullptr; }

static PathbJit *with_slots(const std::string &il, const char *cache = nullptr) {
  PathbJit *j = pathb_jit_new();
  if (cache) pathb_jit_cache(j, cache);
  pathb_jit_slots(j, 1);
  if (pathb_jit_add_il(j, "base", il.data(), il.size()) || pathb_jit_link(j)) fprintf(stderr, "%s\n", pathb_jit_error(j)), exit(3);
  pathb_jit_init(j);
  return j;
}

int main(int argc, char **argv) {
  Checks check;
  typedef long Fn(long);
  {
    PathbJit *j = ctx = with_slots(base);
    Fn *f = sym<Fn>(j, "f"), *caller = sym<Fn>(j, "caller"), *tail = sym<Fn>(j, "tail"), *table = sym<Fn>(j, "table");
    long (*addr)() = sym<long()>(j, "addr");
    check(f(1) == 2 && caller(1) == 4 && tail(1) == 2 && table(1) == 2, "before the update");
    check((Fn *)addr() == f && *sym<Fn *>(j, "tab") == f, "a function with a slot has one address");
    const int u1 = update(j, f_plus(10));
    check(u1 == 1, "new code for $f");
    check(f(1) == 11, "the host's pointer runs the new code");
    check(caller(1) == 22 && tail(1) == 11, "the earlier unit's calls, a tail call too, run it");
    check(table(1) == 11 && ((Fn *)addr())(1) == 11, "a pointer in data, and one that code takes");
    check(sym<Fn>(j, "f") == f && (Fn *)addr() == f, "the address is the one before");
    check(pathb_jit_remove(j, u1) == -1 && says(j, "current code of f"), "the unit with the current code stays");
    check(pathb_jit_collect(j) == 0 && pathb_jit_units(j, nullptr) == 1, "and is not collected");
    const int u2 = update(j, f_plus(20));
    check(u2 == 2 && f(1) == 21 && caller(1) == 42, "new code again");
    check(pathb_jit_collect(j) == 1 && pathb_jit_units(j, nullptr) == 1 && f(1) == 21, "the unit that it replaced is collected");
    // a frame that is in the old code stays there
    Fn *during = sym<Fn>(j, "during");
    check(during(3) == 1003, "the frame that was replaced meanwhile ends in the old code");
    check(during(3) == 5, "the next call runs the new");
    // a function that is not exported has no slot: a unit's own one of that name is its own
    const int u3 = update(j, "function l $own(l %x) {\n@start\n\tret 1\n}\nexport\nfunction l $useown(l %x) {\n@start\n\t%r =l call $own(l %x)\n\tret %r\n}\n");
    check(u3 > 0 && sym<Fn>(j, "viaown")(1) == 8 && sym<Fn>(j, "useown")(1) == 1, "a unit's own function of the same name");
    // a unit that names what a later unit exports
    const int u4 = update(j, "export\nfunction l $twice(l %x) {\n@start\n\t%a =l call $useown(l %x)\n\t%b =l call $f(l %a)\n\tret %b\n}\n");
    check(u4 > 0 && sym<Fn>(j, "twice")(0) == 21, "a unit that calls the earlier ones");
    check(pathb_jit_remove(j, u3) == -1 && says(j, "uses what it defines"), "a unit that another one uses stays");
    check(pathb_jit_remove(j, u4) == 0 && !pathb_jit_sym(j, "twice"), "a unit is removed, and its names with it");
    check(pathb_jit_remove(j, u4) == -1 && pathb_jit_remove(j, u3) == 0 && !pathb_jit_sym(j, "useown"), "then the one that it used");
    // new code that calls itself, and a function that the same unit adds
    Fn *sum = sym<Fn>(j, "sum");
    const int u5 = update(j, "export\nfunction l $sum(l %n) {\n@start\n\tjnz %n, @more, @done\n@more\n\t%m =l sub %n, 1\n\t%a =l call $sum(l %m)\n\t%b =l call $sq(l %n)\n"
                             "\t%r =l add %a, %b\n\tret %r\n@done\n\tret 0\n}\nexport\nfunction l $sq(l %x) {\n@start\n\t%r =l mul %x, %x\n\tret %r\n}\n");
    check(sum(4) == 10 || u5 < 0 ? false : sum(4) == 30, "new code that calls itself and a function of its unit");
    const int u6 = update(j, "export\nfunction l $sq(l %x) {\n@start\n\tret 1\n}\n");
    check(u6 > 0 && sum(4) == 4 && pathb_jit_collect(j) == 0, "which gets new code in turn");
    // what is refused
    check(update(j, "export\ndata $tab = { l 1 }\n") == -1 && says(j, "tab is defined by an earlier unit"), "data of an earlier unit is not replaced");
    check(update(j, "export\nfunction l $f(l %x) {\n@start\n\t%r =l call $nowhere(l %x)\n\tret %r\n}\n") == -1 && says(j, "nowhere") && f(1) == 21,
          "a unit that fails changes nothing");
    check(update(j, "export\nfunction l $f(l %x {\n") == -1 && f(1) == 21, "nor one that is not IL");
    pathb_jit_free(j);
  }
  {   // without slots
    PathbJit *j = jit_of(base, "base");
    Fn *f = sym<Fn>(j, "f");
    check(update(j, f_plus(10)) == -1 && says(j, "without a slot"), "without pathb_jit_slots a function is not replaced");
    check(update(j, "export\nfunction l $g(l %x) {\n@start\n\t%a =l call $f(l %x)\n\t%r =l add %a, 100\n\tret %r\n}\n") == 1 && sym<Fn>(j, "g")(1) == 102 && f(1) == 2,
          "but a unit is added");
    check(pathb_jit_remove(j, 1) == 0 && pathb_jit_units(j, nullptr) == 0, "and removed");
    pathb_jit_free(j);
  }
  {   // thousands of versions: memory does not grow
    PathbJit *j = with_slots(base);
    Fn *f = sym<Fn>(j, "f");
    size_t bytes0 = 0, bytes = 0;
    bool ok = true;
    auto rounds = [&](int from, int to) {
      for (int k = from; k < to; k++) {
        ok = ok && update(j, f_plus(k, "data $buf = { z 4096 }\n")) > 0 && f(1) == 1 + k;
        if (k % 8 == 7) pathb_jit_collect(j);
      }
      pathb_jit_collect(j);
    };
    rounds(0, 500);
    pathb_jit_units(j, &bytes0);
    const long before = resident();
    rounds(500, 4500);
    const long grew = resident() - before;
    check(ok && pathb_jit_units(j, &bytes) == 1 && bytes == bytes0, "4500 versions of a function, one after another");
    check(grew < 3000, ("their memory is freed: " + std::to_string(grew) + " KB more").c_str());
    pathb_jit_free(j);
  }
  {   // threads that call a function while it gets new code
    PathbJit *j = with_slots(base);
    Fn *spin = sym<Fn>(j, "spin");
    std::atomic<bool> stop{false};
    std::atomic<long> wrong{0}, calls{0};
    std::vector<std::thread> th;
    for (int t = 0; t < 3; t++)
      th.emplace_back([&] {
        while (!stop) {
          const long s = spin(1000);   // each call of $f gives one of the versions' numbers: 1, or 100 to 399
          wrong += !(s >= 1000 && s <= 399000);
          calls++;
        }
      });
    bool ok = true;
    for (int k = 100; k < 400; k++) {
      ok = ok && update(j, f_plus(k)) > 0;
      if (k % 16 == 0) std::this_thread::yield();   // (nothing is collected: a thread may be in any of them)
    }
    while (calls < 20) std::this_thread::yield();
    stop = true;
    for (auto &x : th) x.join();
    check(ok && !wrong && spin(10) == 3990, "three threads call a function that gets new code 300 times");
    check(pathb_jit_collect(j) == 299, "the old versions are collected when the threads are done");
    pathb_jit_free(j);
  }
  if (argc > 2) {   // the code cache: a unit after the link is kept as well, and code with slots is not code without
    const std::string il = slurp(argv[1]);
    int cached = 0;
    PathbJit *a = jit_of(il, "kernels", argv[2]);
    PathbJit *b = with_slots(il, argv[2]);
    pathb_jit_functions(b, &cached);
    check(!cached, "the cache has code with slots under another key");
    PathbJit *c = with_slots(il, argv[2]);
    pathb_jit_functions(c, &cached);
    check(cached && sym<Fn>(c, "kfib")(15) == 610, "and gives it back");
    for (PathbJit *j : {a, b, c}) pathb_jit_free(j);
  }
  return check.failed != 0;
}
