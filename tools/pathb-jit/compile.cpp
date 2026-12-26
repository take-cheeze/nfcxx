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

// ---- calls of the unit's functions that have a slot (pathb_jit_slots): the call reads the slot, which saves the stub's jump

void slot_calls(cg::Module &m, cg::Fn &f, const std::unordered_set<std::string_view> &exported) {
  using namespace cg;
  for (size_t at = 0; at < f.blk.size(); at++) {
    Blk &b = f.blk[at];
    const size_t before = b.ins.size();
    for (size_t k = 0; k < b.ins.size(); k++) {
      if (b.ins[k].op != Call || b.ins[k].a >= 0) continue;
      const Con c = f.con[~b.ins[k].a];
      if (c.sym < 0 || c.v || c.thread || !exported.count(m.syms[(size_t)c.sym])) continue;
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
    s.items.push_back({k, {at, (size_t)(p - at)}});
  }
}

struct Part {
  uint32_t unit;
  size_t from, to;     // of the unit's pieces
  size_t functions = 0;
  Object o;
};

void make(const Unit &u, const Scan &s, Part &p, const Config &cfg) {
  cg::Module m;
  cg::Input in;
  cg::Pool pool;
  std::string code, out;
  std::vector<std::string> refs;
  std::vector<char> known;   // by symbol: 1 of the unit, 2 not
  int labels = 0;
  bool vectors = false;
  options(m.opt);
  code.reserve(1 << 16);
  // Each stage goes over a batch of functions before the next one starts: the processor's caches keep a stage's code (it is a tenth faster).
  constexpr size_t Batch = 48;
  struct One {
    const char *at;
    cg::Fn f;
    cg::MFn mf;
  };
  std::vector<One> b;
  b.reserve(Batch + 1);   // (an MFn has the address of its Fn)
  auto each = [&](auto stage) {
    for (One &x : b) try {
        stage(x);
      } catch (const cg::Error &e) {
        throw Failed(place(u, e.at ? e.at : x.at) + "$" + x.f.name + ": " + e.why);
      }
  };
  auto finish = [&] {
    each([&](One &x) {
      cg::build_cfg(x.f);
      cg::make_ssa(x.f);
      thread_locals(m, x.f);
      cg::promote(x.f, cg::L);
    });
    each([&](One &x) { cg::optimize(m, x.f); });
    each([&](One &x) { x.mf = cg::select(m, x.f, pool); });
    each([&](One &x) {
      vectors = vectors || x.mf.vector;
      cg::allocate(x.mf);
    });
    each([&](One &x) { cg::emit(m, x.mf, code, labels, refs); });
    p.functions += b.size();
    b.clear();
  };
  for (size_t k = 0; k < p.to; k++) {
    if (k < p.from && s.items[k].kind != Item::Common) continue;
    in.text = s.items[k].text;
    in.at = 0;
    try {
      for (cg::Fn f; cg::next_function(m, in, out, f);) {
        // What the unit does not define may be anywhere: its address is in a slot. With cfg.slots an exported function of the unit is like that:
        // its address is its stub's (load.cpp), which also a jump of a tail call has to go to (the assembler binds a jump to a name of its section).
        known.resize(m.syms.size());
        for (cg::Con &x : f.con) {
          if (x.sym < 0) continue;
          char &is = known[(size_t)x.sym];
          if (!is) is = !s.names.count(m.syms[(size_t)x.sym]) || (cfg.slots && s.exported.count(m.syms[(size_t)x.sym])) ? 2 : 1;
          x.ext = is == 2;
        }
        if (cfg.slotcalls) slot_calls(m, f, s.exported);
        b.push_back({in.fn, std::move(f), {}});
        if (b.size() >= Batch) finish();
      }
    } catch (const cg::Error &e) {
      throw Failed(place(u, e.at ? e.at : in.text.data()) + e.why);
    }
  }
  finish();
  cg::emit_pool(pool, code, m.opt);
  std::string head;
  if (vectors) head = ".option arch, +v\n";
  for (size_t k = 0; k < in.files.size() && !m.opt.plain; k++) head += ".file " + std::to_string(k + 1) + " " + in.files[k] + "\n";
  for (const std::string &r : refs) cg::emit_ref(r, code, m.opt);
  if (!head.empty()) out.insert(0, head);
  out += code;
  code = std::string();
  p.o.unit = p.unit;
  if (const char *d = getenv("PATHB_JIT_DUMP"); d && *d) fprintf(stderr, "%s", out.c_str());
  p.o.elf = elf_of(assemble(out, u.name, false));
}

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
