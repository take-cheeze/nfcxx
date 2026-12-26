// macOS on arm64: its assembler's objects are Mach-O (tools/qbe-as makes them of the code, cc of what qbe-as refuses). Here one becomes the ELF object
// that says the same, so that there is one loader. The names lose their leading underscore, as the interface's and dlsym's have none.
// PATHB_JIT_MACHO is defined on macOS, and for a build on arm64 Linux that tests this file and Apple's calling convention there.
#include "jit.h"

#if defined PATHB_JIT_MACHO
#include <cstring>

namespace pjit {

namespace {

// <mach-o/loader.h>, <mach-o/nlist.h> and <mach-o/arm64/reloc.h>, which Linux has not
struct Header {
  uint32_t magic, cpu, sub, type, ncmds, size, flags, reserved;
};
struct Command {
  uint32_t cmd, size;
};
struct Segment {
  uint32_t cmd, size;
  char name[16];
  uint64_t addr, vmsize, off, filesize;
  uint32_t maxprot, prot, nsects, flags;
};
struct Section {
  char name[16], segment[16];
  uint64_t addr, size;
  uint32_t off, align, reloff, nreloc, flags, r1, r2, r3;
};
struct Symtab {
  uint32_t cmd, size, symoff, nsyms, stroff, strsize;
};
struct Nlist {
  uint32_t name;
  uint8_t type, sect;
  uint16_t desc;
  uint64_t value;
};
struct Reloc {
  uint32_t at, info;
  uint32_t symbol() const { return info & 0xffffff; }
  bool pcrel() const { return info >> 24 & 1; }
  uint32_t size() const { return 1u << (info >> 25 & 3); }
  bool external() const { return info >> 27 & 1; }
  uint32_t type() const { return info >> 28; }
};
enum { LcSymtab = 2, LcSegment = 0x19 };
enum : uint8_t { Stab = 0xe0, Type = 0x0e, Abs = 0x02, Sect = 0x0e, PrivateExt = 0x10, Ext = 0x01 };
enum : uint16_t { WeakRef = 0x40, WeakDef = 0x80 };
enum { ZeroFill = 1, InitPointers = 9, TermPointers = 10, GbZeroFill = 12, TlvRegular = 0x11, TlvZeroFill = 0x12, TlvVariables = 0x13, TlvLast = 0x15, InitOffsets = 0x16 };
enum { Unsigned, Subtractor, Branch26, Page21, PageOff12, GotPage21, GotPageOff12, PointerToGot, TlvpPage21, TlvpPageOff12, Addend };

std::string_view fixed(const char (&s)[16]) { return {s, strnlen(s, 16)}; }
template <class T> T read(const std::string &f, uint64_t at) {
  if (at > f.size() || sizeof(T) > f.size() - at) throw Failed("a bad Mach-O object");
  T v;
  memcpy(&v, f.data() + at, sizeof v);
  return v;
}

// The relocation of a load, a store or an add with the low 12 bits of an address: by how many bytes it moves.
uint32_t low12(uint32_t w) {
  if ((w & 0x3b000000) != 0x39000000) return R_AARCH64_ADD_ABS_LO12_NC;
  if ((w & 0x04800000) == 0x04800000) return R_AARCH64_LDST128_ABS_LO12_NC;
  static const uint32_t t[4] = {R_AARCH64_LDST8_ABS_LO12_NC, R_AARCH64_LDST16_ABS_LO12_NC, R_AARCH64_LDST32_ABS_LO12_NC, R_AARCH64_LDST64_ABS_LO12_NC};
  return t[w >> 30];
}

}  // namespace

std::string elf_of(const std::string &f) {
  if (f.compare(0, SELFMAG, ELFMAG) == 0) return f;
  const Header h = read<Header>(f, 0);
  if (h.magic != 0xfeedfacf || h.cpu != 0x0100000c || h.type != 1) throw Failed("an object that is not one of this machine");
  std::vector<Section> sect(1);   // from 1, as symbols and relocations count them
  Symtab st{};
  uint64_t at = sizeof h;
  for (uint32_t k = 0; k < h.ncmds; k++) {
    const Command c = read<Command>(f, at);
    if (c.size < sizeof c) throw Failed("a bad Mach-O object");
    if (c.cmd == LcSymtab) st = read<Symtab>(f, at);
    if (c.cmd == LcSegment)
      for (uint32_t i = 0, n = read<Segment>(f, at).nsects; i < n; i++) sect.push_back(read<Section>(f, at + sizeof(Segment) + i * sizeof(Section)));
    at += c.size;
  }

  // The ELF sections: a null one, those of the object under their numbers, then the relocations', the symbols, their names, the sections' names.
  const size_t n = sect.size();
  std::vector<Elf64_Shdr> out(n);
  std::vector<std::vector<Elf64_Rela>> rela(n);
  std::vector<std::string> body(n);
  std::string names(1, '\0');
  auto name = [&](std::string_view s) {
    const uint32_t p = (uint32_t)names.size();
    names.append(s);
    names += '\0';
    return p;
  };
  for (size_t k = 1; k < n; k++) {
    const Section &s = sect[k];
    Elf64_Shdr &o = out[k];
    const std::string_view seg = fixed(s.segment), sn = fixed(s.name);
    const int type = (int)(s.flags & 0xff);
    if (seg == "__LD" || seg == "__DWARF" || s.flags & 0x02000000) {   // (for the linker or a debugger)
      o.sh_type = SHT_NULL;
      continue;
    }
    if (type == InitOffsets || (type >= TlvVariables && type <= TlvLast)) throw Failed("the section " + std::string(sn) + " is not supported");
    const bool zero = type == ZeroFill || type == GbZeroFill || type == TlvZeroFill;
    o.sh_type = zero ? SHT_NOBITS : SHT_PROGBITS;
    o.sh_flags = SHF_ALLOC | (seg == "__TEXT" ? 0 : SHF_WRITE) | (type == TlvRegular || type == TlvZeroFill ? SHF_TLS : 0);
    if (s.flags & 0x80000400) o.sh_flags |= SHF_EXECINSTR;   // (instructions: what the loader takes an exported function by, for its slot)
    o.sh_size = s.size;
    o.sh_addralign = (uint64_t)1 << (s.align < 32 ? s.align : 31);
    o.sh_name = name(sn == "__eh_frame" ? ".eh_frame" : type == InitPointers ? ".init_array" : type == TermPointers ? ".fini_array" : sn);
    if (zero) continue;
    if (s.off > f.size() || s.size > f.size() - s.off) throw Failed("a bad Mach-O object");
    body[k] = f.substr(s.off, s.size);
  }

  // The symbols: the sections', then the object's under their numbers + n (whose order ELF wants to be another one, but this loader does not).
  std::string strings(1, '\0');
  std::vector<Elf64_Sym> syms(n);
  for (size_t k = 1; k < n; k++) syms[k].st_info = ELF64_ST_INFO(STB_LOCAL, STT_SECTION), syms[k].st_shndx = (uint16_t)k;
  if (st.stroff > f.size() || st.strsize > f.size() - st.stroff) throw Failed("a bad Mach-O object");
  for (uint32_t k = 0; k < st.nsyms; k++) {
    const Nlist y = read<Nlist>(f, st.symoff + (uint64_t)k * sizeof(Nlist));
    Elf64_Sym o{};
    const char *s = y.name < st.strsize ? f.data() + st.stroff + y.name : "";
    size_t len = y.name < st.strsize ? strnlen(s, st.strsize - y.name) : 0;
    if (len && *s == '_') s++, len--;
    o.st_name = (uint32_t)strings.size();
    strings.append(s, len);
    strings += '\0';
    int bind = y.type & Ext ? y.desc & WeakDef ? STB_WEAK : STB_GLOBAL : STB_LOCAL, type = STT_NOTYPE;
    if (y.type & Stab) type = STT_FILE, bind = STB_LOCAL, o.st_shndx = SHN_ABS;   // (a debugger's: the loader skips it)
    else if ((y.type & Type) == Abs) o.st_shndx = SHN_ABS, o.st_value = y.value;
    else if ((y.type & Type) == Sect) {
      if (!y.sect || y.sect >= n) throw Failed("a bad Mach-O object");
      o.st_shndx = y.sect, o.st_value = y.value - sect[y.sect].addr;
      if (out[y.sect].sh_flags & SHF_TLS) type = STT_TLS;
    } else if (y.value)   // (common: so many bytes, and the logarithm of the alignment)
      o.st_shndx = SHN_COMMON, o.st_size = y.value, o.st_value = (uint64_t)1 << (y.desc >> 8 & 15), bind = STB_GLOBAL;
    else
      bind = y.desc & WeakRef ? STB_WEAK : STB_GLOBAL;
    o.st_info = (unsigned char)ELF64_ST_INFO(bind, type);
    if (!(y.type & Stab) && y.type & PrivateExt) o.st_other = STV_HIDDEN;
    syms.push_back(o);
  }

  // The relocations. What is in the place already is a part of the addend.
  for (size_t k = 1; k < n; k++) {
    if (out[k].sh_type != SHT_PROGBITS) continue;
    const Section &s = sect[k];
    std::string &b = body[k];
    int64_t add = 0, sub = 0;
    bool minus = false;
    for (uint32_t i = 0; i < s.nreloc; i++) {
      const Reloc r = read<Reloc>(f, s.reloff + (uint64_t)i * sizeof(Reloc));
      if (r.type() == Addend) {
        add = (int32_t)(r.symbol() << 8) >> 8;
        continue;
      }
      const uint32_t size = r.size();
      if (r.at > b.size() || size > b.size() - r.at) throw Failed("a bad Mach-O object");
      if (r.external() ? r.symbol() >= st.nsyms : !r.symbol() || r.symbol() >= n) throw Failed("a bad Mach-O object");
      size_t sym = r.external() ? n + r.symbol() : r.symbol();
      if (r.type() == Subtractor) {   // the next one's, less this: which has to be in this section, whose distance to the place is known
        if (!r.external() || syms[sym].st_shndx != k) throw Failed("a difference of symbols in other sections is not supported");
        sub = (int64_t)syms[sym].st_value;
        minus = true;
        continue;
      }
      uint32_t type = 0, w = 0;
      memcpy(&w, &b[r.at], size < 4 ? size : 4);
      int64_t within = 0;   // how far behind the symbol
      if (!r.external()) add -= (int64_t)sect[sym].addr;   // (an address in the object, not one in its section)
      switch (r.type()) {
        case Unsigned:
          if (size == 8) {
            int64_t v;
            memcpy(&v, &b[r.at], 8);
            add += v, type = minus ? R_AARCH64_PREL64 : R_AARCH64_ABS64;
          } else if (size == 4)
            add += (int32_t)w, type = minus ? R_AARCH64_PREL32 : R_AARCH64_ABS32;
          within = add;
          if (minus) add += (int64_t)r.at - sub;
          break;
        case Branch26: type = R_AARCH64_CALL26; break;
        case Page21: type = R_AARCH64_ADR_PREL_PG_HI21, within = add; break;
        case PageOff12: type = low12(w), within = add; break;
        case GotPage21: type = R_AARCH64_ADR_GOT_PAGE; break;
        case GotPageOff12: type = R_AARCH64_LD64_GOT_LO12_NC; break;
        case PointerToGot:   // (what is in the place is the assembler's, and the linker does not read it)
          if (r.pcrel() && size == 4) type = R_AARCH64_GOTPCREL32;
          break;
      }
      if (!type || (minus && r.type() != Unsigned)) throw Failed("Mach-O relocation type " + std::to_string(r.type()) + " is not supported");
      // A place inside a function (a jump table's target) is the function's symbol and a distance here. It is one in the section for the loader, to
      // which the symbol of a function with a slot is the slot's stub.
      if (const size_t in = syms[sym].st_shndx; within && r.external() && in && in < n && out[in].sh_flags & SHF_EXECINSTR) add += (int64_t)syms[sym].st_value, sym = in;
      Elf64_Rela o;
      o.r_offset = r.at, o.r_info = ELF64_R_INFO((uint64_t)sym, type), o.r_addend = add;
      rela[k].push_back(o);
      add = 0, minus = false;
    }
  }

  std::string e(sizeof(Elf64_Ehdr), '\0');
  auto place = [&](Elf64_Shdr &o, const void *p, size_t size) {
    while (e.size() % 8) e += '\0';
    o.sh_offset = e.size(), o.sh_size = size;
    e.append((const char *)p, size);
  };
  for (size_t k = 1; k < n; k++)
    if (out[k].sh_type == SHT_PROGBITS) place(out[k], body[k].data(), body[k].size());
  const uint32_t symtab = (uint32_t)n;
  Elf64_Shdr o{};
  o.sh_type = SHT_SYMTAB, o.sh_link = symtab + 1, o.sh_entsize = sizeof(Elf64_Sym), o.sh_addralign = 8, o.sh_name = name(".symtab");
  place(o, syms.data(), syms.size() * sizeof(Elf64_Sym)), out.push_back(o);
  o = Elf64_Shdr{};
  o.sh_type = SHT_STRTAB, o.sh_addralign = 1, o.sh_name = name(".strtab");
  place(o, strings.data(), strings.size()), out.push_back(o);
  for (size_t k = 1; k < n; k++) {
    if (rela[k].empty()) continue;
    o = Elf64_Shdr{};
    o.sh_type = SHT_RELA, o.sh_link = symtab, o.sh_info = (uint32_t)k, o.sh_entsize = sizeof(Elf64_Rela), o.sh_addralign = 8, o.sh_name = name(".rela");
    place(o, rela[k].data(), rela[k].size() * sizeof(Elf64_Rela)), out.push_back(o);
  }
  o = Elf64_Shdr{};
  o.sh_type = SHT_STRTAB, o.sh_addralign = 1, o.sh_name = name(".shstrtab");
  place(o, names.data(), names.size()), out.push_back(o);
  while (e.size() % 8) e += '\0';
  Elf64_Ehdr eh{};
  memcpy(eh.e_ident, ELFMAG, SELFMAG);
  eh.e_ident[EI_CLASS] = ELFCLASS64, eh.e_ident[EI_DATA] = ELFDATA2LSB, eh.e_ident[EI_VERSION] = EV_CURRENT;
  eh.e_type = ET_REL, eh.e_machine = EM_AARCH64, eh.e_version = EV_CURRENT, eh.e_ehsize = sizeof eh, eh.e_shentsize = sizeof(Elf64_Shdr);
  eh.e_shoff = e.size(), eh.e_shnum = (uint16_t)out.size(), eh.e_shstrndx = (uint16_t)(out.size() - 1);
  e.append((const char *)out.data(), out.size() * sizeof(Elf64_Shdr));
  memcpy(&e[0], &eh, sizeof eh);
  return e;
}

}  // namespace pjit
#endif
