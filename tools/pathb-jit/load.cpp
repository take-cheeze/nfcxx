// The loader: the objects of a context into one piece of memory, as a linker and the dynamic linker do it together. First what is not written
// (code and constants), the stubs and slots, and from the next page on what is.
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_set>

#include "jit.h"

namespace pjit {

namespace {

constexpr char TlsPrefix[] = "__pathb_jit_tls.", SlotPrefix[] = "__pathb_jit_slot.";   // (compile.cpp)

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
    {"__pathb_jit_tls_get", (void *)tls_get}, {"__pathb_jit_hot", (void *)pathb_jit_hot_}, {"__pathb_jit_osr", (void *)pathb_jit_osr_}, {"__pathb_barrier", (void *)nothing}, {"__pathb_escape", (void *)nothing},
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
  bool fn = false;               // code that Path B's code generator made, under an exported name
  const Name *old = nullptr;     // what an earlier unit of the context has under the name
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

  const Names *before = nullptr; // the names of the context's earlier units
  bool slots = false;
  // The functions that all code reaches through a stub: those with a slot here, and those that an earlier unit has a slot for. BODIES: where their code is.
  std::unordered_map<Target *, uint32_t> slotof;
  std::unordered_map<Target *, uint64_t> bodies;
  std::deque<Target> shadows;
  size_t slotstubs = 0, slotdata = 0;
  std::vector<Image *> uses;

  Loader(Image &i, const Marks &k) : im(i), marks(k) {}
  // (an image that is of a function compiled again: first what the function's unit has under the name and does not export)
  const Name *earlier(std::string_view n) const {
    if (!before) return nullptr;
    if (const Name *own = origins(n)) return own;
    auto it = before->find(std::string(n));
    return it == before->end() ? nullptr : &it->second;
  }
  const Name *origins(std::string_view n) const {
    if (!before || !im.origin) return nullptr;
    auto it = before->find(local_name(*im.origin, im.origin_unit, n));
    return it == before->end() ? nullptr : &it->second;
  }
  void use(const Name &n) {
    if (std::find(uses.begin(), uses.end(), n.owner) == uses.end()) uses.push_back(n.owner);
  }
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
        d.fn = !b.o->text && bind != STB_LOCAL && y.st_shndx < b.eh->e_shnum && b.sh[y.st_shndx].sh_flags & SHF_EXECINSTR;
        const std::string_view n = b.str + y.st_name;
        if (d.fn && bind == STB_GLOBAL && slots && (y.st_other & 3) == STV_HIDDEN) {   // (Config::all)
          d.t = b.t[i] = fresh();
          if ((d.old = origins(n))) use(*d.old), nold++;
          if (!local[b.o->unit].emplace(n, d).second) throw Failed(std::string(n) + " is defined twice");
          own.push_back(d);
          hidden.push_back({b.o->unit, n, d});
          continue;
        }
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
    // A name that an earlier unit has: a weak definition is the earlier one, as for a linker; another is new code for a function with a slot.
    std::unordered_set<Target *> olds;
    for (auto &g : global) {
      Def &d = g.second;
      d.old = earlier(g.first);
      if (!d.old) continue;
      use(*d.old);
      olds.insert(d.t);
      if (d.weak && !d.tls && !d.old->tls) continue;
      if (!d.old->slot || !d.fn || d.weak)
        throw Failed(std::string(g.first) + " is defined by an earlier unit" + (d.fn && !d.old->tls && !d.old->slot ? ", without a slot (pathb_jit_slots)" : ""));
    }
    nold += olds.size();
    for (auto &g : global)   // (the alias of an earlier unit's function is that function)
      if (slots && g.second.fn && !olds.count(g.second.t)) slotof.emplace(g.second.t, (uint32_t)slotof.size());
    for (const Hidden &h : hidden)
      if (!h.d.old) slotof.emplace(h.d.t, (uint32_t)slotof.size());
  }
  struct Hidden {
    uint32_t unit;
    std::string_view name;
    Def d;
  };
  std::vector<Hidden> hidden;   // the functions with a slot that their unit does not export
  size_t nold = 0;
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
        if (starts(n, SlotPrefix)) {
          Def *d = find(b.o->unit, n.substr(sizeof SlotPrefix - 1));
          // (an earlier unit's, which has to be near enough for the instruction that reads it)
          if (const Name *e = d ? d->old : earlier(n.substr(sizeof SlotPrefix - 1)); e && e->slot) {
            b.t[i] = fresh((uint64_t)e->slot);
            reads.push_back(b.t[i]->addr);
            use(*e);
            continue;
          }
          const auto s = d ? slotof.find(d->t) : slotof.end();
          if (s == slotof.end()) throw NoSlotCalls("no slot of " + std::string(n.substr(sizeof SlotPrefix - 1)));
          b.t[i] = fresh(s->second);
          slotasks.push_back(b.t[i]);
          continue;
        }
        if (starts(n, TlsPrefix)) {
          Def *d = find(b.o->unit, n.substr(sizeof TlsPrefix - 1));
          if (!d && im.origin)   // (the unit's own variable, for its function that is compiled again)
            if (auto v = im.origin->tlsvars.find(std::string(n.substr(sizeof TlsPrefix - 1))); v != im.origin->tlsvars.end()) {
              im.vars.push_back(std::make_unique<TlsVar>(TlsVar{const_cast<Tls *>(&im.origin->tls), v->second}));
              b.t[i] = fresh((uint64_t)im.vars.back().get());
              continue;
            }
          if (const Name *e = d ? nullptr : earlier(n.substr(sizeof TlsPrefix - 1)); e && e->tls) {
            im.vars.push_back(std::make_unique<TlsVar>(TlsVar{&e->owner->tls, (size_t)e->addr}));
            b.t[i] = fresh((uint64_t)im.vars.back().get());
            use(*e);
            continue;
          }
          if (!d || !d->tls) throw Failed("the thread-local variable " + std::string(n.substr(sizeof TlsPrefix - 1)) + " is defined by no unit (one of the process is not supported)");
          im.vars.push_back(std::make_unique<TlsVar>(TlsVar{&im.tls, 0}));
          asks.push_back({im.vars.back().get(), *d});
          b.t[i] = fresh((uint64_t)im.vars.back().get());
          continue;
        }
        auto [it, first] = external.emplace(n, Def());
        if (first) {
          const auto *own = im.origin ? &im.origin->locals[im.origin_unit] : nullptr;
          const auto l = own ? own->find(std::string(n)) : decltype(own->end())();
          it->second.t = own && l != own->end() ? fresh(l->second) : outside(n, ELF64_ST_BIND(y.st_info) == STB_WEAK);
        }
        b.t[i] = it->second.t;
      }
  }
  struct Ask {
    TlsVar *v;
    Def d;
  };
  std::vector<Ask> asks;
  std::vector<uint64_t> reads;      // the slots of earlier units that the code reads
  std::vector<Target *> slotasks;   // the symbols that are slots: addr is the slot's number until all have addresses
  Target null;
  Target *outside(std::string_view n, bool weak) {
    if (n == "__dso_handle") return fresh((uint64_t)im.dso);
    if (n == "__pathb_jit_profile") return fresh((uint64_t)im.profile);
    if (n == "_GLOBAL_OFFSET_TABLE_") return &null;   // (gas names it wherever a slot is used)
    for (std::string_view k : keepers)
      if (n == k && im.keep.empty()) im.keep = k;
    for (const Builtin &b : builtins)
      if (n == b.name) return fresh((uint64_t)b.addr);
    if (const Name *e = earlier(n)) {
      if (e->tls) throw Failed("a reference to the thread-local variable " + std::string(n) + " of a form that is not supported");
      use(*e);
      return fresh(e->addr);
    }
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
  size_t listed = 0, listsize = 0;   // the frames

  void place() {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    std::stable_sort(secs.begin(), secs.end(), [](const Sec &a, const Sec &b) { return a.kind != b.kind ? a.kind < b.kind : a.group < b.group; });
    size_t end = 0, align = page, ngot = external.size() + nold + im.vars.size(), k = 0;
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
    // A function that was compiled again is a mapping of its own. Were each at the start of its page, all of them would be in the same few sets of the
    // processor's caches: a program that goes round 400 of them took three times as long. So they start at different places, where the page has room.
    // With an arena they are next to each other: 400 pages are too many for the processor's list of pages as well.
    packed = im.arena && slotof.empty() && std::all_of(secs.begin(), secs.end(), [&](const Sec &s) { return s.kind == 0 && objs[s.obj].sh[s.sec].sh_addralign <= 64; }) &&
             std::none_of(global.begin(), global.end(), [](const auto &g) { return g.second.common; });
    if (im.origin && !packed) {
      size_t need = 64 + stubsize * (external.size() + nold) + slotstubsize * slotof.size() + 8 * ngot + 64;
      for (const Sec &s : secs)
        if (s.kind == 0) need += objs[s.obj].sh[s.sec].sh_size + objs[s.obj].sh[s.sec].sh_addralign;
      const size_t left = (page - need % page) / 64;
      if (left > 1) end = im.serial % left * 64;
    }
    std::vector<const Sec *> frames;
    for (; k < secs.size() && secs[k].kind == 0; k++) {
      Obj &b = objs[secs[k].obj];
      const Elf64_Shdr &s = b.sh[secs[k].sec];
      if (!strcmp(b.name(s), ".eh_frame")) frames.push_back(&secs[k]);
      else b.at[secs[k].sec] = put(s.sh_size, s.sh_addralign);
    }
    // the frames of all objects as one list, which a zero word ends
    if (!frames.empty()) put(0, 8), listed = end;
    for (const Sec *f : frames) {
      Obj &b = objs[f->obj];
      b.at[f->sec] = put(b.sh[f->sec].sh_size, 4);
    }
    if (!frames.empty()) listsize = end - listed, put(4, 4);
    // (each symbol that is not in the memory has a stub and a slot at most)
    region.stubs = put(stubsize * (external.size() + nold), 16);
    slotstubs = put(slotstubsize * slotof.size(), 16);
    region.got = put(8 * ngot, 8);
    if (packed) {
      written = end;
      if (pack(end, page)) return;
    }
    end = written = round(end, page);
    slotdata = put(8 * slotof.size(), 8);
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

  // A place for the code in the context's chunk. The page that it shares with other code stays executable while it is written, as other threads may
  // be in that; the system may refuse that, and then it begins at the next page.
  bool packed = false;
  size_t open_ = 0, openlen = 0;   // the pages that are writable now, in the chunk
  bool pack(size_t len, size_t page) {
    constexpr size_t Reserve = 1 << 20;
    auto near = [&](uint64_t at) {
      return std::all_of(reads.begin(), reads.end(), [&](uint64_t a) {
        const int64_t d = (int64_t)(a - at);
        return d > -((int64_t)1 << 30) && d < ((int64_t)1 << 30) - (int64_t)len;
      });
    };
    for (const Obj &b : objs)
      for (uint32_t i = 0; i < b.eh->e_shnum; i++) {
        const Elf64_Shdr &s = b.sh[i];
        if (s.sh_type != SHT_RELA || !(b.sh[s.sh_info].sh_flags & SHF_ALLOC)) continue;
        const Elf64_Rela *r = (const Elf64_Rela *)(b.o->elf.data() + s.sh_offset);
        for (size_t n = 0; n < s.sh_size / sizeof *r; n++)
          if (wants_low((unsigned)ELF64_R_TYPE(r[n].r_info))) return packed = false;
      }
    std::shared_ptr<Chunk> &c = *im.arena;
    if (!c || round(c->used, 64) + len + page > c->len || !near((uint64_t)c->mem)) {
      const size_t n = std::max(Reserve, round(len, page) + page);
      void *m = mmap(nullptr, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (m == MAP_FAILED) return packed = false;
      auto fresh = std::make_shared<Chunk>((unsigned char *)m, n);
      if (!near((uint64_t)m)) return packed = false;
      c = std::move(fresh);
    }
    size_t at = round(c->used, 64);
    if (at % page) {
      if (!mprotect(c->mem + at / page * page, page, PROT_READ | PROT_WRITE | PROT_EXEC)) open_ = at / page * page;
      else
        open_ = at = round(at, page);
    } else
      open_ = at;
    openlen = round(at + len, page) - open_;
    im.chunk = c;
    const size_t rest = round(at, page);   // the pages that are new
    if (at + len > rest && mprotect(c->mem + rest, round(at + len, page) - rest, PROT_READ | PROT_WRITE)) throw Failed("no memory for the code");
    c->used = at + len;
    im.mem = region.mem = c->mem + at, im.len = len;
    return true;
  }
  // (also when the load failed: the page may have other code)
  bool close() {
    const size_t n = openlen;
    openlen = 0;
    return !n || !mprotect(im.chunk->mem + open_, n, PROT_READ | PROT_EXEC);
  }
  ~Loader() { close(); }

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
    else if (near) {
      for (int64_t off : {(int64_t)1 << 30, -((int64_t)1 << 30)})
        if (at((near & ~(uint64_t)(page - 1)) + (uint64_t)off, [&](uint64_t g) { return (int64_t)(g - near) == (int32_t)(g - near); })) break;
    } else if (!reads.empty())   // (where the kernel puts it by itself is next to the earlier units, nearly always)
      for (int64_t off : {(int64_t)0, (int64_t)1 << 28, -((int64_t)1 << 28)}) {
        const uint64_t slot = reads[0];
        if (off ? at((slot & ~(uint64_t)(page - 1)) + (uint64_t)off, [](uint64_t) { return true; }) : at(0, [](uint64_t) { return true; })) {
          if (const int64_t d = (int64_t)((uint64_t)m - slot); d > -((int64_t)1 << 30) && d < ((int64_t)1 << 30) - (int64_t)im.len) break;
          munmap(m, im.len), m = MAP_FAILED;
        }
      }
    if (m == MAP_FAILED) m = mmap(nullptr, im.len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) throw Failed("no memory for the code");
    im.mem = (unsigned char *)m;
    region.mem = (unsigned char *)round((size_t)m, align);
    for (uint64_t a : reads)
      if (const int64_t d = (int64_t)(a - (uint64_t)m); d < -((int64_t)1 << 30) || d > ((int64_t)1 << 30) - (int64_t)im.len) throw NoSlotCalls("a slot is too far away");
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
    // From here on the address of a function with a slot is its stub's.
    for (auto &g : global) {
      Def &d = g.second;
      if (!d.old) continue;
      if (!bodies.emplace(d.t, d.t->addr).second) throw Failed(std::string(g.first) + " is another name of a function that an earlier unit has");
      if (!d.weak) im.replaces.emplace_back(g.first, d.t->addr);
      d.t->addr = d.old->addr;
    }
    for (const Hidden &h : hidden)
      if (h.d.old) {
        bodies.emplace(h.d.t, h.d.t->addr);
        im.replaces.emplace_back(local_name(*im.origin, im.origin_unit, h.name), h.d.t->addr);
        h.d.t->addr = h.d.old->addr;
      }
    for (const auto &s : slotof) bodies.emplace(s.first, s.first->addr), s.first->addr = (uint64_t)region.mem + slotstubs + slotstubsize * s.second;
    for (const Ask &a : asks) a.v->off = a.d.t->addr;
    for (Target *t : slotasks) t->addr = (uint64_t)region.mem + slotdata + 8 * t->addr;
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
    for (const auto &s : slotof) {
      unsigned char *slot = region.mem + slotdata + 8 * (size_t)s.second;
      memcpy(slot, &bodies.at(s.first), 8);
      slotstub(region.mem + slotstubs + slotstubsize * s.second, slot);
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
      // The unwind tables and what a debugger reads are of the code, not of its stub.
      std::vector<Target *> code;
      if (!bodies.empty() && (others || !strcmp(b.name(to), ".eh_frame"))) {
        code = b.t;
        for (Target *&t : code)
          if (auto it = bodies.find(t); it != bodies.end()) shadows.push_back(*t), shadows.back().addr = it->second, shadows.back().stub = -1, t = &shadows.back();
        r.t = code.data();
      }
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
      for (auto &l : local[u]) {
        add(im.locals[u], l);
        if (starts(l.first, ProfPrefix)) im.records.push_back({l.second.t->addr, std::string(l.first.substr(sizeof ProfPrefix - 1)), (uint32_t)u});
      }
    auto name = [&](std::string n, const Def &d, bool own) {
      const auto s = slotof.find(d.t);
      im.exports.push_back({std::move(n), d.t->addr, s == slotof.end() ? nullptr : (uint64_t *)(region.mem + slotdata + 8 * (size_t)s->second), d.tls,
                            s == slotof.end() ? 0 : bodies.at(d.t), objs[d.obj].o->unit, own});
    };
    for (auto &g : global) {
      if (g.second.old) continue;   // (the earlier unit's)
      add(im.globals, g);
      name(std::string(g.first), g.second, false);
    }
    for (const Hidden &h : hidden)
      if (!h.d.old) name(local_name(im, h.unit, h.name), h.d, true);
    im.uses = std::move(uses);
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

std::string local_name(const Image &im, uint32_t unit, std::string_view name) {
  return '\1' + std::to_string(im.serial) + '.' + std::to_string(unit) + '.' + std::string(name);
}

void load(Image &im, const std::vector<Object> &all, size_t units, const Marks &m, bool gdb, const Names *before, bool slots) {
  Loader l(im, m);
  l.local.resize(units);
  l.before = before, l.slots = slots;
  l.open(all);
  l.define();
  l.resolve();
  l.place();
  im.tls.id = im.tls.size ? tls_id() : NoTls;   // (a unit that takes the place of another has none, mostly)
  l.addresses();
  l.fill();
  if (l.packed ? !l.close() : l.written && mprotect(l.region.mem, l.written, PROT_READ | PROT_EXEC)) throw Failed("the memory cannot be made executable");
  __builtin___clear_cache((char *)l.region.mem, (char *)l.region.mem + l.written);
  if (l.listsize) {
    const Frames f{l.region.mem + l.listed, l.listsize, l.region.mem, l.written};
    frames_add(f);
    im.frames = f;
  }
  l.start();
  l.names();
  if (gdb)
    for (const Obj &b : l.objs) l.debug(b);
}

Chunk::~Chunk() { munmap(mem, len); }

Image::~Image() {
  for (void *d : debug) gdb_remove(d);
  if (frames.list) frames_remove(frames);
  if (mem && !chunk) munmap(mem, len);
  tls_free(tls);
}

}  // namespace pjit
