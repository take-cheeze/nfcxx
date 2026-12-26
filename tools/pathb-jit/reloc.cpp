// The relocations of x86-64, AArch64 and RISC-V, as a static linker applies them. What is too far for a call or a jump is reached through a stub, which reads
// the address from its slot; a slot is what a global offset table has.
#include <cstring>

#include "jit.h"

namespace pjit {

namespace {

inline bool i32(int64_t v) { return v == (int32_t)v; }
template <class T> T rd(const void *p) {
  T v;
  memcpy(&v, p, sizeof v);
  return v;
}
template <class T> void wr(void *p, T v) { memcpy(p, &v, sizeof v); }

}  // namespace

unsigned char *Region::gotslot(uint64_t addr) {
  auto [it, first] = slots.emplace(addr, ngot);
  unsigned char *p = mem + got + 8 * (size_t)it->second;
  if (first) ngot++, wr(p, addr);
  return p;
}

#if defined __x86_64__

const unsigned machine = EM_X86_64;
const size_t stubsize = 8, slotstubsize = 8;

void slotstub(unsigned char *s, const unsigned char *slot) {   // jmp *slot(%rip)
  memcpy(s, "\xff\x25", 2), wr<int32_t>(s + 2, (int32_t)(slot - (s + 6)));
  s[6] = s[7] = 0xcc;
}

unsigned char *Region::stub(Target &t) {   // jmp *slot(%rip)
  bool made = t.stub >= 0;
  if (!made) t.stub = nstub++;
  unsigned char *s = mem + stubs + stubsize * (size_t)t.stub;
  if (!made) memcpy(s, "\xff\x25", 2), wr<int32_t>(s + 2, (int32_t)(gotslot(t.addr) - (s + 6)));
  return s;
}

bool wants_got(unsigned t) { return t == R_X86_64_GOTPCREL || t == R_X86_64_GOTPCRELX || t == R_X86_64_REX_GOTPCRELX; }
bool wants_near(unsigned t) { return t == R_X86_64_PC32; }
bool wants_low(unsigned t) { return t == R_X86_64_32 || t == R_X86_64_32S; }
size_t relsize(unsigned t) { return t == R_X86_64_NONE ? 0 : t == R_X86_64_64 || t == R_X86_64_PC64 ? 8 : 4; }

void relocate(Region &g, const Relocs &r, const std::string &where) {
  for (size_t k = 0; k < r.n; k++) {
    const Elf64_Rela &x = r.rel[k];
    const unsigned type = (unsigned)ELF64_R_TYPE(x.r_info);
    unsigned char *p = r.base + x.r_offset;
    Target &t = *r.t[ELF64_R_SYM(x.r_info)];
    const int64_t S = (int64_t)t.addr, A = x.r_addend, P = (int64_t)p;
    int64_t v;
    switch (type) {
      case R_X86_64_NONE: break;
      case R_X86_64_64: wr<int64_t>(p, S + A); break;
      case R_X86_64_PC64: wr<int64_t>(p, S + A - P); break;
      case R_X86_64_PC32: case R_X86_64_PLT32:
        v = S + A - P;
        if (!i32(v) && type == R_X86_64_PLT32) v = (int64_t)g.stub(t) + A - P;
        if (!i32(v)) throw Failed(where + "a reference that is further than 2 GB");
        wr<int32_t>(p, (int32_t)v);
        break;
      case R_X86_64_GOTPCREL: case R_X86_64_GOTPCRELX: case R_X86_64_REX_GOTPCRELX:
        // (mov slot(%rip), %r: lea sym(%rip), %r is as good where it reaches)
        if (type != R_X86_64_GOTPCREL && A == -4 && p[-2] == 0x8b && i32(S + A - P)) p[-2] = 0x8d, wr<int32_t>(p, (int32_t)(S + A - P));
        else wr<int32_t>(p, (int32_t)((int64_t)g.gotslot(t.addr) + A - P));
        break;
      case R_X86_64_32: case R_X86_64_32S:
        v = S + A;
        if (type == R_X86_64_32 ? (uint64_t)v > UINT32_MAX : !i32(v)) throw Failed(where + "an address as a 32-bit number");
        wr<int32_t>(p, (int32_t)v);
        break;
      default: throw Failed(where + "relocation type " + std::to_string(type) + " is not supported");
    }
  }
}

#elif defined __aarch64__

const unsigned machine = EM_AARCH64;
const size_t stubsize = 16, slotstubsize = 16;

void slotstub(unsigned char *s, const unsigned char *slot) {   // adrp x16, slot; ldr x16, [x16, low 12 bits of slot]; br x16
  const int64_t pages = (((int64_t)slot & ~(int64_t)0xfff) - ((int64_t)s & ~(int64_t)0xfff)) >> 12;
  wr<uint32_t>(s, 0x90000010u | ((uint32_t)pages & 3) << 29 | ((uint32_t)(pages >> 2) & 0x7ffff) << 5);
  wr<uint32_t>(s + 4, 0xf9400210u | (uint32_t)(((uint64_t)slot & 0xfff) >> 3) << 10);
  wr<uint32_t>(s + 8, 0xd61f0200u);
  wr<uint32_t>(s + 12, 0xd503201fu);
}

unsigned char *Region::stub(Target &t) {   // ldr x16, 8; br x16; the address
  bool made = t.stub >= 0;
  if (!made) t.stub = nstub++;
  unsigned char *s = mem + stubs + stubsize * (size_t)t.stub;
  if (!made) memcpy(s, "\x50\x00\x00\x58\x00\x02\x1f\xd6", 8), wr<uint64_t>(s + 8, t.addr);
  return s;
}

bool wants_got(unsigned t) { return t == R_AARCH64_ADR_GOT_PAGE || t == R_AARCH64_LD64_GOT_LO12_NC || t == R_AARCH64_GOTPCREL32; }
bool wants_near(unsigned t) { return t == R_AARCH64_ADR_PREL_PG_HI21 || t == R_AARCH64_PREL32; }
bool wants_low(unsigned t) { return t == R_AARCH64_ABS32; }
size_t relsize(unsigned t) { return t == R_AARCH64_NONE ? 0 : t == R_AARCH64_ABS64 || t == R_AARCH64_PREL64 ? 8 : 4; }

namespace {
void put(unsigned char *p, uint32_t clear, uint32_t set) { wr<uint32_t>(p, (rd<uint32_t>(p) & ~clear) | set); }
int64_t page(int64_t a) { return a & ~(int64_t)0xfff; }
}  // namespace

void relocate(Region &g, const Relocs &r, const std::string &where) {
  for (size_t k = 0; k < r.n; k++) {
    const Elf64_Rela &x = r.rel[k];
    const unsigned type = (unsigned)ELF64_R_TYPE(x.r_info);
    unsigned char *p = r.base + x.r_offset;
    Target &t = *r.t[ELF64_R_SYM(x.r_info)];
    const int64_t P = (int64_t)p;
    int64_t v = (int64_t)t.addr + x.r_addend, d = v - P;
    auto far = [&](int bits) {
      if (d < -((int64_t)1 << bits) || d >= (int64_t)1 << bits) throw Failed(where + "a reference that is too far for its instruction");
    };
    auto adr = [&]() { put(p, 3u << 29 | 0x7ffff << 5, ((uint32_t)d & 3) << 29 | ((uint32_t)(d >> 2) & 0x7ffff) << 5); };
    auto low = [&](int shift) { put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> shift) << 10); };
    switch (type) {
      case R_AARCH64_NONE: break;
      case R_AARCH64_ABS64: wr<int64_t>(p, v); break;
      case R_AARCH64_PREL64: wr<int64_t>(p, d); break;
      case R_AARCH64_ABS32:
        if (!i32(v) && (uint64_t)v > UINT32_MAX) throw Failed(where + "an address as a 32-bit number");
        wr<int32_t>(p, (int32_t)v);
        break;
      case R_AARCH64_PREL32: far(31), wr<int32_t>(p, (int32_t)d); break;
      case R_AARCH64_GOTPCREL32: d = (int64_t)g.gotslot(t.addr) + x.r_addend - P, far(31), wr<int32_t>(p, (int32_t)d); break;
      case R_AARCH64_CALL26: case R_AARCH64_JUMP26:
        if (d < -((int64_t)1 << 27) || d >= (int64_t)1 << 27) d = (int64_t)g.stub(t) - P;
        far(27), put(p, 0x03ffffff, (uint32_t)(d >> 2) & 0x03ffffff);
        break;
      case R_AARCH64_CONDBR19: case R_AARCH64_LD_PREL_LO19: far(20), put(p, 0x7ffff << 5, ((uint32_t)(d >> 2) & 0x7ffff) << 5); break;
      case R_AARCH64_TSTBR14: far(15), put(p, 0x3fff << 5, ((uint32_t)(d >> 2) & 0x3fff) << 5); break;
      case R_AARCH64_ADR_PREL_LO21: far(20), adr(); break;
      case R_AARCH64_ADR_GOT_PAGE: v = (int64_t)g.gotslot((uint64_t)v); [[fallthrough]];
      case R_AARCH64_ADR_PREL_PG_HI21: case R_AARCH64_ADR_PREL_PG_HI21_NC:
        d = (page(v) - page(P)) >> 12;
        if (type != R_AARCH64_ADR_PREL_PG_HI21_NC) far(20);
        adr();
        break;
      case R_AARCH64_ADD_ABS_LO12_NC: case R_AARCH64_LDST8_ABS_LO12_NC: low(0); break;
      case R_AARCH64_LDST16_ABS_LO12_NC: low(1); break;
      case R_AARCH64_LDST32_ABS_LO12_NC: low(2); break;
      case R_AARCH64_LD64_GOT_LO12_NC: v = (int64_t)g.gotslot((uint64_t)v); [[fallthrough]];
      case R_AARCH64_LDST64_ABS_LO12_NC: low(3); break;
      case R_AARCH64_LDST128_ABS_LO12_NC: low(4); break;
      case R_AARCH64_MOVW_UABS_G0: case R_AARCH64_MOVW_UABS_G0_NC: case R_AARCH64_MOVW_UABS_G1: case R_AARCH64_MOVW_UABS_G1_NC:
      case R_AARCH64_MOVW_UABS_G2: case R_AARCH64_MOVW_UABS_G2_NC: case R_AARCH64_MOVW_UABS_G3: {
        int n = type == R_AARCH64_MOVW_UABS_G3 ? 3 : type >= R_AARCH64_MOVW_UABS_G2 ? 2 : type >= R_AARCH64_MOVW_UABS_G1 ? 1 : 0;
        put(p, 0xffff << 5, (uint32_t)((uint64_t)v >> 16 * n & 0xffff) << 5);
        break;
      }
      default: throw Failed(where + "relocation type " + std::to_string(type) + " is not supported");
    }
  }
}

#elif defined __riscv && __riscv_xlen == 64

const unsigned machine = EM_RISCV;
const size_t stubsize = 24, slotstubsize = 16;

void slotstub(unsigned char *s, const unsigned char *slot) {   // auipc t1, slot; ld t1, its low 12 bits(t1); jr t1
  const int64_t v = (int64_t)slot - (int64_t)s;
  wr<uint32_t>(s, 0x00000317u | ((uint32_t)((v + 0x800) >> 12) & 0xfffff) << 12);
  wr<uint32_t>(s + 4, 0x00033303u | ((uint32_t)v & 0xfff) << 20);
  wr<uint32_t>(s + 8, 0x00030067u);
  wr<uint32_t>(s + 12, 0x00000013u);
}

unsigned char *Region::stub(Target &t) {   // auipc t1, 0; ld t1, 16(t1); jr t1; nop; the address
  bool made = t.stub >= 0;
  if (!made) t.stub = nstub++;
  unsigned char *s = mem + stubs + stubsize * (size_t)t.stub;
  if (!made) {
    static const uint32_t code[4] = {0x00000317, 0x01033303, 0x00030067, 0x00000013};
    memcpy(s, code, 16), wr<uint64_t>(s + 16, t.addr);
  }
  return s;
}

bool wants_got(unsigned t) { return t == R_RISCV_GOT_HI20; }
bool wants_near(unsigned t) { return t == R_RISCV_PCREL_HI20; }
bool wants_low(unsigned t) { return t == R_RISCV_32 || t == R_RISCV_HI20; }
size_t relsize(unsigned t) {
  switch (t) {
    case R_RISCV_NONE: case R_RISCV_RELAX: case R_RISCV_ALIGN: return 0;
    case R_RISCV_64: case R_RISCV_ADD64: case R_RISCV_SUB64: case R_RISCV_CALL: case R_RISCV_CALL_PLT: return 8;
    case R_RISCV_ADD8: case R_RISCV_SUB8: case R_RISCV_SET8: case R_RISCV_SET6: case R_RISCV_SUB6: return 1;
    case R_RISCV_ADD16: case R_RISCV_SUB16: case R_RISCV_SET16: case R_RISCV_RVC_BRANCH: case R_RISCV_RVC_JUMP: return 2;
    default: return 4;
  }
}

namespace {
// auipc has the high 20 bits of V, rounded for the 12 with a sign that the next instruction adds.
bool reach(int64_t v) { return v >= -((int64_t)1 << 31) - 0x800 && v < ((int64_t)1 << 31) - 0x800; }
void hi20(unsigned char *p, int64_t v) { wr<uint32_t>(p, (rd<uint32_t>(p) & 0xfff) | ((uint32_t)((v + 0x800) >> 12) & 0xfffff) << 12); }
void lo12i(unsigned char *p, int64_t v) { wr<uint32_t>(p, (rd<uint32_t>(p) & 0xfffff) | ((uint32_t)v & 0xfff) << 20); }
void lo12s(unsigned char *p, int64_t v) {
  uint32_t lo = (uint32_t)v & 0xfff;
  wr<uint32_t>(p, (rd<uint32_t>(p) & 0x1fff07f) | (lo >> 5) << 25 | (lo & 0x1f) << 7);
}
template <class T> void add(unsigned char *p, int64_t v) { wr<T>(p, (T)(rd<T>(p) + (T)v)); }
}  // namespace

void relocate(Region &g, const Relocs &r, const std::string &where) {
  // what the auipc at an address was given, for the instructions with its low 12 bits, which name the auipc's label
  std::unordered_map<int64_t, int64_t> high;
  for (size_t k = 0; k < r.n; k++) {
    const Elf64_Rela &x = r.rel[k];
    const unsigned type = (unsigned)ELF64_R_TYPE(x.r_info);
    if (type != R_RISCV_PCREL_HI20 && type != R_RISCV_GOT_HI20) continue;
    unsigned char *p = r.base + x.r_offset;
    Target &t = *r.t[ELF64_R_SYM(x.r_info)];
    int64_t v = (type == R_RISCV_GOT_HI20 ? (int64_t)g.gotslot(t.addr + (uint64_t)x.r_addend) : (int64_t)t.addr + x.r_addend) - (int64_t)p;
    if (!reach(v)) throw Failed(where + "a reference that is further than 2 GB");
    hi20(p, v);
    high[(int64_t)p] = v;
  }
  for (size_t k = 0; k < r.n; k++) {
    const Elf64_Rela &x = r.rel[k];
    const unsigned type = (unsigned)ELF64_R_TYPE(x.r_info);
    unsigned char *p = r.base + x.r_offset;
    Target &t = *r.t[ELF64_R_SYM(x.r_info)];
    const int64_t P = (int64_t)p, SA = (int64_t)t.addr + x.r_addend;
    int64_t v = SA - P;
    uint64_t u = (uint64_t)v;
    auto far = [&](int bits) {
      if (v < -((int64_t)1 << bits) || v >= (int64_t)1 << bits) throw Failed(where + "a reference that is too far for its instruction");
      u = (uint64_t)v;
    };
    switch (type) {
      case R_RISCV_NONE: case R_RISCV_RELAX: case R_RISCV_ALIGN: case R_RISCV_PCREL_HI20: case R_RISCV_GOT_HI20: break;
      case R_RISCV_64: wr<int64_t>(p, SA); break;
      case R_RISCV_32:
        if (!i32(SA) && (uint64_t)SA > UINT32_MAX) throw Failed(where + "an address as a 32-bit number");
        wr<int32_t>(p, (int32_t)SA);
        break;
      case R_RISCV_32_PCREL: far(31), wr<int32_t>(p, (int32_t)v); break;
      case R_RISCV_ADD8: add<uint8_t>(p, SA); break;
      case R_RISCV_SUB8: add<uint8_t>(p, -SA); break;
      case R_RISCV_SET8: *p = (uint8_t)SA; break;
      case R_RISCV_SET6: *p = (uint8_t)((*p & 0xc0) | (SA & 0x3f)); break;
      case R_RISCV_SUB6: *p = (uint8_t)((*p & 0xc0) | ((*p - SA) & 0x3f)); break;
      case R_RISCV_ADD16: add<uint16_t>(p, SA); break;
      case R_RISCV_SUB16: add<uint16_t>(p, -SA); break;
      case R_RISCV_SET16: wr<uint16_t>(p, (uint16_t)SA); break;
      case R_RISCV_ADD32: add<uint32_t>(p, SA); break;
      case R_RISCV_SUB32: add<uint32_t>(p, -SA); break;
      case R_RISCV_SET32: wr<uint32_t>(p, (uint32_t)SA); break;
      case R_RISCV_ADD64: add<uint64_t>(p, SA); break;
      case R_RISCV_SUB64: add<uint64_t>(p, -SA); break;
      case R_RISCV_CALL: case R_RISCV_CALL_PLT:   // auipc ra; jalr ra
        if (!reach(v)) v = (int64_t)g.stub(t) - P;
        hi20(p, v), lo12i(p + 4, v);
        break;
      case R_RISCV_JAL:
        if (v < -(1 << 20) || v >= 1 << 20) v = (int64_t)g.stub(t) - P;
        far(20);
        wr<uint32_t>(p, (rd<uint32_t>(p) & 0xfff) | (uint32_t)((u >> 20 & 1) << 31 | (u >> 1 & 0x3ff) << 21 | (u >> 11 & 1) << 20 | (u >> 12 & 0xff) << 12));
        break;
      case R_RISCV_BRANCH:
        far(12);
        wr<uint32_t>(p, (rd<uint32_t>(p) & 0x1fff07f) | (uint32_t)((u >> 12 & 1) << 31 | (u >> 5 & 0x3f) << 25 | (u >> 1 & 0xf) << 8 | (u >> 11 & 1) << 7));
        break;
      case R_RISCV_RVC_JUMP:
        far(11);
        wr<uint16_t>(p, (uint16_t)((rd<uint16_t>(p) & 0xe003) | (u >> 11 & 1) << 12 | (u >> 4 & 1) << 11 | (u >> 8 & 3) << 9 | (u >> 10 & 1) << 8 | (u >> 6 & 1) << 7 |
                                   (u >> 7 & 1) << 6 | (u >> 1 & 7) << 3 | (u >> 5 & 1) << 2));
        break;
      case R_RISCV_RVC_BRANCH:
        far(8);
        wr<uint16_t>(p, (uint16_t)((rd<uint16_t>(p) & 0xe383) | (u >> 8 & 1) << 12 | (u >> 3 & 3) << 10 | (u >> 6 & 3) << 5 | (u >> 1 & 3) << 3 | (u >> 5 & 1) << 2));
        break;
      case R_RISCV_PCREL_LO12_I: case R_RISCV_PCREL_LO12_S: {
        auto it = high.find((int64_t)t.addr);
        if (it == high.end()) throw Failed(where + "the low bits of no reference");
        (type == R_RISCV_PCREL_LO12_I ? lo12i : lo12s)(p, it->second);
        break;
      }
      case R_RISCV_HI20: case R_RISCV_LO12_I: case R_RISCV_LO12_S:
        if (!reach(SA)) throw Failed(where + "an address as a 32-bit number");
        (type == R_RISCV_HI20 ? hi20 : type == R_RISCV_LO12_I ? lo12i : lo12s)(p, SA);
        break;
      default: throw Failed(where + "relocation type " + std::to_string(type) + " is not supported");
    }
  }
}

#else
#error "pathb-jit: no loader for this machine"
#endif

}  // namespace pjit
