// arm64 instructions as values, with the encodings GNU as chooses. Two ways in: arm64.cpp reads text into the operands, and a program
// that generates code makes them itself and calls encode() below, for the instruction's bytes. Nothing but base.h is needed.
#pragma once
#include "base.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qbeas::arm64 {

enum Kind : uint8_t { NONE, W, X, WSP, SP, WZR, XZR, B, H, S, D, Q, VEC, LANE, IMM, FIMM, SYMBOL, SHIFT, MEM, NAME, LIST };

struct Op {
	Kind k = NONE;
	uint8_t r = 0;
	uint8_t arr = 0;   // VEC, LANE: size << 1 | Q (a lane: its size << 1)
	uint8_t shift = 0; // SHIFT: 0-3 lsl lsr asr ror, 8-15 uxtb..sxtx
	bool amount = false; // SHIFT: with one
	uint8_t many = 0;  // LIST: how many registers
	int64_t v = 0;     // IMM; SHIFT's amount; LANE's index; LIST's, or -1
	double f = 0;
	uint8_t mod = 0;   // SYMBOL: an A_*, or 0
	Value sym;
	std::string_view name;
	// MEM: [r, index, shift] or [r, v] or [r, mod:sym]
	Kind index = NONE;
	uint8_t ri = 0;
	bool pre = false, has_imm = false, has_shift = false;
};

inline int parse_shift(std::string_view n) {
	static const char *names[] = {"lsl", "lsr", "asr", "ror"};
	static const char *extends[] = {"uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx"};
	for (int i = 0; i < 4; i++)
		if (n == names[i])
			return i;
	for (int i = 0; i < 8; i++)
		if (n == extends[i])
			return 8 + i;
	return -1;
}

inline int condition(std::string_view n) {
	static const char *names[] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};
	for (int i = 0; i < 16; i++)
		if (n == names[i])
			return i;
	return n == "hs" ? 2 : n == "lo" ? 3 : -1;
}

// N:immr:imms of a bitmask immediate, or -1
inline int bitmask(uint64_t v, bool x) {
	if (!x)
		v = (uint32_t)v | v << 32;
	if (!v || !~v)
		return -1;
	int size = 64;
	while (size > 2) {
		int half = size / 2;
		uint64_t m = ((uint64_t)1 << half) - 1;
		if ((v & m) != (v >> half & m))
			break;
		size = half;
	}
	uint64_t mask = size == 64 ? ~(uint64_t)0 : ((uint64_t)1 << size) - 1;
	v &= mask;
	int ones = __builtin_popcountll(v);
	uint64_t run = ones == 64 ? ~(uint64_t)0 : ((uint64_t)1 << ones) - 1;
	for (int rot = 0; rot < size; rot++) {
		uint64_t ror = rot ? ((run >> rot) | (run << (size - rot))) & mask : run;
		if (ror == v) {
			int imms = (int)((~(uint32_t)(size - 1) << 1) & 0x3f) | (ones - 1);
			return (size == 64) << 12 | rot << 6 | imms;
		}
	}
	return -1;
}

struct Modifier {
	const char *n;
	uint8_t add, load;
};
inline constexpr Modifier modifiers[] = {
	{"lo12", A_ADD_LO12, A_LD8_LO12}, {"got", 0, 0}, {"got_lo12", 0, A_GOT_LO12}, {"tprel_hi12", A_TPREL_HI12, 0},
	{"tprel_lo12", A_TPREL_LO12, 0}, {"tprel_lo12_nc", A_TPREL_LO12_NC, 0}, {"gottprel", 0, 0}, {"gottprel_lo12", 0, A_GOTTPREL_LO12},
	{"@pageoff", A_ADD_LO12, A_LD8_LO12}, {"@gotpageoff", 0, A_GOT_LO12}, {"@tlvppageoff", 0, R_TLVP_LO12}, // Mach-O's
};

struct Key { // a mnemonic of up to 8 characters as a number: a comparison is one of numbers
	uint64_t v = 0;
	constexpr Key(std::string_view n) {
		if (n.size() <= 8)
			for (char c : n)
				v = v << 8 | (uint8_t)c;
	}
	template <size_t N> [[gnu::always_inline]] constexpr Key(const char (&n)[N]) { // a literal: a constant once compiled
		static_assert(N <= 9, "a longer one matches nothing");
		for (size_t i = 0; i + 1 < N; i++)
			v = v << 8 | (uint8_t)n[i];
	}
	constexpr bool operator==(const Key &o) const { return v == o.v; }
	constexpr bool operator!=(const Key &o) const { return v != o.v; }
};

// Writes one instruction to an OUT, which has: risc_word(w); risc_field(w, v, type, pcrel), one with a relocation; clang(), whether to
// refuse what clang does; and lse and crc, whether those extensions are there.
template <class Out> struct Encoder {
	Out &as;
	std::string_view n;
	Key key; // N
	Op o[5];
	int count = 0;

	Encoder(Out &a, std::string_view name) : as(a), n(name), key(name) {}

	[[noreturn]] void bad() { refuse("operands not supported: " + std::string(n)); }

	// ---- checks and emission ----

	void word(uint32_t w) { as.risc_word(w); }
	void word(uint32_t w, const Value &v, uint8_t type, bool pcrel) { as.risc_field(w, v, type, pcrel); }
	// a general register that 31 names as the zero register; its width must be SF's when given
	bool zr(const Op &x) const { return x.k == W || x.k == X || x.k == WZR || x.k == XZR; }
	bool sp(const Op &x) const { return x.k == W || x.k == X || x.k == WSP || x.k == SP; }
	bool wide(const Op &x) const { return x.k == X || x.k == XZR || x.k == SP; }
	bool fp(const Op &x) const { return x.k == S || x.k == D; }
	uint32_t sf() const { return wide(o[0]) ? 1u << 31 : 0; }
	uint32_t ftype(const Op &x) { return x.k == S ? 0 : x.k == D ? 1u << 22 : x.k == H ? 3u << 22 : (bad(), 0); }
	void want(int c) {
		if (count != c)
			bad();
	}
	void all_zr(int c) { // operands 0 to C - 1 are of one width
		for (int i = 0; i < c; i++)
			if (!zr(o[i]) || wide(o[i]) != wide(o[0]))
				bad();
	}
	void all_fp(int c) {
		for (int i = 0; i < c; i++)
			if (!fp(o[i]) || o[i].k != o[0].k)
				bad();
	}
	uint32_t rd() const { return o[0].r; }
	static uint32_t rn(const Op &x) { return (uint32_t)x.r << 5; }
	static uint32_t rm(const Op &x) { return (uint32_t)x.r << 16; }
	int64_t imm(const Op &x, int64_t lo, int64_t hi) {
		if (x.k != IMM || x.v < lo || x.v > hi)
			bad();
		return x.v;
	}
	int cond(const Op &x, bool invert = false) {
		int c = x.k == NAME ? condition(x.name) : -1;
		if (c < 0 || (invert && c >= 14))
			bad();
		return c;
	}

	// add, sub, adds, subs of a (Rd), b (Rn), operand 2 at I
	void addsub(const Op &d, const Op &a, int i, bool sub, bool flags) {
		uint32_t w = (wide(a) ? 1u << 31 : 0) | (uint32_t)sub << 30 | (uint32_t)flags << 29 | rn(a) | d.r;
		if (i >= count || wide(d) != wide(a))
			bad();
		const Op &m = o[i];
		const Op *s = i + 1 < count ? &o[i + 1] : nullptr;
		if (count > i + 2 || (s && s->k != SHIFT))
			bad();
		if (m.k == IMM || m.k == SYMBOL) {
			if ((flags ? !zr(d) : !sp(d)) || !sp(a))
				bad();
			if (s && (s->shift != 0 || (s->v != 0 && s->v != 12)))
				bad();
			uint32_t sh = s && s->v == 12 ? 1u << 22 : 0;
			if (m.k == SYMBOL) {
				uint8_t t = modifiers[m.mod - 1].add;
				if (!t || sub || flags || !wide(a) || (t == A_TPREL_HI12 ? s && !sh : s != nullptr))
					bad();
				if (t == A_TPREL_HI12)
					sh = 1u << 22;
				return word(w | 0x11000000 | sh, m.sym, t, false);
			}
			int64_t v = m.v;
			if (v < 0) {
				if (s || v < -0xfff000)
					bad();
				v = -v;
				w ^= 1u << 30;
			}
			if (v > 0xfff && !s && !(v & 0xfff)) {
				v >>= 12;
				sh = 1u << 22;
			}
			if (v > 0xfff)
				refuse("immediate out of range");
			return word(w | 0x11000000 | sh | (uint32_t)v << 10);
		}
		if (!zr(m))
			bad();
		bool stack = d.k == SP || d.k == WSP || a.k == SP || a.k == WSP;
		if (stack || (s && s->shift >= 8)) {
			if ((flags ? !zr(d) : !sp(d)) || !sp(a))
				bad();
			int ext = wide(m) ? 3 : 2;
			int64_t amount = 0;
			if (s) {
				if (s->shift >= 8)
					ext = s->shift - 8;
				else if (s->shift != 0)
					bad();
				amount = s->amount ? s->v : 0;
			}
			if (wide(m) != (wide(a) && (ext & 3) == 3) && !(s && s->shift < 8 && wide(m) == wide(a)))
				bad();
			if (!wide(a) && ((ext & 3) == 3 || wide(m)))
				bad();
			if (amount < 0 || amount > 4)
				bad();
			return word(w | 0x0b200000 | rm(m) | (uint32_t)ext << 13 | (uint32_t)amount << 10);
		}
		if (!zr(d) || !zr(a) || wide(m) != wide(a) || (s && s->shift == 3))
			bad();
		int64_t amount = s ? s->v : 0;
		if (amount < 0 || amount >= (wide(a) ? 64 : 32))
			bad();
		word(w | 0x0b000000 | rm(m) | (uint32_t)(s ? s->shift : 0) << 22 | (uint32_t)amount << 10);
	}

	// opc: and 0, orr 1, eor 2, ands 3; not: bic, orn, eon, bics
	void logical(const Op &d, const Op &a, int i, uint32_t opc, bool inverted) {
		if (i >= count || wide(d) != wide(a) || !zr(a))
			bad();
		uint32_t w = (wide(a) ? 1u << 31 : 0) | opc << 29 | rn(a) | d.r;
		const Op &m = o[i];
		if (m.k == IMM) {
			if (count != i + 1 || inverted || (opc == 3 ? !zr(d) : !sp(d)))
				bad();
			int b = bitmask((uint64_t)m.v, wide(a));
			if (b < 0 || (!wide(a) && m.v >> 32 && m.v >> 31 != -1))
				refuse("immediate not supported");
			return word(w | 0x12000000 | (uint32_t)b << 10);
		}
		const Op *s = i + 1 < count ? &o[i + 1] : nullptr;
		if (!zr(d) || !zr(m) || wide(m) != wide(a) || count > i + 2 || (s && (s->k != SHIFT || s->shift >= 8)))
			bad();
		int64_t amount = s ? s->v : 0;
		if (amount < 0 || amount >= (wide(a) ? 64 : 32))
			bad();
		word(w | 0x0a000000 | (uint32_t)inverted << 21 | (uint32_t)(s ? s->shift : 0) << 22 | rm(m) | (uint32_t)amount << 10);
	}

	void bitfield(uint32_t opc, bool x, uint32_t d, uint32_t a, int64_t immr, int64_t imms) {
		word((x ? 0x80400000 : 0) | opc << 29 | 0x13000000 | (uint32_t)immr << 16 | (uint32_t)imms << 10 | a << 5 | d);
	}

	void move() {
		want(2);
		const Op &d = o[0], &a = o[1];
		if (a.k == IMM && sp(d)) {
			bool x = wide(d);
			uint64_t v = (uint64_t)a.v, all = x ? ~(uint64_t)0 : 0xffffffff;
			if (!x) {
				if (a.v >> 32 != 0 && a.v >> 32 != -1)
					refuse("immediate not supported");
				v &= all;
			}
			if (d.r != 31)
				for (int inverted = 0; inverted < 2; inverted++)
					for (int s = 0; s < (x ? 64 : 32); s += 16) {
						uint64_t u = inverted ? ~v & all : v;
						if (!(u & ~((uint64_t)0xffff << s)))
							return word((x ? 1u << 31 : 0) | (inverted ? 0x12800000 : 0x52800000) | (uint32_t)(s / 16) << 21 |
							            (uint32_t)(u >> s) << 5 | d.r);
					}
			int b = bitmask(v, x);
			if (b < 0)
				refuse("immediate not supported");
			return word((x ? 1u << 31 : 0) | 0x32000000 | (uint32_t)b << 10 | 31 << 5 | d.r);
		}
		if (sp(d) && sp(a) && (d.r == 31 || a.r == 31)) {
			if (wide(d) != wide(a))
				bad();
			return word(sf() | 0x11000000 | rn(a) | d.r);
		}
		if (zr(d) && zr(a)) {
			all_zr(2);
			return word(sf() | 0x2a0003e0 | rm(a) | d.r);
		}
		if (d.k == VEC && a.k == VEC && d.arr == a.arr && d.arr < 2)
			return word(0x0ea01c00 | (uint32_t)d.arr << 30 | rm(a) | rn(a) | d.r);
		if (a.k == LANE && zr(d))
			return lane_to_general(false);
		if (a.k == LANE && ((d.k == S && a.arr == 4) || (d.k == D && a.arr == 6)))
			return word(0x5e000400 | lane(a) | rn(a) | d.r);
		if (d.k == LANE && zr(a))
			return insert();
		bad();
	}

	static uint32_t lane(const Op &x) { return (uint32_t)((x.v << 1 | 1) << (x.arr >> 1)) << 16; }
	void lane_to_general(bool sign) {
		want(2);
		int size = o[1].arr >> 1;
		if (o[1].k != LANE || !zr(o[0]) || (sign ? size > 2 || (size == 2 && !wide(o[0])) : (size == 3) != wide(o[0])))
			bad();
		if (key == "mov" && size < 2)
			bad();
		word((wide(o[0]) ? 1u << 30 : 0) | (sign ? 0x0e002c00 : 0x0e003c00) | lane(o[1]) | rn(o[1]) | rd());
	}
	void insert() {
		want(2);
		if (o[0].k != LANE || !zr(o[1]) || (o[0].arr == 6) != wide(o[1]))
			bad();
		word(0x4e001c00 | lane(o[0]) | rn(o[1]) | rd());
	}
	void duplicate() {
		want(2);
		if (o[0].k != VEC || o[0].arr == 6)
			bad();
		int size = o[0].arr >> 1;
		uint32_t w = 0x0e000400 | (uint32_t)(o[0].arr & 1) << 30 | rn(o[1]) | rd();
		if (o[1].k == LANE) {
			if (o[1].arr >> 1 != size)
				bad();
			return word(w | lane(o[1]));
		}
		if (!zr(o[1]) || (size == 3) != wide(o[1]))
			bad();
		word(w | 0x800 | 1u << (16 + size));
	}

	void fmove() {
		want(2);
		const Op &d = o[0], &a = o[1];
		if (fp(d) && a.k == d.k)
			return word(0x1e204000 | ftype(d) | rn(a) | d.r);
		if (fp(d) && zr(a) && wide(a) == (d.k == D))
			return word(0x1e270000 | ftype(d) | (wide(a) ? 1u << 31 : 0) | rn(a) | d.r);
		if (zr(d) && fp(a) && wide(d) == (a.k == D))
			return word(0x1e260000 | ftype(a) | sf() | rn(a) | d.r);
		if (fp(d) && a.k == FIMM) {
			uint64_t b;
			memcpy(&b, &a.f, 8);
			int e = (int)(b >> 52 & 0x7ff) - 1023;
			if (b & 0xffffffffffffULL || e < -3 || e > 4)
				refuse("immediate not supported");
			uint32_t i = (uint32_t)(b >> 63) << 7 | (uint32_t)(e < 1) << 6 | (uint32_t)((e - 1) & 3) << 4 | (uint32_t)(b >> 48 & 15);
			return word(0x1e201000 | ftype(d) | i << 13 | d.r);
		}
		bad();
	}

	// SIZE: log2 of the access. LOAD: opc for the unsigned offset form. V: an FP register.
	void loadstore(int size, uint32_t opc, bool v, bool unscaled) {
		const Op &t = o[0], &m = o[1];
		if (count < 2 || m.k != MEM)
			bad();
		predictable(t, m, m.pre || count == 3);
		uint32_t w = (uint32_t)(size & 3) << 30 | (uint32_t)v << 26 | 0x38000000 | opc << 22 | rn(m) | t.r;
		if (count == 3) { // post-index
			if (unscaled || o[2].k != IMM || m.has_imm || m.index != NONE || m.pre || o[2].v < -256 || o[2].v > 255)
				bad();
			return word(w | 0x400 | ((uint32_t)o[2].v & 0x1ff) << 12);
		}
		want(2);
		if (m.index != NONE) {
			if (unscaled || m.pre)
				bad();
			int ext = 3;
			bool scaled = false;
			if (m.has_shift) {
				if (m.shift >= 8)
					ext = m.shift - 8;
				if (m.amount && m.v != 0 && m.v != size)
					bad();
				scaled = m.amount && (m.v || !size);
			}
			if ((ext & 1) != (m.index == X))
				bad();
			return word(w | 0x200800 | (uint32_t)m.ri << 16 | (uint32_t)ext << 13 | (uint32_t)scaled << 12);
		}
		if (m.mod) {
			uint8_t r = modifiers[m.mod - 1].load;
			if (!r || m.pre || unscaled)
				bad();
			if (r == A_LD8_LO12)
				r = (uint8_t)(r + size);
			else if (size != 3 || v || opc != 1)
				bad();
			return word(w | 0x01000000, m.sym, r, false);
		}
		if (m.pre) {
			if (!m.has_imm || unscaled || m.v < -256 || m.v > 255)
				bad();
			return word(w | 0xc00 | ((uint32_t)m.v & 0x1ff) << 12);
		}
		if (!unscaled && m.v >= 0 && !(m.v & ((1 << size) - 1)) && m.v >> size <= 0xfff)
			return word(w | 0x01000000 | (uint32_t)(m.v >> size) << 10);
		if (m.v < -256 || m.v > 255)
			refuse("offset out of range");
		word(w | ((uint32_t)m.v & 0x1ff) << 12);
	}

	// what the architecture leaves open, which clang refuses
	void predictable(const Op &t, const Op &m, bool writeback) {
		if (as.clang() && writeback && zr(t) && t.r == m.r && m.r != 31)
			refuse("the base register is written back and is an operand");
	}

	void pair(bool load) {
		const Op &t = o[0], &m = o[2];
		if (count < 3 || m.k != MEM || m.index != NONE || m.mod)
			bad();
		predictable(t, m, m.pre || count == 4);
		predictable(o[1], m, m.pre || count == 4);
		if (as.clang() && load && t.r == o[1].r)
			refuse("one register loaded twice");
		int size;
		uint32_t w = 0;
		if (zr(t) && zr(o[1]) && wide(t) == wide(o[1])) {
			size = wide(t) ? 3 : 2;
			if (key == "ldpsw") {
				if (!wide(t))
					bad();
				size = 2;
				w = 1u << 30;
			} else
				w = wide(t) ? 1u << 31 : 0;
		} else if (t.k == o[1].k && (t.k == S || t.k == D || t.k == Q) && key != "ldpsw") {
			size = t.k == S ? 2 : t.k == D ? 3 : 4;
			w = (uint32_t)(size - 2) << 30 | 1u << 26;
		} else
			bad();
		int64_t v = m.v;
		uint32_t mode = 2;
		if (count == 4) {
			if (o[3].k != IMM || m.has_imm || m.pre)
				bad();
			mode = 1;
			v = o[3].v;
		} else {
			want(3);
			if (m.pre) {
				if (!m.has_imm)
					bad();
				mode = 3;
			}
		}
		if (v & ((1 << size) - 1) || v >> size < -64 || v >> size > 63)
			refuse("offset out of range");
		word(w | 0x28000000 | mode << 23 | (uint32_t)load << 22 | ((uint32_t)(v >> size) & 0x7f) << 15 | (uint32_t)o[1].r << 10 | rn(m) | t.r);
	}

	bool vector3() { // Vd.T, Vn.T, Vm.T
		static const struct {
			Key n;
			uint32_t w;
			uint8_t kind; // 0: the size field and all but 1d; 1: that without 2d; 2: bytes only; 3: FP
		} rows[] = {
			{"add", 0x0e208400, 0}, {"sub", 0x2e208400, 0}, {"mul", 0x0e209c00, 1}, {"and", 0x0e201c00, 2}, {"bic", 0x0e601c00, 2},
			{"orr", 0x0ea01c00, 2}, {"orn", 0x0ee01c00, 2}, {"eor", 0x2e201c00, 2}, {"cmeq", 0x2e208c00, 0}, {"cmgt", 0x0e203400, 0},
			{"cmge", 0x0e203c00, 0}, {"cmhi", 0x2e203400, 0}, {"cmhs", 0x2e203c00, 0}, {"smax", 0x0e206400, 1}, {"smin", 0x0e206c00, 1},
			{"umax", 0x2e206400, 1}, {"umin", 0x2e206c00, 1}, {"zip1", 0x0e003800, 0}, {"zip2", 0x0e007800, 0}, {"uzp1", 0x0e001800, 0},
			{"uzp2", 0x0e005800, 0}, {"trn1", 0x0e002800, 0}, {"trn2", 0x0e006800, 0}, {"fadd", 0x0e20d400, 3}, {"fsub", 0x0ea0d400, 3},
			{"fmul", 0x2e20dc00, 3}, {"fdiv", 0x2e20fc00, 3}, {"fcmeq", 0x0e20e400, 3}, {"fcmgt", 0x2ea0e400, 3}, {"fcmge", 0x2e20e400, 3},
			{"fmax", 0x0e20f400, 3}, {"fmin", 0x0ea0f400, 3}, {"bsl", 0x2e601c00, 2}, {"bit", 0x2ea01c00, 2}, {"bif", 0x2ee01c00, 2},
		};
		if (count != 3 || o[0].k != VEC || o[1].k != VEC || o[2].k != VEC)
			return false;
		if (o[1].arr != o[0].arr || o[2].arr != o[0].arr || o[0].arr == 6)
			bad();
		uint32_t size = o[0].arr >> 1;
		for (auto &r : rows)
			if (key == r.n) {
				if ((r.kind == 1 && size == 3) || (r.kind == 2 && size) || (r.kind == 3 && size < 2))
					bad();
				uint32_t s = r.kind == 2 ? 0 : r.kind == 3 ? (size & 1) << 22 : size << 22;
				word(r.w | (uint32_t)(o[0].arr & 1) << 30 | s | rm(o[2]) | rn(o[1]) | rd());
				return true;
			}
		return false;
	}

	bool vector2() {
		static const struct {
			Key n;
			uint32_t w;
			uint8_t kind; // 0: FP; 1: sxtl's (the result is twice as wide); 2: xtn's; 3: lanes of up to this many bytes, turned; 4: fcvtl; 5: fcvtn
		} rows[] = {
			{"rev64", 0x0e200800, 3}, {"rev32", 0x2e200800, 3}, {"rev16", 0x0e201800, 3}, {"not", 0x2e205800, 3}, {"mvn", 0x2e205800, 3},
			{"sqxtn", 0x0e214800, 2}, {"uqxtn", 0x2e214800, 2}, {"fcvtl", 0x0e217800, 4}, {"fcvtn", 0x0e216800, 5},
			{"fneg", 0x2ea0f800, 0}, {"fabs", 0x0ea0f800, 0}, {"fsqrt", 0x2ea1f800, 0}, {"scvtf", 0x0e21d800, 0}, {"ucvtf", 0x2e21d800, 0},
			{"fcvtzs", 0x0ea1b800, 0}, {"fcvtzu", 0x2ea1b800, 0}, {"sxtl", 0x0f00a400, 1}, {"uxtl", 0x2f00a400, 1},
			{"sxtl2", 0x4f00a400, 1}, {"uxtl2", 0x6f00a400, 1}, {"xtn", 0x0e212800, 2}, {"xtn2", 0x4e212800, 2},
		};
		if (count != 2 || o[0].k != VEC || o[1].k != VEC)
			return false;
		for (auto &r : rows)
			if (key == r.n) {
				uint8_t a = o[0].arr, b = o[1].arr;
				bool second = n.back() == '2';
				uint32_t w = r.w | rn(o[1]) | rd();
				if (r.kind == 3) {
					const int most = key == "rev64" ? 2 : key == "rev32" ? 1 : 0;
					if (a != b || a == 6 || (a >> 1) > most)
						bad();
					word(w | (uint32_t)(a & 1) << 30 | (uint32_t)(a >> 1) << 22);
				} else if (r.kind >= 4) {
					if (r.kind == 5)
						std::swap(a, b); // A: the wide one
					if (!(a == 7 && b == 4) && !(a == 5 && b == 2))
						bad();
					word(w | (a == 7 ? 1u << 22 : 0));
				} else if (r.kind == 0) {
					if (a != b || a < 4 || a == 6)
						bad();
					word(w | (uint32_t)(a & 1) << 30 | (uint32_t)(a >> 1 & 1) << 22);
				} else {
					if (r.kind == 2)
						std::swap(a, b); // A: the wide one
					if (!(a & 1) || (a >> 1) != (b >> 1) + 1 || (bool)(b & 1) != second)
						bad();
					word(w | (r.kind == 1 ? 1u << (19 + (b >> 1)) : (uint32_t)(b >> 1) << 22));
				}
				return true;
			}
		return false;
	}

	void vector_shift() {
		want(3);
		if (o[0].k != VEC || o[1].k != VEC || o[0].arr != o[1].arr || o[0].arr == 6 || o[2].k != IMM)
			bad();
		int bits = 8 << (o[0].arr >> 1);
		bool left = key == "shl";
		if (o[2].v < (left ? 0 : 1) || o[2].v > (left ? bits - 1 : bits))
			bad();
		uint32_t i = (uint32_t)(left ? bits + o[2].v : 2 * bits - o[2].v);
		word((left ? 0x0f005400 : key == "ushr" ? 0x2f000400 : 0x0f000400) | (uint32_t)(o[0].arr & 1) << 30 | i << 16 | rn(o[1]) | rd());
	}

	// [Xn], as the last operand: its register
	uint32_t base(const Op &x) {
		if (x.k != MEM || (x.has_imm && (x.v || x.mod)) || x.index != NONE || x.pre)
			bad();
		return rn(x);
	}

	// ld1 to ld4, st1 to st4 and ld1r to ld4r
	void structure() {
		bool load = n[0] == 'l', all = n.size() == 4;
		int k = n[2] - '0';
		if (count < 2 || count > 3 || o[0].k != LIST || o[1].k != MEM || o[1].has_imm || o[1].index != NONE || o[1].pre)
			bad();
		const Op &l = o[0];
		if ((k != 1 || all || l.v >= 0) && l.many != k)
			bad();
		uint32_t size = l.arr >> 1, w = (uint32_t)load << 22 | rn(o[1]) | l.r;
		int64_t bytes = (l.v >= 0 || all ? 1 << size : 8 << (l.arr & 1)) * l.many;
		if (count == 3) {
			w |= 1u << 23;
			if (o[2].k == IMM && o[2].v == bytes)
				w |= 31u << 16;
			else if (o[2].k == X)
				w |= rm(o[2]);
			else
				bad();
		}
		uint32_t r = (uint32_t)(k - 1) & 1, op = (uint32_t)(k - 1) >> 1; // which of the four
		if (all) {
			if (l.v >= 0)
				bad();
			return word(w | 0x0d00c000 | (uint32_t)(l.arr & 1) << 30 | r << 21 | op << 13 | size << 10);
		}
		if (l.v >= 0) {
			uint32_t i = (uint32_t)l.v << size | (size == 3); // Q:S:size
			return word(w | 0x0d000000 | (i >> 3 & 1) << 30 | r << 21 | (size == 3 ? 2u : size) << 14 | op << 13 | (i & 7) << 10);
		}
		if (k > 1 && l.arr == 6)
			bad();
		static const uint32_t opcodes[] = {0, 7, 8, 4, 0}, ones[] = {0, 7, 10, 6, 2};
		word(w | 0x0c000000 | (uint32_t)(l.arr & 1) << 30 | (k == 1 ? ones[l.many] : opcodes[k]) << 12 | size << 10);
	}

	bool atomic(); // the exclusive pairs and what .arch_extension lse and crc have
	bool system();
	bool simple(); // the forms tables describe
	void encode(); // all but those with a label
};

template <class Out> bool Encoder<Out>::simple() {
	static const struct {
		Key n;
		uint32_t w;
	} none[] = {{"nop", 0xd503201f}, {"yield", 0xd503203f}, {"wfe", 0xd503205f}, {"wfi", 0xd503207f}, {"sev", 0xd503209f}, {"sevl", 0xd50320bf},
	            {"clrex", 0xd5033f5f}, {"eret", 0xd69f03e0}, {"paciasp", 0xd503233f}, {"autiasp", 0xd50323bf}},
	  // Rd, Rn, Rm of one width
	  three[] = {{"udiv", 0x1ac00800}, {"sdiv", 0x1ac00c00}, {"mul", 0x1b007c00}, {"mneg", 0x1b00fc00}},
	  // Rd, Rn of one width
	  two[] = {{"rbit", 0x5ac00000}, {"rev16", 0x5ac00400}, {"clz", 0x5ac01000}, {"cls", 0x5ac01400}},
	  carry[] = {{"adc", 0x1a000000}, {"adcs", 0x3a000000}, {"sbc", 0x5a000000}, {"sbcs", 0x7a000000}},
	  // Xd, Wn, Wm
	  widening[] = {{"smull", 0x9b207c00}, {"umull", 0x9ba07c00}},
	  fp2[] = {{"fabs", 0x1e20c000}, {"fneg", 0x1e214000}, {"fsqrt", 0x1e21c000}, {"frintn", 0x1e244000}, {"frintp", 0x1e24c000},
	           {"frintm", 0x1e254000}, {"frintz", 0x1e25c000}, {"frinta", 0x1e264000}, {"frintx", 0x1e274000}, {"frinti", 0x1e27c000}},
	  fp3[] = {{"fmul", 0x1e200800}, {"fdiv", 0x1e201800}, {"fadd", 0x1e202800}, {"fsub", 0x1e203800}, {"fmax", 0x1e204800},
	           {"fmin", 0x1e205800}, {"fmaxnm", 0x1e206800}, {"fminnm", 0x1e207800}, {"fnmul", 0x1e208800}},
	  fp4[] = {{"fmadd", 0x1f000000}, {"fmsub", 0x1f008000}, {"fnmadd", 0x1f200000}, {"fnmsub", 0x1f208000}},
	  select[] = {{"csel", 0x1a800000}, {"csinc", 0x1a800400}, {"csinv", 0x5a800000}, {"csneg", 0x5a800400}},
	  // an FP register to a general one
	  to_int[] = {{"fcvtns", 0x1e200000}, {"fcvtnu", 0x1e210000}, {"fcvtas", 0x1e240000}, {"fcvtau", 0x1e250000}, {"fcvtps", 0x1e280000},
	              {"fcvtpu", 0x1e290000}, {"fcvtms", 0x1e300000}, {"fcvtmu", 0x1e310000}, {"fcvtzs", 0x1e380000}, {"fcvtzu", 0x1e390000}},
	  exclusive[] = {{"ldxr", 0x885f7c00}, {"ldaxr", 0x885ffc00}, {"ldar", 0x88dffc00}, {"stlr", 0x889ffc00},
	                 {"ldxrb", 0x085f7c00}, {"ldaxrb", 0x085ffc00}, {"ldarb", 0x08dffc00}, {"stlrb", 0x089ffc00},
	                 {"ldxrh", 0x485f7c00}, {"ldaxrh", 0x485ffc00}, {"ldarh", 0x48dffc00}, {"stlrh", 0x489ffc00}},
	  store_exclusive[] = {{"stxr", 0x88007c00}, {"stlxr", 0x8800fc00}, {"stxrb", 0x08007c00}, {"stlxrb", 0x0800fc00},
	                       {"stxrh", 0x48007c00}, {"stlxrh", 0x4800fc00}};
	auto find = [&](auto &t) -> uint32_t {
		for (auto &r : t)
			if (key == r.n)
				return r.w;
		return 0;
	};
	uint32_t w;
	if ((w = find(none))) {
		want(0);
		word(w);
	} else if ((key != "mul" || (count && o[0].k != VEC)) && ((w = find(three)) || (w = find(carry)))) {
		want(3);
		all_zr(3);
		word(w | sf() | rm(o[2]) | rn(o[1]) | rd());
	} else if ((w = find(two))) {
		want(2);
		all_zr(2);
		word(w | sf() | rn(o[1]) | rd());
	} else if ((w = find(widening))) {
		want(3);
		if (!zr(o[0]) || !wide(o[0]) || !zr(o[1]) || wide(o[1]) || !zr(o[2]) || wide(o[2]))
			bad();
		word(w | rm(o[2]) | rn(o[1]) | rd());
	} else if ((w = find(select))) {
		want(4);
		if (zr(o[0])) {
			all_zr(3);
			w |= sf();
		} else
			bad();
		word(w | rm(o[2]) | (uint32_t)cond(o[3]) << 12 | rn(o[1]) | rd());
	} else if (count && fp(o[0]) && (w = find(fp2))) {
		want(2);
		all_fp(2);
		word(w | ftype(o[0]) | rn(o[1]) | rd());
	} else if (count && fp(o[0]) && (w = find(fp3))) {
		want(3);
		all_fp(3);
		word(w | ftype(o[0]) | rm(o[2]) | rn(o[1]) | rd());
	} else if ((w = find(fp4))) {
		want(4);
		all_fp(4);
		word(w | ftype(o[0]) | rm(o[2]) | (uint32_t)o[3].r << 10 | rn(o[1]) | rd());
	} else if (count && zr(o[0]) && (w = find(to_int))) {
		want(2);
		if (!fp(o[1]))
			bad();
		word(w | sf() | ftype(o[1]) | rn(o[1]) | rd());
	} else if ((w = find(exclusive))) {
		want(2);
		bool sized = n.back() == 'b' || n.back() == 'h';
		if (!zr(o[0]) || o[1].k != MEM || o[1].has_imm || o[1].index != NONE || o[1].pre || (sized && wide(o[0])))
			bad();
		word(w | (wide(o[0]) ? 1u << 30 : 0) | rn(o[1]) | rd());
	} else if ((w = find(store_exclusive))) {
		want(3);
		bool sized = n.back() == 'b' || n.back() == 'h';
		if (!zr(o[0]) || wide(o[0]) || !zr(o[1]) || o[2].k != MEM || o[2].has_imm || o[2].index != NONE || o[2].pre || (sized && wide(o[1])) ||
		    o[0].r == o[1].r || (o[0].r == o[2].r && o[0].r != 31)) // unpredictable: gas warns
			bad();
		word(w | (wide(o[1]) ? 1u << 30 : 0) | rm(o[0]) | rn(o[2]) | o[1].r);
	} else
		return false;
	return true;
}

template <class Out> bool Encoder<Out>::atomic() {
	if (n.size() < 3 || !strchr("lsc", n[0]) || !strchr("dtwar", n[1]) || n[2] == 'r' || (n[2] == 'p' && n[1] != 'w')) // not ld, st, swp, cas, crc; ldr, ldp
		return false;
	static const struct {
		const char *n;
		uint32_t w;
	} rows[] = {{"ldadd", 0x0000}, {"ldclr", 0x1000}, {"ldeor", 0x2000}, {"ldset", 0x3000}, {"ldsmax", 0x4000}, {"ldsmin", 0x5000},
	            {"ldumax", 0x6000}, {"ldumin", 0x7000}, {"swp", 0x8000}};
	static const struct {
		Key n;
		uint32_t w;
	} pairs[] = {{"ldxp", 0x887f0000}, {"ldaxp", 0x887f8000}, {"stxp", 0x88200000}, {"stlxp", 0x88208000}};
	for (auto &r : pairs)
		if (key == r.n) {
			bool store = n[0] == 's';
			want(3 + store);
			const Op &a = o[store], &b = o[store + 1], &m = o[store + 2];
			if (!zr(a) || !zr(b) || wide(a) != wide(b) || (store && (!zr(o[0]) || wide(o[0]))))
				bad();
			uint32_t at = base(m);
			// unpredictable: gas warns, or not
			if (store ? o[0].r == a.r || o[0].r == b.r || (o[0].r == m.r && m.r != 31) : a.r == b.r)
				bad();
			word(r.w | (wide(a) ? 1u << 30 : 0) | (store ? rm(o[0]) : 0) | (uint32_t)b.r << 10 | at | a.r);
			return true;
		}
	if (n.substr(0, 5) == "crc32") {
		std::string_view s = n.substr(5);
		bool c = !s.empty() && s[0] == 'c';
		s.remove_prefix(c);
		size_t size = s.size() == 1 ? std::string_view("bhwx").find(s[0]) : s.npos;
		if (size == s.npos)
			return false;
		want(3);
		if (!as.crc || !zr(o[0]) || wide(o[0]) || !zr(o[1]) || wide(o[1]) || !zr(o[2]) || wide(o[2]) != (size == 3))
			bad();
		word(0x1ac04000 | (size == 3 ? 1u << 31 : 0) | (uint32_t)c << 12 | (uint32_t)size << 10 | rm(o[2]) | rn(o[1]) | rd());
		return true;
	}
	// NAME{a,l,al}{b,h}
	std::string_view s = n;
	uint32_t sized = 2, a = 0, l = 0;
	auto end = [&](size_t root) { // the suffixes; false: something else
		s.remove_prefix(root);
		if (!s.empty() && s[0] == 'a')
			a = 1, s.remove_prefix(1);
		if (!s.empty() && s[0] == 'l')
			l = 1, s.remove_prefix(1);
		if (s == "b" || s == "h")
			sized = s == "h", s = {};
		return s.empty();
	};
	auto size = [&](const Op &x) {
		if (!as.lse || !zr(x) || (sized < 2 && wide(x)))
			bad();
		return (sized < 2 ? sized : wide(x) ? 3 : 2) << 30;
	};
	if (n.substr(0, 4) == "casp" && end(4) && sized == 2) {
		want(5);
		for (int i = 0; i < 4; i++)
			if (!zr(o[i]) || wide(o[i]) != wide(o[0]) || (i & 1 ? o[i].r != o[i - 1].r + 1 : o[i].r & 1))
				bad();
		if (!as.lse)
			bad();
		word(0x08207c00 | (wide(o[0]) ? 1u << 30 : 0) | a << 22 | l << 15 | rm(o[0]) | base(o[4]) | o[2].r);
		return true;
	}
	s = n;
	a = l = 0;
	if (n.substr(0, 3) == "cas" && end(3)) {
		want(3);
		if (!zr(o[1]) || wide(o[0]) != wide(o[1]))
			bad();
		word(0x08a07c00 | size(o[0]) | a << 22 | l << 15 | rm(o[0]) | base(o[2]) | o[1].r);
		return true;
	}
	for (auto &r : rows)
		for (bool store : {false, true}) {
			const std::string_view root(r.n), rest = root.substr(2);
			s = n;
			a = l = 0;
			sized = 2;
			if (n.substr(2, rest.size()) != rest || n.substr(0, 2) != (store ? "st" : root.substr(0, 2)) || (store && r.w == 0x8000) || !end(root.size()) || (store && a))
				continue;
			want(3 - store);
			if (!store && (!zr(o[1]) || wide(o[0]) != wide(o[1])))
				bad();
			word(0x38200000 | size(o[0]) | a << 23 | l << 22 | r.w | rm(o[0]) | base(o[2 - store]) | (store ? 31 : o[1].r));
			return true;
		}
	return false;
}

template <class Out> bool Encoder<Out>::system() {
	static const struct {
		Key n;
		const char *op;
		uint32_t v; // op1:CRn:CRm:op2
	} rows[] = {{"dc", "zva", 0x1ba1}, {"dc", "cvac", 0x1bd1}, {"dc", "cvau", 0x1bd9}, {"dc", "civac", 0x1bf1}, {"dc", "ivac", 0x03b1},
	            {"dc", "isw", 0x03b2}, {"dc", "csw", 0x03d2}, {"dc", "cisw", 0x03f2}, {"ic", "ivau", 0x1ba9}, {"ic", "iallu", 0x03a8}, {"ic", "ialluis", 0x0388}};
	if (key != "dc" && key != "ic")
		return false;
	if (!count || o[0].k != NAME)
		bad();
	for (auto &r : rows)
		if (key == r.n && o[0].name == r.op) {
			bool address = r.op[1] != 'a';
			want(1 + address);
			if (address && (!zr(o[1]) || !wide(o[1])))
				bad();
			word(0xd5080000 | r.v << 5 | (address ? o[1].r : 31));
			return true;
		}
	bad();
}

template <class Out> void Encoder<Out>::encode() {
	if (key == "sxtb" || key == "sxth" || key == "sxtw" || key == "uxtb" || key == "uxth" || key == "uxtw") {
		want(2);
		bool sign = n[0] == 's', all = n[3] == 'w';
		if (!zr(o[0]) || !zr(o[1]) || wide(o[1]) || (all && !wide(o[0])))
			bad();
		if (all && !sign)
			return word(0x2a0003e0 | rm(o[1]) | rd());
		return bitfield(sign ? 0 : 2, sign && wide(o[0]), rd(), o[1].r, 0, n[3] == 'b' ? 7 : all ? 31 : 15);
	}
	if (count == 2 && o[0].k == VEC && o[1].k == VEC && vector2()) // (rev16 and mvn: of a general register as well)
		return;
	if (simple() || atomic() || system())
		return;
	if (n.size() >= 3 && (n.substr(0, 2) == "ld" || n.substr(0, 2) == "st") && n[2] >= '1' && n[2] <= '4' && (n.size() == 3 || (n.size() == 4 && n[0] == 'l' && n[3] == 'r')))
		return structure();
	if (count && (o[0].k == VEC || o[0].k == LANE)) {
		if (vector3() || vector2())
			return;
		if (key == "ushr" || key == "sshr" || key == "shl")
			return vector_shift();
		if (key == "dup")
			return duplicate();
		if (key == "ext") { // Vd.16b, Vn.16b, Vm.16b, #n
			want(4);
			if (o[1].k != VEC || o[2].k != VEC || o[3].k != IMM || o[0].arr > 1 || o[1].arr != o[0].arr || o[2].arr != o[0].arr || o[3].v < 0 || o[3].v >= (o[0].arr ? 16 : 8))
				bad();
			return word(0x2e000000 | (uint32_t)(o[0].arr & 1) << 30 | rm(o[2]) | (uint32_t)o[3].v << 11 | rn(o[1]) | rd());
		}
		if (key == "movi") { // Vd.16b, #n: a byte in each
			want(2);
			if (o[1].k != IMM || o[0].arr > 1 || o[1].v < 0 || o[1].v > 255)
				bad();
			return word(0x0f00e400 | (uint32_t)(o[0].arr & 1) << 30 | (uint32_t)(o[1].v >> 5) << 16 | (uint32_t)(o[1].v & 31) << 5 | rd());
		}
		if (key == "mov")
			return move();
		if (key == "ins")
			return insert();
		refuse("instruction not supported: " + std::string(n));
	}
	auto is = [&](Key s) { return key == s; };
	if (is("mov"))
		return move();
	if (is("add") || is("sub") || is("adds") || is("subs")) {
		if (count < 3)
			bad();
		return addsub(o[0], o[1], 2, n[0] == 's', n.size() == 4);
	}
	if (is("cmp") || is("cmn") || is("neg") || is("negs")) {
		if (count < 2)
			bad();
		Op zero;
		zero.k = wide(o[0]) ? XZR : WZR;
		zero.r = 31;
		if (n[0] == 'c')
			return addsub(zero, o[0], 1, is("cmp"), true);
		if (!zr(o[1]) || !zr(o[0]) || (count > 2 && o[2].shift >= 8))
			bad();
		return addsub(o[0], zero, 1, true, is("negs"));
	}
	static const struct {
		Key n;
		uint8_t opc;
		bool inverted;
	} logicals[] = {{"and", 0, false}, {"orr", 1, false}, {"eor", 2, false}, {"ands", 3, false}, {"bic", 0, true}, {"orn", 1, true}, {"eon", 2, true}, {"bics", 3, true}};
	for (auto &l : logicals)
		if (is(l.n)) {
			if (count < 3)
				bad();
			return logical(o[0], o[1], 2, l.opc, l.inverted);
		}
	if (is("tst") || is("mvn")) {
		if (count < 2)
			bad();
		Op zero;
		zero.k = wide(o[0]) ? XZR : WZR;
		zero.r = 31;
		if (is("tst"))
			return logical(zero, o[0], 1, 3, false);
		if (o[1].k == IMM)
			bad();
		return logical(o[0], zero, 1, 1, true);
	}
	if (is("lsl") || is("lsr") || is("asr") || is("ror")) {
		want(3);
		all_zr(2);
		int bits = wide(o[0]) ? 64 : 32, k = parse_shift(n);
		if (o[2].k == IMM) {
			int64_t s = imm(o[2], 0, bits - 1);
			if (k == 0)
				return bitfield(2, bits == 64, rd(), o[1].r, (bits - s) % bits, bits - 1 - s);
			if (k == 3)
				return word((bits == 64 ? 0x93c00000 : 0x13800000) | rm(o[1]) | (uint32_t)s << 10 | rn(o[1]) | rd());
			return bitfield(k == 1 ? 2 : 0, bits == 64, rd(), o[1].r, s, bits - 1);
		}
		all_zr(3);
		return word(sf() | 0x1ac02000 | (uint32_t)k << 10 | rm(o[2]) | rn(o[1]) | rd());
	}
	if (is("ubfx") || is("sbfx") || is("bfxil") || is("ubfiz") || is("sbfiz") || is("bfi")) {
		want(4);
		all_zr(2);
		int64_t bits = wide(o[0]) ? 64 : 32, lsb = imm(o[2], 0, bits - 1), width = imm(o[3], 1, bits - lsb);
		uint32_t opc = n[0] == 's' ? 0 : n[0] == 'b' ? 1 : 2;
		if (is("ubfx") || is("sbfx") || is("bfxil"))
			return bitfield(opc, bits == 64, rd(), o[1].r, lsb, lsb + width - 1);
		return bitfield(opc, bits == 64, rd(), o[1].r, (bits - lsb) % bits, width - 1);
	}
	if (is("extr")) {
		want(4);
		all_zr(3);
		uint32_t s = (uint32_t)imm(o[3], 0, wide(o[0]) ? 63 : 31);
		return word((wide(o[0]) ? 0x93c00000 : 0x13800000) | rm(o[2]) | s << 10 | rn(o[1]) | rd());
	}
	if (is("movz") || is("movn") || is("movk")) {
		if (count < 2 || count > 3 || !zr(o[0]) || (count == 3 && (o[2].k != SHIFT || o[2].shift)))
			bad();
		uint32_t v = (uint32_t)imm(o[1], 0, 0xffff);
		int64_t s = count == 3 ? o[2].v : 0;
		if (s % 16 || s < 0 || s >= (wide(o[0]) ? 64 : 32))
			bad();
		return word(sf() | (is("movz") ? 0x52800000 : is("movn") ? 0x12800000 : 0x72800000) | (uint32_t)(s / 16) << 21 | v << 5 | rd());
	}
	if (is("madd") || is("msub")) {
		want(4);
		all_zr(4);
		return word(sf() | 0x1b000000 | (is("msub") ? 1u << 15 : 0) | rm(o[2]) | (uint32_t)o[3].r << 10 | rn(o[1]) | rd());
	}
	if (is("smaddl") || is("umaddl") || is("smsubl") || is("umsubl")) {
		want(4);
		if (!zr(o[0]) || !wide(o[0]) || !zr(o[1]) || wide(o[1]) || !zr(o[2]) || wide(o[2]) || !zr(o[3]) || !wide(o[3]))
			bad();
		return word((n[0] == 's' ? 0x9b200000 : 0x9ba00000) | (n[2] == 's' ? 1u << 15 : 0) | rm(o[2]) | (uint32_t)o[3].r << 10 | rn(o[1]) | rd());
	}
	if (is("smulh") || is("umulh")) {
		want(3);
		all_zr(3);
		if (!wide(o[0]))
			bad();
		return word((is("smulh") ? 0x9b407c00 : 0x9bc07c00) | rm(o[2]) | rn(o[1]) | rd());
	}
	if (is("rev") || is("rev32")) {
		want(2);
		all_zr(2);
		if (is("rev32") && !wide(o[0]))
			bad();
		return word(sf() | (is("rev") && wide(o[0]) ? 0x5ac00c00 : 0x5ac00800) | rn(o[1]) | rd());
	}
	if (is("cset") || is("csetm")) {
		want(2);
		if (!zr(o[0]))
			bad();
		return word(sf() | (is("cset") ? 0x1a9f07e0 : 0x5a9f03e0) | (uint32_t)(cond(o[1], true) ^ 1) << 12 | rd());
	}
	if (is("cinc") || is("cinv") || is("cneg")) {
		want(3);
		all_zr(2);
		return word(sf() | (is("cinc") ? 0x1a800400 : is("cinv") ? 0x5a800000 : 0x5a800400) | rm(o[1]) | (uint32_t)(cond(o[2], true) ^ 1) << 12 | rn(o[1]) | rd());
	}
	if (is("ccmp") || is("ccmn")) {
		want(4);
		if (!zr(o[0]))
			bad();
		uint32_t w = sf() | (is("ccmp") ? 0x7a400000 : 0x3a400000) | (uint32_t)cond(o[3]) << 12 | rn(o[0]) | (uint32_t)imm(o[2], 0, 15);
		if (o[1].k == IMM)
			return word(w | 0x800 | (uint32_t)imm(o[1], 0, 31) << 16);
		all_zr(2);
		return word(w | rm(o[1]));
	}
	if (is("br") || is("blr") || is("ret")) {
		if (is("ret") && !count)
			return word(0xd65f03c0);
		want(1);
		if (!zr(o[0]) || !wide(o[0]))
			bad();
		return word((is("br") ? 0xd61f0000 : is("blr") ? 0xd63f0000 : 0xd65f0000) | rn(o[0]));
	}
	if (is("brk") || is("svc") || is("hlt") || is("hint")) {
		want(1);
		uint32_t v = (uint32_t)imm(o[0], 0, is("hint") ? 127 : 0xffff);
		return word((is("brk") ? 0xd4200000 : is("svc") ? 0xd4000001 : is("hlt") ? 0xd4400000 : 0xd503201f) | v << 5);
	}
	if (is("dmb") || is("dsb") || is("isb")) {
		static const char *kinds[] = {"", "oshld", "oshst", "osh", "", "nshld", "nshst", "nsh", "", "ishld", "ishst", "ish", "", "ld", "st", "sy"};
		uint32_t v = 15;
		if (count || !is("isb")) {
			want(1);
			v = 0;
			for (uint32_t i = 1; i < 16; i++)
				if (o[0].k == NAME && o[0].name == kinds[i])
					v = i;
			if (!v || (is("isb") && v != 15))
				bad();
		}
		return word((is("dmb") ? 0xd50330bf : is("dsb") ? 0xd503309f : 0xd50330df) | v << 8);
	}
	if (is("mrs") || is("msr")) {
		static const struct {
			const char *n;
			uint32_t v;
			bool read_only;
		} registers[] = {{"tpidr_el0", 0x1de82, false}, {"tpidrro_el0", 0x1de83, false}, {"cntvct_el0", 0x1df02, true}, {"cntfrq_el0", 0x1df00, false},
		                 {"midr_el1", 0x1c000, true}, {"ctr_el0", 0x1d801, true}, {"dczid_el0", 0x1d807, true}, {"cntpct_el0", 0x1df01, true},
		                 {"pmccntr_el0", 0x1dce8, false}, {"daif", 0x1da11, false}, {"currentel", 0x1c212, true},
		                 {"fpcr", 0x1da20, false}, {"fpsr", 0x1da21, false}, {"nzcv", 0x1da10, false}};
		want(2);
		const Op &r = o[is("msr")], &s = o[is("mrs")];
		if (!zr(r) || !wide(r) || s.k != NAME)
			bad();
		for (auto &x : registers)
			if (s.name == x.n && !(x.read_only && is("msr")))
				return word((is("mrs") ? 0xd5300000 : 0xd5100000) | (x.v & 0x7fff) << 5 | r.r);
		unsigned v[5]; // s3_3_c13_c0_2
		char end;
		if (sscanf(std::string(s.name).c_str(), "s%1u_%1u_c%2u_c%2u_%1u%c", v, v + 1, v + 2, v + 3, v + 4, &end) == 5 && (v[0] == 2 || v[0] == 3) &&
		    v[1] < 8 && v[2] < 16 && v[3] < 16 && v[4] < 8)
			return word((is("mrs") ? 0xd5200000 : 0xd5000000) | v[0] << 19 | v[1] << 16 | v[2] << 12 | v[3] << 8 | v[4] << 5 | r.r);
		refuse("system register not supported: " + std::string(s.name));
	}
	if (is("ldr") || is("str") || is("ldur") || is("stur")) {
		if (!count)
			bad();
		bool load = n[0] == 'l', unscaled = n.size() == 4;
		const Op &t = o[0];
		if (zr(t))
			return loadstore(wide(t) ? 3 : 2, load, false, unscaled);
		if (t.k < B || t.k > Q)
			bad();
		return loadstore(t.k - B, t.k == Q ? 2 + load : load, true, unscaled);
	}
	if (is("prfm") || is("prfum")) {
		static const char *types[] = {"pld", "pli", "pst"};
		want(2);
		uint32_t op = 32;
		if (o[0].k == IMM)
			op = (uint32_t)imm(o[0], 0, 31);
		for (uint32_t i = 0; o[0].k == NAME && i < 18; i++)
			if (o[0].name == types[i / 6] + ("l" + std::to_string(i / 2 % 3 + 1)) + (i % 2 ? "strm" : "keep"))
				op = i / 6 << 3 | i % 6;
		if (op == 32)
			bad();
		o[0].r = (uint8_t)op;
		if (o[1].pre || (o[1].index != NONE && op >= 24)) // (another instruction's encodings)
			bad();
		return loadstore(3, 2, false, is("prfum"));
	}
	static const struct {
		Key n, unscaled;
		uint8_t size, opc; // opc 2: 3 into a W register; 4: that, but X only
	} loads[] = {{"ldrb", "ldurb", 0, 1}, {"strb", "sturb", 0, 0}, {"ldrh", "ldurh", 1, 1}, {"strh", "sturh", 1, 0}, {"ldrsb", "ldursb", 0, 2}, {"ldrsh", "ldursh", 1, 2}, {"ldrsw", "ldursw", 2, 4}};
	for (auto &l : loads) {
		bool plain = is(l.n);
		if (!plain && !is(l.unscaled))
			continue;
		if (!count || !zr(o[0]) || (l.opc < 2 && wide(o[0])) || (l.opc == 4 && !wide(o[0])))
			bad();
		return loadstore(l.size, l.opc < 2 ? l.opc : wide(o[0]) ? 2 : 3, false, !plain);
	}
	if (is("ldp") || is("ldpsw") || is("stp"))
		return pair(n[0] == 'l');
	if (is("fmov"))
		return fmove();
	if (is("fcmp") || is("fcmpe")) {
		want(2);
		if (!fp(o[0]))
			bad();
		uint32_t w = 0x1e202000 | ftype(o[0]) | rn(o[0]) | (is("fcmpe") ? 16 : 0);
		if ((o[1].k == FIMM && o[1].f == 0) || (o[1].k == IMM && !o[1].v))
			return word(w | 8);
		all_fp(2);
		return word(w | rm(o[1]));
	}
	if (is("fcsel")) {
		want(4);
		all_fp(3);
		return word(0x1e200c00 | ftype(o[0]) | rm(o[2]) | (uint32_t)cond(o[3]) << 12 | rn(o[1]) | rd());
	}
	if (is("fcvt")) {
		want(2);
		if (o[0].k < H || o[0].k > D || o[1].k < H || o[1].k > D || o[0].k == o[1].k)
			bad();
		uint32_t to = o[0].k == S ? 0 : o[0].k == D ? 1 : 3;
		return word(0x1e224000 | ftype(o[1]) | to << 15 | rn(o[1]) | rd());
	}
	if (is("scvtf") || is("ucvtf")) {
		want(2);
		bool u = n[0] == 'u';
		if (!fp(o[0]))
			bad();
		if (zr(o[1]))
			return word((wide(o[1]) ? 1u << 31 : 0) | (u ? 0x1e230000 : 0x1e220000) | ftype(o[0]) | rn(o[1]) | rd());
		all_fp(2);
		return word((u ? 0x7e21d800 : 0x5e21d800) | ftype(o[0]) | rn(o[1]) | rd());
	}
	if (is("umov") || is("smov"))
		return lane_to_general(n[0] == 's');
	refuse("instruction not supported: " + std::string(n));
}

// ---- without text ----

inline Op reg(Kind k, int r) { // X, W, B, H, S, D, Q
	Op o;
	o.k = k;
	o.r = (uint8_t)r;
	return o;
}
inline Op x(int r) { return reg(r == 31 ? XZR : X, r); }
inline Op w(int r) { return reg(r == 31 ? WZR : W, r); }
inline Op sp() { return reg(SP, 31); }
inline Op wsp() { return reg(WSP, 31); }
inline Op s(int r) { return reg(S, r); }
inline Op d(int r) { return reg(D, r); }
inline Op q(int r) { return reg(Q, r); }
inline Op imm(int64_t v) {
	Op o;
	o.k = IMM;
	o.v = v;
	return o;
}
inline Op fimm(double v) {
	Op o;
	o.k = FIMM;
	o.f = v;
	return o;
}
enum Arrangement : uint8_t { V8B, V16B, V4H, V8H, V2S, V4S, V1D, V2D };
inline Op vec(int r, Arrangement a) {
	Op o = reg(VEC, r);
	o.arr = a;
	return o;
}
inline Op lane(int r, int log2, int index) { // v1.s[2] is lane(1, 2, 2)
	Op o = reg(LANE, r);
	if (log2 < 0 || log2 > 3 || index < 0 || index >= 16 >> log2)
		refuse("lane out of range");
	o.arr = (uint8_t)(log2 << 1);
	o.v = index;
	return o;
}
inline Op list(int first, int many, Arrangement a) { // {v0.16b, v1.16b}
	Op o = reg(LIST, first);
	if (many < 1 || many > 4)
		refuse("bad register list");
	o.arr = a;
	o.many = (uint8_t)many;
	o.index = VEC;
	o.v = -1;
	return o;
}
inline Op name(std::string_view n) { // a condition, a barrier's kind, a system register; N must live on
	Op o;
	o.k = NAME;
	o.name = n;
	return o;
}
enum Shift : uint8_t { LSL = 0, LSR, ASR, ROR, UXTB = 8, UXTH, UXTW, UXTX, SXTB, SXTH, SXTW, SXTX };
inline Op shift(Shift kind, int amount) {
	Op o;
	o.k = SHIFT;
	o.shift = kind;
	o.amount = true;
	o.v = amount;
	return o;
}
inline Op mem(int base, int64_t v = 0) { // [xN, v]; 31 is sp
	Op o;
	o.k = MEM;
	o.r = (uint8_t)base;
	o.has_imm = v;
	o.v = v;
	return o;
}
inline Op pre(int base, int64_t v) { // [xN, v]!; [xN], v is mem(N) and imm(v)
	Op o = mem(base, v);
	o.has_imm = o.pre = true;
	return o;
}
inline Op mem(int base, const Op &index, Shift kind = LSL, int amount = 0) { // [x1, x2, lsl 3], [x1, w2, sxtw 3]
	Op o = mem(base);
	if (index.k != X && index.k != W && index.k != XZR && index.k != WZR)
		refuse("index register expected");
	o.index = index.k == W || index.k == WZR ? W : X;
	o.ri = index.r;
	o.has_shift = kind != LSL || amount;
	o.shift = kind;
	o.amount = amount;
	o.v = amount;
	return o;
}

inline bool field(uint8_t type, int64_t x, uint32_t &w) { // a branch's or an adr's distance into its place; false: too far
	int bits = type == A_CALL26 || type == A_JUMP26 ? 26 : type == A_CONDBR19 || type == A_LIT19 ? 19 : type == A_TSTBR14 ? 14 : 21;
	if (type == A_ADR21) {
		if (x < -(1 << 20) || x >= 1 << 20)
			return false;
		w |= (uint32_t)(x & 3) << 29 | ((uint32_t)(x >> 2) & 0x7ffff) << 5;
	} else {
		if (x & 3 || x < -((int64_t)1 << (bits + 1)) || x >= (int64_t)1 << (bits + 1))
			return false;
		w |= ((uint32_t)(x >> 2) & ((1u << bits) - 1)) << (bits == 26 ? 0 : 5);
	}
	return true;
}

struct Words { // an Encoder's OUT: code with no symbols
	std::vector<uint8_t> &b;
	static constexpr bool lse = true, crc = true;
	static constexpr bool clang() { return false; }
	void risc_word(uint32_t w) {
		for (int i = 0; i < 4; i++)
			b.push_back((uint8_t)(w >> (8 * i)));
	}
	[[noreturn]] void risc_field(uint32_t, const Value &, uint8_t, bool) { refuse("a symbol"); }
};

// Adds the instruction to B; its operands are in the order of the text. b, bl, b.COND, cbz, cbnz, tbz, tbnz, adr and ldr of a literal end in the
// distance in bytes from the instruction, imm(-8). A form there is no encoding for throws a Refusal, and B is as it was.
template <class Operands = std::initializer_list<Op>>
inline void encode(std::vector<uint8_t> &b, std::string_view n, const Operands &operands = {}) {
	Words out{b};
	Encoder<Words> e(out, n);
	if (operands.size() > 5)
		e.bad();
	for (const Op &o : operands)
		e.o[e.count++] = o;
	uint8_t type = 0;
	uint32_t w = 0;
	int before = 0, c; // the operands before the distance
	if (n == "b")
		type = A_JUMP26, w = 0x14000000;
	else if (n == "bl")
		type = A_CALL26, w = 0x94000000;
	else if (n.size() == 4 && n.substr(0, 2) == "b." && (c = condition(n.substr(2))) >= 0)
		type = A_CONDBR19, w = 0x54000000 | (uint32_t)c;
	else if (n == "cbz" || n == "cbnz")
		type = A_CONDBR19, w = n == "cbz" ? 0x34000000 : 0x35000000, before = 1;
	else if (n == "tbz" || n == "tbnz")
		type = A_TSTBR14, w = n == "tbz" ? 0x36000000 : 0x37000000, before = 2;
	else if (n == "adr")
		type = A_ADR21, w = 0x10000000, before = 1;
	else if ((n == "ldr" || n == "ldrsw") && e.count == 2 && e.o[1].k == IMM)
		type = A_LIT19, before = 1;
	if (!type)
		return e.encode();
	e.want(before + 1);
	const Op &r = e.o[0];
	if (type == A_LIT19) {
		if (n == "ldrsw" ? !e.zr(r) || !e.wide(r) : !e.zr(r) && (r.k < S || r.k > Q))
			e.bad();
		w = n == "ldrsw" ? 0x98000000 : (e.zr(r) ? 0x18000000 | (uint32_t)e.wide(r) << 30 : 0x1c000000 | (uint32_t)(r.k - S) << 30);
	} else if (before && (!e.zr(r) || (n == "adr" && !e.wide(r))))
		e.bad();
	else if (before && n != "adr") {
		if (before == 1)
			w |= e.sf();
		else {
			const uint32_t bit = (uint32_t)e.imm(e.o[1], 0, e.wide(r) ? 63 : 31);
			w |= (bit & 32) << 26 | (bit & 31) << 19;
		}
	}
	if (before)
		w |= e.rd();
	if (e.o[before].k != IMM || !field(type, e.o[before].v, w))
		refuse("branch out of range");
	out.risc_word(w);
}

} // namespace qbeas::arm64
