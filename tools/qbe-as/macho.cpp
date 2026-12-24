// Mach-O objects for macOS (x86-64 and arm64), as clang's integrated assembler writes them.
//
// The linker moves "atoms": what is between two symbols that it sees. A label that starts with L is not one, so a reference to it is
// one to the atom it is in and an offset, or, where there is no atom, to its section.
#include "qbe-as.h"

#include <algorithm>
#include <climits>
#include <cstring>

namespace {

enum : uint32_t {
	PURE_INSTRUCTIONS = 0x80000000, NO_TOC = 0x40000000, STRIP_STATIC_SYMS = 0x20000000, NO_DEAD_STRIP = 0x10000000,
	LIVE_SUPPORT = 0x08000000, DEBUG = 0x02000000, SOME_INSTRUCTIONS = 0x400,
	ZEROFILL = 1, CSTRINGS = 2, LITERAL4 = 3, LITERAL8 = 4, MOD_INIT = 9, MOD_TERM = 10, COALESCED = 11, LITERAL16 = 14,
	TLV_REGULAR = 0x11, TLV_ZEROFILL = 0x12, TLV_VARIABLES = 0x13, TLV_INIT = 0x15,
};

struct Named {
	const char *n;
	uint32_t v;
};
const Named types[] = {{"regular", 0}, {"zerofill", ZEROFILL}, {"cstring_literals", CSTRINGS}, {"4byte_literals", LITERAL4},
                       {"8byte_literals", LITERAL8}, {"16byte_literals", LITERAL16}, {"mod_init_funcs", MOD_INIT}, {"mod_term_funcs", MOD_TERM},
                       {"coalesced", COALESCED}, {"thread_local_regular", TLV_REGULAR}, {"thread_local_zerofill", TLV_ZEROFILL},
                       {"thread_local_variables", TLV_VARIABLES}, {"thread_local_init_function_pointers", TLV_INIT}};
const Named attributes[] = {{"none", 0}, {"pure_instructions", PURE_INSTRUCTIONS}, {"no_toc", NO_TOC}, {"strip_static_syms", STRIP_STATIC_SYMS},
                            {"no_dead_strip", NO_DEAD_STRIP}, {"live_support", LIVE_SUPPORT}, {"debug", DEBUG}};

// the directives that name a section
const struct {
	const char *d, *n;
	uint32_t flags;
} known[] = {{".text", "__TEXT,__text", PURE_INSTRUCTIONS}, {".data", "__DATA,__data", 0}, {".bss", "__DATA,__bss", ZEROFILL}, {".const", "__TEXT,__const", 0},
             {".const_data", "__DATA,__const", 0}, {".cstring", "__TEXT,__cstring", CSTRINGS}, {".literal4", "__TEXT,__literal4", LITERAL4},
             {".literal8", "__TEXT,__literal8", LITERAL8}, {".literal16", "__TEXT,__literal16", LITERAL16},
             {".mod_init_func", "__DATA,__mod_init_func", MOD_INIT}, {".mod_term_func", "__DATA,__mod_term_func", MOD_TERM}};

bool zerofill(uint32_t flags) { return (flags & 0xff) == ZEROFILL || (flags & 0xff) == TLV_ZEROFILL; }

uint32_t find(const Named *from, const Named *to, const std::string &n, const char *what) {
	for (; from < to; from++)
		if (n == from->n)
			return from->v;
	refuse(std::string("section ") + what + " not supported: " + n);
}

// (a relocation's second word, less the symbol)
uint32_t info(uint32_t type, bool pcrel, uint32_t log2) { return type << 28 | log2 << 25 | (uint32_t)pcrel << 24; }
constexpr uint32_t EXTERN = 1u << 27;

} // namespace

// Whether its contents are not by symbol, but of a size or a string each: a label in it is in no atom.
static bool no_atoms(const Section &s) {
	const uint32_t t = s.macho & 0xff;
	return t == CSTRINGS || t == LITERAL4 || t == LITERAL8 || t == LITERAL16 || t == MOD_INIT || t == MOD_TERM;
}

Section *Asm::macho_section(const std::string &n, uint32_t flags) {
	auto it = by_name.find(n);
	if (it != by_name.end()) {
		if ((it->second->macho ^ flags) & ~SOME_INSTRUCTIONS)
			refuse("section attributes changed: " + n);
		return it->second;
	}
	Section *s = section(n, "", zerofill(flags) ? 8 : 1, 2 | (flags & PURE_INSTRUCTIONS ? 4 : 0), 0);
	s->macho = flags;
	if (arch == Arch::ARM64) { // a symbol at the start of each, so that there is always an atom
		names.push_back("ltmp" + std::to_string(sections.size() - 1));
		if (symtab.count(names.back()))
			refuse("a symbol with the name " + names.back());
		Sym *l = sym(names.back());
		l->sec = s;
		l->atom = l;
		s->atoms.push_back(l);
	}
	return s;
}

const Sym *Asm::atom_at(const Section &s, uint32_t frag, uint64_t off) const {
	auto a = std::upper_bound(s.atoms.begin(), s.atoms.end(), std::make_pair(frag, off),
	                          [](const std::pair<uint32_t, uint64_t> &x, const Sym *b) { return x < std::make_pair(b->frag, b->off); });
	return a == s.atoms.begin() ? nullptr : a[-1];
}

bool Asm::macho_directive(std::string_view d) {
	auto symbol = [&]() {
		std::string_view n = name();
		if (n.empty())
			refuse("symbol expected");
		return sym(n);
	};
	auto part = [&]() {
		ws();
		const char *q = p;
		while (in_name(*q))
			q++;
		std::string s(p, q);
		p = q;
		if (s.empty() || s.size() > 16 + 20)
			refuse("section name not supported");
		return s;
	};
	auto small = [&](int64_t v, int64_t most) {
		if (v < 0 || v > most)
			refuse("number out of range");
		return (uint64_t)v;
	};
	for (auto &k : known)
		if (d == k.d) {
			change(macho_section(k.n, k.flags));
			return true;
		}
	if (d == ".section") {
		std::string segment = part();
		expect(',');
		std::string n = part();
		if (segment.size() > 16 || n.size() > 16)
			refuse("section name too long");
		n = segment + "," + n;
		uint32_t flags = 0;
		bool given = false;
		if (eat(',')) {
			given = true;
			flags = find(std::begin(types), std::end(types), part(), "type");
			if (eat(',')) {
				flags |= find(std::begin(attributes), std::end(attributes), part(), "attribute");
				while (eat('+'))
					flags |= find(std::begin(attributes), std::end(attributes), part(), "attribute");
			}
		}
		if (segment == "__LD" || n == "__TEXT,__eh_frame" || segment == "__DWARF")
			refuse("section not supported: " + n);
		auto it = by_name.find(n);
		if (n == "__TEXT,__text")
			flags |= PURE_INSTRUCTIONS;
		if (!given && it != by_name.end())
			flags = it->second->macho & ~SOME_INSTRUCTIONS;
		change(macho_section(n, flags));
		return true;
	}
	if (d == ".subsections_via_symbols") {
		subsections = true;
		return true;
	}
	if (d == ".weak_definition" || d == ".weak_reference" || d == ".no_dead_strip" || d == ".private_extern") {
		do {
			Sym *s = symbol();
			if (s->temp())
				refuse("a local label in " + std::string(d));
			s->named = true;
			if (d == ".private_extern")
				s->private_extern = true;
			else
				s->desc |= d == ".weak_definition" ? 0x80 : d == ".weak_reference" ? 0x40 : 0x20;
		} while (eat(','));
		return true;
	}
	if (d == ".comm" || d == ".lcomm") {
		if (d == ".lcomm")
			macho_section("__DATA,__bss", ZEROFILL);
		Sym *s = symbol();
		expect(',');
		const uint64_t n = small(constant(), (int64_t)1 << 40);
		const uint64_t a = eat(',') ? small(constant(), 15) : 0;
		if (s->sec || s->has_equ || s->common || s->temp())
			refuse("symbol defined twice: " + std::string(s->name));
		if (d == ".comm") {
			if (!n)
				refuse(".comm of no size");
			s->common = true;
			s->common_size = n;
			s->desc = (uint16_t)(s->desc | a << 8);
			return true;
		}
		Section *was = cur, *before = prev;
		change(macho_section("__DATA,__bss", ZEROFILL));
		align((uint64_t)1 << a, -1, 0);
		label(s);
		cur->nobits_size += n;
		cur = was, prev = before;
		return true;
	}
	if (d == ".zerofill") {
		std::string segment = part();
		expect(',');
		std::string n = part();
		expect(',');
		Section *to = macho_section(segment + "," + n, ZEROFILL); // (its own symbol is before S)
		Sym *s = symbol();
		expect(',');
		const uint64_t size = small(constant(), (int64_t)1 << 40);
		const uint64_t a = eat(',') ? small(constant(), 15) : 0;
		Section *was = cur, *before = prev;
		change(to);
		align((uint64_t)1 << a, -1, 0);
		label(s);
		cur->nobits_size += size;
		cur = was, prev = before;
		return true;
	}
	if (d == ".align" || d == ".p2align") {
		const uint64_t n = small(constant(), 15);
		int fill = -1;
		uint32_t max = 0;
		if (eat(',')) {
			ws();
			if (*p != ',')
				fill = (int)(constant() & 0xff);
			if (eat(','))
				max = (uint32_t)small(constant(), INT32_MAX);
		}
		align((uint64_t)1 << n, fill, max);
		return true;
	}
	// of the others, those that mean the same as in ELF
	static const char *const same[] = {".globl", ".global", ".set", ".equ", ".byte", ".short", ".word", ".2byte", ".long", ".int", ".4byte", ".quad", ".8byte",
	                                   ".ascii", ".asciz", ".string", ".fill", ".zero", ".space", ".skip", ".balign", ".uleb128", ".sleb128", ".hword",
	                                   ".xword", ".inst", ".dword"};
	for (const char *s : same)
		if (d == s)
			return false;
	if (d.substr(0, 5) == ".cfi_" && d != ".cfi_adjust_cfa_offset" && d != ".cfi_rel_offset")
		return false;
	if (macro_directive(d))
		return true;
	refuse("directive not supported: " + std::string(d));
}

// The place of each section: those with contents, then the others.
void Asm::macho_layout() {
	uint64_t at = 0;
	int index = 0;
	for (int virt = 0; virt < 2; virt++)
		for (Section &s : sections)
			if (s.nobits() == (bool)virt) {
				at = (at + s.align - 1) & ~(s.align - 1);
				s.address = at;
				at += s.size();
			}
	for (Section &s : sections)
		s.index = ++index;
	if (index > 255)
		refuse("too many sections");
}

void Asm::macho_reloc(Section &s, uint64_t at, Value v, int size, uint8_t type, bool pcrel) {
	const bool arm = arch == Arch::ARM64;
	uint8_t *field = &s.out[at];
	const uint32_t log2 = size == 8 ? 3 : size == 4 ? 2 : size == 2 ? 1 : 0;
	auto store = [&](uint64_t x) {
		if (size < 8 && ((int64_t)x < -((int64_t)1 << (8 * size - 1)) || (int64_t)x >= (int64_t)1 << (8 * size - !(!pcrel))))
			refuse("value does not fit");
		for (int i = 0; i < size; i++)
			field[i] = (uint8_t)(x >> (8 * i));
	};
	auto put = [&](uint32_t t, bool rel, uint32_t l, const Sym *to, int64_t number = 0) {
		if (to) {
			if (to->name.empty())
				refuse("reference to a place without a name");
			const_cast<Sym *>(to)->in_reloc = true;
		}
		s.relocs.push_back({at, info(t, rel, l) | (to ? EXTERN : 0), const_cast<Sym *>(to), number});
	};
	v = settle(v, false);
	auto atom = [&](const Sym *x) -> const Sym * {
		if (!x->temp() || (x->sec && x->in_reloc)) // (one that a relocation has named is a symbol from there on)
			return x;
		if (x->sec && no_atoms(*x->sec))
			return nullptr;
		if (x->between)
			refuse("a local label just before another symbol: " + std::string(x->name));
		return x->atom;
	};
	if (type == R_HERE) { // (within the object: the difference is known)
		if (!v.add || !v.add->sec || !v.sub || v.c || v.sub->sec != &s)
			refuse("relocation not supported");
		return store(v.add->sec->address + addr(v.add) - s.address - addr(v.sub));
	}
	if (type == R_GOT_HERE && !arm) { // sym@GOTPCREL+4
		if (!v.add || v.sub || v.add->temp())
			refuse("relocation not supported");
		store((uint64_t)v.c);
		return put(4, true, log2, v.add);
	}
	if (type == R_GOT_HERE) {
		if (!v.add || !v.sub || v.c || v.sub->sec != &s || addr(v.sub) != at || !arm || v.add->temp())
			refuse("relocation not supported");
		store((v.add->sec ? addr(v.add) : 0) - addr(v.sub));
		return put(7, true, log2, v.add);
	}
	const bool data = type == R_64 || type == R_32 || type == R_16 || type == R_8;
	if (v.sub) {
		if (!data || !v.add)
			refuse("difference of symbols not supported");
		const Sym *a = v.add->sec ? atom(v.add) : v.add, *b = v.sub->sec ? atom(v.sub) : nullptr;
		if (v.add->sec && v.add->sec == v.sub->sec && a == b)
			v.c += (int64_t)(addr(v.add) - addr(v.sub)), v.add = v.sub = nullptr;
		else {
			if (!a || !b || a == b || size < 4 || v.add->sec == v.sub->sec || v.sub->has_equ)
				refuse("difference of symbols not supported");
			store((uint64_t)v.c + (v.add->sec ? addr(v.add) - addr(a) : 0) - (addr(v.sub) - addr(b)));
			put(0, false, log2, a);
			return put(arm ? 1 : 5, false, log2, b);
		}
	}
	if (!v.add) {
		if (!data)
			refuse("a constant where a symbol is needed");
		return store((uint64_t)v.c);
	}
	Sym *t = v.add;
	// what is known now
	const bool got = type == R_GOTPCREL || type == R_GOTPCRELX || type == R_REX_GOTPCRELX || type == R_TLVP;
	const bool branch = type == A_CALL26 || type == A_JUMP26 || type == A_CONDBR19 || type == A_TSTBR14 || type == A_ADR21 || type == A_LIT19;
	if (t->sec == &s && (arm ? branch : pcrel && !got)) {
		const Sym *here = nullptr;
		for (const Sym *a : s.atoms) {
			if (addr(a) > at)
				break;
			here = a;
		}
		if (arm ? t->temp() || !subsections || atom(t) == here : atom(t) == here) {
			const int64_t x = (int64_t)addr(t) + v.c - (int64_t)at;
			if (!arm)
				return store((uint64_t)x);
			if (!arm64_field(type, x, field))
				refuse("branch out of range");
			return;
		}
	}
	const Sym *base = t->sec ? atom(t) : t;
	if ((s.macho & DEBUG) && t->sec)
		base = nullptr;
	if (arm) {
		if (type == R_64) {
			const bool local = !t->sec || (t->sec->macho & 0xff) != CSTRINGS;
			if (!base && t->temp() && !(s.macho & DEBUG) && no_atoms(*t->sec) && (v.c || !local))
				base = t;
			if (base) {
				store((uint64_t)v.c + (t->sec ? addr(t) - addr(base) : 0));
				return put(0, false, 3, base);
			}
			store(t->sec->address + addr(t) + (uint64_t)v.c);
			return put(0, false, 3, nullptr, t->sec->index);
		}
		uint32_t r;
		bool rel = false;
		switch (type) {
		case A_CALL26: case A_JUMP26: r = 2, rel = true; break;
		case A_PAGE21: r = 3, rel = true; break;
		case A_ADD_LO12: case A_LD8_LO12: case A_LD16_LO12: case A_LD32_LO12: case A_LD64_LO12: case A_LD128_LO12: r = 4; break;
		case A_GOT_PAGE: r = 5, rel = true; break;
		case A_GOT_LO12: r = 6; break;
		case R_TLVP_PAGE: r = 8, rel = true; break;
		case R_TLVP_LO12: r = 9; break;
		default: refuse("relocation not supported");
		}
		if (!base)
			base = t;
		const int64_t addend = v.c + (int64_t)(t->sec ? addr(t) - addr(base) : 0);
		if (addend && r > 4)
			refuse("offset of a GOT entry");
		if (addend < 0 || addend > 0x7fffff)
			refuse("offset out of range");
		put(r, rel, 2, base);
		if (addend)
			put(10, false, 2, nullptr, addend & 0xffffff);
		return;
	}
	// x86-64: the field is from its end, plus what is behind it in the instruction
	if (type == R_64) {
		if (!base && t->temp() && no_atoms(*t->sec) && v.c)
			base = t;
		store((uint64_t)v.c + (base ? t->sec ? addr(t) - addr(base) : 0 : t->sec->address + addr(t)));
		return put(0, false, 3, base, base ? 0 : t->sec->index);
	}
	if (!pcrel || size != 4)
		refuse("relocation not supported");
	uint32_t r = 1;
	if (type == R_CALL || type == R_BRANCH || type == R_PLT32)
		r = 2;
	else if (got)
		r = type == R_TLVP ? 9 : at >= 3 && field[-2] == 0x8b && (field[-3] & 0xf8) == 0x48 ? 3 : 4;
	else {
		const int64_t behind = -(v.c + 4);
		r = behind == 1 ? 6 : behind == 2 ? 7 : behind == 4 ? 8 : 1;
	}
	if (got && (t->temp() || (r == 9 && v.c != -4)))
		refuse("relocation not supported");
	if (!base && t->temp() && no_atoms(*t->sec) && v.c != -4)
		base = t;
	if (base)
		store((uint64_t)(v.c + 4) + (t->sec ? addr(t) - addr(base) : 0));
	else
		store(t->sec->address + addr(t) + (uint64_t)v.c - s.address - at);
	put(r, true, 2, base, base ? 0 : t->sec->index);
}

std::string Asm::write_macho() {
	line = 0;
	auto le = [](std::string &o, uint64_t v, int n) {
		for (int i = 0; i < n; i++)
			o += (char)(v >> (8 * i));
	};
	const bool arm = arch == Arch::ARM64;
	// the symbols: local ones, those that others see and what is undefined, the last two by name
	std::vector<Sym *> list[3];
	for (Sym &s : syms) {
		if (s.name.empty() || s.section_sym || (s.temp() && !s.in_reloc))
			continue;
		if (s.abs)
			refuse("an absolute symbol: " + std::string(s.name));
		const bool defined = s.sec;
		if (!defined && s.has_equ)
			refuse("an alias of an undefined symbol: " + std::string(s.name));
		if (!defined && !s.common && !s.used && !s.in_reloc && !s.global && !s.named)
			continue;
		if (!defined && s.temp())
			refuse("undefined label " + std::string(s.name));
		if (!defined && !s.common && (s.desc & 0x80))
			refuse(".weak_definition of an undefined symbol");
		if (defined && (s.desc & 0x40))
			refuse(".weak_reference of a symbol defined here");
		list[!defined ? 2 : s.global || s.private_extern ? 1 : 0].push_back(&s);
	}
	for (int i = 1; i < 3; i++)
		std::sort(list[i].begin(), list[i].end(), [](const Sym *a, const Sym *b) { return a->name < b->name; });
	std::string symbols, strings(1, '\0');
	int n = 0;
	for (auto &l : list)
		for (Sym *s : l) {
			s->index = n++;
			le(symbols, strings.size(), 4);
			strings.append(s->name);
			strings += '\0';
			le(symbols, (s->sec ? 0xe : 0) | (s->global || !s->sec || s->private_extern) | (s->private_extern ? 0x10 : 0), 1);
			le(symbols, s->sec ? (uint64_t)s->sec->index : 0, 1);
			const Sym *flags = s;
			while (flags->has_equ && flags->equ.add) // clang writes those of what an alias is for
				flags = flags->equ.add;
			le(symbols, flags->desc, 2);
			le(symbols, s->sec ? s->sec->address + addr(s) : s->common ? s->common_size : 0, 8);
		}
	while (strings.size() % 8)
		strings += '\0';

	const uint64_t count = sections.size();
	const uint32_t segment = (uint32_t)(72 + 80 * count), commands = segment + 24 + (n ? 24 + 80 : 0);
	const uint64_t start = 32 + commands;
	uint64_t memory = 0, file = 0;
	for (const Section &s : sections) {
		memory = std::max(memory, s.address + s.size());
		if (!s.nobits())
			file = std::max(file, s.address + s.size());
	}
	uint64_t relocs = start + ((file + 7) & ~(uint64_t)7);
	std::string out;
	for (uint32_t x : {0xfeedfacfu, arm ? 0x0100000cu : 0x01000007u, arm ? 0u : 3u, 1u, n ? 4u : 2u, commands, subsections ? 0x2000u : 0u, 0u})
		le(out, x, 4);
	le(out, 0x19, 4); // LC_SEGMENT_64
	le(out, segment, 4);
	out.append(16, '\0');
	le(out, 0, 8);
	le(out, memory, 8);
	le(out, start, 8);
	le(out, file, 8);
	le(out, 7, 4);
	le(out, 7, 4);
	le(out, count, 4);
	le(out, 0, 4);
	std::string table;
	for (const Section &s : sections) {
		const size_t comma = s.name.find(',');
		std::string segname = s.name.substr(0, comma), sectname = s.name.substr(comma + 1);
		segname.resize(16);
		sectname.resize(16);
		out += sectname + segname;
		le(out, s.address, 8);
		le(out, s.size(), 8);
		le(out, s.nobits() ? 0 : start + s.address, 4);
		le(out, (uint64_t)__builtin_ctzll(s.align), 4);
		le(out, s.relocs.empty() ? 0 : relocs + table.size(), 4);
		le(out, s.relocs.size(), 4);
		le(out, s.macho, 4);
		le(out, 0, 8);
		le(out, 0, 4);
		for (size_t i = s.relocs.size(); i--;) { // the last one first
			const Reloc &r = s.relocs[i];
			le(table, r.off, 4);
			le(table, r.type | (r.sym ? (uint32_t)r.sym->index : (uint32_t)r.addend), 4);
		}
	}
	le(out, 0x32, 4); // LC_BUILD_VERSION: macOS
	le(out, 24, 4);
	le(out, 1, 4);
	le(out, macos, 4);
	le(out, 0, 8);
	if (n) {
		const uint64_t at = relocs + table.size();
		for (uint64_t x : {(uint64_t)2, (uint64_t)24, at, (uint64_t)n, at + symbols.size(), (uint64_t)strings.size()})
			le(out, x, 4); // LC_SYMTAB
		const uint64_t a = list[0].size(), b = list[1].size(), c = list[2].size();
		for (uint64_t x : {(uint64_t)0xb, (uint64_t)80, (uint64_t)0, a, a, b, a + b, c})
			le(out, x, 4); // LC_DYSYMTAB
		le(out, 0, 8);
		out.append(40, '\0');
	}
	for (int virt = 0; virt < 1; virt++)
		for (const Section &s : sections)
			if (!s.nobits()) {
				out.resize(start + s.address, '\0');
				out.append((const char *)s.out.data(), s.out.size());
			}
	out.resize(relocs, '\0');
	out += table + symbols + strings;
	return out;
}
