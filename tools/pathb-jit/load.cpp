// The loader: the objects of a context into one piece of memory, as a linker and the dynamic linker do it together. First what is not written
// (code and constants), the stubs and slots, and from the next page on what is.
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>

#include "jit.h"

extern "C" {
void __register_frame(void *);
void __deregister_frame(void *);
}

namespace pjit {

namespace {

constexpr char TlsPrefix[] = "__pathb_jit_tls.";   // (compile.cpp)

// ---- what Path B's code calls that no library has: scripts/pathb-ssa-build's ASM_HELPERS, which it adds to a unit's assembly

void nothing() {}
void fence() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void check(int bad, int) {
  if (bad) abort();
}
uint64_t ticks() {
#if defined __x86_64__
  return __builtin_ia32_rdtsc();
#else
  uint64_t v;
#if defined __aarch64__
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
#else
  __asm__ volatile("rdtime %0" : "=r"(v));
#endif
  return v;
#endif
}
// (of the function that calls them)
extern "C" __attribute__((visibility("hidden"))) void pathb_jit_retaddr(), pathb_jit_frameaddr(), pathb_jit_sp();
#if defined __APPLE__
#define FN(name, body) ".p2align 4\n.globl _" #name "\n.private_extern _" #name "\n_" #name ":\n" body
#else
#define FN(name, body) ".p2align 4\n.hidden " #name "\n" #name ":\n" body
#endif
__asm__(".text\n"
#if defined __x86_64__
        FN(pathb_jit_retaddr, "\tmovq 8(%rbp), %rax\n\tret\n") FN(pathb_jit_frameaddr, "\tmovq %rbp, %rax\n\tret\n") FN(pathb_jit_sp, "\tleaq 8(%rsp), %rax\n\tret\n")
#elif defined __aarch64__
        FN(pathb_jit_retaddr, "\tldr x0, [x29, #8]\n\tret\n") FN(pathb_jit_frameaddr, "\tmov x0, x29\n\tret\n") FN(pathb_jit_sp, "\tmov x0, sp\n\tret\n")
#else
        FN(pathb_jit_retaddr, "\tld a0, 8(s0)\n\tret\n") FN(pathb_jit_frameaddr, "\taddi a0, s0, 16\n\tret\n") FN(pathb_jit_sp, "\tmv a0, sp\n\tret\n")
#endif
);

struct Builtin {
  std::string_view name;
  void *addr;
};
const Builtin builtins[] = {
    {"__pathb_jit_tls_get", (void *)tls_get}, {"__pathb_barrier", (void *)nothing}, {"__pathb_escape", (void *)nothing},
    {"__pathb_vasink_w", (void *)nothing}, {"__pathb_vasink_l", (void *)nothing}, {"__pathb_vasink_s", (void *)nothing},
    {"__pathb_vasink_d", (void *)nothing}, {"__pathb_fence", (void *)fence}, {"__pathb_rdtsc", (void *)ticks}, {"pathb_check", (void *)check},
    {"__pathb_retaddr", (void *)pathb_jit_retaddr}, {"__pathb_frameaddr", (void *)pathb_jit_frameaddr}, {"__pathb_sp", (void *)pathb_jit_sp}};

// The imports that register a handler which belongs to no module, or to one thread: __cxa_finalize does not run them.
constexpr std::string_view keepers[] = {"atexit", "on_exit", "at_quick_exit", "__cxa_thread_atexit", "__cxa_thread_atexit_impl", "_tlv_atexit", "pthread_atfork"};

bool starts(std::string_view s, std::string_view with) { return s.compare(0, with.size(), with) == 0; }
size_t round(size_t v, size_t to) { return (v + to - 1) & ~(to - 1); }

struct Def {
  Target *t = nullptr;
  uint32_t obj = 0, sym = 0;
  bool weak = false, tls = false, common = false;
};
using Defs = std::unordered_map<std::string_view, Def>;

struct Obj {
  const Object *o;
  const Elf64_Ehdr *eh;
  const Elf64_Shdr *sh;
  const Elf64_Sym *sym = nullptr;
  size_t nsym = 0;
  const char *str = nullptr;
  std::vector<size_t> at;        // by section: its place in the memory, in the block of thread-local data, or None
  std::vector<Target *> t;       // by symbol
  const char *name(const Elf64_Shdr &s) const { return o->elf.data() + sh[eh->e_shstrndx].sh_offset + s.sh_name; }
};
constexpr size_t None = (size_t)-1;

struct Loader {
  Image &im;
  const Marks &marks;
  std::vector<Obj> objs;
  std::deque<Target> targets;
  Defs global, external;
  std::vector<Defs> local;       // by unit
  struct Sec {
    uint32_t obj, sec;
    int kind;                    // 0 not written, 1 written, 2 thread-local with a first value, 3 without
    std::string_view group;      // a name that __start_ and __stop_ symbols can have
  };
  std::vector<Sec> secs;
  struct Edge {
    Target *t;
    std::string_view group;
    bool stop;
  };
  std::vector<Edge> edges;

  Loader(Image &i, const Marks &k) : im(i), marks(k) {}
  Target *fresh(uint64_t addr = 0) {
    targets.emplace_back();
    targets.back().addr = addr;
    return &targets.back();
  }
  static bool ident(std::string_view s) {
    for (char c : s)
      if (!(c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'))) return false;
    return !s.empty();
  }

  void open(const std::vector<Object> &all) {
    objs.resize(all.size());
    for (size_t k = 0; k < all.size(); k++) {
      Obj &b = objs[k];
      const std::string &f = all[k].elf;
      b.o = &all[k];
      b.eh = (const Elf64_Ehdr *)f.data();
      if (f.size() < sizeof *b.eh || memcmp(b.eh->e_ident, ELFMAG, SELFMAG) || b.eh->e_ident[EI_CLASS] != ELFCLASS64 || b.eh->e_type != ET_REL || b.eh->e_machine != machine ||
          b.eh->e_shoff + (uint64_t)b.eh->e_shnum * sizeof(Elf64_Shdr) > f.size())
        throw Failed("an object that is not one of this machine");
      b.sh = (const Elf64_Shdr *)(f.data() + b.eh->e_shoff);
      b.at.assign(b.eh->e_shnum, None);
      for (uint32_t i = 0; i < b.eh->e_shnum; i++) {
        const Elf64_Shdr &s = b.sh[i];
        if (s.sh_type != SHT_NOBITS && s.sh_offset + s.sh_size > f.size()) throw Failed("a bad object");
        if (s.sh_type == SHT_SYMTAB) {
          b.sym = (const Elf64_Sym *)(f.data() + s.sh_offset);
          b.nsym = s.sh_size / sizeof *b.sym;
          b.str = f.data() + b.sh[s.sh_link].sh_offset;
        }
        if (!(s.sh_flags & SHF_ALLOC) || s.sh_type == SHT_NOTE || !s.sh_size) continue;
        std::string_view n = b.name(s);
        int kind = s.sh_flags & SHF_TLS ? s.sh_type == SHT_NOBITS ? 3 : 2 : s.sh_flags & SHF_WRITE ? 1 : 0;
        secs.push_back({(uint32_t)k, i, kind, kind < 2 && ident(n) ? n : std::string_view()});
      }
      b.t.assign(b.nsym, nullptr);
    }
  }

  // The names that the objects define, each with one target: of several definitions of an exported one all references mean the first
  // that is not weak.
  void define() {
    std::vector<uint32_t> parts(local.size(), 0);
    for (const Obj &b : objs) parts[b.o->unit]++;
    for (uint32_t k = 0; k < objs.size(); k++) {
      Obj &b = objs[k];
      for (uint32_t i = 1; i < b.nsym; i++) {
        const Elf64_Sym &y = b.sym[i];
        const int type = ELF64_ST_TYPE(y.st_info), bind = ELF64_ST_BIND(y.st_info);
        if (y.st_shndx == SHN_UNDEF || type == STT_FILE) continue;
        Def d;
        d.obj = k, d.sym = i, d.common = y.st_shndx == SHN_COMMON;
        d.tls = type == STT_TLS || (y.st_shndx < b.eh->e_shnum && b.sh[y.st_shndx].sh_flags & SHF_TLS);
        const std::string_view n = b.str + y.st_name;
        if (bind == STB_LOCAL) {
          d.t = b.t[i] = fresh();
          d.t->tls = d.tls;
          if (type != STT_SECTION && !n.empty()) local[b.o->unit].emplace(n, d);
          own.push_back(d);
          continue;
        }
        d.weak = bind == STB_WEAK || d.common || marks.weak.count(n);
        auto [it, first] = global.emplace(n, d);
        if (first) it->second.t = fresh(), it->second.t->tls = d.tls;
        else if (it->second.weak && !d.weak) d.t = it->second.t, it->second = d;
        else if (!it->second.weak && !d.weak) throw Failed(std::string(n) + " is defined twice");
        else if (d.common && it->second.common && y.st_size > size(it->second)) d.t = it->second.t, it->second = d;
        b.t[i] = it->second.t;
      }
    }
    for (const Alias &a : marks.alias) {
      Def *to = find(a.unit, a.target);
      if (!to) throw Failed("the alias " + a.name + " of " + a.target + ", which is not there");
      if (!global.emplace(a.name, *to).second) throw Failed(a.name + " is defined twice");
    }
  }
  std::vector<Def> own;     // the local definitions (the assembler's labels have the same names in several objects)
  uint64_t size(const Def &d) const { return objs[d.obj].sym[d.sym].st_size; }
  Def *find(uint32_t unit, std::string_view n) {
    auto l = local[unit].find(n);
    if (l != local[unit].end()) return &l->second;
    auto g = global.find(n);
    return g == global.end() ? nullptr : &g->second;
  }

  // What an object does not define: another object of its unit, another unit, or the process.
  void resolve() {
    for (Obj &b : objs)
      for (uint32_t i = 0; i < b.nsym; i++) {
        const Elf64_Sym &y = b.sym[i];
        if (b.t[i]) continue;
        const std::string_view n = b.str + y.st_name;
        if (!i || y.st_shndx != SHN_UNDEF || n.empty()) {
          b.t[i] = &null;
          continue;
        }
        if (Def *d = find(b.o->unit, n)) {
          b.t[i] = d->t;
          continue;
        }
        if (starts(n, TlsPrefix)) {
          Def *d = find(b.o->unit, n.substr(sizeof TlsPrefix - 1));
          if (!d || !d->tls) throw Failed("the thread-local variable " + std::string(n.substr(sizeof TlsPrefix - 1)) + " is defined by no unit (one of the process is not supported)");
          im.vars.push_back(std::make_unique<TlsVar>(TlsVar{&im.tls, 0}));
          asks.push_back({im.vars.back().get(), *d});
          b.t[i] = fresh((uint64_t)im.vars.back().get());
          continue;
        }
        auto [it, first] = external.emplace(n, Def());
        if (first) it->second.t = outside(n, ELF64_ST_BIND(y.st_info) == STB_WEAK);
        b.t[i] = it->second.t;
      }
  }
  struct Ask {
    TlsVar *v;
    Def d;
  };
  std::vector<Ask> asks;
  Target null;
  Target *outside(std::string_view n, bool weak) {
    if (n == "__dso_handle") return fresh((uint64_t)im.dso);
    if (n == "_GLOBAL_OFFSET_TABLE_") return &null;   // (gas names it wherever a slot is used)
    for (std::string_view k : keepers)
      if (n == k && im.keep.empty()) im.keep = k;
    for (const Builtin &b : builtins)
      if (n == b.name) return fresh((uint64_t)b.addr);
    for (bool stop : {false, true}) {
      std::string_view p = stop ? "__stop_" : "__start_";
      if (!starts(n, p)) continue;
      for (const Sec &s : secs)
        if (s.group == n.substr(p.size())) {
          edges.push_back({fresh(), s.group, stop});
          return edges.back().t;
        }
    }
    void *a = nullptr;
#if defined PATHB_JIT_MACHO && !defined __APPLE__   // (the test's: what has other arguments in Apple's convention is in a library of its own)
    a = dlsym(RTLD_DEFAULT, ("pathb_apple_" + std::string(n)).c_str());
#endif
    if (!a) a = dlsym(RTLD_DEFAULT, std::string(n).c_str());
    if (!a && !weak && !marks.weak.count(n)) throw Failed("undefined symbol " + std::string(n));
    return fresh((uint64_t)a);
  }

  std::string where(const Obj &b, const Elf64_Shdr &s) const { return std::string(b.name(s)) + ": "; }

  Region region{};
  size_t written = 0;   // where what is written starts

  void place() {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    std::stable_sort(secs.begin(), secs.end(), [](const Sec &a, const Sec &b) { return a.kind != b.kind ? a.kind < b.kind : a.group < b.group; });
    size_t end = 0, align = page, ngot = external.size() + im.vars.size(), k = 0;
    for (const Obj &b : objs)
      for (uint32_t i = 0; i < b.eh->e_shnum; i++) {
        const Elf64_Shdr &s = b.sh[i];
        if (s.sh_type != SHT_RELA) continue;
        const Elf64_Rela *r = (const Elf64_Rela *)(b.o->elf.data() + s.sh_offset);
        for (size_t n = 0; n < s.sh_size / sizeof *r; n++) ngot += wants_got((unsigned)ELF64_R_TYPE(r[n].r_info));
      }
    auto put = [&](size_t size, size_t al) {
      if (al > align) align = al;
      size_t p = round(end, al ? al : 1);
      end = p + size;
      return p;
    };
    for (; k < secs.size() && secs[k].kind == 0; k++) {
      Obj &b = objs[secs[k].obj];
      const Elf64_Shdr &s = b.sh[secs[k].sec];
      const bool frames = !strcmp(b.name(s), ".eh_frame");
      b.at[secs[k].sec] = put(s.sh_size + (frames ? 4 : 0), frames ? 8 : s.sh_addralign);   // (a zero word ends the frames)
    }
    // (each symbol that is not in the memory has a stub and a slot at most)
    region.stubs = put(stubsize * external.size(), 16);
    region.got = put(8 * ngot, 8);
    end = written = round(end, page);
    for (; k < secs.size() && secs[k].kind == 1; k++) {
      Obj &b = objs[secs[k].obj];
      const Elf64_Shdr &s = b.sh[secs[k].sec];
      b.at[secs[k].sec] = put(s.sh_size, s.sh_addralign);
    }
    for (auto &g : global)
      if (g.second.common) {
        const Elf64_Sym &y = objs[g.second.obj].sym[g.second.sym];
        g.second.t->addr = put(y.st_size, y.st_value);
      }
    // the block of thread-local data
    Tls &t = im.tls;
    for (; k < secs.size(); k++) {
      Obj &b = objs[secs[k].obj];
      const Elf64_Shdr &s = b.sh[secs[k].sec];
      const size_t al = s.sh_addralign ? s.sh_addralign : 1;
      if (al > t.align) t.align = al;
      t.size = round(t.size, al);
      b.at[secs[k].sec] = t.size;
      t.size += s.sh_size;
      if (secs[k].kind == 2) t.image.resize(t.size), memcpy(&t.image[b.at[secs[k].sec]], b.o->elf.data() + s.sh_offset, s.sh_size);
    }
    map(round(end ? end : 1, page), align, page);
  }

  // The memory: where data has addresses as 32-bit numbers (as that of a program that is not position-independent may), in the first 2 GB;
  // near what inline asm reads of the process with a 32-bit displacement, if anything.
  void map(size_t len, size_t align, size_t page) {
    uint64_t near = 0;
    bool low = false;
    for (const Obj &b : objs)
      for (uint32_t i = 0; i < b.eh->e_shnum; i++) {
        const Elf64_Shdr &s = b.sh[i];
        if (s.sh_type != SHT_RELA || !(b.sh[s.sh_info].sh_flags & SHF_ALLOC)) continue;
        const Elf64_Rela *r = (const Elf64_Rela *)(b.o->elf.data() + s.sh_offset);
        for (size_t n = 0; n < s.sh_size / sizeof *r; n++) {
          const size_t y = ELF64_R_SYM(r[n].r_info);
          const unsigned type = (unsigned)ELF64_R_TYPE(r[n].r_info);
          low = low || wants_low(type);
          if (!near && b.o->text && y < b.nsym && b.sym[y].st_shndx == SHN_UNDEF && wants_near(type) && !find(b.o->unit, b.str + b.sym[y].st_name)) near = b.t[y]->addr;
        }
      }
    im.len = len + (align > page ? align : 0);
    void *m = MAP_FAILED;
    // (the address is a wish; what it became is checked)
    auto at = [&](uint64_t a, auto good) {
      m = mmap((void *)a, im.len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (m != MAP_FAILED && !good((uint64_t)m)) munmap(m, im.len), m = MAP_FAILED;
      return m != MAP_FAILED;
    };
    if (low)
      for (uint64_t a = 0x10000000; a < 0x7c000000 && !at(a, [&](uint64_t g) { return g + im.len < 0x7fffffff; }); a += 0x4000000) {}
    else if (near)
      for (int64_t off : {(int64_t)1 << 30, -((int64_t)1 << 30)})
        if (at((near & ~(uint64_t)(page - 1)) + (uint64_t)off, [&](uint64_t g) { return (int64_t)(g - near) == (int32_t)(g - near); })) break;
    if (m == MAP_FAILED) m = mmap(nullptr, im.len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) throw Failed("no memory for the code");
    im.mem = (unsigned char *)m;
    region.mem = (unsigned char *)round((size_t)m, align);
  }

  uint64_t address(const Def &d) const {
    if (d.common) return (uint64_t)region.mem + d.t->addr;
    const Obj &b = objs[d.obj];
    const Elf64_Sym &y = b.sym[d.sym];
    if (y.st_shndx == SHN_ABS) return y.st_value;
    if (y.st_shndx >= b.eh->e_shnum) throw Failed("a bad object");
    const size_t at = b.at[y.st_shndx];
    // (a section that is not loaded: an offset in it. One with nothing in it: any place)
    if (at == None) return b.sh[y.st_shndx].sh_flags & SHF_ALLOC ? (uint64_t)region.mem + y.st_value : y.st_value;
    return d.tls ? at + y.st_value : (uint64_t)region.mem + at + y.st_value;
  }
  void addresses() {
    for (auto &g : global) g.second.t->addr = g.second.common ? g.second.t->addr + (uint64_t)region.mem : address(g.second);
    for (const Def &d : own) d.t->addr = address(d);
    for (const Ask &a : asks) a.v->off = a.d.t->addr;
    for (const Edge &e : edges) {
      uint64_t lo = UINT64_MAX, hi = 0;
      for (const Sec &s : secs) {
        if (s.group != e.group) continue;
        const uint64_t a = (uint64_t)region.mem + objs[s.obj].at[s.sec];
        lo = std::min(lo, a), hi = std::max(hi, a + objs[s.obj].sh[s.sec].sh_size);
      }
      e.t->addr = e.stop ? hi : lo;
    }
  }

  void fill() {
    for (const Sec &s : secs) {
      const Obj &b = objs[s.obj];
      const Elf64_Shdr &h = b.sh[s.sec];
      if (s.kind < 2 && h.sh_type != SHT_NOBITS) memcpy(region.mem + b.at[s.sec], b.o->elf.data() + h.sh_offset, h.sh_size);
    }
    for (const Obj &b : objs) relocs(b, false, nullptr);
  }
  // The relocations of an object's loaded sections, or (COPY: its bytes again, for a debugger) of its others.
  void relocs(const Obj &b, bool others, char *copy) {
    for (uint32_t i = 0; i < b.eh->e_shnum; i++) {
      const Elf64_Shdr &s = b.sh[i];
      if (s.sh_type != SHT_RELA || s.sh_info >= b.eh->e_shnum) continue;
      const Elf64_Shdr &to = b.sh[s.sh_info];
      if (others != !(to.sh_flags & SHF_ALLOC)) continue;
      if (!others && b.at[s.sh_info] == None) continue;
      Relocs r;
      r.base = others ? (unsigned char *)copy + to.sh_offset : to.sh_flags & SHF_TLS ? (unsigned char *)&im.tls.image[b.at[s.sh_info]] : region.mem + b.at[s.sh_info];
      r.size = to.sh_size;
      r.rel = (const Elf64_Rela *)(b.o->elf.data() + s.sh_offset);
      r.n = s.sh_size / sizeof *r.rel;
      r.t = b.t.data();
      r.nt = b.nsym;
      for (size_t k = 0; k < r.n; k++) {
        const size_t y = ELF64_R_SYM(r.rel[k].r_info), n = relsize((unsigned)ELF64_R_TYPE(r.rel[k].r_info));
        if (y >= r.nt || n > r.size || r.rel[k].r_offset > r.size - n) throw Failed(where(b, to) + "a bad relocation");
        if (r.t[y]->tls) throw Failed(where(b, to) + "a reference to thread-local data of a form that is not supported");
      }
      relocate(region, r, where(b, to));
    }
  }

  void start() {
    for (const Startup &s : marks.startup) {
      Def *d = find(s.unit, s.sym);
      if (!d) throw Failed("the startup function " + s.sym + " is not there");
      im.startup.push_back({s.fini, s.prio ? s.prio : 65536, (void *)d->t->addr});
    }
    for (const Sec &s : secs) {
      const Obj &b = objs[s.obj];
      const Elf64_Shdr &h = b.sh[s.sec];
      const std::string_view n = b.name(h);
      const bool ini = starts(n, ".init_array"), fini = starts(n, ".fini_array");
      if (s.kind != 1 || !(ini || fini)) continue;
      const int prio = n.size() > 12 ? atoi(n.data() + 12) : 65536;
      for (size_t k = 0; k + 8 <= h.sh_size; k += 8)
        if (void *fn = *(void **)(region.mem + b.at[s.sec] + k)) im.startup.push_back({fini, prio, fn});
    }
  }

  void names() {
    im.locals.resize(local.size());
    for (size_t u = 0; u < local.size(); u++)
      for (auto &l : local[u]) add(im.locals[u], l);
    for (auto &g : global) add(im.globals, g);
  }
  void add(std::unordered_map<std::string, uint64_t> &to, const Defs::value_type &d) {
    if (d.second.tls) im.tlsvars.emplace(d.first, d.second.t->addr);
    else to.emplace(d.first, d.second.t->addr);
  }

  // The object as a debugger reads it: the sections with their addresses, and what was loaded of them.
  void debug(const Obj &b) {
    std::string f = b.o->elf;
    relocs(b, true, &f[0]);
    Elf64_Shdr *sh = (Elf64_Shdr *)(&f[0] + b.eh->e_shoff);
    for (uint32_t i = 0; i < b.eh->e_shnum; i++) {
      // (BFD reads no object whose groups have members that are not there)
      if (sh[i].sh_type == SHT_RELA || sh[i].sh_type == SHT_GROUP) sh[i].sh_type = SHT_NULL;
      sh[i].sh_flags &= ~(uint64_t)SHF_GROUP;
      if (b.at[i] == None || sh[i].sh_flags & SHF_TLS) continue;
      sh[i].sh_addr = (uint64_t)region.mem + b.at[i];
      if (sh[i].sh_type != SHT_NOBITS) memcpy(&f[0] + sh[i].sh_offset, region.mem + b.at[i], sh[i].sh_size);
    }
    im.debug.push_back(gdb_add(std::move(f)));
  }
};

}  // namespace

void load(Image &im, const std::vector<Object> &all, size_t units, const Marks &m, bool gdb) {
  Loader l(im, m);
  l.local.resize(units);
  im.tls.id = tls_id();
  l.open(all);
  l.define();
  l.resolve();
  l.place();
  l.addresses();
  l.fill();
  if (l.written && mprotect(l.region.mem, l.written, PROT_READ | PROT_EXEC)) throw Failed("the memory cannot be made executable");
  __builtin___clear_cache((char *)l.region.mem, (char *)l.region.mem + l.written);
  for (const Loader::Sec &s : l.secs) {
    const Obj &b = l.objs[s.obj];
    if (strcmp(b.name(b.sh[s.sec]), ".eh_frame")) continue;
    unsigned char *f = l.region.mem + b.at[s.sec];
#if defined __APPLE__   // one description at a time, where libgcc has a table: they are what is not a CIE, whose second word is 0
    for (uint32_t w[2]; memcpy(w, f, 4), w[0]; f += 4 + w[0]) {
      memcpy(w, f, 8);
      if (w[1]) im.frames.push_back(f), __register_frame(f);
    }
#else
    im.frames.push_back(f);
    __register_frame(f);
#endif
  }
  l.start();
  l.names();
  if (gdb)
    for (const Obj &b : l.objs) l.debug(b);
}

Image::~Image() {
  for (void *d : debug) gdb_remove(d);
  for (unsigned char *f : frames) __deregister_frame(f);
  if (mem) munmap(mem, len);
  tls_free(tls);
}

}  // namespace pjit
