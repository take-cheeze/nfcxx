// The units' IL to objects: tools/pathb-cg to assembly, tools/qbe-as to the bytes. A unit is cut into parts, which several threads read and
// compile; each part is an object of its own, which names what is in the others (load.cpp puts them together).
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <unordered_set>

#include "../pathb-cg/alloc.h"
#include "../pathb-cg/ir.h"
#include "../qbe-as/libqbe-as.h"
#include "jit.h"

#if defined __APPLE__
#include <crt_externs.h>
#define environ (*_NSGetEnviron())   // (a dynamic library has not the name)
#else
extern "C" char **environ;
#endif

namespace pjit {

namespace {

std::string place(const Unit &u, const char *at) {
  long line = 1 + std::count(u.text.data(), at, '\n');
  return u.name + ":" + std::to_string(line) + ": ";
}

void options(cg::Options &o) {
#if defined __aarch64__
  o.arch = cg::A64;
#elif defined __riscv
  o.arch = cg::R64;
#endif
#if defined PATHB_JIT_MACHO
  o.apple = o.plain = true;
#endif
}

// Where the temporaries of block B are defined, after instructions were put into it.
void defs(cg::Fn &f, int32_t b) {
  std::vector<cg::Ins> &v = f.blk[b].ins;
  for (size_t n = 0; n < v.size(); n++)
    if (cg::Ref t = v[n].to; t > 0 && v[n].op != cg::Nop) f.tmp[t].blk = b, f.tmp[t].ins = (int32_t)n;
}

// ---- thread-local data: its address is a call's result (tls.cpp), one per variable, where all uses are after it

void thread_locals(cg::Module &m, cg::Fn &f) {
  using namespace cg;
  for (size_t c = 0, n = f.con.size(); c < n; c++) {
    if (!f.con[c].thread) continue;
    const Con k = f.con[c];
    const Ref r = ~(Ref)c;
    int32_t at = -1;   // the block that dominates the uses
    auto up = [&](int32_t b) {
      for (; at >= 0 && at != b;) {
        int32_t &x = f.blk[at].rpo > f.blk[b].rpo ? at : b;
        x = f.blk[x].idom;
      }
      at = b;
    };
    Ref to = 0;
    auto uses = [&](auto fn) {
      for (int32_t b : f.order) {
        Blk &k = f.blk[b];
        for (Phi &p : k.phi)
          for (size_t i = 0; i < p.arg.size(); i++) fn(p.arg[i], p.blk[i]);
        for (Ins &i : k.ins) {
          fn(i.a, b), fn(i.b, b);
          if (i.op == Call) {
            CallInfo &c = f.calls[i.aux];
            fn(c.env, b);
            for (Arg &a : c.args) fn(a.r, b);
          } else if (i.op == Select || i.op == Maskstore)
            fn(i.aux, b);
        }
        fn(k.jarg, b);
      }
    };
    uses([&](Ref &x, int32_t b) {
      if (x == r) up(b);
    });
    if (at < 0) continue;
    while (f.blk[at].depth || f.blk[at].pad >= 0) at = f.blk[at].idom;
    to = f.newtmp(L);
    const Ref base = k.v ? f.newtmp(L) : to;
    uses([&](Ref &x, int32_t) {
      if (x == r) x = to;
    });
    auto symbol = [&](std::string_view s) {
      Con c;
      c.sym = m.sym(s);
      c.ext = true;
      return f.addcon(c);
    };
    const std::string s = m.syms[(size_t)k.sym];
    CallInfo ci;
    ci.eh = EhNever;
    ci.args.push_back({L, -1, symbol(s[0] == '"' ? "\"__pathb_jit_tls." + s.substr(1) : "__pathb_jit_tls." + s)});
    Ins i[2];
    i[0].op = Call, i[0].cls = L, i[0].to = base, i[0].a = symbol("__pathb_jit_tls_get"), i[0].aux = (int32_t)f.calls.size();
    f.calls.push_back(std::move(ci));
    i[1].op = Add, i[1].cls = L, i[1].to = to, i[1].a = base, i[1].b = f.number(k.v);
    std::vector<Ins> &v = f.blk[at].ins;
    v.insert(v.begin(), i, i + (k.v ? 2 : 1));
    defs(f, at);
    f.leaf = false;
  }
}

// ---- the profile (pathb_jit_profile): a function counts down its entries and the ends of its loops, and remembers what its indirect calls called

// The function's record is data of the unit, `__pathb_jit_prof.NAME`: the count, the context's profile (the loader has its address), the number of
// sites, a spare word, and two words a site: the last callee and how many times it was not the one before. RECORDS gets its IL.
//
// The entry block begins with
//     count = count - 1; if (count <= 0) __pathb_jit_hot(record)
// behind its allocs, which have to stay there. The call is in a block of its own, so the block is cut in two. With cfg.loops a block that
// jumps back (to one that is on the way to it from the entry: each loop has such a jump) ends with count = count - 1.
void profile(cg::Module &m, cg::Fn &f, const Config &cfg, std::string &records) {
  using namespace cg;
  const std::string name = f.name[0] == '"' ? "\"__pathb_jit_prof." + f.name.substr(1) : "__pathb_jit_prof." + f.name;
  OsrPlan plan;   // (of the function as it was read: pathb_jit_osr makes the continuation of that)
  bool osr = cfg.osr && cfg.loops && !osr_plan(m, f, plan);
  Con rec;
  rec.sym = m.sym(name);
  auto field = [&](int64_t off) {
    Con c = rec;
    c.v = off;
    return f.addcon(c);
  };
  auto ins = [&](std::vector<Ins> &v, uint8_t op, uint8_t cls, Ref a, Ref b) {
    Ins i;
    i.op = op, i.cls = cls, i.a = a, i.b = b, i.size = op == Load || op == Store ? 8 : 0;
    if (op != Store) i.to = f.newtmp(cls);
    v.push_back(i);
    return i.to;
  };
  // the sites: the first of the function's calls of a temporary
  int64_t sites = 0;
  for (size_t at = 0, n = f.blk.size(); at < n && cfg.sites; at++) {
    std::vector<Ins> v;
    for (const Ins &i : f.blk[at].ins) {
      if (i.op == Call && i.a > 0 && sites < MaxSites) {
        const Ref was = field(32 + 16 * sites), changes = field(40 + 16 * sites);
        sites++;
        const Ref old = ins(v, Load, L, was, 0), ne = ins(v, Cmp, L, old, i.a);
        v.back().cc = CcNE, v.back().acls = L;
        const Ref n0 = ins(v, Load, L, changes, 0), n1 = ins(v, Add, L, n0, ne);
        ins(v, Store, L, n1, changes);
        ins(v, Store, L, i.a, was);
      }
      v.push_back(i);
    }
    if (v.size() != f.blk[at].ins.size()) f.blk[at].ins = std::move(v), defs(f, (int32_t)at);
  }
  // the ends of loops: the count only, as a call there would have every value of the loop live across it
  const size_t n = f.blk.size();
  std::vector<char> back(n, 0), head(n, 0);
  if (cfg.loops) loop_ends(f, back, head);
  bool plain = true;
  for (const Param &q : f.params) plain = plain && q.cls <= D && f.tmp[q.r].cls == q.cls;   // (not: a vector; a temporary that is a w and an l)
  // In a function with loops the count is a temporary from the entry on, which a loop's end takes one from and a return writes back: the count in
  // memory would be a load and a store that each round waits for (a loop of five instructions took four times as long). What the function's
  // calls and other threads count meanwhile is lost then; the count only has to run out some time.
  Ref count = 0;
  if (plain && std::find(back.begin(), back.end(), 1) != back.end()) count = f.newtmp(L), f.again.push_back(count);
  osr = osr && count;
  for (size_t at = 0; at < n; at++) {
    Blk &b = f.blk[at];
    std::vector<Ins> v;
    if (back[at] && osr) {   // (counted where the round starts, below)
    } else if (back[at] && count) {
      Ins i;
      i.op = Sub, i.cls = L, i.to = count, i.a = count, i.b = f.number(1);
      v.push_back(i);
    } else if (back[at]) {
      const Ref c0 = ins(v, Load, L, field(0), 0), c1 = ins(v, Sub, L, c0, f.number(1));
      ins(v, Store, L, c1, field(0));
    } else if (b.jt == Jret && count)
      ins(v, Store, L, count, field(0));
    if (v.empty()) continue;
    // (a call that a landing pad may follow stays the last one, and so does one that the return may make a jump of)
    b.ins.insert(b.ins.end() - ((b.eh >= 0 || b.jt == Jret) && !b.ins.empty() && b.ins.back().op == Call), v.begin(), v.end());
    defs(f, (int32_t)at);
  }
  // The entry. The parameters are put into the frame for the call and read again behind it, so that none of them needs a register that a
  // call keeps.
  if (plain) {
    const int32_t hot = (int32_t)n, then = hot + 1;
    f.blk.resize(n + 2);
    Blk &b = f.blk[0], &h = f.blk[hot], &r = f.blk[then];
    size_t k = 0;
    while (k < b.ins.size() && b.ins[k].op == Alloc) k++;
    r.ins.assign(b.ins.begin() + (long)k, b.ins.end());
    b.ins.resize(k);
    r.jt = b.jt, r.jarg = b.jarg, r.loc = b.loc, r.s1 = b.s1, r.s2 = b.s2, r.tab = std::move(b.tab), r.eh = b.eh;
    for (Blk &x : f.blk)
      for (Phi &ph : x.phi)
        for (int32_t &from : ph.blk)
          if (from == 0) from = then;
    // A parameter arrives under another name: the function's own name of it is defined here, and again behind the call.
    std::vector<Ref> own;
    for (Param &q : f.params) {
      own.push_back(q.r);
      q.r = f.newtmp(f.tmp[q.r].cls);
      f.tmp[q.r].blk = 0;
      if (std::find(f.again.begin(), f.again.end(), own.back()) == f.again.end()) f.again.push_back(own.back());
    }
    Ref area = 0;
    if (!f.params.empty()) {
      area = ins(b.ins, Alloc, L, f.number(8 * (int64_t)f.params.size()), 0);
      b.ins.back().size = 8;
    }
    const Ref c0 = ins(b.ins, Load, L, field(0), 0), c1 = ins(b.ins, Sub, L, c0, f.number(1));
    ins(b.ins, Store, L, c1, field(0));
    const Ref more = ins(b.ins, Cmp, W, c1, f.number(0));
    b.ins.back().cc = CcG, b.ins.back().acls = L;
    if (count) {
      Ins i;
      i.op = Copy, i.cls = L, i.to = count, i.a = c1;
      b.ins.push_back(i);
    }
    for (size_t q = 0; q < own.size(); q++) {
      Ins i;
      i.op = Copy, i.cls = f.tmp[own[q]].cls, i.to = own[q], i.a = f.params[q].r;
      b.ins.push_back(i);
    }
    b.jt = Jnz, b.jarg = more, b.s1 = then, b.s2 = hot, b.tab.clear(), b.eh = -1;
    std::vector<Ref> place;
    for (size_t q = 0; q < f.params.size(); q++) {
      const uint8_t c = f.tmp[f.params[q].r].cls;
      place.push_back(q ? ins(h.ins, Add, L, area, f.number(8 * (int64_t)q)) : area);
      ins(h.ins, Store, c, f.params[q].r, place[q]);
      h.ins.back().size = c == W || c == S ? 4 : 8;
    }
    CallInfo ci;
    ci.eh = EhNever;
    ci.args.push_back({L, -1, field(0)});
    if (area) ci.args.push_back({L, -1, area});   // (its address is known outside, so the optimizer leaves the stores and loads)
    Con fn;
    fn.sym = m.sym("__pathb_jit_hot");
    fn.ext = true;
    Ins call;
    call.op = Call, call.cls = W, call.a = f.addcon(fn), call.aux = (int32_t)f.calls.size();
    f.calls.push_back(std::move(ci));
    h.ins.push_back(call);
    for (size_t q = 0; q < f.params.size(); q++) {
      const uint8_t c = f.tmp[f.params[q].r].cls;
      Ins i;
      i.op = Load, i.cls = c, i.to = own[q], i.a = place[q], i.size = c == W || c == S ? 4 : 8;
      h.ins.push_back(i);
    }
    if (count) {
      Ins i;
      i.op = Load, i.cls = L, i.size = 8, i.to = count, i.a = field(0);
      h.ins.push_back(i);
    }
    h.jt = Jjmp, h.s1 = then, h.cold = true;
    f.leaf = false;
    defs(f, 0), defs(f, hot), defs(f, then);
  }
  // pathb_jit_osr. A block that a jump goes back to begins, behind its phis, with
  //     count = count - 1; if (count == 0) { buffer = the live temporaries; code = __pathb_jit_osr(record, block);
  //                                          if (code) return code(buffer); the live temporaries = buffer; count = the record's }
  // The temporaries are read again behind the call, as the parameters are at the entry: none of them is live across it, so the loop keeps its
  // registers. The call of the continuation is one block for all loops of the function.
  if (osr) {
    size_t most = 1;
    for (size_t k = 0; k < plan.heads.size(); k++)
      if (plan.can[k]) most = std::max(most, plan.live[k].size());
    Ins room;
    room.op = Alloc, room.cls = L, room.size = 8, room.to = f.newtmp(L), room.a = f.number(8 * (int64_t)most);
    {
      std::vector<Ins> &v = f.blk[0].ins;
      size_t k = 0;
      while (k < v.size() && v[k].op == Alloc) k++;
      v.insert(v.begin() + (long)k, room);
    }
    const Ref buf = room.to, code = f.newtmp(L);
    f.again.push_back(code);
    Con fn;
    fn.sym = m.sym("__pathb_jit_osr");
    fn.ext = true;
    const Ref helper = f.addcon(fn);
    int32_t go = -1;
    for (size_t k = 0; k < plan.heads.size(); k++) {
      const int32_t h = plan.heads[k];
      if (f.blk[h].pad >= 0) continue;   // (a loop of exceptions: it does not count)
      const int32_t rest = cut(f, h, 0);
      {
        Ins i;
        i.op = Sub, i.cls = L, i.to = count, i.a = count, i.b = f.number(1);
        f.blk[h].ins.push_back(i);
      }
      if (!plan.can[k]) continue;
      const int32_t cold = (int32_t)f.blk.size(), again = cold + 1;
      f.blk.resize(f.blk.size() + (go < 0 ? 3 : 2));
      if (go < 0) go = again + 1;
      Blk &b = f.blk[h], &c = f.blk[cold], &a = f.blk[again];
      // (a test for 0, which the subtraction's flags have: the count is above 0 before it, as the entry sees to)
      const Ref more = ins(b.ins, Cmp, W, count, f.number(0));
      b.ins.back().cc = CcNE, b.ins.back().acls = L;
      b.jt = Jnz, b.jarg = more, b.s1 = rest, b.s2 = cold;
      std::vector<Ref> place;
      for (size_t t = 0; t < plan.live[k].size(); t++) {
        const uint8_t cl = f.tmp[plan.live[k][t]].cls;
        place.push_back(t ? ins(c.ins, Add, L, buf, f.number(8 * (int64_t)t)) : buf);
        ins(c.ins, Store, cl, plan.live[k][t], place[t]);
        c.ins.back().size = cl == W || cl == S ? 4 : 8;
      }
      CallInfo ci;
      ci.eh = EhNever;
      ci.args.push_back({L, -1, field(0)});
      ci.args.push_back({L, -1, f.number(h)});
      Ins call;
      call.op = Call, call.cls = L, call.to = code, call.a = helper, call.aux = (int32_t)f.calls.size();
      f.calls.push_back(std::move(ci));
      c.ins.push_back(call);
      const Ref any = ins(c.ins, Cmp, W, code, f.number(0));
      c.ins.back().cc = CcNE, c.ins.back().acls = L;
      c.jt = Jnz, c.jarg = any, c.s1 = go, c.s2 = again, c.rare = true;
      for (size_t t = 0; t < plan.live[k].size(); t++) {
        const Ref r = plan.live[k][t];
        const uint8_t cl = f.tmp[r].cls;
        Ins i;
        i.op = Load, i.cls = cl, i.to = r, i.a = place[t], i.size = cl == W || cl == S ? 4 : 8;
        a.ins.push_back(i);
        if (std::find(f.again.begin(), f.again.end(), r) == f.again.end()) f.again.push_back(r);
      }
      {
        Ins i;
        i.op = Load, i.cls = L, i.size = 8, i.to = count, i.a = field(0);
        a.ins.push_back(i);
      }
      a.jt = Jjmp, a.s1 = rest, a.rare = true;
    }
    if (go >= 0) {
      Blk &g = f.blk[go];
      CallInfo ci;
      ci.args.push_back({L, -1, buf});
      Ins call;
      call.op = Call, call.cls = f.ret == None ? (uint8_t)W : f.ret, call.to = f.ret == None ? 0 : f.newtmp(f.ret), call.a = code, call.aux = (int32_t)f.calls.size();
      f.calls.push_back(std::move(ci));
      g.ins.push_back(call);
      g.jt = Jret, g.jarg = call.to, g.rare = true;
    }
    redefine(f);
  }
  records += "data $" + name + " = align 8 { l " + std::to_string(cfg.profile) + ", l $__pathb_jit_profile, l " + std::to_string(sites) + ", l 0";
  if (sites) records += ", z " + std::to_string(16 * sites);
  records += " }\n";
}

// ---- calls of the unit's functions that have a slot (pathb_jit_slots): the call reads the slot, which saves the stub's jump

template <class F> void slot_calls(cg::Module &m, cg::Fn &f, F slotted) {
  using namespace cg;
  for (size_t at = 0; at < f.blk.size(); at++) {
    Blk &b = f.blk[at];
    const size_t before = b.ins.size();
    for (size_t k = 0; k < b.ins.size(); k++) {
      if (b.ins[k].op != Call || b.ins[k].a >= 0) continue;
      const Con c = f.con[~b.ins[k].a];
      if (c.sym < 0 || c.v || c.thread || !slotted(m.syms[(size_t)c.sym])) continue;
      const std::string s = m.syms[(size_t)c.sym];
      Con slot;
      slot.sym = m.sym(s[0] == '"' ? "\"__pathb_jit_slot." + s.substr(1) : "__pathb_jit_slot." + s);
      Ins l;
      l.op = Load, l.cls = L, l.size = 8, l.to = f.newtmp(L), l.a = f.addcon(slot), l.loc = b.ins[k].loc;
      b.ins[k].a = l.to;
      b.ins.insert(b.ins.begin() + (long)k++, l);
    }
    if (b.ins.size() != before) defs(f, (int32_t)at);
  }
}

// ---- the assembler

// $CC's, for what qbe-as refuses (rare: inline asm only). PATHB_JIT_AS=cc: always.
bool cc(const std::string &text, std::string &obj, std::string &why) {
  const char *t = getenv("TMPDIR");
  std::string dir = std::string(t && *t ? t : "/tmp") + "/pathb-jit-XXXXXX";
  if (!mkdtemp(&dir[0])) return why = "no temporary directory", false;
  const std::string src = dir + "/a.s", to = dir + "/a.o", err = dir + "/err";
  auto slurp = [](const std::string &p, std::string &s) {
    FILE *f = fopen(p.c_str(), "rb");
    if (!f) return false;
    char b[4096];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
    return fclose(f) == 0;
  };
  bool ok = false;
  if (FILE *f = fopen(src.c_str(), "wb")) {
    ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = !fclose(f) && ok;
  }
#if defined __riscv
  std::string cmd = "exec ${CC:-cc} -mno-relax -c -o \"$1\" \"$2\" 2> \"$3\"";
#elif defined __APPLE__   // (no frames that only the linker's table has)
  std::string cmd = "exec ${CC:-cc} -femit-dwarf-unwind=always -c -o \"$1\" \"$2\" 2> \"$3\"";
#else
  std::string cmd = "exec ${CC:-cc} -c -o \"$1\" \"$2\" 2> \"$3\"";   // ($CC may be several words)
#endif
  char *argv[] = {(char *)"sh", (char *)"-c", &cmd[0], (char *)"sh", (char *)to.c_str(), (char *)src.c_str(), (char *)err.c_str(), nullptr};
  pid_t pid;
  int st = -1;
  ok = ok && !posix_spawn(&pid, "/bin/sh", nullptr, nullptr, argv, environ);
  if (ok) {
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    ok = st == 0 && slurp(to, obj);
  }
  if (!ok) why.clear(), slurp(err, why), why = why.substr(0, why.find_last_not_of('\n') + 1);
  for (const std::string *p : {&src, &to, &err}) unlink(p->c_str());
  rmdir(dir.c_str());
  return ok;
}

std::string assemble(const std::string &text, const std::string &name, bool asm_) {
  const char *as = asm_ ? getenv("PATHB_JIT_AS") : nullptr, *dbg = asm_ ? getenv("PATHB_JIT_DEBUG") : nullptr;
  char why[512] = "PATHB_JIT_AS";
  size_t n = 0;
  if (!as || strcmp(as, "cc")) {
    if (unsigned char *b = qbe_as_object(text.data(), text.size(), name.c_str(), &n, why, sizeof why)) {
      std::string s((char *)b, n);
      free(b);
      if (dbg && *dbg) fprintf(stderr, "pathb-jit: inline asm: qbe-as\n");
      return s;
    }
    if (!asm_) throw Failed(why);
  }
  if (dbg && *dbg) fprintf(stderr, "pathb-jit: inline asm: cc: %s\n", why);
  std::string s, e;
  if (!cc(text, s, e)) throw Failed(name + ": the assembler failed: " + (e.empty() ? why : e));
  return s;
}

// ---- the division of the work

// The definitions of a unit, as pieces of its text, each read by itself: a type or the name of a source file (all threads read those), data, or a
// function. What this does not understand is one piece up to the end; cg::next_function has the messages.
struct Item {
  enum Kind : uint8_t { Common, Data, Function } kind;
  std::string_view text;
};
struct Scan {
  std::vector<Item> items;
  std::unordered_set<std::string_view> names;   // of what is defined
  std::unordered_set<std::string_view> exported;   // of those the exported functions
  std::unordered_map<std::string_view, size_t> functions;   // where in items each function is
  bool slotted(std::string_view name, const Config &cfg) const { return cfg.slots && (exported.count(name) || (cfg.all && functions.count(name))); }
};
void scan(std::string_view t, Scan &s) {
  const char *p = t.data(), *const e = p + t.size();
  auto quoted = [&] {   // over a string
    for (p++; p < e && *p != '"'; p++)
      if (*p == '\\') p++;
    p = p < e ? p + 1 : e;
  };
  auto comment = [&] {
    p = (const char *)memchr(p, '\n', (size_t)(e - p));
    if (!p) p = e;
  };
  auto blanks = [&] {
    for (; p < e; p++)
      if (*p == '#') {
        if (comment(), p == e) return;
      } else if (*p != ' ' && *p != '\t' && *p != '\n')
        return;
  };
  auto word = [&] {
    const char *b = p;
    while (p < e && ((unsigned char)*p > ' ' && *p != '"' && *p != '(' && *p != '=' && *p != '{' && *p != ',')) p++;
    return std::string_view(b, (size_t)(p - b));
  };
  for (;;) {
    blanks();
    if (p >= e) return;
    const char *at = p;
    Item::Kind k = Item::Common;
    bool exported = false;
    std::string_view function;
    for (;;) {
      blanks();
      if (p < e && *p == '"') {   // a section's name or flags
        quoted();
        continue;
      }
      std::string_view w = word();
      if (w == "function") k = Item::Function;
      else if (w == "data") k = Item::Data;
      else if (w == "export") {
        exported = true;
        continue;
      } else if (w == "thread" || w == "common" || w == "section") continue;
      else if (w == "dbgfile") {
        blanks();
        if (p < e) quoted();
      } else if (w != "type")
        return s.items.push_back({Item::Function, {at, (size_t)(e - at)}});
      else
        k = Item::Common;
      if (w == "type" || k != Item::Common) {
        while (p < e && *p != '$' && *p != ':' && *p != '#') p++;
        if (k == Item::Function && p < e && *p == ':') p = std::min(std::find(p, e, '$'), e);
        if (p < e && *p == '$') {
          const char *b = ++p;
          if (p < e && *p == '"') quoted();
          else word();
          s.names.insert({b, (size_t)(p - b)});
          if (exported && k == Item::Function) s.exported.insert({b, (size_t)(p - b)});
          if (k == Item::Function) function = {b, (size_t)(p - b)};
        }
        if (k == Item::Function) {   // its last line begins with }
          // (memchr: the C library's memmem takes several times as long for two bytes)
          const char *q = p;
          while ((q = (const char *)memchr(q, '\n', (size_t)(e - q))) && !(++q < e && *q == '}')) {}
          p = q && q < e ? q + 1 : e;
        } else
          for (int depth = 0; p < e;) {
            if (*p == '"') {
              quoted();
              continue;
            }
            if (*p == '#') {
              comment();
              continue;
            }
            const char c = *p++;
            depth += c == '{' ? 1 : c == '}' ? -1 : 0;
            if (c == '}' && depth <= 0) break;
          }
      }
      break;
    }
    if (!function.empty()) s.functions.emplace(function, s.items.size());
    s.items.push_back({k, {at, (size_t)(p - at)}});
  }
}

struct Part {
  uint32_t unit;
  size_t from, to;     // of the unit's pieces
  size_t functions = 0;
  Object o;
};

// The way of a unit's functions to an object: the passes, the assembly and the assembler.
struct Maker {
  const Unit &u;
  cg::Module m;
  cg::Input in;
  cg::Pool pool;
  std::string code, out, records;
  std::vector<std::string> refs;
  int labels = 0;
  bool vectors = false;
  bool webs = false;   // cg::MFn::webs for the functions: the code tests its counts in loops (pathb_jit_osr)
  size_t functions = 0;
  // Each stage goes over a batch of functions before the next one starts: the processor's caches keep a stage's code (it is a tenth faster).
  static constexpr size_t Batch = 48;
  struct One {
    const char *at;
    cg::Fn f;
    cg::MFn mf;
  };
  std::vector<One> b;

  explicit Maker(const Unit &unit) : u(unit) {
    options(m.opt);
    code.reserve(1 << 16);
    b.reserve(Batch + 1);   // (an MFn has the address of its Fn)
  }
  template <class F> void each(F stage) {
    for (One &x : b) try {
        stage(x);
      } catch (const cg::Error &e) {
        throw Failed(place(u, e.at ? e.at : x.at) + "$" + x.f.name + ": " + e.why);
      }
  }
  void finish() {
    each([&](One &x) {
      cg::build_cfg(x.f);
      cg::make_ssa(x.f);
      thread_locals(m, x.f);
      cg::vector_values(m, x.f);
      cg::promote(x.f, cg::L);
    });
    each([&](One &x) { cg::optimize(m, x.f); });
    each([&](One &x) {
      x.mf = cg::select(m, x.f, pool);
      x.mf.webs = webs;
    });
    each([&](One &x) {
      vectors = vectors || x.mf.vector;
      cg::allocate(x.mf);
    });
    each([&](One &x) { cg::emit(m, x.mf, code, labels, refs); });
    functions += b.size();
    b.clear();
  }
  // Config::all: a function that the unit does not export gets a symbol that its other objects can name, and no other unit.
  void hide(cg::Fn &f) {
    f.exported = true;
    code += m.opt.apple ? "\t.private_extern " : "\t.hidden ";
    if (m.opt.apple && f.name[0] != '"') code += '_';   // (as the emitter)
    code += f.name + "\n";
  }
  void add(const char *at, cg::Fn &&f) {
    b.push_back({at, std::move(f), {}});
    if (b.size() >= Batch) finish();
  }
  // The next function of the item TEXT, if there is one. Its data goes to the assembly.
  bool next(std::string_view text, bool first, cg::Fn &f) {
    if (first) in.text = text, in.at = 0;
    try {
      return cg::next_function(m, in, out, f);
    } catch (const cg::Error &e) {
      throw Failed(place(u, e.at ? e.at : in.text.data()) + e.why);
    }
  }
  std::string object() {
    finish();
    if (!records.empty()) {   // (data only: its assembly goes to OUT)
      cg::Input more;
      more.text = records;
      try {
        for (cg::Fn f; cg::next_function(m, more, out, f);) {}
      } catch (const cg::Error &e) {
        throw Failed(u.name + ": the profile's records: " + e.why);
      }
    }
    cg::emit_pool(pool, code, m.opt);
    std::string head;
    if (vectors) head = ".option arch, +v\n";
    for (size_t k = 0; k < in.files.size() && !m.opt.plain; k++) head += ".file " + std::to_string(k + 1) + " " + in.files[k] + "\n";
    for (const std::string &r : refs) cg::emit_ref(r, code, m.opt);
    if (!head.empty()) out.insert(0, head);
    out += code;
    code = std::string();
    if (const char *d = getenv("PATHB_JIT_DUMP"); d && *d) fprintf(stderr, "%s", out.c_str());
    return elf_of(assemble(out, u.name, false));
  }
};

void make(const Unit &u, const Scan &s, Part &p, const Config &cfg) {
  Maker k(u);
  k.webs = cfg.profile && cfg.loops && cfg.osr;
  const auto slotted = [&](std::string_view n) { return s.slotted(n, cfg); };
  std::vector<char> known;   // by symbol: 1 of the unit, 2 not
  for (size_t n = 0; n < p.to; n++) {
    if (n < p.from && s.items[n].kind != Item::Common) continue;
    bool first = true;
    for (cg::Fn f; k.next(s.items[n].text, first, f); first = false) {
      // What the unit does not define may be anywhere: its address is in a slot. With cfg.slots an exported function of the unit is like that:
      // its address is its stub's (load.cpp), which also a jump of a tail call has to go to (the assembler binds a jump to a name of its section).
      known.resize(k.m.syms.size());
      for (cg::Con &x : f.con) {
        if (x.sym < 0) continue;
        char &is = known[(size_t)x.sym];
        if (!is) is = !s.names.count(k.m.syms[(size_t)x.sym]) || s.slotted(k.m.syms[(size_t)x.sym], cfg) ? 2 : 1;
        x.ext = is == 2;
      }
      if (cfg.profile) profile(k.m, f, cfg, k.records);
      if (cfg.slotcalls) slot_calls(k.m, f, slotted);
      if (cfg.slots && cfg.all && !f.exported) k.hide(f);
      k.add(k.in.fn, std::move(f));
    }
  }
  p.o.unit = p.unit;
  p.o.elf = k.object();
  p.functions = k.functions;
}

}  // namespace

// ---- a function again, with what ran (pathb_jit_tier; inline.cpp has the two changes)

struct Source::Scanned : Scan {};

Source source(const Unit &u) {
  Source o;
  auto s = std::make_shared<Source::Scanned>();
  scan(u.text, *s);
  for (const std::string_view n : s->exported) o.exported.emplace_back(n[0] == '"' ? n.substr(1, n.size() - 2) : n);
  std::sort(o.exported.begin(), o.exported.end());
  const std::vector<Unit> one{u};
  Marks m;
  marks(one, m);
  for (const auto &w : m.weak) o.weak.emplace(std::string_view(u.text).substr((size_t)(w.first.data() - one[0].text.data()), w.first.size()), true);
  o.scan = std::move(s);
  o.digest = cache_digest(u.text);
  return o;
}

Object tier(const Unit &u, const Source &source, Tier &t, const Config &cfg) {
  const Scan &s = *source.scan;
  Maker k(u);
  for (const Item &i : s.items)
    if (i.kind == Item::Common) {
      bool first = true;
      for (cg::Fn none; k.next(i.text, first, none); first = false) {}
    }
  // A function of the unit by the name that its symbol has, or as the IL spells it.
  auto item = [&](const std::string &name) {
    auto it = s.functions.find(name);
    if (it == s.functions.end()) it = s.functions.find("\"" + name + "\"");
    return it;
  };
  // Everything that the function names is another unit's here: the loader finds it in the function's unit first.
  auto read = [&](size_t at, cg::Fn &f) {
    if (!k.next(s.items[at].text, true, f)) return false;
    for (cg::Con &x : f.con) x.ext = x.sym >= 0;
    return true;
  };
  const auto self = item(t.function);
  cg::Fn hot;
  if (self == s.functions.end() || !read(self->second, hot) || !(hot.exported || t.block >= 0 || cfg.all)) throw Failed(u.name + ": no exported function " + t.function);
  const cg::Fn first = hot;
  const bool selfok = inline_callee(k.m, first) && inline_size(first) <= t.size;
  std::unordered_map<size_t, std::unique_ptr<cg::Fn>> read_;   // by item; null: not one to inline
  auto symbol = [](const std::string &n) { return n.size() > 1 && n[0] == '"' ? n.substr(1, n.size() - 2) : n; };
  auto callee = [&](size_t at) -> const cg::Fn * {
    if (at == self->second) return selfok ? &first : nullptr;
    auto [it, fresh] = read_.emplace(at, nullptr);
    if (fresh) {
      auto f = std::make_unique<cg::Fn>();
      // (an exported function may have got other code since, or be one that another unit's definition stands for)
      if (read(at, *f) && (!f->exported || std::find(t.changed.begin(), t.changed.end(), symbol(f->name)) == t.changed.end()) && inline_callee(k.m, *f) && inline_size(*f) <= t.size) it->second = std::move(f);
    }
    return it->second.get();
  };
  size_t grown = 0;
  const size_t most = 16 * t.size;
  auto put = [&](int32_t b, size_t n, size_t at, const cg::Fn &c, std::vector<std::pair<int32_t, int32_t>> *made) {
    int32_t from = 0, to = 0;
    if (grown + inline_size(c) > most || !inline_call(hot, b, n, c, &from, &to)) return false;
    grown += inline_size(c);
    t.calls++;
    if (c.exported && at != self->second) {
      std::string name = symbol(c.name);
      if (std::find(t.inlined.begin(), t.inlined.end(), name) == t.inlined.end()) t.inlined.push_back(std::move(name));
    }
    if (made) made->emplace_back(from, to);
    return true;
  };
  // the calls of a temporary that the profile saw one callee of, in the profile's order; the last first, as a change leaves what is before it
  struct Site {
    int32_t b;
    size_t n, at;
  };
  std::vector<Site> sites;
  for (size_t b = 0, n = 0; b < hot.blk.size(); b++)
    for (size_t i = 0; i < hot.blk[b].ins.size(); i++)
      if (hot.blk[b].ins[i].op == cg::Call && hot.blk[b].ins[i].a > 0 && n < (size_t)MaxSites) {
        if (n < t.sites.size())
          for (const std::string &name : t.sites[n])
            if (const auto it = item(name); it != s.functions.end() && callee(it->second)) {
              sites.push_back({(int32_t)b, i, it->second});
              break;
            }
        n++;
      }
  // pathb_jit_osr: from here on the function is its continuation, whose entry is another block
  std::vector<char> reached(hot.blk.size(), 1);
  if (t.block >= 0) {
    if (hot.exported && cfg.slots && !t.self) throw Failed(u.name + ": " + t.function + " has other code now");
    OsrPlan plan;
    if (const char *why = osr_plan(k.m, hot, plan)) throw Failed(u.name + ": no continuation of " + t.function + ": " + why);
    const size_t at = (size_t)(std::find(plan.heads.begin(), plan.heads.end(), t.block) - plan.heads.begin());
    if (at >= plan.heads.size() || !plan.can[at]) throw Failed(u.name + ": no continuation of " + t.function + " at block " + std::to_string(t.block));
    osr_continuation(hot, plan, at);
    t.symbol = symbol(hot.name);
    sites.erase(std::remove_if(sites.begin(), sites.end(), [](const Site &x) { return x.b == 0; }), sites.end());
    // (what the new entry does not reach is not compiled: nothing is inlined there)
    std::fill(reached.begin(), reached.end(), 0);
    std::vector<int32_t> todo{0};
    reached[0] = 1;
    while (!todo.empty()) {
      const int32_t b = todo.back();
      todo.pop_back();
      hot.blk[(size_t)b].succs([&](int32_t to) {
        if (!reached[(size_t)to]) reached[(size_t)to] = 1, todo.push_back(to);
      });
    }
    sites.erase(std::remove_if(sites.begin(), sites.end(), [&](const Site &x) { return !reached[(size_t)x.b]; }), sites.end());
  }
  for (size_t x = sites.size(); x-- > 0;) {
    const cg::Fn &c = *callee(sites[x].at);
    cg::Con target;
    target.sym = k.m.sym(c.name), target.ext = true;
    const cg::Ref r = hot.addcon(target);
    // (first whether the call passes what the callee takes: a test with the same call behind it gains nothing)
    cg::Fn probe = hot;
    if (grown + inline_size(c) > most || !inline_call(probe, sites[x].b, sites[x].n, c, nullptr, nullptr)) continue;
    const int32_t direct = guard_call(hot, sites[x].b, sites[x].n, r);
    if (direct >= 0 && put(direct, 0, sites[x].at, c, nullptr)) t.guards++, t.calls--;
  }
  // the calls of the unit's functions, and then those in what that brought
  std::vector<std::pair<int32_t, int32_t>> where, next;
  for (int32_t b = 0, to = (int32_t)hot.blk.size(), all = (int32_t)reached.size(); b < to; b++)
    if (b >= all || reached[(size_t)b]) where.emplace_back(b, b + 1);   // (the blocks behind ALL: of the tests above)
  for (int depth = 0; depth < 2; depth++) {
    sites.clear();
    for (const auto &w : where)
      for (int32_t b = w.first; b < w.second; b++)
        for (size_t i = 0; i < hot.blk[(size_t)b].ins.size(); i++) {
          const cg::Ins &x = hot.blk[(size_t)b].ins[i];
          if (x.op != cg::Call || x.a >= 0 || hot.con[(size_t)~x.a].sym < 0 || hot.con[(size_t)~x.a].v) continue;
          if (const auto it = s.functions.find(k.m.syms[(size_t)hot.con[(size_t)~x.a].sym]); it != s.functions.end() && callee(it->second))
            sites.push_back({b, i, it->second});
        }
    next.clear();
    for (size_t x = sites.size(); x-- > 0;) put(sites[x].b, sites[x].n, sites[x].at, *callee(sites[x].at), &next);
    where.swap(next);
  }
  redefine(hot);
  if (cfg.slotcalls) slot_calls(k.m, hot, [&](std::string_view n) { return s.slotted(n, cfg); });
  if (t.block < 0 && !hot.exported) k.hide(hot);
  k.add(s.items[self->second].text.data(), std::move(hot));
  Object o;
  o.elf = k.object();
  return o;
}

namespace {

int processors() {
#if defined __APPLE__
  return (int)std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
#else
  cpu_set_t s;
  return sched_getaffinity(0, sizeof s, &s) ? 1 : CPU_COUNT(&s);
#endif
}

}  // namespace

std::vector<Object> compile(const std::vector<Unit> &units, const Marks &m, int threads, size_t *functions, const Config &cfg) {
  constexpr size_t least = 12 << 10;   // bytes of IL, below which another thread costs more than it saves
  std::vector<Scan> scans(units.size());
  std::vector<Part> parts;
  size_t all = 0;
  for (const Unit &u : units) all += u.text.size();
  if (threads <= 0) threads = std::min(processors(), 4);
  threads = (int)std::min<size_t>((size_t)threads, std::max<size_t>(1, all / least));
  // (more parts than threads: the text says little of the work, and who is done takes the next)
  const size_t share = threads > 1 ? std::max(all / ((size_t)threads * 3) + 1, least / 2) : SIZE_MAX;
  for (uint32_t k = 0; k < units.size(); k++) {
    Scan &s = scans[k];
    scan(units[k].text, s);
    size_t work = 0;
    Part p{k, 0, 0, 0, {}};
    for (size_t i = 0; i < s.items.size(); i++) {
      if (s.items[i].kind == Item::Common) continue;
      work += s.items[i].text.size();
      p.to = i + 1;
      if (work >= share) parts.push_back(p), p = Part{k, i + 1, i + 1, 0, {}}, work = 0;
    }
    if (p.to > p.from || s.items.size()) p.to = s.items.size(), parts.push_back(p);
  }
  std::atomic<size_t> next{0};
  std::mutex lock;
  std::exception_ptr failed;
  size_t which = SIZE_MAX;   // the first part that failed: the message does not depend on the threads
  auto run = [&]() {
    cg::Heap heap;
    for (size_t k; (k = next.fetch_add(1)) < parts.size();) try {
        make(units[parts[k].unit], scans[parts[k].unit], parts[k], cfg);
      } catch (...) {
        std::lock_guard<std::mutex> g(lock);
        if (k < which) which = k, failed = std::current_exception();
      }
  };
  threads = (int)std::min<size_t>((size_t)threads, std::max<size_t>(parts.size(), 1));
  if (threads > 1) {   // (the process's signal handlers do not run in them)
    sigset_t every, before;
    sigfillset(&every);
    pthread_sigmask(SIG_SETMASK, &every, &before);
    std::vector<std::thread> t;
    try {
      while ((int)t.size() < threads - 1) t.emplace_back(run);
    } catch (const std::system_error &) {   // (no more of them: this one does the work)
    }
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
    run();
    for (std::thread &x : t) x.join();
  } else
    run();
  if (failed) std::rethrow_exception(failed);
  std::vector<Object> o;
  *functions = 0;
  for (Part &p : parts) o.push_back(std::move(p.o)), *functions += p.functions;
  for (auto &t : m.texts) o.push_back({elf_of(assemble(t.second, units[t.first].name + ": inline asm", true)), t.first, true});
  for (auto &x : m.objects) o.push_back({elf_of(x.second), x.first, true});
  return o;
}

// ---- the comments of the units

namespace {

std::string base64(std::string_view s) {
  std::string o;
  uint32_t acc = 0;
  int bits = 0;
  for (char c : s) {
    int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) continue;
    acc = acc << 6 | (uint32_t)v;
    if ((bits += 6) >= 8) o += (char)(acc >> (bits -= 8));
  }
  return o;
}

}  // namespace

void marks(const std::vector<Unit> &units, Marks &m) {
#if defined PATHB_JIT_MACHO
  const std::string pre = "_";
#else
  const std::string pre;
#endif
  for (uint32_t k = 0; k < units.size(); k++) {
    std::string_view t = units[k].text;
    std::string text;
    std::set<std::string_view> seen;
    constexpr std::string_view key = "# pathb-";
    for (size_t at = 0; (at = t.find(key, at)) != t.npos;) {
      size_t e = std::min(t.find('\n', at), t.size());
      std::string_view line = t.substr(at + key.size(), e - at - key.size());
      const bool own = !at || t[at - 1] == '\n';
      at = e;
      if (!own) continue;
      std::vector<std::string_view> w;
      for (size_t p = 0; p < line.size();) {
        size_t q = std::min(line.find(' ', p), line.size());
        if (q > p) w.push_back(line.substr(p, q - p));
        p = q + 1;
      }
      auto word = [&](size_t i) { return i < w.size() ? std::string(w[i]) : std::string(); };
      if (w.empty()) continue;
      if (w[0] == "weak" && w.size() == 2) m.weak[w[1]] = true;
      else if (w[0] == "startup" && w.size() == 4) {
        if (w[1] != ".init_array" && w[1] != ".fini_array") throw Failed(units[k].name + ": the startup section " + word(1) + " is not supported");
        m.startup.push_back({w[1] == ".fini_array", atoi(word(2).c_str()), k, word(3)});
      } else if (w[0] == "alias" && w.size() >= 4) {
        if (w[1] == "ifunc") throw Failed(units[k].name + ": the indirect function " + word(2) + " is not supported");
        m.alias.push_back({k, word(2), word(3)});
      } else if (!seen.insert(line).second)
        continue;
      else if (w[0] == "text" && w.size() == 2)
        text += base64(w[1]) + "\n";
      else if (w[0] == "object" && w.size() == 2)
        m.objects.emplace_back(k, base64(w[1]));
      // (AArch64: a class result's address comes in x8, and the IL has it as an argument: docs/notes/pathb-default.md)
      else if (w[0] == "hidden-entry" && w.size() == 4) {
        const std::string n = word(1);
        text += "\t.text\n" + (w[3] == "local" ? "" : "\t.globl " + pre + n + "\n") + (pre.empty() ? "\t.type " + n + ", %function\n" : "") + pre + n + ":\n\tmov x" + word(2) +
                ", x8\n\tb " + pre + n + ".nfcxxhid\n" + (pre.empty() ? "\t.size " + n + ", .-" + n + "\n" : "");
      } else if (w[0] == "hidden-thunk" && w.size() == 3)
        text += "\t.text\n" + pre + word(1) + ".nfcxxx8:\n\tmov x8, x" + word(2) + "\n\tb " + pre + word(1) + "\n";
      else if (w[0] == "hidden-ind" && w.size() == 2)
        text += "\t.text\n" + pre + "nfcxxx8.ind" + word(1) + ":\n\tmov x8, x" + word(1) + "\n\tmov x16, x" + std::to_string(atoi(word(1).c_str()) + 1) + "\n\tbr x16\n";
    }
    if (!text.empty()) m.texts.emplace_back(k, std::move(text));
  }
}

}  // namespace pjit
