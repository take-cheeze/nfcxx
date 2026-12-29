// Relaxation, relocations and the ELF object, following gas's relax_segment, adjust_reloc_syms and tc-i386.c.
#include "qbe-as.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>

void put_uleb(std::vector<uint8_t> &out, uint64_t v) {
	do {
		uint8_t b = v & 0x7f;
		v >>= 7;
		out.push_back(v ? b | 0x80 : b);
	} while (v);
}

void put_sleb(std::vector<uint8_t> &out, int64_t v) {
	for (;;) {
		uint8_t b = v & 0x7f;
		v >>= 7;
		bool done = (v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40));
		out.push_back(done ? b : b | 0x80);
		if (done)
			return;
	}
}

// ---- symbols defined by .set ----

// The label (or undefined symbol) and offset a .set symbol stands for.
static void resolve_equ(Asm &as, Sym *s) {
	if (!s->has_equ || s->abs || s->sec)
		return;
	if (s->resolving)
		refuse("circular .set of " + std::string(s->name));
	s->resolving = true;
	Value v = s->equ;
	if (v.sub)
		refuse(".set to a difference that is not constant");
	if (v.add) {
		resolve_equ(as, v.add);
		if (v.add->abs)
			v = Value{nullptr, nullptr, v.c + v.add->equ.c};
	}
	s->resolving = false;
	if (!v.add) {
		s->equ = v;
		s->abs = true;
		return;
	}
	Sym *t = v.add;
	if (t->sec) {
		s->sec = t->sec;
		s->off = t->off;
		s->frag = t->frag;
		s->plus = t->plus + v.c;
		if (!s->type)
			s->type = t->type;
		if (!s->has_size && t->has_size) {
			s->has_size = true;
			s->size = t->size;
		}
		return;
	}
	if (t->common || s->global || s->weak)
		refuse(".set to a symbol that is not defined here");
	if (t->has_equ) // an alias of an undefined symbol
		v = Value{t->equ.add, nullptr, v.c + t->equ.c};
	s->equ = v;
}

Value Asm::settle(Value v, bool fold) const {
	for (Sym **e : {&v.add, &v.sub}) {
		Sym *s = *e;
		if (!s || !s->has_equ || s->sec)
			continue;
		if (s->abs) {
			v.c += e == &v.add ? s->equ.c : -s->equ.c;
			*e = nullptr;
		} else {
			v.c += e == &v.add ? s->equ.c : -s->equ.c;
			*e = s->equ.add;
		}
	}
	if (fold && v.add && v.sub && v.add->sec && v.add->sec == v.sub->sec) {
		v.c += (int64_t)(addr(v.add) - addr(v.sub));
		v.add = v.sub = nullptr;
	}
	return v;
}

// ---- relaxation ----

static bool relaxes(const Asm &as, const Section *s, const Frag &f, uint32_t i) {
	const Value &v = f.v;
	if (as.format == Format::MACHO)
		return v.add && v.add->sec == s && !v.sub && v.add->atom == as.atom_at(*s, i, f.off);
	return v.add && !v.sub && v.add->sec == s && !v.add->weak && !v.add->ifunc() && !v.add->unique;
}

static int64_t number(Asm &as, const Frag &f) {
	Value v = as.settle(f.v);
	if (!v.constant()) {
		as.line = f.line;
		refuse("expression is not constant");
	}
	return v.c;
}

static size_t leb_size(const Frag &f, int64_t n) {
	std::vector<uint8_t> b;
	if (f.kind == Frag::Sleb)
		put_sleb(b, n);
	else
		put_uleb(b, (uint64_t)n);
	return b.size();
}

// A branch of riscv64: compressed, or not, or a conditional one's inverse over a jump. A jump that does not reach is the linker's.
static uint64_t riscv_size(const Section &s, const Frag &f, uint64_t at, int64_t target) {
	const bool jump = f.kind == Frag::RvJump;
	const Value &v = f.v;
	if (!v.add || v.sub || v.add->sec != &s || v.add->weak || v.add->ifunc() || v.add->unique)
		return jump ? 4 : 8;
	const uint64_t x = (uint64_t)(target + f.v.c - (int64_t)at), reach = jump ? 2048 : 256;
	return f.rvc && x + reach < 2 * reach ? 2 : jump || x + 4096 < 8192 ? 4 : f.rvc ? 6 : 8;
}

static uint64_t wide_size(const Frag &f) { return (f.kind == Frag::Jmp ? 5 : 6) - (f.code16 ? 2 : 0); }

static bool relax(Asm &as, Section &s) {
	bool changed = false;
	size_t n = s.frags.size();
	for (int pass = 0;; pass++) {
		if (pass > 1000)
			refuse("relaxation does not settle in " + s.name);
		bool again = false;
		int64_t stretch = 0;
		for (size_t i = 0; i < n; i++) {
			Frag &f = s.frags[i];
			s.before[i] += (uint64_t)stretch;
			uint64_t at = f.off + s.before[i], size = f.size;
			switch (f.kind) {
			case Frag::Align:
				size = (0 - at) & (((uint64_t)1 << f.p2) - 1);
				if (f.max && size > f.max)
					size = 0;
				break;
			case Frag::RvBranch:
			case Frag::RvJump: size = riscv_size(s, f, at, f.v.add->sec ? (int64_t)as.addr(f.v.add) : 0); break;
			case Frag::Uleb:
			case Frag::Sleb: size = leb_size(f, number(as, f)); break;
			case Frag::Jmp:
			case Frag::Jcc: {
				if (f.wide)
					break;
				const Sym *t = f.v.add;
				int64_t target = (int64_t)as.addr(t) + f.v.c, from = (int64_t)at + 1;
				if (stretch && t->frag > i) { // not moved yet on this pass
					uint32_t region = t->frag < n ? s.frags[t->frag].region : s.frags[n - 1].region + (s.frags[n - 1].kind == Frag::Align);
					if (stretch < 0 || region == f.region)
						target += stretch;
					else if (target < from)
						target = (int64_t)(at + size);
				}
				int64_t disp = target - from - 1;
				if (disp < -128 || disp > 127) {
					f.wide = true;
					size = wide_size(f);
				}
				break;
			}
			}
			if (size != f.size) {
				stretch += (int64_t)(size - f.size);
				f.size = size;
				again = changed = true;
			}
		}
		s.before[n] += (uint64_t)stretch;
		if (!again)
			return changed;
	}
}

static void start_relax(Asm &as, Section &s) {
	uint64_t sum = 0;
	uint32_t region = 0;
	s.before.reserve(s.frags.size() + 1);
	for (size_t i = 0; i < s.frags.size(); i++) {
		Frag &f = s.frags[i];
		s.before.push_back(sum);
		f.region = region;
		switch (f.kind) {
		case Frag::Align:
			f.size = (0 - (f.off + sum)) & (((uint64_t)1 << f.p2) - 1);
			if (f.max && f.size > f.max)
				f.size = 0;
			region++;
			break;
		case Frag::Jmp:
		case Frag::Jcc:
			f.wide = !relaxes(as, &s, f, (uint32_t)i);
			f.size = f.wide ? wide_size(f) : 2;
			break;
		case Frag::RvBranch:
		case Frag::RvJump: { // gas's first guess has the frags to come at 0
			const Sym *t = f.v.add;
			int64_t to = 0;
			if (t->sec == &s && t->frag <= i)
				to = (int64_t)(t->off + s.before[t->frag]) + t->plus;
			else if (t->sec == &s) {
				auto b = std::upper_bound(s.breaks.begin(), s.breaks.end(), t->off);
				uint64_t start = std::max(s.frags[t->frag - 1].off, b == s.breaks.begin() ? 0 : b[-1]);
				to = (int64_t)(t->off - start) + t->plus;
			}
			f.size = riscv_size(s, f, f.off + sum, to);
			break;
		}
		default: break;
		}
		sum += f.size;
	}
	s.before.push_back(sum);
}

// ---- the bytes of the variable parts ----

static void nops(const Asm &as, std::vector<uint8_t> &out, uint64_t n, bool after_data, bool code16) {
	const Arch arch = as.arch;
	const bool macho = as.format == Format::MACHO;
	if (as.riscv()) {
		if (n % 4)
			refuse("alignment after data in code");
		for (; n; n -= 4)
			out.insert(out.end(), {0x13, 0x00, 0x00, 0x00});
		return;
	}
	if (arch == Arch::ARM64) {
		if (n % 4)
			refuse("alignment after data in code");
		for (; n; n -= 4)
			out.insert(out.end(), {0x1f, 0x20, 0x03, 0xd5});
		return;
	}
	static const uint8_t pattern32[8][8] = {
		{0x90},
		{0x66, 0x90},
		{0x8d, 0x76, 0x00},
		{0x8d, 0x74, 0x26, 0x00},
		{0x2e, 0x8d, 0x74, 0x26, 0x00},
		{0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00},
		{0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00},
		{0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00},
	};
	static const uint8_t pattern[11][11] = {
		{0x90},
		{0x66, 0x90},
		{0x0f, 0x1f, 0x00},
		{0x0f, 0x1f, 0x40, 0x00},
		{0x0f, 0x1f, 0x44, 0x00, 0x00},
		{0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00},
		{0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00},
		{0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
		{0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
		{0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
		{0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
	};
	if (n && after_data && !macho) { // the data may be the start of an instruction, which the padding must not become part of
		out.push_back(0x90);
		n--;
	}
	if (code16) {
		static const uint8_t patterns[5][5] = {{0x90}, {0x89, 0xf6}, {0x8d, 0x74, 0x00}, {0x8d, 0xb4, 0x00, 0x00}, {0x2e, 0x8d, 0xb4, 0x00, 0x00}};
		if (n >= 130)
			refuse("a long padding in 16-bit code");
		if (n / 5 > 2)
			out.insert(out.end(), {0xeb, (uint8_t)(n -= 2)});
		for (size_t k; n; n -= k)
			k = std::min<uint64_t>(n, 5), out.insert(out.end(), patterns[k - 1], patterns[k - 1] + k);
		return;
	}
	const size_t longest = arch == Arch::I386 ? 8 : macho ? 10 : 11;
	if (!macho && n / longest > (arch == Arch::I386 ? 2 : 7)) { // a jump over the rest
		if (n - 2 < 128) {
			out.push_back(0xeb);
			out.push_back((uint8_t)(n -= 2));
		} else {
			n -= 5;
			out.push_back(0xe9);
			for (int i = 0; i < 4; i++)
				out.push_back((uint8_t)(n >> (8 * i)));
		}
	}
	while (n) {
		size_t k = std::min<uint64_t>(n, longest);
		const uint8_t *b = arch == Arch::I386 ? pattern32[k - 1] : pattern[k - 1];
		out.insert(out.end(), b, b + k);
		n -= k;
	}
}

static void store(std::vector<uint8_t> &out, uint64_t at, uint64_t v, int n) {
	for (int i = 0; i < n; i++)
		out[at + i] = (uint8_t)(v >> (8 * i));
}

static uint32_t i386_reloc(uint8_t type) {
	switch (type) {
	case R_32: case R_32S: return 1;
	case R_PC32: return 2;
	case R_PLT32: return 4;
	case R_16: return 20;
	case R_PC16: return 21;
	case R_8: return 22;
	case R_PC8: return 23;
	default: refuse("relocation not supported");
	}
}

// riscv64: a linker may move any code, so what refers to code, and most else, is left to it.
static void riscv_apply(Asm &as, Section &s, uint64_t at, Value v, int size, uint8_t type) {
	auto relocate = [&](uint32_t t, Sym *x, int64_t add) {
		if (x->name.empty())
			x->name = ".L0 "; // as gas names its own
		x->in_reloc = true;
		s.relocs.push_back({at, t, x, add});
	};
	if (type == V_ALIGN)
		return s.relocs.push_back({at, 43, nullptr, v.c});
	v = as.settle(v, false);
	if (v.add && v.sub && v.add->sec && v.add->sec == v.sub->sec && !v.add->sec->exec())
		v = as.settle(v);
	const bool data = type < A_FIRST;
	if (v.sub) {
		if (!v.add || !v.sub->sec || !data)
			refuse("difference of symbols not supported");
		const uint32_t n = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
		relocate(33 + n, v.add, v.c);
		relocate(37 + n, v.sub, 0);
		return;
	}
	if (!v.add) {
		if (!data)
			refuse("a symbol is needed");
		if (size < 8 && (v.c < -((int64_t)1 << (8 * size - 1)) || v.c >= (int64_t)1 << (8 * size)))
			refuse("value does not fit");
		return store(s.out, at, (uint64_t)v.c, size);
	}
	if ((type >= V_TPREL_HI && type <= V_TPREL_ADD) || type == V_TLS_IE_HI) {
		if (v.add->sec && !(v.add->sec->flags & 0x400))
			refuse("thread-local access to " + std::string(v.add->name));
		if (type == V_TPREL_HI && v.c && v.add->sec && as.addr(v.add))
			refuse("%tprel_hi of a symbol defined here with an offset"); // gas adds the symbol's own offset twice
		v.add->tls = true;
	}
	if (type == V_JAL || type == V_BRANCH || type == V_RVC_BRANCH || type == V_RVC_JUMP) { // the field has what is known now
		int64_t x = (v.add->sec ? (int64_t)as.addr(v.add) : 0) + v.c - (int64_t)at;
		uint32_t bits = type == V_JAL ? riscv_jal(x) : type == V_BRANCH ? riscv_branch(x) : type == V_RVC_JUMP ? riscv_cj(x) : riscv_cbranch(x);
		for (int i = 0; i < size; i++)
			s.out[at + (uint64_t)i] |= (uint8_t)(bits >> (8 * i));
	}
	uint32_t bits = 0; // of the addend
	switch (type) {
	case V_HI20: case V_TPREL_HI: bits = ((uint32_t)v.c + 0x800) & 0xfffff000; break;
	case V_LO12_I: bits = (uint32_t)v.c << 20; break;
	case V_LO12_S: bits = ((uint32_t)v.c >> 5 & 0x7f) << 25 | ((uint32_t)v.c & 31) << 7; break;
	default: break;
	}
	for (int i = 0; bits && i < 4; i++)
		s.out[at + (uint64_t)i] |= (uint8_t)(bits >> (8 * i));
	relocate(riscv_reloc(type), v.add, v.c);
	if (as.rvc && riscv_relaxable(type))
		s.relocs.push_back({at, 51, nullptr, v.c});
}

static bool format_coff(const Asm &as) { return as.format == Format::COFF; }

// A field of the section: its value, or a relocation.
static void apply(Asm &as, Section &s, uint64_t at, Value v, int size, uint8_t type, bool pcrel) {
	if (as.riscv())
		return riscv_apply(as, s, at, v, size, type);
	if (as.format == Format::MACHO)
		return as.macho_reloc(s, at, v, size, type, pcrel);
	auto fits = [&](int64_t x) {
		if (size == 8)
			return true;
		int64_t half = (int64_t)1 << (8 * size - 1);
		return x >= -half && x < (pcrel || type == R_32S ? half : 2 * half);
	};
	v = as.settle(v);
	const bool difference = v.sub;
	if (v.sub) { // x - y, y in this section, is relative to here
		if (v.sub->sec != &s || pcrel)
			refuse("difference of symbols in different sections");
		if (type != R_64 && type != R_32 && type != R_16 && type != R_8)
			refuse("difference of symbols in an instruction");
		v.c += (int64_t)(at - as.addr(v.sub));
		v.sub = nullptr;
		type = type == R_64 ? R_PC64 : type == R_32 ? R_PC32 : type == R_16 ? R_PC16 : R_PC8;
		pcrel = true;
		if (!v.add)
			refuse("a negated symbol");
	}
	if (type >= A_FIRST && type <= A_LAST && (v.sub || !v.add))
		refuse("a symbol is needed");
	if (!v.add) {
		if (pcrel || (type != R_64 && type != R_32 && type != R_32S && type != R_16 && type != R_8))
			refuse("a constant where a symbol is needed");
		if (!fits(v.c))
			refuse("value does not fit");
		store(s.out, at, (uint64_t)v.c, size);
		return;
	}
	Sym *t = v.add;
	if (format_coff(as) && !(t->sec == &s && pcrel))
		return as.coff_reloc(s, at, v, size, type);
	bool forced = t->weak || t->ifunc() || t->unique || !t->sec;
	bool here = t->sec == &s && !forced;
	bool arm64 = as.arch == Arch::ARM64;
	switch (type) {
	case A_CALL26: case A_JUMP26: case A_CONDBR19: case A_TSTBR14: case A_ADR21: case A_LIT19:
		if (here && !t->global) {
			if (!arm64_field(type, (int64_t)as.addr(t) + v.c - (int64_t)at, &s.out[at]))
				refuse("branch out of range");
			return;
		}
		break;
	case A_TPREL_HI12: case A_TPREL_LO12: case A_TPREL_LO12_NC: case A_GOTTPREL_PAGE: case A_GOTTPREL_LO12:
		if (t->sec && !(t->sec->flags & 0x400))
			refuse("thread-local access to " + std::string(t->name));
		t->tls = true;
		break;
	case R_BRANCH:
	case R_CALL:
		if (here && (!(t->global && type == R_CALL) || format_coff(as))) {
			int64_t x = (int64_t)as.addr(t) + v.c - (int64_t)at;
			if (!fits(x))
				refuse("branch out of range");
			store(s.out, at, (uint64_t)x, size);
			return;
		}
		if (as.arch == Arch::I386)
			type = size == 2 ? R_PC16 : R_PC32; // (an explicit @plt has its own type)
		else
			type = type == R_CALL || ((forced || t->global) && v.c == -4) ? R_PLT32 : R_PC32;
		break;
	case R_PC8: case R_PC16: case R_PC32: case R_PC64:
		if (here && (!t->global || format_coff(as))) {
			int64_t x = (int64_t)as.addr(t) + v.c - (int64_t)at;
			if (!fits(x))
				refuse("value does not fit");
			store(s.out, at, (uint64_t)x, size);
			return;
		}
		break;
	case R_GOTTPOFF: case R_TLSGD: case R_TLSLD: case R_TPOFF32: case R_TPOFF64: case R_DTPOFF32: case R_DTPOFF64:
		if (t->sec && !(t->sec->flags & 0x400))
			refuse("thread-local access to " + std::string(t->name));
		t->tls = true;
		break;
	default: break;
	}
	bool absolute = type == R_64 || type == R_32 || type == R_32S || type == R_16 || type == R_8;
	bool field = type >= A_FIRST && type <= A_LAST && !t->tls;
	bool relative = type == R_PC8 || type == R_PC16 || type == R_PC32 || type == R_PC64 || type == R_PLT32;
	// into a mergeable section gas keeps the symbol when there is an offset, and for what is relative: on i386 not for a call
	bool keep = as.arch == Arch::I386 && relative && !difference ? v.c != -4 : relative || v.c;
	// a local symbol becomes its section and an offset, where gas does that
	if ((absolute || relative || field) && !forced && !t->global && !t->section_sym && !(t->sec->flags & 0x400) &&
	    !((t->sec->flags & 0x10) && keep) && !(t->sec != &s && !t->sec->group.empty() && !t->temp())) {
		v.c += (int64_t)as.addr(t);
		t = t->sec->sym;
		if (type == R_PLT32)
			type = R_PC32;
	}
	t->in_reloc = true;
	if (as.arch == Arch::I386) { // the addend is in the field
		if (t->name == "_GLOBAL_OFFSET_TABLE_")
			refuse("reference to _GLOBAL_OFFSET_TABLE_");
		store(s.out, at, (uint64_t)v.c, size);
	}
	s.relocs.push_back({at, arm64 ? arm64_reloc(type) : as.arch == Arch::I386 ? i386_reloc(type) : type, t, v.c});
}

static void convert(Asm &as, Section &s) {
	if (s.nobits())
		return;
	std::vector<uint8_t> &out = s.out;
	out.reserve(s.size());
	uint64_t done = 0;
	size_t fix = 0;
	std::vector<size_t> wide; // the branches that may need a relocation
	auto copy = [&](uint64_t to) {
		out.insert(out.end(), s.data.begin() + (std::ptrdiff_t)done, s.data.begin() + (std::ptrdiff_t)to);
		done = to;
	};
	for (size_t i = 0; i < s.frags.size(); i++) {
		const Frag &f = s.frags[i];
		copy(f.off);
		switch (f.kind) {
		case Frag::Align:
			if (f.code)
				nops(as, out, f.size, f.after_data, f.code16);
			else
				out.insert(out.end(), f.size, f.fill);
			break;
		case Frag::Uleb:
			if (as.riscv() && as.rvc) { // a linker that shortens the code between the symbols: SET_ULEB128, SUB_ULEB128
				const Value v = as.settle(f.v, false);
				for (Sym *x : {v.add, v.sub}) {
					if (!x)
						refuse("LEB128 of symbols");
					x->in_reloc = true;
					s.relocs.push_back({out.size(), x == v.add ? 60u : 61u, x, x == v.add ? v.c : 0});
				}
			}
			put_uleb(out, (uint64_t)number(as, f));
			break;
		case Frag::Sleb: put_sleb(out, number(as, f)); break;
		case Frag::RvBranch:
		case Frag::RvJump: {
			uint32_t w = f.word;
			if (f.size == 2 || f.size == 6)
				w = f.kind == Frag::RvJump ? 0xa001 : 0xc001 | (w >> 12 & 1) << 13 | (w >> 15 & 7) << 7;
			if (f.size > 4) // the opposite condition, over a jump
				w = f.size == 6 ? (w ^ 0x2000) | riscv_cbranch(6) : (w ^ 0x1000) | riscv_branch(8);
			for (int k = 0; k < (f.size % 4 ? 2 : 4); k++)
				out.push_back((uint8_t)(w >> (8 * k)));
			if (f.size > 4)
				out.insert(out.end(), {0x6f, 0, 0, 0});
			wide.push_back(i);
			break;
		}
		case Frag::Jmp:
		case Frag::Jcc:
			if (!f.wide) {
				out.push_back(f.kind == Frag::Jmp ? 0xeb : (uint8_t)(0x70 | f.cc));
				out.push_back((uint8_t)(as.addr(f.v.add) + (uint64_t)f.v.c - out.size() - 1));
				break;
			}
			if (f.kind == Frag::Jmp)
				out.push_back(0xe9);
			else {
				out.push_back(0x0f);
				out.push_back((uint8_t)(0x80 | f.cc));
			}
			out.insert(out.end(), f.code16 ? 2 : 4, 0);
			wide.push_back(i);
			break;
		}
	}
	copy(s.data.size());
	// the relocations in the order of their places
	auto branch = [&](const Frag &f, size_t i) {
		as.line = f.line;
		Value v = f.v;
		if (f.kind == Frag::RvBranch || f.kind == Frag::RvJump) {
			const bool jump = f.kind == Frag::RvJump;
			if (f.size == 2)
				return riscv_apply(as, s, f.off + s.before[i], v, 2, jump ? V_RVC_JUMP : V_RVC_BRANCH);
			return riscv_apply(as, s, f.off + s.before[i] + f.size - 4, v, 4, jump || f.size > 4 ? V_JAL : V_BRANCH);
		}
		const int size = f.code16 ? 2 : 4;
		v.c -= size;
		apply(as, s, f.off + s.before[i] + f.size - (uint64_t)size, v, size, R_BRANCH, true);
	};
	for (size_t i : wide) {
		for (; fix < s.fixups.size() && s.fixups[fix].frag <= i; fix++) {
			const Fixup &x = s.fixups[fix];
			as.line = x.line;
			apply(as, s, x.off + s.before[x.frag], x.v, x.size, x.type, x.pcrel);
		}
		branch(s.frags[i], i);
	}
	for (; fix < s.fixups.size(); fix++) {
		const Fixup &x = s.fixups[fix];
		as.line = x.line;
		apply(as, s, x.off + s.before[x.frag], x.v, x.size, x.type, x.pcrel);
	}
}

void Asm::finish() {
	line = 0;
	for (Sym &s : syms) {
		if (!s.section_sym && !s.name.empty() && by_name.count(std::string(s.name)))
			refuse("a symbol with the name of a section: " + std::string(s.name));
		resolve_equ(*this, &s);
	}
	if (riscv()) // gas fills code to the section's alignment
		for (Section &s : sections)
			if (s.exec() && s.here() + s.frags.size()) {
				cur = &s;
				if (s.align == 4 && !rvc && (s.here() - s.code_base) % 4)
					refuse("code section that ends in the middle of a word");
				if (s.align > (rvc ? 1 : 4)) {
					map('x');
					align_frag(s.align, rvc ? 0 : -1, 0); // (zeros where a linker relaxes)
				}
			}
	join_parts();
	for (Section &s : sections)
		start_relax(*this, s);
	for (bool again = true; again;) {
		again = false;
		for (Section &s : sections)
			if (!s.frags.empty())
				again |= relax(*this, s);
	}
	if (!x86() && format != Format::MACHO)
		drop_mappings();
	if (riscv()) { // the vendor "riscv" says of the file: Tag_RISCV_arch
		if (by_name.count(".riscv.attributes"))
			refuse("a .riscv.attributes section");
		cur = section(".riscv.attributes", "", 0x70000003, 0, 0);
		const std::string arch_string = arch == Arch::RISCV32 ? riscv32_arch(used) : riscv_arch(rvc, rvv);
		const char *const arch_name = arch_string.c_str();
		const uint32_t tag = 6 + (uint32_t)strlen(arch_name) + 1 + (names_csr ? 4 : 0);
		byte('A');
		emit(4 + 6 + tag, 4);
		for (char c : {'r', 'i', 's', 'c', 'v', '\0', '\1'})
			byte(c);
		emit(tag, 4);
		byte(5);
		for (const char *c = arch_name;; c++) {
			byte(*c);
			if (!*c)
				break;
		}
		if (names_csr)
			emit(0x0b0a0108, 4); // Tag_RISCV_priv_spec 1, Tag_RISCV_priv_spec_minor 11
	}
	// the tables made from the code: their contents need no relaxation, as the addresses are known now
	if (format == Format::MACHO)
		write_macho_frames();
	else {
		write_frames();
		write_lines();
	}
	if (noexecstack && !by_name.count(".note.GNU-stack"))
		section(".note.GNU-stack", "", 1, 0, 0);
	for (Section &s : sections)
		if (s.before.empty())
			s.before.push_back(0);
	if (format == Format::MACHO)
		macho_layout();
	for (Section &s : sections) {
		line = 0;
		if ((s.flags & 0x10) && s.entsize && s.size() % s.entsize)
			refuse("a part of an entry at the end of " + s.name);
		convert(*this, s);
	}
}

// ---- ELF ----

namespace {

struct Strtab {
	std::string s = std::string(1, '\0');
	uint32_t add(std::string_view n) {
		if (n.empty())
			return 0;
		uint32_t o = (uint32_t)s.size();
		s.append(n);
		s += '\0';
		return o;
	}
};

struct Shdr {
	uint32_t name = 0, type = 0;
	uint64_t flags = 0, offset = 0, size = 0;
	uint32_t link = 0, info = 0;
	uint64_t align = 1, entsize = 0;
	const void *data = nullptr;
};

struct ElfSym { // (as in ELF64)
	uint32_t name;
	uint8_t info, other;
	uint16_t shndx;
	uint64_t value, size;
};
struct ElfRela {
	uint64_t off, info;
	int64_t addend;
};
struct ElfRel32 {
	uint32_t off, info;
};
struct ElfRela32 {
	uint32_t off, info;
	int32_t addend;
};
struct ElfSym32 {
	uint32_t name, value, size;
	uint8_t info, other;
	uint16_t shndx;
};
static_assert(sizeof(ElfSym) == 24 && sizeof(ElfRela) == 24, "ELF layout");
static_assert(sizeof(ElfSym32) == 16 && sizeof(ElfRel32) == 8, "ELF layout");

} // namespace

std::string Asm::write() {
	if (format == Format::COFF)
		return write_coff();
	if (format == Format::MACHO)
		return write_macho();
	std::vector<Shdr> sh(1);
	Strtab shstr, str;
	line = 0;
	const bool e32 = elf32(), rel = arch == Arch::I386; // (riscv32 has RELA)
	const uint64_t word = e32 ? 4 : 8;

	// group sections come first
	std::vector<std::pair<std::string, std::vector<uint32_t>>> groups; // the signature, the contents
	std::unordered_map<std::string, size_t> group_index;
	std::vector<size_t> group_section;
	for (Section &s : sections)
		if (!s.group.empty() && group_index.emplace(s.group, groups.size()).second) {
			groups.push_back({s.group, {1}});
			group_section.push_back(sh.size());
			Shdr h;
			h.name = groups.size() == 1 ? shstr.add(".group") : sh[group_section[0]].name;
			h.type = 17;
			h.align = h.entsize = 4;
			sh.push_back(h);
		}
	for (Section &s : sections) {
		s.index = (int)sh.size();
		Shdr h;
		h.type = s.type;
		h.flags = s.flags;
		h.align = s.align;
		h.entsize = s.entsize;
		h.size = s.size();
		h.data = s.out.data();
		std::vector<uint32_t> *g = s.group.empty() ? nullptr : &groups[group_index[s.group]].second;
		if (g)
			g->push_back((uint32_t)s.index);
		if (s.relocs.empty()) {
			h.name = shstr.add(s.name);
			sh.push_back(h);
			continue;
		}
		const uint32_t prefix = rel ? 4 : 5;
		h.name = shstr.add((rel ? ".rel" : ".rela") + s.name) + prefix; // the name is the end of that of its relocations
		sh.push_back(h);
		Shdr r;
		r.name = h.name - prefix;
		r.type = rel ? 9 : 4;
		r.flags = 0x40 | (g ? 0x200 : 0);
		r.align = word;
		r.entsize = rel ? 8 : e32 ? 12 : 24;
		r.info = (uint32_t)s.index;
		if (g)
			g->push_back((uint32_t)sh.size());
		sh.push_back(r);
	}
	if (sh.size() >= 0xff00)
		refuse("too many sections");

	for (size_t i = 0; i < groups.size(); i++) { // the signature is the symbol of the group's name
		names.push_back(groups[i].first);
		Sym *s = sym(names.back());
		if (!s->sec && !s->has_equ && !s->common && !s->global && !s->weak)
			s->group = (int)group_section[i]; // the group section itself defines it
		if (!s->sec && !s->has_equ && !s->common && (!s->group || s->in_reloc))
			refuse("the name of a group that nothing defines is used: " + groups[i].first);
		s->in_reloc = true;
	}

	// symbols: locals first
	std::vector<ElfSym> locals(1), globals;
	std::vector<Sym *> global_syms;
	if (!x86()) // gas keeps every section's symbol there
		for (size_t i : group_section)
			locals.push_back({0, 3, 0, (uint16_t)i, 0, 0});
	for (std::string_view f : file_syms)
		locals.push_back({str.add(f), 4, 0, 0xfff1, 0, 0});
	for (Sym &s : syms) {
		if (s.section_sym) {
			if (s.in_reloc || !x86()) {
				s.index = (int)locals.size();
				locals.push_back({0, 3, 0, (uint16_t)s.sec->index, 0, 0});
			}
			continue;
		}
		if (s.temp() && !s.in_reloc) {
			if (s.has_size && !settle(s.size).constant())
				refuse(".size of " + std::string(s.name) + " is not constant");
			continue;
		}
		if (s.name.empty())
			refuse("a relocation needs a name for a numbered label");
		bool defined = s.sec || s.abs || s.common || s.group;
		if (!defined && s.has_size)
			refuse(".size of " + std::string(s.name) + ", which is not defined");
		if (!defined && (s.has_equ || (s.weak && !s.in_reloc)))
			continue; // another name of an undefined symbol, or a weak one nothing uses
		if (s.local && (!defined || s.global || s.weak))
			refuse(".local of a symbol that is not local: " + std::string(s.name));
		int bind = s.unique ? 10 : s.weak ? 2 : s.global || s.common || !defined ? 1 : 0;
		int type = s.type;
		if ((type < 2 && s.tls) || (s.sec && (s.sec->flags & 0x400)))
			type = 6;
		int64_t size = 0;
		if (s.has_size) {
			Value v = settle(s.size);
			if (!v.constant())
				refuse(".size of " + std::string(s.name) + " is not constant");
			size = v.c;
		}
		ElfSym o = {str.add(s.name), (uint8_t)(bind << 4 | type), s.visibility,
		            (uint16_t)(s.abs ? 0xfff1 : s.common ? 0xfff2 : s.sec ? s.sec->index : s.group),
		            s.abs ? (uint64_t)s.equ.c : s.common ? s.common_align : s.sec ? addr(&s) : 0, (uint64_t)size};
		if (bind) {
			global_syms.push_back(&s);
			globals.push_back(o);
		} else {
			s.index = (int)locals.size();
			locals.push_back(o);
		}
	}
	for (size_t i = 0; i < global_syms.size(); i++)
		global_syms[i]->index = (int)(locals.size() + i);
	uint32_t nlocal = (uint32_t)locals.size();
	locals.insert(locals.end(), globals.begin(), globals.end());

	uint32_t symtab_index = (uint32_t)sh.size();
	for (size_t i = 0; i < groups.size(); i++) {
		Shdr &h = sh[group_section[i]];
		h.link = symtab_index;
		h.info = (uint32_t)symtab[groups[i].first]->index;
		h.data = groups[i].second.data();
		h.size = 4 * groups[i].second.size();
	}
	std::deque<std::vector<ElfRela>> relas;
	std::deque<std::vector<ElfRel32>> rels;
	std::deque<std::vector<ElfRela32>> relas32;
	for (Section &s : sections) {
		if (s.relocs.empty())
			continue;
		Shdr &h = sh[(size_t)s.index + 1];
		h.link = symtab_index;
		if (e32 && !rel) {
			relas32.emplace_back();
			std::vector<ElfRela32> &r = relas32.back();
			for (const Reloc &x : s.relocs) {
				if (x.sym && x.sym->index >= 1 << 24)
					refuse("too many symbols");
				r.push_back({(uint32_t)x.off, (uint32_t)(x.sym ? x.sym->index : 0) << 8 | x.type, (int32_t)x.addend});
			}
			h.data = r.data();
			h.size = 12 * r.size();
			continue;
		}
		if (e32) {
			rels.emplace_back();
			std::vector<ElfRel32> &r = rels.back();
			for (const Reloc &x : s.relocs) {
				if (x.sym->index >= 1 << 24)
					refuse("too many symbols");
				r.push_back({(uint32_t)x.off, (uint32_t)x.sym->index << 8 | x.type});
			}
			h.data = r.data();
			h.size = 8 * r.size();
			continue;
		}
		relas.emplace_back();
		std::vector<ElfRela> &r = relas.back();
		r.reserve(s.relocs.size());
		for (const Reloc &x : s.relocs)
			r.push_back({x.off, (uint64_t)(x.sym ? x.sym->index : 0) << 32 | x.type, x.addend});
		h.data = r.data();
		h.size = 24 * r.size();
	}
	std::vector<ElfSym32> syms32;
	if (e32)
		for (const ElfSym &s : locals)
			syms32.push_back({s.name, (uint32_t)s.value, (uint32_t)s.size, s.info, s.other, s.shndx});
	Shdr h;
	if (locals.size() > 1) {
		h.name = shstr.add(".symtab");
		h.type = 2;
		h.align = word;
		h.entsize = e32 ? 16 : 24;
		h.link = symtab_index + 1;
		h.info = nlocal;
		h.data = e32 ? (const void *)syms32.data() : locals.data();
		h.size = h.entsize * locals.size();
		sh.push_back(h);
		h = Shdr();
		h.name = shstr.add(".strtab");
		h.type = 3;
		h.data = str.s.data();
		h.size = str.s.size();
		sh.push_back(h);
		h = Shdr();
	}
	h.name = shstr.add(".shstrtab");
	h.type = 3;
	h.data = shstr.s.data();
	h.size = shstr.s.size();
	sh.push_back(h);

	const size_t ehsize = e32 ? 52 : 64, shsize = e32 ? 40 : 64;
	std::string out(ehsize, '\0');
	size_t total = ehsize;
	for (const Shdr &x : sh)
		total += x.type == 8 ? 64 : x.size + x.align + 64;
	out.reserve(total);
	auto le = [&](uint64_t v, int n) {
		for (int i = 0; i < n; i++)
			out += (char)(v >> (8 * i));
	};
	for (size_t i = 1; i < sh.size(); i++) {
		if (sh[i].type != 8)
			out.resize((out.size() + sh[i].align - 1) & ~(sh[i].align - 1));
		sh[i].offset = out.size();
		if (sh[i].type != 8 && sh[i].size)
			out.append((const char *)sh[i].data, sh[i].size);
	}
	out.resize((out.size() + word - 1) & ~(size_t)(word - 1));
	uint64_t shoff = out.size();
	if (e32 && shoff > INT32_MAX)
		refuse("the object is too large");
	const int w = (int)word; // the size of an address, an offset
	for (const Shdr &x : sh) {
		if (e32 && x.size > UINT32_MAX)
			refuse("a section is too large");
		le(x.name, 4);
		le(x.type, 4);
		le(x.flags, w);
		le(0, w);
		le(x.offset, w);
		le(x.size, w);
		le(x.link, 4);
		le(x.info, 4);
		le(x.type ? x.align : 0, w);
		le(x.entsize, w);
	}
	std::string body;
	body.swap(out);
	out.assign("\x7f" "ELF\2\1\1\0\0\0\0\0\0\0\0\0", 16);
	if (e32)
		out[4] = 1;
	if (gnu_osabi)
		out[7] = 3;
	le(1, 2);
	le(riscv() ? 243 : arch == Arch::ARM64 ? 183 : e32 ? 3 : 62, 2); // e_machine
	le(1, 4);
	le(0, w);
	le(0, w);
	le(shoff, w);
	le(!riscv() ? 0 : arch == Arch::RISCV32 ? float_abi : rvc ? 5 : 4, 4); // e_flags: the float ABI, and RVC
	le(ehsize, 2);
	le(0, 2);
	le(0, 2);
	le(shsize, 2);
	le(sh.size(), 2);
	le(sh.size() - 1, 2);
	body.replace(0, ehsize, out);
	return body;
}
