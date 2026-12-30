// What the texts of all targets have in common: names and lines, the order of the blocks, and the exception tables.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string_view>
#include <type_traits>

#include "ir.h"

namespace cg {

inline std::string dwref(const std::string &s) { return s[0] == '"' ? "\"DW.ref." + s.substr(1) : "DW.ref." + s; }   // (as emit_ref defines it)

// The text of a function while it is written: what the emitters use of a string, inline (std::string's own are calls), with room that
// is asked for once a piece.
class Text {
  char *b = nullptr, *p = nullptr, *e = nullptr;
  void grow(size_t n) {
    const size_t at = (size_t)(p - b), cap = std::max((size_t)(e - b) * 2, at + n + 4096);
    char *q = (char *)realloc(b, cap);
    if (!q) throw std::bad_alloc();
    b = q, p = q + at, e = q + cap;
  }

 public:
  Text() = default;
  Text(const Text &) = delete;
  Text &operator=(const Text &) = delete;
  ~Text() { free(b); }
  void room(size_t n) {
    if ((size_t)(e - p) < n) grow(n);
  }
  Text &append(const char *s, size_t n) {
    room(n);
    memcpy(p, s, n);
    p += n;
    return *this;
  }
  Text &append(const std::string &s, size_t at, size_t n) { return append(s.data() + at, n); }
  Text &operator+=(char c) {
    room(1);
    *p++ = c;
    return *this;
  }
  Text &operator+=(const char *s) { return append(s, strlen(s)); }
  Text &operator+=(const std::string &s) { return append(s.data(), s.size()); }
  Text &operator+=(std::string_view s) { return append(s.data(), s.size()); }
  size_t size() const { return (size_t)(p - b); }
  const char *data() const { return b; }
  char &back() { return p[-1]; }
  void resize(size_t n) {   // (to less)
    p = b + n;
  }
  void insert(size_t at, const char *s) {
    const size_t n = strlen(s);
    room(n);
    memmove(b + at + n, b + at, (size_t)(p - b) - at);
    memcpy(b + at, s, n);
    p += n;
  }
  void swap(Text &x) { std::swap(b, x.b), std::swap(p, x.p), std::swap(e, x.e); }
};

struct Emit {
  const Module &m;
  MFn &f;
  Text o;
  std::string &dest;   // where the text goes at the end
  std::vector<std::string> &refs;
  bool apple, win;           // Mach-O, PE
  int label;                 // the number of the first block's label
  bool leaf;                 // it has no frame pointer
  int32_t frame = 0;         // what is subtracted from rsp
  std::vector<std::pair<int, int32_t>> saves;   // callee-saved registers and their places
  Emit(const Module &mod, MFn &fn, std::string &s, std::vector<std::string> &rf, int l) : m(mod), f(fn), dest(s), refs(rf), apple(mod.opt.apple), win(mod.opt.win), label(l), leaf(fn.f->leaf) {}

  ~Emit() { dest.append(o.data(), o.size()); }

  // (a literal's length is known where it is written)
  template <size_t N> void t(const char (&s)[N]) { o.append(s, N - 1); }
  template <size_t N> void t(char (&s)[N]) { o += (const char *)s; }   // (a buffer, not a literal)
  template <class T, class = std::enable_if_t<std::is_same_v<T, const char *> || std::is_same_v<T, char *>>> void t(T s) { o += s; }
  void n(int64_t v) {
    char b[24];
    char *p = b + 24;
    uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    do *--p = (char)('0' + u % 10);
    while (u /= 10);
    if (v < 0) *--p = '-';
    o.append(p, (size_t)(b + 24 - p));
  }
  void local(const char *s) {   // a local label's name: .Lx... or, for Mach-O, Lx...
    if (!apple) o += '.';
    t(s);
  }
  void sym(const std::string &s) {   // (a quoted name is the whole one)
    if (apple && s[0] != '"') o += '_';
    o += s;
  }
  void comma() { t(", "); }
  void nl() { o += '\n'; }

  int32_t loc = 0;   // the line that the text is at
  void line(int32_t l) {
    if (!l || l == loc || m.opt.plain) return;
    loc = l;
    t("\t.loc ");
    n(f.f->file);
    o += ' ';
    n(f.f->locs[l].first);
    if (f.f->locs[l].second) o += ' ', n(f.f->locs[l].second);
    nl();
  }

  // ---- the exception tables: the Itanium C++ ABI's, as QBE writes them (emit.c), with labels .Lxeh... of the function's
  // number, which is the label of its first block

  struct Site {
    int32_t b, e;            // the labels of its start and end
    int32_t pad;             // the landing pad's block, or -1
  };
  std::vector<Site> sites;
  bool eh = false, gap = false;   // gap: a call that is in no site came since the last one
  int32_t pad = -1;               // of the block's last call
  int32_t nmark = 0;

  void mark(const char *k, int32_t i = -1) {
    local("Lxeh");
    t(k);
    n(label);
    if (i >= 0) o += '_', n(i);
  }
  bool callsite(uint8_t kind, int32_t p) {
    if (kind == EhNever) return false;
    if (kind == EhTerm) {
      gap = true;
      return false;
    }
    if (kind != EhPad) p = -1;
    // (the instructions between two calls throw nothing: one site for both)
    if (!sites.empty() && !gap && sites.back().pad == p) {
      sites.back().e = nmark++;
      return true;
    }
    gap = false;
    mark("b", nmark);
    t(":\n");
    sites.push_back({nmark, nmark, p});
    nmark++;
    return true;
  }
  void leb(const char *k, int32_t i, const char *k2, int32_t j, const char *more = "") {
    t("\t.uleb128 ");
    mark(k, i);
    o += '-';
    mark(k2, j);
    t(more);
    nl();
  }
  void num(const char *d, int64_t v) {
    t(d);
    n(v);
    nl();
  }
  void ref(const std::string &s) {
    if (apple || win) return;   // (its assembler makes the pointer, or the function has one of its own)
    if (std::find(refs.begin(), refs.end(), s) == refs.end()) refs.push_back(s);
  }
  void tables() {
    const Fn &fn = *f.f;
    std::vector<int32_t> pads;   // Fn::pads, of the sites
    bool specs = !fn.ehspec.empty();
    for (const Site &s : sites) {
      if (s.pad < 0) continue;
      int32_t p = f.blk[s.pad].pad;
      if (std::find(pads.begin(), pads.end(), p) != pads.end()) continue;
      pads.push_back(p);
      specs = specs || !fn.pads[p].specs.empty();
    }
    bool types = fn.ehty.size() > 1 || specs;
    auto acts = [&](const Pad &p) { return p.act.size() + (p.specs.empty() && !fn.ehspec.empty() ? 1 : 0); };
    // (Mach-O: with a name that is not local before it, as clang's, or the assembler takes the functions' addresses of it for others)
    if (apple) t("\t.section __TEXT,__gcc_except_tab\n\t.p2align 2\nGCC_except_tablex"), n(label), t(":\n");
    else if (win) t("\t.seh_handler "), t(fn.ehc ? "__gcc" : "__gxx"), t("_personality_seh0, @unwind, @except\n\t.seh_handlerdata\n\t.p2align 2\n");
    else t("\t.section .gcc_except_table,\"a\",@progbits\n\t.p2align 2\n");
    mark("L");
    t(":\n\t.byte 0xff\n");           // no LPStart: the pads are offsets from the function
    if (types) {
      t(m.opt.mips ? "\t.byte 0x80\n" : "\t.byte 0x9b\n");   // the types: indirect, pcrel, sdata4 (mips, as its gcc: indirect and absolute)
      leb("T", -1, "Tb", -1);
      mark("Tb");
      t(":\n");
    } else
      t("\t.byte 0xff\n");
    t("\t.byte 0x01\n");              // the call sites: uleb128
    leb("Ce", -1, "Cb", -1);
    mark("Cb");
    t(":\n");
    for (const Site &s : sites) {
      leb("b", s.b, "s", -1);
      leb("e", s.e, "b", s.b);
      if (s.pad < 0) {
        t("\t.uleb128 0\n\t.uleb128 0\n");
        continue;
      }
      leb("p", s.pad, "s", -1);
      int32_t p = f.blk[s.pad].pad;
      if (acts(fn.pads[p])) leb("A", p, "At", -1, "+1");
      else t("\t.uleb128 0\n");
    }
    mark("Ce");
    t(":\n");
    mark("At");
    t(":\n");
    // the actions of each pad, a record each, the next one behind it: its clauses and filters, the function's filter, the cleanup
    for (int32_t k : pads) {
      const Pad &p = fn.pads[k];
      size_t na = acts(p), all = na + (p.clean ? 1 : 0);
      if (!na) continue;
      mark("A", k);
      t(":\n");
      for (size_t i = 0; i < na; i++) {
        if (i < p.act.size() && p.act[i] < 0) {   // (the offset of its list behind the types, negative, less 1)
          if ((size_t)-p.act[i] > p.specs.size()) throw Error{"an exception specification that is not there"};
          t("\t.sleb128 ");
          mark("T");
          o += '-';
          speclabel(k, -p.act[i]);
          t("-1\n");
        } else
          num("\t.sleb128 ", i < p.act.size() ? p.act[i] : -1);
        t(i + 1 < all ? "\t.sleb128 1\n" : "\t.sleb128 0\n");
      }
      if (p.clean) t("\t.sleb128 0\n\t.sleb128 0\n");
    }
    if (types) {
      t("\t.p2align 2\n");
      for (size_t i = fn.ehty.size(); i-- > 1;) {   // type id N is the N-th before the label
        if (fn.ehty[i].empty()) {
          t("\t.long 0\n");
          continue;
        }
        ref(fn.ehty[i]);
        if (apple) {   // the pointer that the linker makes, relative to here
          mark("Y", (int32_t)i);
          t(":\n\t.long "), sym(fn.ehty[i]);
          if (m.opt.arch == X64) t("@GOTPCREL+4\n");
          else t("@GOT-"), mark("Y", (int32_t)i), nl();
          continue;
        }
        if (win) {
          t("\t.long "), mark("Y", (int32_t)i), t("-.\n");
          continue;
        }
        t("\t.long ");
        o += dwref(fn.ehty[i]);
        t(m.opt.mips ? "\n" : "-.\n");
      }
      mark("T");
      t(":\n");
      if (!fn.ehspec.empty()) {
        for (int32_t x : fn.ehspec) num("\t.uleb128 ", x);
        t("\t.uleb128 0\n");
      }
      for (int32_t k : pads)
        for (size_t j = 0; j < fn.pads[k].specs.size(); j++) {
          speclabel(k, (int32_t)j + 1);
          t(":\n");
          for (int32_t x : fn.pads[k].specs[j]) num("\t.uleb128 ", x);
          t("\t.uleb128 0\n");
        }
    }
    t("\t.text\n");
    if (win && types) {
      for (size_t i = 1; i < fn.ehty.size(); i++)
        if (!fn.ehty[i].empty()) t("\t.data\n\t.p2align 3\n"), mark("Y", (int32_t)i), t(":\n\t.quad "), o += fn.ehty[i], nl();
      t("\t.text\n");
    }
    ref(fn.ehc ? "__gcc_personality_v0" : "__gxx_personality_v0");
  }
  void speclabel(int32_t k, int32_t j) {
    mark("S", k);
    o += '_';
    n(j);
  }

  std::vector<int32_t> thread;   // where a jump to a block ends up
  int32_t target(int32_t b) {
    int32_t to = b;
    for (int k = 0; k < 64; k++) {
      const MBlk &x = f.blk[to];
      if (!x.ins.empty() || x.zero || x.jt != Jjmp || x.pad >= 0) return to;
      to = x.s1;
    }
    return b;   // (a loop of nothing, or a chain that long)
  }
  void lab(int32_t b) {
    local("Lxbb");
    n(label + b);
  }
  void bare() {   // the name without its quotes
    const std::string &s = f.f->name;
    if (s[0] == '"') o.append(s, 1, s.size() - 2);
    else o += s;
  }
  // The function's section and label, and whether it has exception tables.
  bool cfi = false, seh = false;   // (the forms of the unwind tables)
  void begin(const char *align) {
    const Fn &fn = *f.f;
    if (!fn.sec.empty()) {
      t(".section ");
      o += fn.sec;
      if (!fn.secflags.empty()) o += ',', o += fn.secflags;
      nl();
    } else if (m.opt.csky || (m.opt.fnsec && !m.opt.apple && !m.opt.win)) t(".section .text."), bare(), t(",\"ax\",@progbits\n");   // (linked with --gc-sections)
    else
      t(".text\n");
    t(align);
    if (fn.exported) t(".globl "), sym(fn.name), nl();
    sym(fn.name);
    t(":\n");
    cfi = (m.opt.unwind || fn.ehtab) && !leaf && !win;   // (nothing gets to a landing pad without them)
    seh = (m.opt.unwind || fn.ehtab) && !leaf && win;
    if (seh) t("\t.seh_proc "), o += fn.name, nl();
    if (cfi) t("\t.cfi_startproc\n");
    if (fn.ehtab && !leaf) {
      eh = fn.ehnoexc || !fn.ehspec.empty();
      for (const MBlk &b : f.blk) eh = eh || b.eh >= 0;
      for (const MCallInfo &c : f.calls) eh = eh || c.eh == EhTerm;
    }
    if (eh) {
      mark("s");
      if (win) t(":\n");
      else {
        // (Mach-O: the table's address in full, as clang's, which the linker's compact form of the unwind tables needs)
        t(apple ? ":\n\t.cfi_personality 0x9b, ___gxx_personality_v0\n\t.cfi_lsda 16, "
          : m.opt.mips ? fn.ehc ? ":\n\t.cfi_personality 0x80, DW.ref.__gcc_personality_v0\n\t.cfi_lsda 0, "
                                : ":\n\t.cfi_personality 0x80, DW.ref.__gxx_personality_v0\n\t.cfi_lsda 0, "
          : fn.ehc ? ":\n\t.cfi_personality 0x9b, DW.ref.__gcc_personality_v0\n\t.cfi_lsda 0x1b, "
                   : ":\n\t.cfi_personality 0x9b, DW.ref.__gxx_personality_v0\n\t.cfi_lsda 0x1b, ");
        mark("L");
        nl();
      }
    }
    if (f.f->locs.size() > 1) line(1);   // (else what comes first has the line of the function before this one)
  }
  // The blocks in the order of the text, and which of them jumps reach.
  std::vector<int32_t> ord;
  std::vector<char> reached;
  void blocks() {
    size_t nb = f.blk.size();
    std::vector<char> skip(nb, 0);
    reached.assign(nb, 0);
    for (size_t k = 1; k < nb; k++) skip[k] = target((int32_t)k) != (int32_t)k;
    for (size_t k = 0; k < nb; k++) {
      MBlk &b = f.blk[k];
      if (b.s1 >= 0) b.s1 = target(b.s1);
      if (b.s2 >= 0) b.s2 = target(b.s2);
      if (b.loop >= 0) b.loop = target(b.loop);
      for (int32_t &x : b.tab) x = target(x);
    }
    for (int32_t k : f.layout)
      if (!skip[k] || k == 0) ord.push_back(k);
    for (size_t q = 0; q < ord.size(); q++) {
      MBlk &b = f.blk[ord[q]];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (b.jt == Jnz && b.s1 == b.s2) b.jt = Jjmp;
      if (b.jt == Jjmp && b.s1 != next) reached[b.s1] = 1;
      if (b.jt == Jnz) {
        if (f.mc->arch == X64 && b.cc >= CcFE) reached[b.s1] = reached[b.s2] = 1;   // (two jumps)
        else {
          if (b.s1 != next) reached[b.s1] = 1;
          if (b.s2 != next) reached[b.s2] = 1;
        }
      }
      if (b.jt == Jtab) {
        reached[b.s1] = 1;
        for (int32_t x : b.tab) reached[x] = 1;
      }
    }
  }
  std::string jumptables;
  void finish() {
    const Fn &fn = *f.f;
    if (cfi) t("\t.cfi_endproc\n");
    if (win) {   // (all of it in the function's section, which may be one that the linker drops)
      if (seh) t("\tnop\n");   // (a call at the end returns to within the function)
      o += jumptables;
      if (eh) tables();
      if (seh) t("\t.seh_endproc\n");
      t("/* end function "), o += fn.name, t(" */\n\n");
      return;
    }
    if (!apple) {
      t(".type "), o += fn.name, t(", @function\n");
      t(".size "), o += fn.name, t(", .-"), o += fn.name, nl();
    }
    if (!jumptables.empty() && (m.opt.csky || m.opt.mips)) t("\t.section .rodata."), bare(), t(",\"a\"\n"), o += jumptables, t("\t.text\n");
    else if (!jumptables.empty()) t(apple ? "\t.section __DATA,__const\n" : "\t.section .data.rel.ro,\"aw\"\n"), o += jumptables, t("\t.text\n");
    if (eh) tables();
    t("/* end function "), o += fn.name, t(" */\n\n");
  }
  int tablelabel = 0;
};

void x64_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs);
void a64_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs);
void r64_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs);
void csky_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs);
void mips_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs);

}  // namespace cg
