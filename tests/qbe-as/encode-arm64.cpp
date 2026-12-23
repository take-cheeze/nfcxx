// tools/qbe-as/arm64-encode.h without text: every mnemonic with many operands. Writes the code to CODE and the same instructions
// as text to TEXT, which GNU as must assemble to the same bytes (run.sh).
#include "../../tools/qbe-as/arm64-encode.h"
#include <random>
using namespace qbeas::arm64;

static std::string text(const Op &o, bool distance) {
	static const char *arrangements[] = {"8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d"};
	static const char *shifts[] = {"lsl", "lsr", "asr", "ror", "", "", "", "", "uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx"};
	const std::string n = std::to_string(o.r);
	auto number = [](int64_t v) { return "#" + std::to_string(v); };
	switch (o.k) {
	case W: return "w" + n;
	case X: return "x" + n;
	case WZR: return "wzr";
	case XZR: return "xzr";
	case WSP: return "wsp";
	case SP: return "sp";
	case H: return "h" + n;
	case S: return "s" + n;
	case D: return "d" + n;
	case B: return "b" + n;
	case Q: return "q" + n;
	case VEC: return "v" + n + "." + arrangements[o.arr];
	case LANE: return "v" + n + "." + "bhsd"[o.arr >> 1] + "[" + std::to_string(o.v) + "]";
	case IMM: return distance ? ".+" + std::to_string(o.v) : number(o.v);
	case FIMM: return "#" + std::to_string(o.f);
	case SHIFT: return shifts[o.shift] + (" " + number(o.v));
	case NAME: return std::string(o.name);
	case LIST: {
		std::string s = "{";
		for (int i = 0; i < o.many; i++)
			s += (i ? ", v" : "v") + std::to_string((o.r + i) % 32) + "." + arrangements[o.arr];
		return s + "}";
	}
	default: break;
	}
	std::string s = "[" + (o.r == 31 ? "sp" : "x" + n);
	if (o.index != NONE)
		s += (o.index == W ? ", w" : ", x") + (o.ri == 31 ? "zr" : std::to_string(o.ri));
	if (o.has_shift)
		s += std::string(", ") + shifts[o.shift] + (o.amount ? " " + number(o.v) : "");
	if (o.has_imm)
		s += ", " + number(o.v);
	return s + (o.pre ? "]!" : "]");
}

static const char *const names[] = {
	"nop", "yield", "wfe", "wfi", "sev", "sevl", "clrex", "eret", "paciasp", "autiasp", "udiv", "sdiv", "mul", "mneg", "rbit", "rev16", "clz", "cls",
	"adc", "adcs", "sbc", "sbcs", "smull", "umull", "fabs", "fneg", "fsqrt", "frintn", "frintp", "frintm", "frintz", "frinta", "frintx", "frinti",
	"fmul", "fdiv", "fadd", "fsub", "fmax", "fmin", "fmaxnm", "fminnm", "fnmul", "fmadd", "fmsub", "fnmadd", "fnmsub", "csel", "csinc", "csinv",
	"csneg", "fcvtns", "fcvtnu", "fcvtas", "fcvtau", "fcvtps", "fcvtpu", "fcvtms", "fcvtmu", "fcvtzs", "fcvtzu", "ldxr", "ldaxr", "ldar", "stlr",
	"ldxrb", "ldaxrb", "ldarb", "stlrb", "ldxrh", "ldaxrh", "ldarh", "stlrh", "stxr", "stlxr", "stxrb", "stlxrb", "stxrh", "stlxrh", "ldxp", "ldaxp",
	"stxp", "stlxp", "crc32b", "crc32h", "crc32w", "crc32x", "crc32cb", "crc32ch", "crc32cw", "crc32cx", "cas", "casa", "casal", "casb", "caslh",
	"casp", "caspal", "ldadd", "ldadda", "ldaddalb", "ldclr", "ldeorl", "ldset", "ldsmaxh", "ldsmin", "ldumax", "lduminal", "swp", "swpal", "stadd",
	"stclrl", "stsetb", "dc", "ic", "and", "bic", "orr", "orn", "eor", "eon", "ands", "bics", "cmeq", "cmgt", "cmge", "cmhi", "cmhs", "smax", "smin",
	"umax", "umin", "zip1", "zip2", "uzp1", "uzp2", "trn1", "trn2", "fcmeq", "fcmgt", "fcmge", "scvtf", "ucvtf", "sxtl", "uxtl", "sxtl2", "uxtl2",
	"xtn", "xtn2", "ushr", "sshr", "shl", "dup", "mov", "ins", "ld1", "ld2", "ld3", "ld4", "st1", "st2", "st3", "st4", "ld1r", "ld2r", "ld3r", "ld4r",
	"add", "sub", "adds", "subs", "cmp", "cmn", "neg", "negs", "tst", "mvn", "lsl", "lsr", "asr", "ror", "ubfx", "sbfx", "bfxil", "ubfiz", "sbfiz",
	"bfi", "extr", "movz", "movn", "movk", "madd", "msub", "smaddl", "umaddl", "smsubl", "umsubl", "smulh", "umulh", "rev", "rev32", "cset", "csetm",
	"cinc", "cinv", "cneg", "ccmp", "ccmn", "br", "blr", "ret", "brk", "svc", "hlt", "hint", "dmb", "dsb", "isb", "mrs", "msr", "ldr", "str", "ldur",
	"stur", "prfm", "prfum", "ldrb", "strb", "ldrh", "strh", "ldrsb", "ldrsh", "ldrsw", "ldurb", "sturb", "ldurh", "sturh", "ldursb", "ldursh",
	"ldursw", "ldp", "ldpsw", "stp", "fmov", "fcmp", "fcmpe", "fcsel", "fcvt", "umov", "smov", "sxtb", "sxth", "sxtw", "uxtb", "uxth", "uxtw", "b", "bl",
	"b.eq", "b.ne", "b.hs", "b.lo", "b.le", "cbz", "cbnz", "tbz", "tbnz", "adr"};

int main(int argc, char **argv) {
	if (argc != 3)
		return 2;
	std::mt19937 g(1);
	auto pick = [&](int n) { return (int)(g() % (unsigned)n); };
	auto number = [&]() -> int64_t {
		static const int64_t v[] = {0, 1, 2, 3, 4, 7, 8, 12, 16, 31, 32, 63, 64, 255, 256, 504, 512, 4095, 4096, 0xfff000, 65535, 65536, 0xff00ff, -1, -4, -8, -16,
		                            -255, -256, -257, -512, -4096, 1 << 20, -(1 << 20), 0xffffffff, 0x0f0f0f0f0f0f0f0f, INT64_MIN, 0x7fff, -32768, 1 << 15};
		return v[pick(40)];
	};
	auto memory = [&]() {
		const int base = pick(32);
		switch (pick(5)) {
		case 0: return mem(base);
		case 1: return mem(base, number());
		case 2: return pre(base, number());
		case 3: return mem(base, x(pick(32)), pick(2) ? LSL : SXTX, pick(5));
		default: return mem(base, w(pick(32)), pick(2) ? UXTW : SXTW, pick(5));
		}
	};
	auto word = [&]() {
		static const char *v[] = {"eq", "ne", "hs", "mi", "gt", "al", "nv", "ish", "ishst", "sy", "ld", "nzcv", "fpcr", "tpidr_el0", "cntvct_el0", "s3_3_c13_c0_2",
		                          "zva", "civac", "ivau", "iallu", "pldl1keep", "pstl3strm", "pldl2strm"};
		return name(v[pick(23)]);
	};
	auto operand = [&](int kind) {
		switch (kind) {
		case 0: return x(pick(32));
		case 1: return w(pick(32));
		case 2: return pick(2) ? sp() : wsp();
		case 3: return s(pick(32));
		case 4: return d(pick(32));
		case 5: return pick(2) ? q(pick(32)) : reg(pick(2) ? H : B, pick(32));
		case 6: return vec(pick(32), (Arrangement)pick(8));
		case 7: {
			const int size = pick(4);
			return lane(pick(32), size, pick(16 >> size));
		}
		case 8: return imm(number());
		case 9: return imm(pick(64));
		case 10: return fimm((pick(32) - 16) * 0.125);
		case 11: return memory();
		case 12: return shift((Shift)(pick(2) ? pick(4) : 8 + pick(8)), pick(5) ? pick(5) : 16 * pick(4));
		case 13: return list(pick(32), 1 + pick(4), (Arrangement)pick(8));
		default: return word();
		}
	};
	// operands of kinds that random ones seldom hit together
	static const char *const shapes[] = {"xww", "wxm", "wwm", "wwwm", "wxxm", "wwx", "xwwx", "ww#n", "xx#n", "wx#n", "Lm", "Lmx", "Lm#", "Vv", "vV", "nx", "#M", "nM",
	                                     "xxxn", "wwwn", "xxn", "wwn", "xx##", "ww##", "ss#", "xl", "wl", "x##", "xxxx", "lx", "lw", "xxM", "wwM", "wm", "xm", "sss", "ss", "ws", "xs", "sl", "sw", "sx", "xw", "ww", "wf", "xf", "fw", "fx",
	                                     "ff", "fff", "ffff", "fffn"};
	auto shape = [&](const char *f) {
		std::vector<Op> o;
		const int size = pick(3);
		for (; *f; f++)
			switch (*f) {
			case 'x': o.push_back(x(pick(32))); break;
			case 'w': o.push_back(w(pick(32))); break;
			case 'm': o.push_back(mem(pick(32))); break;
			case 'M': o.push_back(memory()); break;
			case '#': o.push_back(imm(pick(3) ? pick(32) : 1 << pick(7))); break;
			case 'n': o.push_back(word()); break;
			case 'L': o.push_back(operand(13)); break;
			case 's': o.push_back(vec(pick(32), (Arrangement)(2 * size + 1))); break;
			case 'f': o.push_back(size ? d(pick(32)) : qbeas::arm64::s(pick(32))); break;
			case 'l': o.push_back(operand(7)); break;
			case 'V': o.push_back(vec(pick(32), (Arrangement)(2 * size + 3))); break;
			case 'v': o.push_back(vec(pick(32), (Arrangement)(2 * size + pick(2)))); break;
			}
		return o;
	};
	std::vector<uint8_t> code;
	std::string out = "\t.arch armv8.1-a\n\t.text\n", unused;
	int n = 0;
	for (const char *m : names) {
		const bool jump = *m == 'b' && (!m[1] || m[1] == '.' || (m[1] == 'l' && !m[2]));
		int found = 0;
		for (int k = 0; k < 9000 && found < 300; k++) {
			std::vector<Op> o((size_t)(jump ? 1 : pick(k < 40 ? 2 : 6)));
			const int c = pick(8);
			const Arrangement a = (Arrangement)pick(8);
			for (size_t i = 0; i < o.size(); i++) {
				// mostly operands of one kind, then what comes last
				const bool last = i + 1 == o.size() || (i && i + 2 == o.size());
				o[i] = last && pick(3) ? operand(8 + pick(7)) : pick(6) ? operand(c) : operand(pick(8));
				if (o[i].k == VEC && pick(4))
					o[i].arr = a;
			}
			if (*m == 'c' && !strncmp(m, "casp", 4) && o.size() == 5 && pick(2))
				for (int i = 0; i < 4; i++)
					o[(size_t)i] = reg(c & 1 ? X : W, i & 1 ? o[(size_t)i - 1].r + 1 : 2 * pick(14));
			if (!jump && k % 3 == 0)
				o = shape(shapes[(size_t)k / 3 % (sizeof shapes / sizeof *shapes)]);
			const size_t at = code.size();
			try {
				encode(code, m, o);
			} catch (const qbeas::Refusal &) {
				if (code.size() != at)
					return printf("%s: a refusal left bytes\n", m), 1;
				continue;
			}
			const std::string_view v(m);
			const bool distance = jump || v[0] == 'c' ? v == "cbz" || v == "cbnz" || jump : v == "tbz" || v == "tbnz" || v == "adr" || ((v == "ldr" || v == "ldrsw") && o.size() == 2);
			out += "\t" + std::string(m);
			for (size_t i = 0; i < o.size(); i++)
				out += (i ? ", " : " ") + text(o[i], distance && i + 1 == o.size());
			out += "\n";
			found++;
			n++;
		}
		if (!found)
			unused += std::string(" ") + m;
	}
	FILE *f = fopen(argv[1], "wb"), *h = fopen(argv[2], "w");
	if (!f || !h || fwrite(code.data(), 1, code.size(), f) != code.size() || fputs(out.c_str(), h) < 0 || fclose(f) || fclose(h))
		return 1;
	if (!unused.empty())
		return printf("never encoded:%s\n", unused.c_str()), 1;
	printf("%d instructions of %zu mnemonics\n", n, sizeof names / sizeof *names);
	return 0;
}
