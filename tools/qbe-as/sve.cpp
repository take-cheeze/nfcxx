// The common SVE instructions: arithmetic, comparisons, reductions, permutations, loads and stores of whole vectors, and the
// predicates' and counters' own. What .arch or .arch_extension has not turned on is refused, as GNU as does.
#include "qbe-as.h"

#include <cstring>

namespace {

enum Kind : uint8_t { NONE, Z, P, X, W, SP, WSP, FP, IMM, MEM, NAME, LIST };

struct Op {
	Kind k = NONE;
	uint8_t r = 0;
	int8_t size = -1; // .b to .d; FP: b0 to d0
	char how = 0;     // p0/m, p0/z
	int64_t v = 0;    // IMM; a lane; MEM's
	bool lane = false, has = false, vl = false; // MEM: has: an index; vl: v times the vector's length
	int8_t index = -1;
	int64_t shift = 0; // MEM's, IMM's
	bool shifted = false;
	std::string_view name;
};

struct Row {
	const char *n, *sizes, *form;
	uint32_t w;
};
// The form, one character an operand:
//   d n m a: a vector at 0, 5, 16, 10; e: the destination again; M: one at 5 after that
//   G Z g: a governing predicate p0-p7 at 10, with /m, /z or neither; 4: any at 10, with neither; q: the same, with /z
//   D N Q: a predicate at 0, 5, 16; V: a scalar at 0 (of 64 bits: v); L: {Zn}; h: a vector at 5, of half the size
//   b: at 5, and c: at 16, of a quarter of the size
const Row rows[] = {
	{"add", "bhsd", "dnm", 0x04200000}, {"sub", "bhsd", "dnm", 0x04200400}, {"sqadd", "bhsd", "dnm", 0x04201000}, {"uqadd", "bhsd", "dnm", 0x04201400},
	{"sqsub", "bhsd", "dnm", 0x04201800}, {"uqsub", "bhsd", "dnm", 0x04201c00}, {"fadd", "hsd", "dnm", 0x65000000}, {"fsub", "hsd", "dnm", 0x65000400},
	{"fmul", "hsd", "dnm", 0x65000800}, {"zip1", "bhsd", "dnm", 0x05206000}, {"zip2", "bhsd", "dnm", 0x05206400}, {"uzp1", "bhsd", "dnm", 0x05206800},
	{"uzp2", "bhsd", "dnm", 0x05206c00}, {"trn1", "bhsd", "dnm", 0x05207000}, {"trn2", "bhsd", "dnm", 0x05207400}, {"tbl", "bhsd", "dLm", 0x05203000},
	{"add", "bhsd", "dGeM", 0x04000000}, {"sub", "bhsd", "dGeM", 0x04010000}, {"subr", "bhsd", "dGeM", 0x04030000}, {"smax", "bhsd", "dGeM", 0x04080000},
	{"umax", "bhsd", "dGeM", 0x04090000}, {"smin", "bhsd", "dGeM", 0x040a0000}, {"umin", "bhsd", "dGeM", 0x040b0000}, {"sabd", "bhsd", "dGeM", 0x040c0000},
	{"uabd", "bhsd", "dGeM", 0x040d0000}, {"mul", "bhsd", "dGeM", 0x04100000}, {"smulh", "bhsd", "dGeM", 0x04120000}, {"umulh", "bhsd", "dGeM", 0x04130000},
	{"sdiv", "sd", "dGeM", 0x04140000}, {"udiv", "sd", "dGeM", 0x04150000}, {"sdivr", "sd", "dGeM", 0x04160000}, {"udivr", "sd", "dGeM", 0x04170000},
	{"orr", "bhsd", "dGeM", 0x04180000}, {"eor", "bhsd", "dGeM", 0x04190000}, {"and", "bhsd", "dGeM", 0x041a0000}, {"bic", "bhsd", "dGeM", 0x041b0000},
	{"asr", "bhsd", "dGeM", 0x04108000}, {"lsr", "bhsd", "dGeM", 0x04118000}, {"lsl", "bhsd", "dGeM", 0x04138000}, {"fadd", "hsd", "dGeM", 0x65008000},
	{"fsub", "hsd", "dGeM", 0x65018000}, {"fmul", "hsd", "dGeM", 0x65028000}, {"fsubr", "hsd", "dGeM", 0x65038000}, {"fmaxnm", "hsd", "dGeM", 0x65048000},
	{"fminnm", "hsd", "dGeM", 0x65058000}, {"fmax", "hsd", "dGeM", 0x65068000}, {"fmin", "hsd", "dGeM", 0x65078000}, {"fabd", "hsd", "dGeM", 0x65088000},
	{"fscale", "hsd", "dGeM", 0x65098000}, {"fdivr", "hsd", "dGeM", 0x650c8000}, {"fdiv", "hsd", "dGeM", 0x650d8000},
	{"abs", "bhsd", "dGn", 0x0416a000}, {"neg", "bhsd", "dGn", 0x0417a000}, {"cls", "bhsd", "dGn", 0x0418a000}, {"clz", "bhsd", "dGn", 0x0419a000},
	{"cnt", "bhsd", "dGn", 0x041aa000}, {"cnot", "bhsd", "dGn", 0x041ba000}, {"fabs", "hsd", "dGn", 0x041ca000}, {"fneg", "hsd", "dGn", 0x041da000},
	{"not", "bhsd", "dGn", 0x041ea000}, {"sxtb", "hsd", "dGn", 0x0410a000}, {"uxtb", "hsd", "dGn", 0x0411a000}, {"sxth", "sd", "dGn", 0x0412a000},
	{"uxth", "sd", "dGn", 0x0413a000}, {"sxtw", "d", "dGn", 0x0414a000}, {"uxtw", "d", "dGn", 0x0415a000}, {"revb", "hsd", "dGn", 0x05248000},
	{"revh", "sd", "dGn", 0x05258000}, {"revw", "d", "dGn", 0x05268000}, {"rbit", "bhsd", "dGn", 0x05278000}, {"frintn", "hsd", "dGn", 0x6500a000},
	{"frintp", "hsd", "dGn", 0x6501a000}, {"frintm", "hsd", "dGn", 0x6502a000}, {"frintz", "hsd", "dGn", 0x6503a000}, {"frinta", "hsd", "dGn", 0x6504a000},
	{"frintx", "hsd", "dGn", 0x6506a000}, {"frinti", "hsd", "dGn", 0x6507a000}, {"fsqrt", "hsd", "dGn", 0x650da000}, {"rev", "bhsd", "dn", 0x05383800},
	{"scvtf", "s", "dGn", 0x6514a000}, {"scvtf", "d", "dGn", 0x6516a000}, {"ucvtf", "s", "dGn", 0x6515a000}, {"ucvtf", "d", "dGn", 0x6517a000},
	{"fcvtzs", "s", "dGn", 0x651ca000}, {"fcvtzs", "d", "dGn", 0x651ea000}, {"fcvtzu", "s", "dGn", 0x651da000}, {"fcvtzu", "d", "dGn", 0x651fa000},
	{"mla", "bhsd", "dGnm", 0x04004000}, {"mls", "bhsd", "dGnm", 0x04006000}, {"mad", "bhsd", "dGmn", 0x0400c000}, {"msb", "bhsd", "dGmn", 0x0400e000},
	{"fmla", "hsd", "dGnm", 0x65200000}, {"fmls", "hsd", "dGnm", 0x65202000}, {"fnmla", "hsd", "dGnm", 0x65204000}, {"fnmls", "hsd", "dGnm", 0x65206000},
	{"fmad", "hsd", "dGnm", 0x65208000}, {"fmsb", "hsd", "dGnm", 0x6520a000}, {"fnmad", "hsd", "dGnm", 0x6520c000}, {"fnmsb", "hsd", "dGnm", 0x6520e000},
	{"cmpeq", "bhsd", "DZnm", 0x2400a000}, {"cmpne", "bhsd", "DZnm", 0x2400a010}, {"cmpge", "bhsd", "DZnm", 0x24008000}, {"cmpgt", "bhsd", "DZnm", 0x24008010},
	{"cmphi", "bhsd", "DZnm", 0x24000010}, {"cmphs", "bhsd", "DZnm", 0x24000000}, {"cmple", "bhsd", "DZmn", 0x24008000}, {"cmplt", "bhsd", "DZmn", 0x24008010},
	{"cmplo", "bhsd", "DZmn", 0x24000010}, {"cmpls", "bhsd", "DZmn", 0x24000000}, {"fcmeq", "hsd", "DZnm", 0x65006000}, {"fcmne", "hsd", "DZnm", 0x65006010},
	{"fcmge", "hsd", "DZnm", 0x65004000}, {"fcmgt", "hsd", "DZnm", 0x65004010}, {"fcmle", "hsd", "DZmn", 0x65004000}, {"fcmlt", "hsd", "DZmn", 0x65004010},
	{"fcmuo", "hsd", "DZnm", 0x6500c000}, {"saddv", "bhs", "vgn", 0x04002000}, {"uaddv", "bhsd", "vgn", 0x04012000}, {"smaxv", "bhsd", "Vgn", 0x04082000},
	{"umaxv", "bhsd", "Vgn", 0x04092000}, {"sminv", "bhsd", "Vgn", 0x040a2000}, {"uminv", "bhsd", "Vgn", 0x040b2000}, {"orv", "bhsd", "Vgn", 0x04182000},
	{"eorv", "bhsd", "Vgn", 0x04192000}, {"andv", "bhsd", "Vgn", 0x041a2000}, {"faddv", "hsd", "Vgn", 0x65002000}, {"fmaxnmv", "hsd", "Vgn", 0x65042000},
	{"fminnmv", "hsd", "Vgn", 0x65052000}, {"fmaxv", "hsd", "Vgn", 0x65062000}, {"fminv", "hsd", "Vgn", 0x65072000}, {"sel", "bhsd", "d4nm", 0x0520c000},
	{"sunpklo", "hsd", "dh", 0x05303800}, {"sunpkhi", "hsd", "dh", 0x05313800}, {"uunpklo", "hsd", "dh", 0x05323800}, {"uunpkhi", "hsd", "dh", 0x05333800},
	{"sdot", "sd", "dbc", 0x44000000}, {"udot", "sd", "dbc", 0x44000400},
	// of all the bits, and so of one size only
	{"and", "D", "dnm", 0x04203000}, {"orr", "D", "dnm", 0x04603000}, {"eor", "D", "dnm", 0x04a03000}, {"bic", "D", "dnm", 0x04e03000},
	{"and", "B", "DqNQ", 0x25004000}, {"bic", "B", "DqNQ", 0x25004010}, {"eor", "B", "DqNQ", 0x25004200}, {"orr", "B", "DqNQ", 0x25804000},
	{"orn", "B", "DqNQ", 0x25804010}, {"nor", "B", "DqNQ", 0x25804200}, {"nand", "B", "DqNQ", 0x25804210}, {"ands", "B", "DqNQ", 0x25404000},
	{"bics", "B", "DqNQ", 0x25404010}, {"eors", "B", "DqNQ", 0x25404200}, {"orrs", "B", "DqNQ", 0x25c04000}, {"orns", "B", "DqNQ", 0x25c04010},
	{"nors", "B", "DqNQ", 0x25c04200}, {"nands", "B", "DqNQ", 0x25c04210}, {"sel", "B", "D4NQ", 0x25004210}, {"ptest", "B", "4N", 0x2550c000},
};

struct Encoder {
	Asm &as;
	std::string_view n;
	Op o[6];
	int count = 0;

	[[noreturn]] void bad() { refuse("operands not supported: " + std::string(n)); }

	static int number(std::string_view s, int max) {
		if (s.empty() || s.size() > 2 || (s.size() == 2 && s[0] == '0'))
			return -1;
		int v = 0;
		for (char c : s) {
			if (c < '0' || c > '9')
				return -1;
			v = v * 10 + c - '0';
		}
		return v <= max ? v : -1;
	}

	bool reg(std::string_view w, Op &x) {
		x.k = NONE;
		if (w == "sp" || w == "wsp" || w == "xzr" || w == "wzr") {
			x.k = w == "sp" ? SP : w == "wsp" ? WSP : w == "xzr" ? X : W;
			x.r = 31;
			return true;
		}
		size_t dot = w.find('.');
		if (w.size() < 2)
			return false;
		int r = number(w.substr(1, dot == w.npos ? dot : dot - 1), w[0] == 'p' ? 15 : w[0] == 'x' || w[0] == 'w' ? 30 : 31);
		if (r < 0)
			return false;
		x.r = (uint8_t)r;
		if (dot != w.npos) {
			size_t s = std::string_view("bhsd").find(w.substr(dot + 1));
			if (w.size() != dot + 2 || s == w.npos || (w[0] != 'z' && w[0] != 'p'))
				return false;
			x.size = (int8_t)s;
		}
		size_t s;
		switch (w[0]) {
		case 'z': x.k = Z; return true;
		case 'p': x.k = P; return true;
		case 'x': x.k = X; return true;
		case 'w': x.k = W; return true;
		default:
			s = std::string_view("bhsd").find(w[0]);
			if (s == w.npos)
				return false;
			x.k = FP;
			x.size = (int8_t)s;
			return true;
		}
	}

	bool at_number() {
		as.ws();
		return *as.p == '#' || *as.p == '-' || (*as.p >= '0' && *as.p <= '9');
	}
	int64_t value() {
		as.eat('#');
		return as.constant();
	}

	void operands() {
		if (as.at_end())
			return;
		do {
			if (count == 6)
				bad();
			as.ws();
			Op &x = o[count];
			if (*as.p == '{') {
				as.p++;
				if (!reg(as.name(), x) || x.k != Z)
					bad();
				as.expect('}');
				x.k = LIST;
			} else if (*as.p == '[') {
				as.p++;
				if (!reg(as.name(), x) || (x.k != X && x.k != SP) || (x.k == X && x.r == 31))
					bad();
				x.k = MEM;
				if (as.eat(',')) {
					x.has = true;
					Op i;
					if (at_number()) {
						x.v = value();
						if (as.eat(',')) {
							if (as.name() != "mul" || as.name() != "vl")
								bad();
							x.vl = true;
						} else if (x.v)
							bad();
					} else {
						if (!reg(as.name(), i) || i.k != X)
							bad();
						x.index = (int8_t)i.r;
						if (as.eat(',')) {
							if (as.name() != "lsl")
								bad();
							x.shift = value();
							x.shifted = true;
						}
					}
				}
				as.expect(']');
			} else if (at_number()) {
				x.k = IMM;
				x.v = value();
			} else {
				std::string_view w = as.name();
				if (w.empty())
					bad();
				if (w == "lsl" || w == "mul") { // of the immediate before it, or of a count
					if (!count || o[count - 1].shifted || (w == "lsl" ? o[count - 1].k != IMM : o[count - 1].k != NAME))
						bad();
					o[count - 1].shift = value();
					o[count - 1].shifted = true;
					continue;
				}
				if (!reg(w, x)) {
					x.k = NAME;
					x.name = w;
				} else if (*as.p == '/' && x.k == P) {
					as.p++;
					std::string_view h = as.name();
					if (h != "m" && h != "z")
						bad();
					x.how = h[0];
				} else if (*as.p == '[' && x.k == Z) {
					as.p++;
					x.lane = true;
					x.v = as.constant();
					as.expect(']');
				}
			}
			count++;
		} while (as.eat(','));
	}

	void word(uint32_t w) { as.risc_word(w); }
	void want(int c) {
		if (count != c)
			bad();
	}
	uint32_t in(int64_t v, int64_t lo, int64_t hi, int bits) {
		if (v < lo || v > hi)
			bad();
		return (uint32_t)v & ((1u << bits) - 1);
	}
	bool general(const Op &x) const { return x.k == X || x.k == W; }
	void vectors(int k) { // the first K are of one size
		for (int i = 0; i < k; i++)
			if (o[i].k != Z || o[i].size < 0 || o[i].size != o[0].size || o[i].lane)
				bad();
	}

	bool row(const Row &r) {
		const int k = (int)strlen(r.form);
		if (count != k)
			return false;
		int size = -1;
		uint32_t w = r.w;
		for (int i = 0; i < k; i++) {
			const Op &x = o[i];
			const char f = r.form[i];
			Kind kind = strchr("dnmaeMhbc", f) ? Z : strchr("GZg4qDNQ", f) ? P : f == 'L' ? LIST : FP;
			if ((x.k != kind && !(f == 'L' && x.k == Z)) || x.lane)
				return false;
			int s = x.size;
			if (strchr("GZg4q", f)) {
				if (s >= 0 || x.how != (f == 'G' ? 'm' : f == 'Z' || f == 'q' ? 'z' : 0) || (x.r > 7 && f != '4' && f != 'q'))
					return false;
				w |= (uint32_t)x.r << 10;
				continue;
			}
			if (s < 0 || x.how)
				return false;
			if (f == 'v') {
				if (s != 3)
					return false;
			} else {
				s += f == 'h' ? 1 : f == 'b' || f == 'c' ? 2 : 0;
				if (size >= 0 && s != size)
					return false;
				size = s;
			}
			if (f == 'e') {
				if (x.r != o[0].r)
					return false;
				continue;
			}
			w |= (uint32_t)x.r << (strchr("dDVv", f) ? 0 : strchr("nMNLhb", f) ? 5 : 16);
		}
		if (r.sizes[0] < 'a') { // no size field
			if (size >= 0 && size != (r.sizes[0] == 'D' ? 3 : 0))
				return false;
		} else {
			if (size < 0 || size > 3 || !strchr(r.sizes, "bhsd"[size]))
				return false;
			w |= (uint32_t)size << 22;
		}
		word(w);
		return true;
	}

	static int pattern(std::string_view s) {
		static const char *names[] = {"pow2", "vl1", "vl2", "vl3", "vl4", "vl5", "vl6", "vl7", "vl8", "vl16", "vl32", "vl64", "vl128", "vl256"};
		for (int i = 0; i < 14; i++)
			if (s == names[i])
				return i;
		return s == "mul4" ? 29 : s == "mul3" ? 30 : s == "all" ? 31 : -1;
	}

	bool memory() {
		static const struct {
			const char *n;
			uint8_t msz;
			int8_t type[4]; // for .b to .d
		} loads[] = {{"ld1b", 0, {0, 1, 2, 3}}, {"ld1sb", 0, {-1, 14, 13, 12}}, {"ld1h", 1, {-1, 5, 6, 7}}, {"ld1sh", 1, {-1, -1, 9, 8}},
		             {"ld1w", 2, {-1, -1, 10, 11}}, {"ld1sw", 2, {-1, -1, -1, 4}}, {"ld1d", 3, {-1, -1, -1, 15}}};
		if (count == 2 && o[1].k == MEM && (n == "ldr" || n == "str")) {
			const Op &t = o[0], &m = o[1];
			if ((t.k != Z && t.k != P) || t.size >= 0 || t.how || t.lane || m.index >= 0)
				bad();
			uint32_t v = in(m.v, -256, 255, 9);
			word((n == "ldr" ? 0x85800000 : 0xe5800000) | (t.k == Z ? 0x4000 : 0) | (v >> 3) << 16 | (v & 7) << 10 | (uint32_t)m.r << 5 | t.r);
			return true;
		}
		if (count != 3 || o[0].k != LIST || o[1].k != P || o[2].k != MEM)
			return false;
		const Op &t = o[0], &g = o[1], &m = o[2];
		auto put = [&](uint32_t w, uint32_t by_register, uint32_t by_immediate, int scale) {
			if (g.r > 7 || g.size >= 0)
				bad();
			w |= (uint32_t)g.r << 10 | (uint32_t)m.r << 5 | t.r;
			if (m.index >= 0) {
				if (m.index == 31 || m.shift != scale)
					bad();
				return word(w | by_register | (uint32_t)m.index << 16);
			}
			word(w | by_immediate | in(m.v, -8, 7, 4) << 16);
		};
		if (t.size < 0)
			bad();
		for (auto &l : loads)
			if (n == l.n) {
				if (l.type[(int)t.size] < 0 || g.how != 'z')
					bad();
				put(0xa4000000 | (uint32_t)l.type[(int)t.size] << 21, 0x4000, 0xa000, l.msz);
				return true;
			}
		size_t s = n.size() == 4 && n.substr(0, 3) == "st1" ? std::string_view("bhwd").find(n[3]) : n.npos;
		if (s == n.npos)
			return false;
		if (g.how || (int)s > t.size)
			bad();
		put(0xe4000000 | (uint32_t)s << 23 | (uint32_t)t.size << 21, 0x4000, 0xe000, (int)s);
		return true;
	}

	bool run() {
		for (const Row &r : rows)
			if (n == r.n && row(r))
				return true;
		if (memory())
			return true;
		auto is = [&](const char *s) { return n == s; };
		const Op &a = o[0], &b = o[1], &c = o[2];
		const uint32_t size = a.size > 0 ? (uint32_t)a.size << 22 : 0;
		if (is("ptrue") || is("ptrues")) {
			int p = count == 2 && b.k == NAME && !b.shifted ? pattern(b.name) : 31;
			if (count < 1 || count > 2 || (count == 2 && (b.k != NAME || b.shifted)) || a.k != P || a.size < 0 || a.how || p < 0)
				bad();
			word((is("ptrue") ? 0x2518e000 : 0x2519e000) | size | (uint32_t)p << 5 | a.r);
			return true;
		}
		if (is("pfalse")) {
			want(1);
			if (a.k != P || a.size || a.how)
				bad();
			word(0x2518e400 | a.r);
			return true;
		}
		static const struct {
			const char *n;
			uint32_t w;
		} whiles[] = {{"whilelt", 0x25200400}, {"whilele", 0x25200410}, {"whilelo", 0x25200c00}, {"whilels", 0x25200c10}};
		for (auto &r : whiles)
			if (is(r.n)) {
				want(3);
				if (a.k != P || a.size < 0 || a.how || !general(b) || c.k != b.k)
					bad();
				word(r.w | size | (b.k == X ? 0x1000 : 0) | (uint32_t)c.r << 16 | (uint32_t)b.r << 5 | a.r);
				return true;
			}
		size_t s = n.size() == 4 ? std::string_view("bhwd").find(n[3]) : n.npos;
		std::string_view root = n.substr(0, 3);
		if (s != n.npos && (root == "cnt" || root == "inc" || root == "dec")) {
			int p = count == 2 && b.k == NAME ? pattern(b.name) : 31;
			if (count < 1 || count > 2 || (count == 2 && b.k != NAME) || a.k != X || p < 0)
				bad();
			uint32_t m = count == 2 && b.shifted ? in(b.shift, 1, 16, 5) - 1 : 0;
			word((root == "cnt" ? 0x0420e000 : root == "inc" ? 0x0430e000 : 0x0430e400) | (uint32_t)s << 22 | m << 16 | (uint32_t)p << 5 | a.r);
			return true;
		}
		if (is("cntp")) {
			want(3);
			if (a.k != X || b.k != P || b.size >= 0 || b.how || c.k != P || c.size < 0 || c.how)
				bad();
			word(0x25208000 | (uint32_t)c.size << 22 | (uint32_t)b.r << 10 | (uint32_t)c.r << 5 | a.r);
			return true;
		}
		if (is("incp") || is("decp")) {
			want(2);
			if (a.k != X || b.k != P || b.size < 0 || b.how)
				bad();
			word((is("incp") ? 0x252c8800 : 0x252d8800) | (uint32_t)b.size << 22 | (uint32_t)b.r << 5 | a.r);
			return true;
		}
		if (is("rdvl")) {
			want(2);
			if (a.k != X || b.k != IMM || b.shifted)
				bad();
			word(0x04bf5000 | in(b.v, -32, 31, 6) << 5 | a.r);
			return true;
		}
		if (is("addvl") || is("addpl")) {
			want(3);
			for (int i = 0; i < 2; i++)
				if (o[i].k != SP && (o[i].k != X || o[i].r == 31))
					bad();
			if (c.k != IMM || c.shifted)
				bad();
			word((is("addvl") ? 0x04205000 : 0x04605000) | (uint32_t)b.r << 16 | in(c.v, -32, 31, 6) << 5 | a.r);
			return true;
		}
		if (count && a.k == Z && a.size < 0) {
			if (!is("movprfx") || count != 2 || b.k != Z || b.size >= 0 || b.lane || a.lane)
				bad();
			word(0x0420bc00 | (uint32_t)b.r << 5 | a.r);
			return true;
		}
		if (!count || a.k != Z || a.lane) {
			// the comparisons with an immediate
			static const struct {
				const char *n;
				uint32_t w;
				bool sign;
			} compares[] = {{"cmpeq", 0x25008000, true}, {"cmpne", 0x25008010, true}, {"cmpge", 0x25000000, true}, {"cmpgt", 0x25000010, true},
			                {"cmplt", 0x25002000, true}, {"cmple", 0x25002010, true}, {"cmphs", 0x24200000, false}, {"cmphi", 0x24200010, false},
			                {"cmplo", 0x24202000, false}, {"cmpls", 0x24202010, false}};
			for (auto &r : compares)
				if (is(r.n)) {
					want(4);
					if (a.k != P || a.size < 0 || a.how || b.k != P || b.how != 'z' || b.size >= 0 || b.r > 7 || c.k != Z || c.size != a.size || c.lane || o[3].k != IMM ||
					    o[3].shifted)
						bad();
					uint32_t v = r.sign ? in(o[3].v, -16, 15, 5) << 16 : in(o[3].v, 0, 127, 7) << 14;
					word(r.w | size | v | (uint32_t)b.r << 10 | (uint32_t)c.r << 5 | a.r);
					return true;
				}
			if (is("mov") && count == 2 && a.k == P && b.k == P && !a.size && !b.size && !a.how && !b.how) {
				word(0x25804000 | (uint32_t)b.r << 16 | (uint32_t)b.r << 10 | (uint32_t)b.r << 5 | a.r);
				return true;
			}
			return false;
		}
		// Zd.T, ...
		if (is("movprfx")) {
			want(3);
			if (b.k != P || !b.how || b.size >= 0 || b.r > 7 || c.k != Z || c.size != a.size || c.lane)
				bad();
			word((b.how == 'm' ? 0x04112000 : 0x04102000) | size | (uint32_t)b.r << 10 | (uint32_t)c.r << 5 | a.r);
			return true;
		}
		auto broadcast = [&](const Op &x) { // an immediate of 8 bits, or that times 256
			int64_t v = x.v;
			bool up = x.shifted && x.shift == 8;
			if (x.shifted && x.shift != 8)
				bad();
			if (!x.shifted && (v < -128 || v > 127) && !(v & 255))
				v /= 256, up = true;
			if (up && !a.size)
				bad();
			return (uint32_t)up << 13 | in(v, -128, 127, 8) << 5;
		};
		if (is("dup") || is("mov")) {
			if (count == 2 && (b.k == SP || b.k == WSP || (general(b) && b.r != 31))) {
				if ((b.k == X || b.k == SP) != (a.size == 3))
					bad();
				word(0x05203800 | size | (uint32_t)b.r << 5 | a.r);
				return true;
			}
			if (count == 2 && b.k == IMM) {
				word(0x2538c000 | size | broadcast(b) | a.r);
				return true;
			}
			if (count == 2 && b.k == Z && b.lane && b.size == a.size) {
				uint32_t v = (in(b.v, 0, (64 >> a.size) - 1, 6) << 1 | 1) << a.size;
				word(0x05202000 | (v >> 5) << 22 | (v & 31) << 16 | (uint32_t)b.r << 5 | a.r);
				return true;
			}
			if (is("mov") && count == 2 && b.k == Z && !b.lane && a.size == 3 && b.size == 3) {
				word(0x04603000 | (uint32_t)b.r << 16 | (uint32_t)b.r << 5 | a.r);
				return true;
			}
			if (is("mov") && count == 3 && b.k == P && b.how == 'm' && b.size < 0 && c.k == Z && !c.lane && c.size == a.size) {
				word(0x0520c000 | size | (uint32_t)a.r << 16 | (uint32_t)b.r << 10 | (uint32_t)c.r << 5 | a.r);
				return true;
			}
			bad();
		}
		if (is("index")) {
			want(3);
			uint32_t w = 0x04204000 | size | a.r;
			for (int i = 1; i < 3; i++) {
				const Op &x = o[i];
				const int at = i == 1 ? 5 : 16;
				if (x.k == IMM && !x.shifted)
					w |= in(x.v, -16, 15, 5) << at;
				else if (x.k == (a.size == 3 ? X : W))
					w |= (uint32_t)x.r << at | 0x400u << (i - 1);
				else
					bad();
			}
			word(w);
			return true;
		}
		if ((is("add") || is("sub")) && count == 3 && c.k == IMM) {
			vectors(2);
			if (b.r != a.r)
				bad();
			int64_t v = c.v;
			bool up = c.shifted && c.shift == 8;
			if (c.shifted && c.shift != 8)
				bad();
			if (!c.shifted && v > 255 && !(v & 255))
				v >>= 8, up = true;
			if (up && !a.size)
				bad();
			word((is("add") ? 0x2520c000 : 0x2521c000) | size | (uint32_t)up << 13 | in(v, 0, 255, 8) << 5 | a.r);
			return true;
		}
		if (is("mul") && count == 3 && c.k == IMM) {
			vectors(2);
			if (b.r != a.r || c.shifted)
				bad();
			word(0x2530c000 | size | in(c.v, -128, 127, 8) << 5 | a.r);
			return true;
		}
		if ((is("lsl") || is("lsr") || is("asr")) && count == 3 && c.k == IMM) {
			vectors(2);
			if (c.shifted)
				bad();
			const int bits = 8 << a.size;
			const bool left = is("lsl");
			uint32_t v = left ? (uint32_t)bits + in(c.v, 0, bits - 1, 7) : 2 * (uint32_t)bits - in(c.v, 1, bits, 7);
			word((left ? 0x04209c00 : is("lsr") ? 0x04209400 : 0x04209000) | (v >> 5) << 22 | (v & 31) << 16 | (uint32_t)b.r << 5 | a.r);
			return true;
		}
		return false;
	}
};

} // namespace

// False: not one of SVE's, and nothing is read.
bool Asm::sve_instruction(std::string_view n) {
	ws();
	const char *q = p;
	while (*q == '{' || *q == ' ')
		q++;
	bool vector = (*q == 'z' || *q == 'p') && q[1] >= '0' && q[1] <= '9';
	// smaxv b0, p0, z1.b; whose first operand says nothing
	for (const Row &r : rows)
		vector |= (r.form[0] == 'v' || r.form[0] == 'V') && n == r.n;
	if (n.size() == 4)
		for (const char *s : {"cntb", "cnth", "cntw", "cntd", "cntp", "incb", "inch", "incw", "incd", "incp", "decb", "dech", "decw", "decd", "decp", "rdvl"})
			vector |= n == s;
	vector |= n == "addvl" || n == "addpl";
	if (!vector)
		return false;
	Encoder e{*this, n, {}, 0};
	const char *from = p;
	e.operands();
	if (n[0] != 'p' && e.count && (n.substr(0, 4) == "smax" || n.substr(0, 4) == "smin" || n.substr(0, 4) == "umax" || n.substr(0, 4) == "umin") && e.count == 2) {
		p = from; // Advanced SIMD's
		return false;
	}
	if (!sve)
		refuse("SVE is not in the architecture");
	if (!e.run())
		refuse("instruction not supported: " + std::string(n));
	return true;
}
