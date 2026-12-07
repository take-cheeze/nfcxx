// The GC7000 instruction table, decoder, encoder, disassembler and assembler (isa.hpp, docs/notes/gc7000.md).
#include "isa.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace gc7000 {

#include "isa_tables.inc"

static const char *const FIELD_NAMES[] = {
  "SAT", "TYPE_BIT2", "TYPE_BIT01", "DST_USE", "DST", "COMPS", "UNK", "RMODE", "PMODE", "SKPHP", "LOW_HALF",
  "HIGH_HALF", "DST_FULL", "COND",
  "SRC0_USE", "SRC0_REG", "SRC0", "SRC0_AMODE", "SRC0_RGROUP",
  "SRC1_USE", "SRC1_REG", "SRC1", "SRC1_AMODE", "SRC1_RGROUP",
  "SRC2_USE", "SRC2_REG", "SRC2", "SRC2_AMODE", "SRC2_RGROUP",
  "TEX_ID", "TEX_SWIZ", "LEFT_SHIFT", "LOCAL", "DENORM", "TARGET",
};
static_assert(sizeof FIELD_NAMES / sizeof FIELD_NAMES[0] == F_COUNT, "FIELD_NAMES");

const char *field_name(int f) { return f >= 0 && f < F_COUNT ? FIELD_NAMES[f] : "?"; }
int num_ops() { return (int)(sizeof OPS / sizeof OPS[0]); }
const OpDesc &op(int i) { return OPS[i]; }
int find_op(const std::string &name) {
  for (int i = 0; i < num_ops(); i++)
    if (name == OPS[i].name) return i;
  return -1;
}

Word from_dwords(const uint32_t d[4]) {
  Word w;
  w.lo = (uint64_t)d[0] | (uint64_t)d[1] << 32;
  w.hi = (uint64_t)d[2] | (uint64_t)d[3] << 32;
  return w;
}
void to_dwords(Word w, uint32_t d[4]) {
  d[0] = (uint32_t)w.lo, d[1] = (uint32_t)(w.lo >> 32), d[2] = (uint32_t)w.hi, d[3] = (uint32_t)(w.hi >> 32);
}

static bool bit(Word w, unsigned i) { return i < 64 ? (w.lo >> i) & 1 : (w.hi >> (i - 64)) & 1; }
static void put_bit(Word &w, unsigned i, bool b) {
  uint64_t &x = i < 64 ? w.lo : w.hi;
  uint64_t m = 1ull << (i & 63);
  x = b ? x | m : x & ~m;
}
uint32_t get_bits(Word w, unsigned low, unsigned high) {
  uint32_t v = 0;
  for (unsigned i = high + 1; i-- > low;) v = v << 1 | bit(w, i);
  return v;
}
void set_bits(Word &w, unsigned low, unsigned high, uint32_t v) {
  for (unsigned i = low; i <= high; i++) put_bit(w, i, (v >> (i - low)) & 1);
}
static Word field_mask(const FieldPos &p) {
  Word m;
  set_bits(m, p.low, p.high, ~0u);
  return m;
}

const FieldPos *Inst::pos(int field) const {
  if (op < 0) return nullptr;
  const OpDesc &d = OPS[op];
  for (int i = 0; i < d.nfields; i++)
    if (d.f[i].field == field) return &d.f[i];
  return nullptr;
}

int decode(Word w, Inst &out, int *nmatch) {
  int found = -1, n = 0;
  for (int i = 0; i < num_ops(); i++)
    if ((w.lo & OPS[i].mask.lo) == OPS[i].val.lo && (w.hi & OPS[i].mask.hi) == OPS[i].val.hi) found = i, n++;
  if (nmatch) *nmatch = n;
  if (n != 1) return n == 0 ? -1 : -2;
  out = Inst();
  out.op = found;
  const OpDesc &d = OPS[found];
  Word covered = d.mask;
  for (int i = 0; i < d.nfields; i++) {
    out.v[d.f[i].field] = get_bits(w, d.f[i].low, d.f[i].high);
    Word m = field_mask(d.f[i]);
    covered.lo |= m.lo, covered.hi |= m.hi;
  }
  out.stray.lo = w.lo & ~covered.lo;
  out.stray.hi = w.hi & ~covered.hi;
  return 0;
}

Word encode(const Inst &in) {
  const OpDesc &d = OPS[in.op];
  Word w = in.stray;
  for (int i = 0; i < d.nfields; i++) set_bits(w, d.f[i].low, d.f[i].high, in.v[d.f[i].field]);
  w.lo = (w.lo & ~d.mask.lo) | d.val.lo;
  w.hi = (w.hi & ~d.mask.hi) | d.val.hi;
  return w;
}

// ---- text form ----

static const char *const COND[] = {"",   "gt",  "lt", "ge", "le",  "eq",  "ne",  "and",
                                   "or", "xor", "not", "nz", "gez", "gz", "lez", "lz"};
static const char *const TYPE[] = {"", "s32", "s8", "u16", "f16", "s16", "u32", "u8"};
static const char *const ROUND[] = {"", "rtz", "rtne"};
static const char *const AMODE[] = {"", "[a.x]", "[a.y]", "[a.z]", "[a.w]"};
static const char *const RGROUP[] = {"t", "i", "u", "uh", "th", "g5", "g6"};
static const char *const IMM_TYPE[] = {"f20", "s20", "u20", "f16"};
static const char SWZ[] = "xyzw";

static std::string fmt(const char *f, unsigned v) {
  char b[32];
  snprintf(b, sizeof b, f, v);
  return b;
}
static std::string swiz(uint32_t s) {
  std::string r = ".";
  for (int i = 0; i < 4; i++) r += SWZ[(s >> (2 * i)) & 3];
  return r;
}
static std::string wrmask(uint32_t m) {
  std::string r = ".";
  for (int i = 0; i < 4; i++) r += (m >> i) & 1 ? SWZ[i] : '_';
  return r;
}
static std::string amode(uint32_t a) { return a < 5 ? AMODE[a] : fmt("[am%u]", a); }

// The three parts of a source: the 10-bit SRCn field (swizzle, neg, abs), its register, mode and group.
static std::string src_text(uint32_t s, uint32_t reg, uint32_t am, uint32_t grp) {
  if (grp == 7) {  // an immediate: the 20 bits are spread over the source's fields (etnaviv.xml #instruction-src)
    uint32_t v = (am & 1) << 19 | ((s >> 9) & 1) << 18 | ((s >> 8) & 1) << 17 | (s & 0xff) << 9 | reg;
    return fmt("#0x%05x", v) + ":" + IMM_TYPE[(am >> 1) & 3];
  }
  std::string r;
  bool neg = (s >> 8) & 1, abs = (s >> 9) & 1;
  if (neg) r += '-';
  if (abs) r += '|';
  r += RGROUP[grp] + std::to_string(reg) + amode(am) + swiz(s & 0xff);
  if (abs) r += '|';
  return r;
}

std::string disasm(const Inst &in) {
  const OpDesc &d = OPS[in.op];
  std::string s = d.name;
  bool used[F_COUNT] = {};
  auto has = [&](int f) { return in.pos(f) != nullptr; };
  auto take = [&](int f) {
    used[f] = true;
    return in.v[f];
  };
  // modifiers, in a fixed order
  if (has(F_COND)) {
    uint32_t c = take(F_COND);
    if (c < 16) s += c ? std::string(".") + COND[c] : "";
    else s += c == 22 ? ".selmsb" : fmt(".cond%u", c);
  }
  if (has(F_TYPE_BIT2) && has(F_TYPE_BIT01)) {
    uint32_t t = take(F_TYPE_BIT2) << 2 | take(F_TYPE_BIT01);
    if (t) s += std::string(".") + TYPE[t];
  }
  if (has(F_SAT) && take(F_SAT)) s += ".sat";
  if (const FieldPos *p = in.pos(F_RMODE)) {
    uint32_t r = take(F_RMODE);
    if (p->kind == K_ROUND) s += r < 3 ? (r ? std::string(".") + ROUND[r] : "") : fmt(".rnd%u", r);
    else if (r) s += fmt(".rmode%u", r);  // the texture forms: bits 32-34 as an addressing mode, not a rounding
  }
  if (has(F_PMODE) && !take(F_PMODE)) s += ".pack";  // bool_inv: shown when clear, as etnaviv's disassembler does
  if (has(F_SKPHP) && take(F_SKPHP)) s += ".skphp";
  if (has(F_UNK) && take(F_UNK)) s += ".unk";
  if (has(F_DST_FULL) && take(F_DST_FULL)) s += ".hp";
  if (has(F_LOW_HALF) && has(F_HIGH_HALF)) {
    uint32_t t = take(F_HIGH_HALF) << 1 | take(F_LOW_HALF);
    if (t) s += t == 1 ? ".t0" : t == 2 ? ".t1" : ".t01";
  }
  if (has(F_LOCAL) && take(F_LOCAL)) s += ".local";
  if (has(F_DENORM) && take(F_DENORM)) s += ".denorm";
  if (has(F_LEFT_SHIFT)) {
    uint32_t l = take(F_LEFT_SHIFT);
    if (l) s += fmt(".ls%u", l);
  }
  // operands: destination, texture, three sources, branch target
  std::vector<std::string> ops;
  if (has(F_DST)) {
    bool use = has(F_DST_USE) ? in.v[F_DST_USE] : true;
    used[F_DST_USE] = true;
    if (use) {
      uint32_t x = take(F_DST);
      ops.push_back("t" + std::to_string((x >> 3) & 0x7f) + amode(x & 7) + wrmask(x >> 10));
    } else {
      ops.push_back("void");
      if (!in.v[F_DST]) used[F_DST] = true;  // else DST shows in the braces
    }
  } else if (has(F_COMPS)) {
    ops.push_back("mem" + wrmask(take(F_COMPS)));
  } else {
    ops.push_back("void");
  }
  if (has(F_TEX_ID)) ops.push_back("tex" + std::to_string(take(F_TEX_ID)) + swiz(take(F_TEX_SWIZ)));
  for (int n = 0; n < 3; n++) {
    int base = F_SRC0_USE + 5 * n;  // USE, REG, SRC, AMODE, RGROUP
    if (!has(base + 2)) {
      ops.push_back("void");
      continue;
    }
    bool use = has(base) ? in.v[base] : true;
    used[base] = true;
    bool rest = in.v[base + 1] || in.v[base + 2] || in.v[base + 3] || in.v[base + 4];
    if (use) {
      ops.push_back(src_text(take(base + 2), take(base + 1), take(base + 3), take(base + 4)));
    } else {
      ops.push_back("void");
      if (!rest) used[base + 1] = used[base + 2] = used[base + 3] = used[base + 4] = true;
    }
  }
  if (has(F_TARGET)) ops.push_back("@" + std::to_string(take(F_TARGET)));
  s += ' ';
  for (size_t i = 0; i < ops.size(); i++) s += (i ? ", " : "") + ops[i];
  // whatever the forms above do not show
  std::string extra;
  for (int i = 0; i < d.nfields; i++) {
    int f = d.f[i].field;
    if (!used[f]) extra += std::string(extra.empty() ? "" : " ") + FIELD_NAMES[f] + fmt("=0x%x", in.v[f]);
  }
  if (in.stray.lo || in.stray.hi) {
    char b[64];
    snprintf(b, sizeof b, "stray=0x%016llx%016llx", (unsigned long long)in.stray.hi, (unsigned long long)in.stray.lo);
    extra += std::string(extra.empty() ? "" : " ") + b;
  }
  if (!extra.empty()) s += " {" + extra + "}";
  return s;
}

// ---- assembler ----

namespace {
struct Parser {
  const std::string &s;
  size_t i = 0;
  std::string err;
  explicit Parser(const std::string &str) : s(str) {}
  void ws() {
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
  }
  bool eat(const char *t) {
    size_t n = strlen(t);
    if (s.compare(i, n, t) == 0) return i += n, true;
    return false;
  }
  bool num(uint32_t &v) {
    size_t j = i;
    int base = 10;
    if (s.compare(i, 2, "0x") == 0) base = 16, j += 2;
    size_t k = j;
    while (k < s.size() && (base == 16 ? isxdigit((unsigned char)s[k]) : isdigit((unsigned char)s[k]))) k++;
    if (k == j) return false;
    v = (uint32_t)strtoul(s.substr(j, k - j).c_str(), nullptr, base);
    i = k;
    return true;
  }
  bool fail(const std::string &m) {
    if (err.empty()) err = m + " at column " + std::to_string(i + 1);
    return false;
  }
  bool swiz(uint32_t &out) {
    if (!eat(".")) return fail("expected a swizzle");
    out = 0;
    for (int c = 0; c < 4; c++) {
      const char *p = i < s.size() ? strchr(SWZ, s[i]) : nullptr;
      if (!p || !*p) return fail("bad swizzle");
      out |= (uint32_t)(p - SWZ) << (2 * c);
      i++;
    }
    return true;
  }
  bool mask(uint32_t &out) {
    if (!eat(".")) return fail("expected a write mask");
    out = 0;
    for (int c = 0; c < 4; c++) {
      if (i >= s.size() || (s[i] != SWZ[c] && s[i] != '_')) return fail("bad write mask");
      if (s[i] == SWZ[c]) out |= 1u << c;
      i++;
    }
    return true;
  }
  bool amode(uint32_t &out) {
    out = 0;
    for (uint32_t a = 1; a < 5; a++)
      if (eat(AMODE[a])) return out = a, true;
    if (eat("[am")) {
      if (!num(out) || !eat("]")) return fail("bad addressing mode");
    }
    return true;
  }
  // an operand ends at ',' or '{' or the end
  bool at_end_of_operand() {
    ws();
    return i >= s.size() || s[i] == ',' || s[i] == '{';
  }
};
}  // namespace

bool assemble(const std::string &line, Inst &out, std::string &err) {
  Parser p(line);
  out = Inst();
  p.ws();
  size_t start = p.i;
  while (p.i < line.size() && (isalnum((unsigned char)line[p.i]) || line[p.i] == '_')) p.i++;
  std::string name = line.substr(start, p.i - start);
  out.op = find_op(name);
  if (out.op < 0) return err = "unknown instruction '" + name + "'", false;
  auto has = [&](int f) { return out.pos(f) != nullptr; };
  auto need = [&](int f, const std::string &what) {
    if (has(f)) return true;
    return p.fail(name + " has no " + what);
  };
  uint32_t type = 0, thread = 0;
  // PMODE is bool_inv: clear when shown, so it starts set and ".pack" clears it
  if (has(F_PMODE)) out.v[F_PMODE] = 1;
  while (p.eat(".")) {
    size_t a = p.i;
    while (p.i < line.size() && (isalnum((unsigned char)line[p.i]) || line[p.i] == '_')) p.i++;
    std::string m = line.substr(a, p.i - a);
    uint32_t v = 0;
    auto suffix = [&](const char *pre) {
      size_t n = strlen(pre);
      if (m.compare(0, n, pre) != 0 || m.size() == n) return false;
      char *e;
      v = (uint32_t)strtoul(m.c_str() + n, &e, 10);
      return *e == 0;
    };
    // which field the modifier sets, and to what
    int field = -1;
    const char *what = "";
    for (uint32_t c = 1; c < 16; c++)
      if (m == COND[c]) field = F_COND, what = "condition", v = c;
    for (uint32_t t = 1; t < 8; t++)
      if (m == TYPE[t]) field = F_TYPE_BIT2, what = "type", type = t;
    for (uint32_t r = 1; r < 3; r++)
      if (m == ROUND[r]) field = F_RMODE, what = "rounding", v = r;
    if (field >= 0) {
    } else if (m == "selmsb") field = F_COND, what = "condition", v = 22;
    else if (suffix("cond")) field = F_COND, what = "condition";
    else if (suffix("rnd") || suffix("rmode")) field = F_RMODE, what = "RMODE";
    else if (suffix("ls")) field = F_LEFT_SHIFT, what = "left shift";
    else if (m == "sat") field = F_SAT, what = "sat", v = 1;
    else if (m == "pack") field = F_PMODE, what = "pack", v = 0;
    else if (m == "skphp") field = F_SKPHP, what = "skphp", v = 1;
    else if (m == "unk") field = F_UNK, what = "unk", v = 1;
    else if (m == "hp") field = F_DST_FULL, what = "hp", v = 1;
    else if (m == "t0" || m == "t1" || m == "t01") field = F_LOW_HALF, what = "thread", thread = m == "t0" ? 1 : m == "t1" ? 2 : 3;
    else if (m == "local") field = F_LOCAL, what = "local", v = 1;
    else if (m == "denorm") field = F_DENORM, what = "denorm", v = 1;
    else return err = "unknown modifier ." + m, false;
    if (!need(field, what)) return err = p.err, false;
    if (field != F_TYPE_BIT2 && field != F_LOW_HALF) out.v[field] = v;
  }
  out.v[F_TYPE_BIT2] = type >> 2, out.v[F_TYPE_BIT01] = type & 3;
  out.v[F_LOW_HALF] = thread & 1, out.v[F_HIGH_HALF] = thread >> 1;

  // operands
  std::vector<std::string> ops;
  auto comma = [&](bool first) {
    p.ws();
    if (!first && !p.eat(",")) return p.fail("expected ','");
    p.ws();
    return true;
  };
  // destination slot
  if (!comma(true)) return err = p.err, false;
  if (p.eat("void")) {
    if (has(F_DST_USE)) out.v[F_DST_USE] = 0;
  } else if (p.eat("mem")) {
    if (!need(F_COMPS, "memory destination") || !p.mask(out.v[F_COMPS])) return err = p.err, false;
  } else if (p.eat("t")) {
    uint32_t reg, am, msk;
    if (!need(F_DST, "destination") || !p.num(reg) || !p.amode(am) || !p.mask(msk)) return err = p.err, false;
    if (reg > 0x7f || am > 7) return err = "the destination register does not fit", false;
    out.v[F_DST] = am | reg << 3 | msk << 10;
    out.v[F_DST_USE] = 1;
  } else {
    return err = "bad destination at column " + std::to_string(p.i + 1), false;
  }
  if (has(F_TEX_ID)) {
    if (!comma(false) || !p.eat("tex") || !p.num(out.v[F_TEX_ID]) || !p.swiz(out.v[F_TEX_SWIZ]))
      return err = p.err.empty() ? "bad texture operand" : p.err, false;
  }
  for (int n = 0; n < 3; n++) {
    int base = F_SRC0_USE + 5 * n;
    if (!comma(false)) return err = p.err, false;
    if (p.eat("void")) {
      if (has(base)) out.v[base] = 0;
      continue;
    }
    if (!has(base + 2)) return err = std::string(name) + " has no source " + std::to_string(n), false;
    if (has(base)) out.v[base] = 1;
    uint32_t reg = 0, am = 0, grp = 0, sw = 0;
    if (p.eat("#")) {
      uint32_t v;
      if (!p.num(v) || !p.eat(":")) return err = p.err.empty() ? "bad immediate" : p.err, false;
      int t = -1;
      for (int k = 0; k < 4; k++)
        if (p.eat(IMM_TYPE[k])) t = k;
      if (t < 0 || v >> 20) return err = "bad immediate", false;
      grp = 7, reg = v & 0x1ff, sw = ((v >> 9) & 0xff) | ((v >> 17) & 1) << 8 | ((v >> 18) & 1) << 9;
      am = (uint32_t)t << 1 | v >> 19;
    } else {
      bool neg = p.eat("-"), abs = p.eat("|");
      grp = 99;
      for (uint32_t g : {4u, 3u, 5u, 6u, 0u, 1u, 2u})  // th and uh before t and u
        if (p.eat(RGROUP[g])) {
          grp = g;
          break;
        }
      if (grp == 99 || !p.num(reg) || !p.amode(am) || !p.swiz(sw)) return err = p.err.empty() ? "bad source" : p.err, false;
      if (abs && !p.eat("|")) return err = "unclosed |", false;
      sw |= (uint32_t)neg << 8 | (uint32_t)abs << 9;
    }
    out.v[base + 1] = reg, out.v[base + 2] = sw, out.v[base + 3] = am, out.v[base + 4] = grp;
  }
  if (has(F_TARGET)) {
    if (!comma(false) || !p.eat("@") || !p.num(out.v[F_TARGET])) return err = p.err.empty() ? "bad target" : p.err, false;
  }
  p.ws();
  if (p.eat("{")) {
    for (;;) {
      p.ws();
      if (p.eat("}")) break;
      size_t a = p.i;
      while (p.i < line.size() && (isalnum((unsigned char)line[p.i]) || line[p.i] == '_')) p.i++;
      std::string f = line.substr(a, p.i - a);
      if (!p.eat("=")) return err = "expected '=' after " + f, false;
      if (f == "stray") {
        if (!p.eat("0x") || p.i + 32 > line.size()) return err = "bad stray bits", false;
        out.stray.hi = strtoull(line.substr(p.i, 16).c_str(), nullptr, 16);
        out.stray.lo = strtoull(line.substr(p.i + 16, 16).c_str(), nullptr, 16);
        p.i += 32;
        continue;
      }
      int k = -1;
      for (int j = 0; j < F_COUNT; j++)
        if (f == FIELD_NAMES[j]) k = j;
      if (k < 0 || !has(k)) return err = name + " has no field " + f, false;
      if (!p.num(out.v[k])) return err = "bad value for " + f, false;
    }
  }
  p.ws();
  if (p.i != line.size()) return err = "trailing text at column " + std::to_string(p.i + 1), false;
  // a value wider than its field would be cut by encode: refuse it instead
  const OpDesc &d = OPS[out.op];
  for (int i = 0; i < d.nfields; i++) {
    unsigned w = d.f[i].high - d.f[i].low + 1;
    if (w < 32 && out.v[d.f[i].field] >> w) return err = std::string(FIELD_NAMES[d.f[i].field]) + " does not fit", false;
  }
  return true;
}

}  // namespace gc7000
