// riscv64 instructions (RV64IMAFD, Zicsr, Zifencei, and of V what vectors of integers and floats need), with the expansions GNU as gives its macros. With Asm::rvc what cc -c makes
// for rv64gc: compressed instructions, and relocations for a linker that relaxes. Without it neither: `as -mno-relax`'s for its
// default -march.
#include "qbe-as.h"
#include "riscv64-encode.h"

using namespace qbeas::riscv64;

const char *riscv_arch(bool rvc, bool rvv) {
#define VECTORS "_zve32f1p0_zve32x1p0_zve64d1p0_zve64f1p0_zve64x1p0_zvl128b1p0_zvl32b1p0_zvl64b1p0"
	if (rvv)
		return rvc ? "rv64i2p1_m2p0_a2p1_f2p2_d2p2_c2p0_v1p0_zicsr2p0_zifencei2p0_zmmul1p0" VECTORS : "rv64i2p0_m2p0_a2p0_f2p0_d2p0_v1p0_zmmul1p0" VECTORS;
	return rvc ? "rv64i2p1_m2p0_a2p1_f2p2_d2p2_c2p0_zicsr2p0_zifencei2p0_zmmul1p0" : "rv64i2p0_m2p0_a2p0_f2p0_d2p0_zmmul1p0";
}

std::string riscv32_arch(unsigned used) {
	std::string s = "rv32i2p1";
	if (used & 1)
		s += "_m2p0";
	if (used & 2)
		s += "_a2p1";
	if (used & 12)
		s += "_f2p2";
	if (used & 8)
		s += "_d2p2";
	if (used & 12)
		s += "_zicsr2p0";
	return s + "_zifencei2p0";
}

bool riscv_relaxable(uint8_t type) { return type >= V_CALL && type <= V_TPREL_ADD; }

uint32_t riscv_reloc(uint8_t type) {
	switch (type) {
	case R_32: return 1;
	case R_64: return 2;
	case V_BRANCH: return 16;
	case V_JAL: return 17;
	case V_CALL: return 19;
	case V_GOT_HI: return 20;
	case V_TLS_IE_HI: return 21;
	case V_PCREL_HI: return 23;
	case V_PCREL_LO_I: return 24;
	case V_PCREL_LO_S: return 25;
	case V_HI20: return 26;
	case V_LO12_I: return 27;
	case V_LO12_S: return 28;
	case V_TPREL_HI: return 29;
	case V_TPREL_LO_I: return 30;
	case V_TPREL_LO_S: return 31;
	case V_TPREL_ADD: return 32;
	case V_RVC_BRANCH: return 44;
	case V_RVC_JUMP: return 45;
	default: refuse("relocation not supported");
	}
}

uint32_t riscv_branch(int64_t x) { return branch_field(x); }
uint32_t riscv_jal(int64_t x) { return jal_field(x); }
uint32_t riscv_cbranch(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 8 & 1) << 12 | (v >> 3 & 3) << 10 | (v >> 6 & 3) << 5 | (v >> 1 & 3) << 3 | (v >> 5 & 1) << 2;
}
uint32_t riscv_cj(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 11 & 1) << 12 | (v >> 4 & 1) << 11 | (v >> 8 & 3) << 9 | (v >> 10 & 1) << 8 | (v >> 6 & 1) << 7 | (v >> 7 & 1) << 6 |
	       (v >> 1 & 7) << 3 | (v >> 5 & 1) << 2;
}

namespace {

int number(std::string_view s, int max) {
	if (s.empty() || s.size() > 2 || (s.size() == 2 && s[0] == '0'))
		return -1;
	int n = 0;
	for (char c : s) {
		if (c < '0' || c > '9')
			return -1;
		n = n * 10 + (c - '0');
	}
	return n <= max ? n : -1;
}

int gpr(std::string_view n) {
	static const char *names[] = {"zero", "ra", "sp", "gp", "tp"};
	for (int i = 0; i < 5; i++)
		if (n == names[i])
			return i;
	if (n == "fp")
		return 8;
	if (n.empty())
		return -1;
	int k = number(n.substr(1), 31);
	if (k < 0)
		return -1;
	switch (n[0]) {
	case 'x': return k;
	case 'a': return k < 8 ? 10 + k : -1;
	case 't': return k < 3 ? 5 + k : k < 7 ? 25 + k : -1;
	case 's': return k < 2 ? 8 + k : k < 12 ? 16 + k : -1;
	default: return -1;
	}
}

int fpr(std::string_view n) {
	if (n.size() < 2 || n[0] != 'f')
		return -1;
	int k = number(n.substr(1), 31);
	if (k >= 0)
		return k;
	k = number(n.substr(2), 31);
	if (k < 0)
		return -1;
	switch (n[1]) {
	case 'a': return k < 8 ? 10 + k : -1;
	case 't': return k < 8 ? k : k < 12 ? 20 + k : -1;
	case 's': return k < 2 ? 8 + k : k < 12 ? 16 + k : -1;
	default: return -1;
	}
}

int vr(std::string_view n) { return n.empty() || n[0] != 'v' ? -1 : number(n.substr(1), 31); }

struct Text { // the operands in the source, for Encoder
	Asm &as;
	std::string_view name;

	Text(Asm &a, std::string_view n) : as(a), name(n) {}

	[[noreturn]] void bad() { refuse("operands not supported: " + std::string(name)); }
	void comma() { as.expect(','); }
	bool more() { return as.eat(','); }
	bool none() { return as.at_end(); }
	int64_t constant() { return as.constant(); }
	std::string_view word_name() {
		as.ws();
		return as.name();
	}

	bool try_reg(uint32_t &r, int kind = 0) {
		as.ws();
		const char *p = as.p;
		int k = kind == 2 ? vr(as.name()) : kind ? fpr(as.name()) : gpr(as.name());
		if (k < 0) {
			as.p = p;
			return false;
		}
		r = (uint32_t)k;
		return true;
	}
	uint32_t reg(bool fp = false) {
		uint32_t r;
		if (!try_reg(r, fp))
			bad();
		return r;
	}
	uint32_t next(bool fp = false) {
		comma();
		return reg(fp);
	}
	// %lo(SYM) and the like: TYPE is its field here, for the instruction form (I, S, U, or R's %tprel_add)
	bool modifier(char form, Value &v, uint8_t &type) {
		as.ws();
		if (*as.p != '%')
			return false;
		static const struct {
			const char *n;
			char form;
			uint8_t type;
		} mods[] = {{"lo", 'I', V_LO12_I}, {"lo", 'S', V_LO12_S}, {"pcrel_lo", 'I', V_PCREL_LO_I}, {"pcrel_lo", 'S', V_PCREL_LO_S},
		            {"tprel_lo", 'I', V_TPREL_LO_I}, {"tprel_lo", 'S', V_TPREL_LO_S}, {"hi", 'U', V_HI20}, {"pcrel_hi", 'U', V_PCREL_HI},
		            {"got_pcrel_hi", 'U', V_GOT_HI}, {"tprel_hi", 'U', V_TPREL_HI}, {"tprel_add", 'R', V_TPREL_ADD}};
		as.p++;
		std::string_view n = as.name();
		for (auto &m : mods)
			if (m.form == form && n == m.n) {
				as.expect('(');
				v = as.expr();
				as.expect(')');
				as.ws();
				while (*as.p == '+' || *as.p == '-')
					v.c += as.constant();
				if (!v.add || v.sub)
					refuse("symbol expected");
				type = m.type;
				return true;
			}
		refuse("relocation not supported: %" + std::string(n));
	}
	Value symbol() {
		Value v = as.expr();
		if (!v.add || v.sub)
			refuse("symbol expected");
		return v;
	}

	void word(uint32_t v) {
		const uint32_t c = as.rvc ? compress(v, name) : 0;
		if (!c)
			return as.risc_word(v);
		as.risc_place();
		as.emit(c, 2);
	}
	void field(uint32_t v, uint8_t type, const Value &x) { // an instruction with a relocation
		as.risc_word(v);
		as.cur->fixups.push_back({as.cur->data.size() - 4, (uint32_t)as.cur->frags.size(), as.line, x, 4, type, false});
		if (type == V_HI20 || type == V_PCREL_HI || type == V_TPREL_HI || type == V_TPREL_ADD)
			as.cur->breaks.push_back(as.cur->here());
	}
	// the auipc of an address, and the label its partner names
	Value high(uint32_t rd, const Value &v, uint8_t type) {
		if (as.cur->nobits() || !as.cur->exec())
			refuse("code in a section that is not code");
		as.map('x');
		Value l;
		l.add = as.mark();
		field(0x17 | rd << 7, type, v);
		return l;
	}

	void memory(uint32_t op, uint32_t r, bool store, bool fp) { // r: rd, or rs2 of a store
		uint32_t base;
		Value v;
		uint8_t type = 0;
		const uint32_t insn = op | (store ? r << 20 : r << 7);
		as.ws();
		if (!modifier(store ? 'S' : 'I', v, type)) {
			const char *q = as.p;
			bool plain = false; // (REG)
			if (*q == '(') {
				as.p++;
				uint32_t r;
				plain = try_reg(r);
				as.p = q;
			}
			if (!plain)
				v = as.expr();
		}
		if (as.eat('(')) {
			base = reg();
			as.expect(')');
			if (type)
				return field(insn | base << 15, type, v);
			if (!v.constant() || v.c < -2048 || v.c > 2047)
				refuse("offset out of range");
			return word(insn | base << 15 | (store ? Encoder<Text>::s(v.c) : Encoder<Text>::i(v.c)));
		}
		if (type || !v.add || v.sub)
			bad();
		if (!r && !store && !fp)
			bad(); // gas has no macro for x0
		uint32_t tmp = r;
		if (store || fp)
			tmp = next();
		if (!tmp && (store || fp))
			bad(); // nor through it
		Value l = high(tmp, v, V_PCREL_HI);
		field(insn | tmp << 15, store ? V_PCREL_LO_S : V_PCREL_LO_I, l);
	}

	void branch(uint32_t op, Frag::Kind kind = Frag::RvBranch) {
		Value v = symbol();
		if (as.cur->nobits() || !as.cur->exec())
			refuse("code in a section that is not code");
		as.risc_place();
		Frag f;
		f.kind = kind;
		f.word = op;
		const uint32_t a = op >> 15 & 31; // (of c.beqz, c.bnez)
		f.rvc = as.rvc && (kind == Frag::RvJump || (!(op >> 20 & 31) && !(op & 0x6000) && a >= 8 && a < 16));
		f.v = v;
		f.line = as.line;
		f.off = as.cur->here();
		as.cur->frags.push_back(f);
	}

	uint32_t csr_number() {
		as.names_csr = true;
		as.ws();
		return *as.p >= '0' && *as.p <= '9' ? (uint32_t)Encoder<Text>::range(as.constant(), 0, 4095) : Encoder<Text>::csr_named(as.name());
	}
	uint32_t offset_register(int64_t &v) { // V(REG)
		v = as.constant();
		return address_register(v);
	}

	uint32_t address_register(int64_t offset) { // (REG)
		if (offset < -2048 || offset > 2047)
			refuse("offset out of range");
		as.expect('(');
		uint32_t r = reg();
		as.expect(')');
		return r << 15;
	}
	uint32_t address() { // (REG), 0(REG)
		as.ws();
		if (*as.p != '(' && as.constant())
			bad();
		as.expect('(');
		uint32_t r = reg();
		as.expect(')');
		return r << 15;
	}

	void symbolic(const Insn &x) { // the forms with a symbol
		uint32_t op = x.op, rd;
		switch (x.form) {
		case F_LLA:
		case F_LGA:
		case F_LATLSIE: {
			rd = reg();
			if (!rd)
				bad();
			comma();
			Value l = high(rd, symbol(), x.form == F_LGA ? V_GOT_HI : x.form == F_LATLSIE ? V_TLS_IE_HI : V_PCREL_HI);
			return field((x.form != F_LLA ? 0x3003 : 0x13) | rd << 7 | rd << 15, V_PCREL_LO_I, l);
		}
		case F_CALL:
		case F_TAIL: {
			uint8_t rel = 0;
			Value v = as.expr(&rel);
			if (!v.add || v.sub)
				refuse("symbol expected");
			rd = x.form == F_CALL ? 1 : 6;
			field(0x17 | rd << 7, V_CALL, v);
			as.risc_word(0x67 | rd << 15 | (x.form == F_CALL ? 1 << 7 : 0));
			as.cur->breaks.push_back(as.cur->here());
			return;
		}
		case F_J: return as.rvc ? branch(op, Frag::RvJump) : field(op, V_JAL, symbol());
		case F_JAL: {
			const char *q = as.p;
			rd = 1;
			if (try_reg(rd) && !as.eat(',')) { // a symbol with a register's name
				as.p = q;
				bad();
			}
			return field(op | rd << 7, V_JAL, symbol());
		}
		default: bad();
		}
	}
};

// RV32 reads the same table: what only RV64 has is refused, and li and the shifts by a number are those of 32 bits. True: done.
bool riscv32(Text &in, std::string_view n, const Insn &x) {
	const bool fp = n[0] == 'f' && n != "fence" && n != "fence.i" && n != "fence.tso";
	if (n == "ld" || n == "sd" || n == "lwu" || n == "sext.w" || n == "negw" || n == "addw" || n == "addiw" || n == "subw" ||
	    n == "sllw" || n == "srlw" || n == "sraw" || n == "slliw" || n == "srliw" || n == "sraiw" || n == "mulw" || n == "divw" ||
	    n == "divuw" || n == "remw" || n == "remuw" || n == "fmv.x.d" || n == "fmv.d.x" || (fp && (n.find(".l.") != n.npos || n.find(".lu.") != n.npos)) ||
	    (fp && n.size() > 2 && (n.substr(n.size() - 2) == ".l" || (n.size() > 3 && n.substr(n.size() - 3) == ".lu"))))
		refuse("an instruction of RV64: " + std::string(n));
	if (n.substr(0, 3) == "mul" || n.substr(0, 3) == "div" || n.substr(0, 3) == "rem")
		in.as.used |= 1;
	if (n.substr(0, 3) == "amo" || n.substr(0, 3) == "lr." || n.substr(0, 3) == "sc.")
		in.as.used |= 2;
	if (fp)
		in.as.used |= n.find(".d") != n.npos || n == "fld" || n == "fsd" ? 8 : 4;
	Encoder<Text> e(in);
	if (x.form == F_LI) {
		const uint32_t rd = e.reg();
		in.comma();
		const int64_t v = in.constant();
		if (v < -(int64_t)0x80000000 || v > 0xffffffffll)
			refuse("a constant of more than 32 bits");
		const uint32_t w = (uint32_t)v, low = ((w & 0xfff) ^ 0x800) - 0x800, up = w - low;
		if (up)
			in.word(0x37 | rd << 7 | up);
		if (low || !up)
			in.word(0x13 | rd << 7 | (up ? rd : 0) << 15 | low << 20);
		return true;
	}
	if (x.form == F_SH && x.size == 6) {
		const uint32_t rd = e.reg(), a = e.next();
		in.comma();
		in.word(x.op | rd << 7 | a << 15 | Encoder<Text>::i(e.imm(0, 31)));
		return true;
	}
	return false;
}

} // namespace

int riscv_dwarf_register(std::string_view n) {
	const int r = gpr(n), f = r < 0 ? fpr(n) : -1;
	return r >= 0 ? r : f >= 0 ? 32 + f : -1;
}

void Asm::riscv_instruction(std::string_view n) {
	auto it = table().t.find(std::string(n));
	if (it == table().t.end())
		refuse("instruction not supported: " + std::string(n));
	if (it->second.form >= F_VSET && !rvv)
		refuse("a vector instruction without .option arch, +v: " + std::string(n));
	Text in(*this, n);
	if (arch == Arch::RISCV32 && riscv32(in, n, it->second))
		return;
	Encoder<Text>(in).run(it->second);
}
