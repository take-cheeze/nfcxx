// riscv64 instructions (RV64IMAFD, Zicsr, Zifencei), with the expansions GNU as gives its macros. With Asm::rvc what cc -c makes
// for rv64gc: compressed instructions, and relocations for a linker that relaxes. Without it neither: `as -mno-relax`'s for its
// default -march.
#include "qbe-as.h"

#include <climits>
#include <cstring>

const char *riscv_arch(bool rvc) {
	return rvc ? "rv64i2p1_m2p0_a2p1_f2p2_d2p2_c2p0_zicsr2p0_zifencei2p0_zmmul1p0" : "rv64i2p0_m2p0_a2p0_f2p0_d2p0_zmmul1p0";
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

uint32_t riscv_branch(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 12 & 1) << 31 | (v >> 5 & 63) << 25 | (v >> 1 & 15) << 8 | (v >> 11 & 1) << 7;
}
uint32_t riscv_jal(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 20 & 1) << 31 | (v >> 1 & 0x3ff) << 21 | (v >> 11 & 1) << 20 | (v >> 12 & 0xff) << 12;
}
uint32_t riscv_cbranch(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 8 & 1) << 12 | (v >> 3 & 3) << 10 | (v >> 6 & 3) << 5 | (v >> 1 & 3) << 3 | (v >> 5 & 1) << 2;
}
uint32_t riscv_cj(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 11 & 1) << 12 | (v >> 4 & 1) << 11 | (v >> 8 & 3) << 9 | (v >> 10 & 1) << 8 | (v >> 6 & 1) << 7 | (v >> 7 & 1) << 6 |
	       (v >> 1 & 7) << 3 | (v >> 5 & 1) << 2;
}

uint32_t riscv_compress(uint32_t w, std::string_view name) {
	const uint32_t rd = w >> 7 & 31, a = w >> 15 & 31, b = w >> 20 & 31, f3 = w >> 12 & 7, f7 = w >> 25;
	const int32_t imm = (int32_t)w >> 20;
	auto small = [](uint32_t r) { return r >= 8 && r < 16; };
	const bool six = imm >= -32 && imm < 32;
	const uint32_t imm6 = ((uint32_t)imm >> 5 & 1) << 12 | ((uint32_t)imm & 31) << 2;
	// the scaled offsets of (sp) and of (REG)
	auto sp_offset = [](uint32_t v, bool d) { // of a load
		return d ? (v >> 5 & 1) << 12 | (v >> 3 & 3) << 5 | (v >> 6 & 7) << 2 : (v >> 5 & 1) << 12 | (v >> 2 & 7) << 4 | (v >> 6 & 3) << 2;
	};
	auto offset = [](uint32_t v, bool d) {
		return (v >> 3 & 7) << 10 | (d ? (v >> 6 & 3) << 5 : (v >> 2 & 1) << 6 | (v >> 6 & 1) << 5);
	};
	switch (w & 0x7f) {
	case 0x13:
		if (f3 == 0) {
			const bool add = name == "add"; // (with a constant: GNU as has less for it)
			if (!rd)
				return !a && !imm && (name == "nop" || name == "addi") ? 0x0001 : 0;
			if (a == 2 && small(rd) && imm > 0 && imm < 1024 && imm % 4 == 0) // c.addi4spn
				return ((uint32_t)imm >> 4 & 3) << 11 | ((uint32_t)imm >> 6 & 15) << 7 | ((uint32_t)imm >> 2 & 1) << 6 |
				       ((uint32_t)imm >> 3 & 1) << 5 | (rd - 8) << 2;
			if (a == rd && (imm || add) && six)
				return 0x0001 | rd << 7 | imm6;
			if (a == 2 && rd == 2 && imm && imm % 16 == 0 && imm >= -512 && imm < 512) // c.addi16sp
				return 0x6101 | ((uint32_t)imm >> 9 & 1) << 12 | ((uint32_t)imm >> 4 & 1) << 6 | ((uint32_t)imm >> 6 & 1) << 5 |
				       ((uint32_t)imm >> 7 & 3) << 3 | ((uint32_t)imm >> 5 & 1) << 2;
			if (!a)
				return six && (name == "li" || name == "addi") ? 0x4001 | rd << 7 | imm6 : 0;
			return imm || add ? 0 : 0x8002 | rd << 7 | a << 2;
		}
		if (rd != a)
			return 0;
		if (f3 == 1)
			return rd && imm ? 0x0002 | rd << 7 | imm6 : 0;
		if (f3 == 5 && small(rd) && (imm & 63))
			return 0x8001 | (w >> 30 & 1) << 10 | (rd - 8) << 7 | imm6;
		return f3 == 7 && small(rd) && six ? 0x8801 | (rd - 8) << 7 | imm6 : 0;
	case 0x1b: return f3 == 0 && rd && rd == a && six ? 0x2001 | rd << 7 | imm6 : 0;
	case 0x37: {
		const int32_t up = (int32_t)w >> 12;
		return rd && rd != 2 && up && up >= -32 && up < 32 ? 0x6001 | rd << 7 | ((uint32_t)up >> 5 & 1) << 12 | ((uint32_t)up & 31) << 2 : 0;
	}
	case 0x33:
		if (!f7 && !f3) {
			if (!rd || !b)
				return 0;
			if (!a)
				return 0x8002 | rd << 7 | b << 2;
			return rd == a ? 0x9002 | rd << 7 | b << 2 : rd == b ? 0x9002 | rd << 7 | a << 2 : 0;
		}
		[[fallthrough]];
	case 0x3b: {
		const bool word = w & 8;
		uint32_t op;
		if (word)
			op = f3 ? 0 : f7 == 32 ? 0x9c01 : f7 ? 0 : 0x9c21;
		else if (f7 == 32)
			op = f3 ? 0 : 0x8c01;
		else
			op = f7 ? 0 : f3 == 4 ? 0x8c21 : f3 == 6 ? 0x8c41 : f3 == 7 ? 0x8c61 : 0;
		if (!op || !small(rd) || !small(a) || !small(b))
			return 0;
		if (rd == a)
			return op | (rd - 8) << 7 | (b - 8) << 2;
		return rd == b && f7 != 32 ? op | (rd - 8) << 7 | (a - 8) << 2 : 0;
	}
	case 0x03:
	case 0x07: {
		const bool d = f3 == 3, fp = w & 4;
		const int32_t size = d ? 8 : 4;
		if ((f3 != 2 && !d) || (fp && !d) || imm < 0 || imm % size)
			return 0;
		if (a == 2 && (rd || fp) && imm < 64 * size)
			return (fp ? 0x2002 : d ? 0x6002 : 0x4002) | rd << 7 | sp_offset((uint32_t)imm, d);
		if (small(a) && small(rd) && imm < 32 * size)
			return (fp ? 0x2000 : d ? 0x6000 : 0x4000) | (a - 8) << 7 | (rd - 8) << 2 | offset((uint32_t)imm, d);
		return 0;
	}
	case 0x23:
	case 0x27: {
		const bool d = f3 == 3, fp = w & 4;
		const int32_t size = d ? 8 : 4;
		const int32_t to = ((int32_t)w >> 25) * 32 + (int32_t)rd;
		const uint32_t v = (uint32_t)to;
		if ((f3 != 2 && !d) || (fp && !d) || to < 0 || to % size)
			return 0;
		if (a == 2 && to < 64 * size)
			return (fp ? 0xa002 : d ? 0xe002 : 0xc002) | b << 2 | (d ? (v >> 3 & 7) << 10 | (v >> 6 & 7) << 7 : (v >> 2 & 15) << 9 | (v >> 6 & 3) << 7);
		if (small(a) && small(b) && to < 32 * size)
			return (fp ? 0xa000 : d ? 0xe000 : 0xc000) | (a - 8) << 7 | (b - 8) << 2 | offset(v, d);
		return 0;
	}
	case 0x67:
		if (imm || !a)
			return 0;
		return name == "jr" || name == "ret" ? 0x8002 | a << 7 : name == "jalr" && rd == 1 ? 0x9002 | a << 7 : 0;
	case 0x73: return w == 0x100073 ? 0x9002 : 0;
	default: return 0;
	}
}

namespace {

enum Form : uint8_t {
	F_R, F_I, F_SH, F_LOAD, F_STORE, F_FLOAD, F_FSTORE, F_BR, F_BRSWAP, F_BRZ, F_ZBR, F_U, F_FIXED,
	F_MONADIC, // rd, rs: `op` has the rest, its bits in rs1
	F_SWAPPED, // rd, rs2, rs1
	F_RS2,     // rd, rs2 (rs1 is x0)
	F_EXTEND,  // two shifts by `size`
	F_FP3, F_FP2, F_FPR, F_FPCMP, F_FPCMPSWAP, F_FMA, F_FSAME, F_X_F, F_F_X, F_CVT, F_AMO, F_LR,
	F_LI, F_LLA, F_LGA, F_CALL, F_TAIL, F_J, F_JAL, F_JR, F_JALR, F_FENCE, F_CSRR, F_CSRW, F_CSR3, F_CSRI, F_RDCSR,
};

struct Insn { // (no padding between the fields: the borrow checker reads a copy of it as uninitialized)
	uint32_t op = 0;
	uint32_t imm_op = 0; // F_R: the form with an immediate, or 0
	Form form = F_FIXED;
	uint8_t size = 0; // shift bits, F_EXTEND's shift, a conversion's register kinds
	bool rm = false;  // takes a rounding mode

	Insn() = default;
	Insn(Form form, uint32_t op, uint8_t size = 0, uint32_t imm_op = 0, bool rm = false)
		: op(op), imm_op(imm_op), form(form), size(size), rm(rm) {}
};

struct Table {
	std::unordered_map<std::string, Insn> t;

	static uint32_t r(uint32_t f7, uint32_t f3, uint32_t op) { return f7 << 25 | f3 << 12 | op; }

	void amo(const std::string &n, Form f, uint32_t f5) {
		static const struct {
			const char *suffix;
			uint32_t bits;
		} order[] = {{"", 0}, {".aq", 2}, {".rl", 1}, {".aqrl", 3}};
		for (auto &o : order)
			for (uint32_t d = 0; d < 2; d++)
				t[n + (d ? ".d" : ".w") + o.suffix] = {f, r(f5 << 2 | o.bits, 2 + d, 0x2f)};
	}

	Table() {
		static const struct {
			const char *n;
			uint32_t f7, f3, op;
			const char *imm; // NAMEi
		} rr[] = {
			{"add", 0, 0, 0x33, "addi"}, {"sub", 32, 0, 0x33, ""}, {"sll", 0, 1, 0x33, "slli"}, {"slt", 0, 2, 0x33, "slti"},
			{"sltu", 0, 3, 0x33, "sltiu"}, {"xor", 0, 4, 0x33, "xori"}, {"srl", 0, 5, 0x33, "srli"},
			{"sra", 32, 5, 0x33, "srai"}, {"or", 0, 6, 0x33, "ori"}, {"and", 0, 7, 0x33, "andi"},
			{"addw", 0, 0, 0x3b, "addiw"}, {"subw", 32, 0, 0x3b, ""}, {"sllw", 0, 1, 0x3b, "slliw"},
			{"srlw", 0, 5, 0x3b, "srliw"}, {"sraw", 32, 5, 0x3b, "sraiw"},
			{"mul", 1, 0, 0x33, ""}, {"mulh", 1, 1, 0x33, ""}, {"mulhsu", 1, 2, 0x33, ""}, {"mulhu", 1, 3, 0x33, ""},
			{"div", 1, 4, 0x33, ""}, {"divu", 1, 5, 0x33, ""}, {"rem", 1, 6, 0x33, ""}, {"remu", 1, 7, 0x33, ""},
			{"mulw", 1, 0, 0x3b, ""}, {"divw", 1, 4, 0x3b, ""}, {"divuw", 1, 5, 0x3b, ""}, {"remw", 1, 6, 0x3b, ""},
			{"remuw", 1, 7, 0x3b, ""},
		};
		for (auto &x : rr) {
			Insn i = {F_R, r(x.f7, x.f3, x.op)};
			if (*x.imm) {
				bool shift = x.f3 == 1 || x.f3 == 5;
				i.size = !shift ? 0 : x.op == 0x3b ? 5 : 6;
				i.imm_op = i.op & ~0x20u;
				t[x.imm] = {shift ? F_SH : F_I, i.imm_op, i.size};
			}
			t[x.n] = i;
		}
		static const struct {
			const char *n;
			Form f;
			uint32_t f3, op;
		} mem[] = {
			{"lb", F_LOAD, 0, 3}, {"lh", F_LOAD, 1, 3}, {"lw", F_LOAD, 2, 3}, {"ld", F_LOAD, 3, 3}, {"lbu", F_LOAD, 4, 3},
			{"lhu", F_LOAD, 5, 3}, {"lwu", F_LOAD, 6, 3}, {"flw", F_FLOAD, 2, 7}, {"fld", F_FLOAD, 3, 7},
			{"sb", F_STORE, 0, 0x23}, {"sh", F_STORE, 1, 0x23}, {"sw", F_STORE, 2, 0x23}, {"sd", F_STORE, 3, 0x23},
			{"fsw", F_FSTORE, 2, 0x27}, {"fsd", F_FSTORE, 3, 0x27},
			{"beq", F_BR, 0, 0x63}, {"bne", F_BR, 1, 0x63}, {"blt", F_BR, 4, 0x63}, {"bge", F_BR, 5, 0x63},
			{"bltu", F_BR, 6, 0x63}, {"bgeu", F_BR, 7, 0x63}, {"bgt", F_BRSWAP, 4, 0x63}, {"ble", F_BRSWAP, 5, 0x63},
			{"bgtu", F_BRSWAP, 6, 0x63}, {"bleu", F_BRSWAP, 7, 0x63}, {"beqz", F_BRZ, 0, 0x63}, {"bnez", F_BRZ, 1, 0x63},
			{"bltz", F_BRZ, 4, 0x63}, {"bgez", F_BRZ, 5, 0x63}, {"bgtz", F_ZBR, 4, 0x63}, {"blez", F_ZBR, 5, 0x63},
			{"lui", F_U, 0, 0x37}, {"auipc", F_U, 0, 0x17},
		};
		for (auto &x : mem)
			t[x.n] = {x.f, r(0, x.f3, x.op)};
		static const struct {
			const char *n;
			Form f;
			uint32_t op;
			uint8_t size;
		} other[] = {
			{"nop", F_FIXED, 0x13, 0}, {"ret", F_FIXED, 0x8067, 0}, {"ecall", F_FIXED, 0x73, 0}, {"ebreak", F_FIXED, 0x100073, 0},
			{"fence.i", F_FIXED, 0x100f, 0}, {"fence.tso", F_FIXED, 0x8330000f, 0},
			{"mv", F_MONADIC, 0x13, 0}, {"not", F_MONADIC, 0xfff04013, 0}, {"sext.w", F_MONADIC, 0x1b, 0},
			{"zext.b", F_MONADIC, 0x0ff07013, 0}, {"seqz", F_MONADIC, 0x00103013, 0}, {"sltz", F_MONADIC, 0x2033, 0},
			{"neg", F_RS2, 0x40000033, 0}, {"negw", F_RS2, 0x4000003b, 0}, {"snez", F_RS2, 0x3033, 0}, {"sgtz", F_RS2, 0x2033, 0},
			{"sgt", F_SWAPPED, 0x2033, 0}, {"sgtu", F_SWAPPED, 0x3033, 0},
			{"sext.b", F_EXTEND, 0x40005013, 56}, {"sext.h", F_EXTEND, 0x40005013, 48}, {"zext.h", F_EXTEND, 0x5013, 48},
			{"zext.w", F_EXTEND, 0x5013, 32},
			{"li", F_LI, 0, 0}, {"lla", F_LLA, 0, 0}, {"lga", F_LGA, 0, 0}, {"call", F_CALL, 0, 0}, {"tail", F_TAIL, 0, 0},
			{"j", F_J, 0x6f, 0}, {"jal", F_JAL, 0x6f, 0}, {"jr", F_JR, 0x67, 0}, {"jalr", F_JALR, 0x67, 0},
			{"fence", F_FENCE, 0x0f, 0}, {"csrr", F_CSRR, 0x2073, 0}, {"csrw", F_CSRW, 0x1073, 0}, {"csrs", F_CSRW, 0x2073, 0},
			{"csrc", F_CSRW, 0x3073, 0}, {"csrrw", F_CSR3, 0x1073, 0}, {"csrrs", F_CSR3, 0x2073, 0}, {"csrrc", F_CSR3, 0x3073, 0},
			{"csrrwi", F_CSRI, 0x5073, 0}, {"csrrsi", F_CSRI, 0x6073, 0}, {"csrrci", F_CSRI, 0x7073, 0},
			{"rdcycle", F_RDCSR, 0xc0002073, 0}, {"rdtime", F_RDCSR, 0xc0102073, 0}, {"rdinstret", F_RDCSR, 0xc0202073, 0},
			{"frcsr", F_RDCSR, 0x00302073, 0}, {"frrm", F_RDCSR, 0x00202073, 0}, {"frflags", F_RDCSR, 0x00102073, 0},
		};
		for (auto &x : other)
			t[x.n] = {x.f, x.op, x.size};
		amo("lr", F_LR, 2);
		static const struct {
			const char *n;
			uint32_t f5;
		} amos[] = {{"sc", 3}, {"amoswap", 1}, {"amoadd", 0}, {"amoxor", 4}, {"amoand", 12}, {"amoor", 8}, {"amomin", 16},
		            {"amomax", 20}, {"amominu", 24}, {"amomaxu", 28}};
		for (auto &a : amos)
			amo(a.n, F_AMO, a.f5);
		for (uint32_t d = 0; d < 2; d++) {
			const std::string s = d ? ".d" : ".s";
			static const struct {
				const char *n;
				Form f;
				uint32_t f7, f3;
				bool rm;
			} fp[] = {
				{"fadd", F_FP3, 0, 7, true}, {"fsub", F_FP3, 4, 7, true}, {"fmul", F_FP3, 8, 7, true}, {"fdiv", F_FP3, 12, 7, true},
				{"fsgnj", F_FP3, 16, 0, false}, {"fsgnjn", F_FP3, 16, 1, false}, {"fsgnjx", F_FP3, 16, 2, false},
				{"fmin", F_FP3, 20, 0, false}, {"fmax", F_FP3, 20, 1, false}, {"fsqrt", F_FP2, 44, 7, true},
				{"fmv", F_FSAME, 16, 0, false}, {"fneg", F_FSAME, 16, 1, false}, {"fabs", F_FSAME, 16, 2, false},
				{"feq", F_FPCMP, 80, 2, false}, {"flt", F_FPCMP, 80, 1, false}, {"fle", F_FPCMP, 80, 0, false},
				{"fgt", F_FPCMPSWAP, 80, 1, false}, {"fge", F_FPCMPSWAP, 80, 0, false}, {"fclass", F_X_F, 112, 1, false},
			};
			for (auto &x : fp)
				t[x.n + s] = {x.f, r(x.f7 | d, x.f3, 0x53), 0, 0, x.rm};
			static const char *fma[] = {"fmadd", "fmsub", "fnmsub", "fnmadd"};
			for (uint32_t i = 0; i < 4; i++)
				t[fma[i] + s] = {F_FMA, r(d, 7, 0x43 | i << 2), 0, 0, true};
			static const char *ints[] = {"w", "wu", "l", "lu"};
			for (uint32_t i = 0; i < 4; i++) {
				t[std::string("fcvt.") + ints[i] + s] = {F_CVT, r(96 | d, 7, 0x53) | i << 20, 1, 0, true};
				t["fcvt" + s + "." + ints[i]] = {F_CVT, r(104 | d, d && i < 2 ? 0 : 7, 0x53) | i << 20, 2, 0, !(d && i < 2)};
			}
		}
		t["fcvt.s.d"] = {F_CVT, r(32, 7, 0x53) | 1 << 20, 3, 0, true};
		t["fcvt.d.s"] = {F_CVT, r(33, 0, 0x53), 3, 0, false};
		t["fmv.x.w"] = {F_X_F, r(112, 0, 0x53)};
		t["fmv.x.d"] = {F_X_F, r(113, 0, 0x53)};
		t["fmv.w.x"] = {F_F_X, r(120, 0, 0x53)};
		t["fmv.d.x"] = {F_F_X, r(121, 0, 0x53)};
	}
};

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

struct Encoder {
	Asm &as;
	std::string_view name;

	[[noreturn]] void bad() { refuse("operands not supported: " + std::string(name)); }
	void comma() { as.expect(','); }

	bool try_reg(uint32_t &r, bool fp = false) {
		as.ws();
		const char *p = as.p;
		int k = fp ? fpr(as.name()) : gpr(as.name());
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
	int64_t imm(int64_t lo, int64_t hi) {
		int64_t v = as.constant();
		if (v < lo || v > hi)
			refuse("immediate out of range");
		return v;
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
		const uint32_t c = as.rvc ? riscv_compress(v, name) : 0;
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
	static uint32_t i(int64_t v) { return (uint32_t)v << 20; }
	static uint32_t s(int64_t v) { return ((uint32_t)v >> 5 & 0x7f) << 25 | ((uint32_t)v & 31) << 7; }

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
			return word(insn | base << 15 | (store ? s(v.c) : i(v.c)));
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

	void load_constant(uint32_t rd, int64_t v) {
		int64_t low = ((v & 0xfff) ^ 0x800) - 0x800;
		int64_t up = (int64_t)((uint64_t)v - (uint64_t)low);
		if (v != (int32_t)v) {
			int shift = 12;
			while (!(up >> shift & 1))
				shift++;
			load_constant(rd, up >> shift);
			word(0x1013 | rd << 7 | rd << 15 | (uint32_t)shift << 20);
			if (low)
				word(0x13 | rd << 7 | rd << 15 | i(low));
			return;
		}
		uint32_t from = 0;
		if (up) {
			word(0x37 | rd << 7 | ((uint32_t)up & 0xfffff000));
			from = rd;
		}
		if (low || !from)
			word(0x1b | rd << 7 | from << 15 | i(low));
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

	uint32_t rounding(uint32_t op) {
		if (!as.eat(','))
			return op;
		as.ws();
		static const char *modes[] = {"rne", "rtz", "rdn", "rup", "rmm", "", "", "dyn"};
		std::string_view n = as.name();
		for (uint32_t m = 0; m < 8; m++)
			if (!n.empty() && n == modes[m])
				return (op & ~0x7000u) | m << 12;
		bad();
	}

	uint32_t csr() {
		as.names_csr = true;
		as.ws();
		if (*as.p >= '0' && *as.p <= '9')
			return i(imm(0, 4095));
		std::string_view n = as.name();
		static const struct {
			const char *n;
			uint32_t v;
		} names[] = {{"fflags", 1}, {"frm", 2}, {"fcsr", 3}, {"cycle", 0xc00}, {"time", 0xc01}, {"instret", 0xc02}};
		for (auto &c : names)
			if (n == c.n)
				return c.v << 20;
		refuse("CSR not supported: " + std::string(n));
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

	void run(const Insn &x) {
		uint32_t op = x.op, rd, a;
		switch (x.form) {
		case F_FIXED: return word(op);
		case F_R:
			rd = reg() << 7;
			a = next() << 15;
			comma();
			if (uint32_t b; try_reg(b)) {
				if (name == "add" && as.eat(',')) {
					Value v;
					uint8_t type;
					if (!modifier('R', v, type) || b != 4)
						bad();
					return field(op | rd | a | b << 20, type, v);
				}
				return word(op | rd | a | b << 20);
			}
			if (!x.imm_op)
				bad();
			op = x.imm_op;
			if (x.size)
				return word(op | rd | a | i(imm(0, (1 << x.size) - 1)));
			return immediate(op | rd | a);
		case F_I:
			rd = reg() << 7;
			a = next() << 15;
			comma();
			return immediate(op | rd | a);
		case F_SH:
			rd = reg() << 7;
			a = next() << 15;
			comma();
			return word(op | rd | a | i(imm(0, (1 << x.size) - 1)));
		case F_MONADIC:
			rd = reg() << 7;
			return word(op | rd | next() << 15);
		case F_RS2:
			rd = reg() << 7;
			return word(op | rd | next() << 20);
		case F_SWAPPED:
			rd = reg() << 7;
			a = next() << 20;
			return word(op | rd | a | next() << 15);
		case F_EXTEND:
			rd = reg();
			a = next();
			word(0x1013 | rd << 7 | a << 15 | (uint32_t)x.size << 20);
			return word(op | rd << 7 | rd << 15 | (uint32_t)x.size << 20);
		case F_LOAD:
		case F_FLOAD:
			rd = reg(x.form == F_FLOAD);
			comma();
			return memory(op, rd, false, x.form == F_FLOAD);
		case F_STORE:
		case F_FSTORE:
			rd = reg(x.form == F_FSTORE);
			comma();
			return memory(op, rd, true, x.form == F_FSTORE);
		case F_BR:
		case F_BRSWAP: {
			const bool swap = x.form == F_BRSWAP;
			a = reg() << (swap ? 20 : 15);
			a |= next() << (swap ? 15 : 20);
			comma();
			return branch(op | a);
		}
		case F_BRZ:
		case F_ZBR:
			a = reg() << (x.form == F_BRZ ? 15 : 20);
			comma();
			return branch(op | a);
		case F_U: {
			rd = reg() << 7;
			comma();
			Value v;
			uint8_t type;
			if (modifier('U', v, type)) {
				if ((type == V_HI20 || type == V_TPREL_HI) != (op == 0x37))
					bad();
				return field(op | rd, type, v);
			}
			return word(op | rd | (uint32_t)imm(0, 0xfffff) << 12);
		}
		case F_LI: {
			rd = reg();
			comma();
			int64_t v = as.constant();
			if (v >= -2048 && v <= 2047)
				return word(0x13 | rd << 7 | i(v));
			return load_constant(rd, v);
		}
		case F_LLA:
		case F_LGA: {
			rd = reg();
			if (!rd)
				bad();
			comma();
			Value l = high(rd, symbol(), x.form == F_LGA ? V_GOT_HI : V_PCREL_HI);
			return field((x.form == F_LGA ? 0x3003 : 0x13) | rd << 7 | rd << 15, V_PCREL_LO_I, l);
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
		case F_JR: return word(op | reg() << 15);
		case F_JALR: {
			rd = reg();
			if (!as.eat(','))
				return word(op | 1 << 7 | rd << 15);
			name = {}; // GNU as compresses the form above only
			if (try_reg(a)) {
				int64_t v = as.eat(',') ? imm(-2048, 2047) : 0;
				return word(op | rd << 7 | a << 15 | i(v));
			}
			int64_t v = as.constant();
			return word(op | rd << 7 | i(v) | address_register(v));
		}
		case F_FENCE: {
			if (as.at_end())
				return word(0x0ff0000f);
			auto set = [&]() {
				uint32_t v = 0;
				const char *all = "iorw";
				for (char c : as.name()) {
					while (*all && *all != c)
						all++;
					if (!*all)
						bad();
					v |= 8u >> (strchr("iorw", c) - "iorw");
					all++;
				}
				if (!v)
					bad();
				return v;
			};
			uint32_t p = set();
			comma();
			return word(op | p << 24 | set() << 20);
		}
		case F_CSRR:
			rd = reg() << 7;
			comma();
			return word(op | rd | csr());
		case F_RDCSR: return word(op | reg() << 7);
		case F_CSRW:
			a = csr();
			return word(op | a | next() << 15);
		case F_CSR3:
			rd = reg() << 7;
			comma();
			a = csr();
			return word(op | rd | a | next() << 15);
		case F_CSRI:
			rd = reg() << 7;
			comma();
			a = csr();
			comma();
			return word(op | rd | a | (uint32_t)imm(0, 31) << 15);
		case F_FP3:
			rd = reg(true) << 7;
			a = next(true) << 15;
			a |= next(true) << 20;
			return word((x.rm ? rounding(op) : op) | rd | a);
		case F_FP2:
			rd = reg(true) << 7;
			a = next(true) << 15;
			return word(rounding(op) | rd | a);
		case F_FSAME:
			rd = reg(true) << 7;
			a = next(true);
			return word(op | rd | a << 15 | a << 20);
		case F_FPCMP:
		case F_FPCMPSWAP: {
			const bool swap = x.form == F_FPCMPSWAP;
			rd = reg() << 7;
			a = next(true) << (swap ? 20 : 15);
			return word(op | rd | a | next(true) << (swap ? 15 : 20));
		}
		case F_FMA:
			rd = reg(true) << 7;
			a = next(true) << 15;
			a |= next(true) << 20;
			a |= next(true) << 27;
			return word(rounding(op) | rd | a);
		case F_X_F:
			rd = reg() << 7;
			return word(op | rd | next(true) << 15);
		case F_F_X:
			rd = reg(true) << 7;
			return word(op | rd | next() << 15);
		case F_CVT: // size 1: to an integer, 2: from one, 3: between the two kinds
			rd = reg(x.size != 1) << 7;
			a = next(x.size != 2) << 15;
			return word((x.rm ? rounding(op) : op) | rd | a);
		case F_LR:
			rd = reg() << 7;
			comma();
			return word(op | rd | address());
		case F_AMO:
			rd = reg() << 7;
			a = next() << 20;
			comma();
			return word(op | rd | a | address());
		default: bad();
		}
	}

	void immediate(uint32_t op) { // of an instruction like addi
		Value v;
		uint8_t type;
		if (modifier('I', v, type))
			return field(op, type, v);
		word(op | i(imm(-2048, 2047)));
	}
};

} // namespace

void Asm::riscv_instruction(std::string_view n) {
	static const Table table;
	auto it = table.t.find(std::string(n));
	if (it == table.t.end())
		refuse("instruction not supported: " + std::string(n));
	Encoder{*this, n}.run(it->second);
}
