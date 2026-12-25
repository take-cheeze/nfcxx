// riscv64 instructions as values, with GNU as's encodings, macros included. Two ways in: riscv64.cpp reads text into Encoder, and a program
// that generates code gives encode() below the operands, for the instruction's bytes. Nothing but base.h is needed.
#pragma once
#include "base.h"
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace qbeas::riscv64 {

// a distance in its place in a branch, in a jal
inline uint32_t branch_field(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 12 & 1) << 31 | (v >> 5 & 63) << 25 | (v >> 1 & 15) << 8 | (v >> 11 & 1) << 7;
}
inline uint32_t jal_field(int64_t x) {
	uint32_t v = (uint32_t)x;
	return (v >> 20 & 1) << 31 | (v >> 1 & 0x3ff) << 21 | (v >> 11 & 1) << 20 | (v >> 12 & 0xff) << 12;
}

// The compressed form of W, which NAME wrote, or 0
inline uint32_t compress(uint32_t w, std::string_view name) {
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

enum Form : uint8_t {
	F_R, F_I, F_SH, F_LOAD, F_STORE, F_FLOAD, F_FSTORE, F_BR, F_BRSWAP, F_BRZ, F_ZBR, F_U, F_FIXED,
	F_MONADIC, // rd, rs: `op` has the rest, its bits in rs1
	F_SWAPPED, // rd, rs2, rs1
	F_RS2,     // rd, rs2 (rs1 is x0)
	F_EXTEND,  // two shifts by `size`
	F_FP3, F_FP2, F_FPR, F_FPCMP, F_FPCMPSWAP, F_FMA, F_FSAME, F_X_F, F_F_X, F_CVT, F_AMO, F_LR,
	F_LI, F_LLA, F_LGA, F_LATLSIE, F_CALL, F_TAIL, F_J, F_JAL, F_JR, F_JALR, F_FENCE, F_CSRR, F_CSRW, F_CSR3, F_CSRI, F_RDCSR,
	// vectors (all forms from here on)
	F_VSET, F_VSETI, F_VLOAD, F_VSTRIDE, // vsetvli, vsetivli; (REG), with a stride
	F_VV, F_VX, F_VF, F_VI, F_VU,        // vd, vs2, and vs1, a register, or a number (VU: without its sign)
	F_VUN, F_VV0,                        // vd, vs2; vd
	F_VMERGE,                            // F_VV and so on by `size`, and v0
	F_VMV,                               // vd, and a source by `size`
	F_VXS,                               // a scalar register and vs2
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

	// The vector instructions: NAME.FORMS, funct6, and the forms: v, x, f, i or u (vs1, a register, a number); w: the first source is wide
	void vectors() {
		const uint32_t opv = 0x57, vm = 1u << 25;
		t["vsetvli"] = {F_VSET, opv | 7 << 12};
		t["vsetivli"] = {F_VSETI, opv | 7 << 12 | 3u << 30};
		for (uint32_t k = 0; k < 4; k++) {
			const std::string bits = std::to_string(8 << k) + ".v";
			const uint32_t width = (k ? 4 + k : 0) << 12 | vm;
			t["vle" + bits] = {F_VLOAD, 0x07 | width};
			t["vse" + bits] = {F_VLOAD, 0x27 | width};
			t["vlse" + bits] = {F_VSTRIDE, 0x07 | width | 2u << 26};
			t["vsse" + bits] = {F_VSTRIDE, 0x27 | width | 2u << 26};
		}
		static const struct {
			const char *n;
			uint32_t f6;
			const char *forms;
		} ops[] = {
			{"vadd.v", 0, "vxi"}, {"vsub.v", 2, "vx"}, {"vrsub.v", 3, "xi"}, {"vminu.v", 4, "vx"}, {"vmin.v", 5, "vx"}, {"vmaxu.v", 6, "vx"},
			{"vmax.v", 7, "vx"}, {"vand.v", 9, "vxi"}, {"vor.v", 10, "vxi"}, {"vxor.v", 11, "vxi"}, {"vrgather.v", 12, "vxu"},
			{"vslideup.v", 14, "xu"}, {"vslidedown.v", 15, "xu"}, {"vmseq.v", 24, "vxi"}, {"vmsne.v", 25, "vxi"}, {"vmsltu.v", 26, "vx"},
			{"vmslt.v", 27, "vx"}, {"vmsleu.v", 28, "vxi"}, {"vmsle.v", 29, "vxi"}, {"vmsgtu.v", 30, "xi"}, {"vmsgt.v", 31, "xi"},
			{"vsll.v", 37, "vxu"}, {"vsrl.v", 40, "vxu"}, {"vsra.v", 41, "vxu"}, {"vnsrl.w", 44, "vxu"}, {"vnsra.w", 45, "vxu"},
			{"vfadd.v", 0, "Vf"}, {"vfsub.v", 2, "Vf"}, {"vfmin.v", 4, "Vf"}, {"vfmax.v", 6, "Vf"}, {"vfdiv.v", 32, "Vf"}, {"vfmul.v", 36, "Vf"},
			{"vmfeq.v", 24, "Vf"}, {"vmfle.v", 25, "Vf"}, {"vmflt.v", 27, "Vf"}, {"vmfne.v", 28, "Vf"}, {"vmul.v", 37, "MX"},
			{"vmand.m", 25, "m"}, {"vmor.m", 26, "m"}, {"vmxor.m", 27, "m"},
		};
		for (auto &x : ops)
			for (const char *f = x.forms; *f; f++) {
				const char c = *f;
				const uint32_t f3 = c == 'v' ? 0 : c == 'V' ? 1 : c == 'M' || c == 'm' ? 2 : c == 'i' || c == 'u' ? 3 : c == 'x' ? 4 : c == 'f' ? 5 : 6;
				const Form form = c == 'x' || c == 'X' ? F_VX : c == 'f' ? F_VF : c == 'i' ? F_VI : c == 'u' ? F_VU : F_VV;
				t[std::string(x.n) + (c == 'u' ? 'i' : c == 'V' || c == 'M' ? 'v' : c == 'X' ? 'x' : c)] = {form, opv | vm | x.f6 << 26 | f3 << 12, (uint8_t)(c == 'm')};
			}
		static const struct {
			const char *n;
			uint32_t f6, f3, a;
		} one[] = {
			{"vzext.vf8", 18, 2, 2}, {"vsext.vf8", 18, 2, 3}, {"vzext.vf4", 18, 2, 4}, {"vsext.vf4", 18, 2, 5}, {"vzext.vf2", 18, 2, 6},
			{"vsext.vf2", 18, 2, 7}, {"vfcvt.xu.f.v", 18, 1, 0}, {"vfcvt.x.f.v", 18, 1, 1}, {"vfcvt.f.xu.v", 18, 1, 2}, {"vfcvt.f.x.v", 18, 1, 3},
			{"vfcvt.rtz.xu.f.v", 18, 1, 6}, {"vfcvt.rtz.x.f.v", 18, 1, 7}, {"vfwcvt.f.xu.v", 18, 1, 10}, {"vfwcvt.f.x.v", 18, 1, 11},
			{"vfwcvt.f.f.v", 18, 1, 12}, {"vfwcvt.rtz.xu.f.v", 18, 1, 14}, {"vfwcvt.rtz.x.f.v", 18, 1, 15}, {"vfncvt.f.xu.w", 18, 1, 18},
			{"vfncvt.f.x.w", 18, 1, 19}, {"vfncvt.f.f.w", 18, 1, 20}, {"vfncvt.rtz.xu.f.w", 18, 1, 22}, {"vfncvt.rtz.x.f.w", 18, 1, 23},
			{"vfsqrt.v", 19, 1, 0},
		};
		for (auto &x : one)
			t[x.n] = {F_VUN, opv | vm | x.f6 << 26 | x.f3 << 12 | x.a << 15};
		t["vid.v"] = {F_VV0, opv | vm | 20u << 26 | 2 << 12 | 17 << 15};
		t["vmv1r.v"] = {F_VUN, opv | vm | 39u << 26 | 3 << 12, 1};
		const uint32_t move = opv | 23u << 26;
		t["vmerge.vvm"] = {F_VMERGE, move, F_VV};
		t["vmerge.vxm"] = {F_VMERGE, move | 4 << 12, F_VX};
		t["vmerge.vim"] = {F_VMERGE, move | 3 << 12, F_VI};
		t["vfmerge.vfm"] = {F_VMERGE, move | 5 << 12, F_VF};
		t["vmv.v.v"] = {F_VMV, move | vm, F_VV};
		t["vmv.v.x"] = {F_VMV, move | vm | 4 << 12, F_VX};
		t["vmv.v.i"] = {F_VMV, move | vm | 3 << 12, F_VI};
		t["vfmv.v.f"] = {F_VMV, move | vm | 5 << 12, F_VF};
		t["vmv.s.x"] = {F_VMV, opv | vm | 16u << 26 | 6 << 12, F_VX};
		t["vfmv.s.f"] = {F_VMV, opv | vm | 16u << 26 | 5 << 12, F_VF};
		t["vmv.x.s"] = {F_VXS, opv | vm | 16u << 26 | 2 << 12, 0};
		t["vfmv.f.s"] = {F_VXS, opv | vm | 16u << 26 | 1 << 12, 1};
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
			{"li", F_LI, 0, 0}, {"lla", F_LLA, 0, 0}, {"lga", F_LGA, 0, 0}, {"la.tls.ie", F_LATLSIE, 0, 0}, {"call", F_CALL, 0, 0}, {"tail", F_TAIL, 0, 0},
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
		vectors();
		t["fmv.x.w"] = {F_X_F, r(112, 0, 0x53)};
		t["fmv.x.d"] = {F_X_F, r(113, 0, 0x53)};
		t["fmv.w.x"] = {F_F_X, r(120, 0, 0x53)};
		t["fmv.d.x"] = {F_F_X, r(121, 0, 0x53)};
	}
};

inline const Table &table() {
	static const Table t;
	return t;
}

// The forms. IN is where the operands come from, one after another, and where the instructions go: Text (riscv64.cpp), Values.
template <class In> struct Encoder {
	In &in;

	Encoder(In &in) : in(in) {}

	uint32_t reg(int kind = 0) { // 1: of floats, 2: of vectors
		uint32_t r;
		if (!in.try_reg(r, kind))
			in.bad();
		return r;
	}
	uint32_t next(int kind = 0) {
		in.comma();
		return reg(kind);
	}
	static int64_t range(int64_t v, int64_t lo, int64_t hi) {
		if (v < lo || v > hi)
			refuse("immediate out of range");
		return v;
	}
	int64_t imm(int64_t lo, int64_t hi) { return range(in.constant(), lo, hi); }
	static uint32_t i(int64_t v) { return (uint32_t)v << 20; }
	static uint32_t s(int64_t v) { return ((uint32_t)v >> 5 & 0x7f) << 25 | ((uint32_t)v & 31) << 7; }
	void word(uint32_t v) { in.word(v); }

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

	uint32_t rounding(uint32_t op) {
		if (!in.more())
			return op;
		static const char *modes[] = {"rne", "rtz", "rdn", "rup", "rmm", "", "", "dyn"};
		std::string_view n = in.word_name();
		for (uint32_t m = 0; m < 8; m++)
			if (!n.empty() && n == modes[m])
				return (op & ~0x7000u) | m << 12;
		in.bad();
	}

	uint32_t csr() { return in.csr_number() << 20; }
	static uint32_t csr_named(std::string_view n) {
		static const struct {
			const char *n;
			uint32_t v;
		} names[] = {{"fflags", 1}, {"frm", 2}, {"fcsr", 3}, {"cycle", 0xc00}, {"time", 0xc01}, {"instret", 0xc02}};
		for (auto &c : names)
			if (n == c.n)
				return c.v;
		refuse("CSR not supported: " + std::string(n));
	}

	// the last source of a vector instruction, in its field; v0.t behind it
	uint32_t source(uint8_t form) {
		in.comma();
		if (form == F_VI)
			return ((uint32_t)imm(-16, 15) & 31) << 15;
		if (form == F_VU)
			return (uint32_t)imm(0, 31) << 15;
		return reg(form == F_VV ? 2 : form == F_VF ? 1 : 0) << 15;
	}
	uint32_t masked(uint32_t op) {
		if (!in.more())
			return op;
		if (in.word_name() != "v0.t")
			in.bad();
		return op & ~(1u << 25);
	}
	uint32_t vtype() { // e32, m1, ta, ma
		uint32_t v = 8;
		static const struct {
			const char *n;
			uint32_t v;
		} sizes[] = {{"e8", 0}, {"e16", 1}, {"e32", 2}, {"e64", 3}}, groups[] = {{"m1", 0}, {"m2", 1}, {"m4", 2}, {"m8", 3}, {"mf8", 5}, {"mf4", 6}, {"mf2", 7}};
		in.comma();
		std::string_view n = in.word_name();
		for (auto &x : sizes)
			if (n == x.n)
				v = x.v << 3 | 0x100;
		in.comma();
		n = in.word_name();
		bool known = false;
		for (auto &x : groups)
			if (n == x.n)
				v |= x.v, known = true;
		in.comma();
		n = in.word_name();
		known &= n == "ta" || n == "tu";
		v |= (n == "ta") << 6;
		in.comma();
		n = in.word_name();
		known &= n == "ma" || n == "mu";
		v |= (n == "ma") << 7;
		if (!known || !(v & 0x100))
			in.bad();
		return (v & 0xff) << 20;
	}

	void run(const Insn &x) {
		uint32_t op = x.op, rd, a;
		switch (x.form) {
		case F_FIXED: return word(op);
		case F_R:
			rd = reg() << 7;
			a = next() << 15;
			in.comma();
			if (uint32_t b; in.try_reg(b)) {
				if (in.name == "add" && in.more()) {
					Value v;
					uint8_t type;
					if (!in.modifier('R', v, type) || b != 4)
						in.bad();
					return in.field(op | rd | a | b << 20, type, v);
				}
				return word(op | rd | a | b << 20);
			}
			if (!x.imm_op)
				in.bad();
			op = x.imm_op;
			if (x.size)
				return word(op | rd | a | i(imm(0, (1 << x.size) - 1)));
			return immediate(op | rd | a);
		case F_I:
			rd = reg() << 7;
			a = next() << 15;
			in.comma();
			return immediate(op | rd | a);
		case F_SH:
			rd = reg() << 7;
			a = next() << 15;
			in.comma();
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
			in.comma();
			return in.memory(op, rd, false, x.form == F_FLOAD);
		case F_STORE:
		case F_FSTORE:
			rd = reg(x.form == F_FSTORE);
			in.comma();
			return in.memory(op, rd, true, x.form == F_FSTORE);
		case F_BR:
		case F_BRSWAP: {
			const bool swap = x.form == F_BRSWAP;
			a = reg() << (swap ? 20 : 15);
			a |= next() << (swap ? 15 : 20);
			in.comma();
			return in.branch(op | a);
		}
		case F_BRZ:
		case F_ZBR:
			a = reg() << (x.form == F_BRZ ? 15 : 20);
			in.comma();
			return in.branch(op | a);
		case F_U: {
			rd = reg() << 7;
			in.comma();
			Value v;
			uint8_t type;
			if (in.modifier('U', v, type)) {
				if ((type == V_HI20 || type == V_TPREL_HI) != (op == 0x37))
					in.bad();
				return in.field(op | rd, type, v);
			}
			return word(op | rd | (uint32_t)imm(0, 0xfffff) << 12);
		}
		case F_LI: {
			rd = reg();
			in.comma();
			int64_t v = in.constant();
			if (v >= -2048 && v <= 2047)
				return word(0x13 | rd << 7 | i(v));
			return load_constant(rd, v);
		}
		case F_LLA:
		case F_LGA:
		case F_LATLSIE:
		case F_CALL:
		case F_TAIL:
		case F_J:
		case F_JAL: return in.symbolic(x);
		case F_JR: return word(op | reg() << 15);
		case F_JALR: {
			rd = reg();
			if (!in.more())
				return word(op | 1 << 7 | rd << 15);
			in.name = {}; // GNU as compresses the form above only
			if (in.try_reg(a)) {
				int64_t v = in.more() ? imm(-2048, 2047) : 0;
				return word(op | rd << 7 | a << 15 | i(v));
			}
			int64_t v;
			a = in.offset_register(v);
			return word(op | rd << 7 | i(range(v, -2048, 2047)) | a);
		}
		case F_FENCE: {
			if (in.none())
				return word(0x0ff0000f);
			auto set = [&]() {
				uint32_t v = 0;
				const char *all = "iorw";
				for (char c : in.word_name()) {
					while (*all && *all != c)
						all++;
					if (!*all)
						in.bad();
					v |= 8u >> (strchr("iorw", c) - "iorw");
					all++;
				}
				if (!v)
					in.bad();
				return v;
			};
			uint32_t p = set();
			in.comma();
			return word(op | p << 24 | set() << 20);
		}
		case F_CSRR:
			rd = reg() << 7;
			in.comma();
			return word(op | rd | csr());
		case F_RDCSR: return word(op | reg() << 7);
		case F_CSRW:
			a = csr();
			return word(op | a | next() << 15);
		case F_CSR3:
			rd = reg() << 7;
			in.comma();
			a = csr();
			return word(op | rd | a | next() << 15);
		case F_CSRI:
			rd = reg() << 7;
			in.comma();
			a = csr();
			in.comma();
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
			in.comma();
			return word(op | rd | in.address());
		case F_AMO:
			rd = reg() << 7;
			a = next() << 20;
			in.comma();
			return word(op | rd | a | in.address());
		case F_VSET:
			rd = reg() << 7;
			a = next() << 15;
			return word(op | rd | a | vtype());
		case F_VSETI:
			rd = reg() << 7;
			in.comma();
			a = (uint32_t)imm(0, 31) << 15;
			return word(op | rd | a | vtype());
		case F_VLOAD:
		case F_VSTRIDE:
			rd = reg(2) << 7;
			in.comma();
			a = in.address();
			if (x.form == F_VSTRIDE)
				a |= next() << 20;
			return word(masked(op) | rd | a);
		case F_VV:
		case F_VX:
		case F_VF:
		case F_VI:
		case F_VU:
			rd = reg(2) << 7;
			rd |= next(2) << 20;
			a = source(x.form);
			return word((x.size ? op : masked(op)) | rd | a);
		case F_VUN:
			rd = reg(2) << 7;
			a = next(2) << 20;
			return word((x.size ? op : masked(op)) | rd | a);
		case F_VV0:
			rd = reg(2) << 7;
			return word(masked(op) | rd);
		case F_VMERGE:
			rd = reg(2) << 7;
			rd |= next(2) << 20;
			a = source(x.size);
			if (next(2))
				in.bad();
			return word(op | rd | a);
		case F_VMV:
			rd = reg(2) << 7;
			return word(op | rd | source(x.size));
		case F_VXS:
			rd = reg(x.size) << 7;
			return word(op | rd | next(2) << 20);
		default: in.bad();
		}
	}

	void immediate(uint32_t op) { // of an instruction like addi
		Value v;
		uint8_t type;
		if (in.modifier('I', v, type))
			return in.field(op, type, v);
		word(op | i(imm(-2048, 2047)));
	}
};

// ---- without text ----

enum Kind : uint8_t { REG, FREG, IMM, MEM, NAME, VREG };
struct Op {
	Kind k = IMM;
	uint8_t r = 0;
	int64_t v = 0;
	std::string_view name;
};
inline Op any(Kind k, int r, int64_t v = 0) {
	if (r < 0 || r > 31)
		refuse("no such register");
	Op o;
	o.k = k;
	o.r = (uint8_t)r;
	o.v = v;
	return o;
}
inline Op x(int r) { return any(REG, r); }
inline Op f(int r) { return any(FREG, r); }
inline Op v(int r) { return any(VREG, r); }
inline Op mem(int base, int64_t offset = 0) { return any(MEM, base, offset); } // 8(sp) is mem(2, 8)
inline Op imm(int64_t v) { return any(IMM, 0, v); }
inline Op name(std::string_view n) { // a rounding mode, a fence's set, a CSR, vsetvli's "e32", the mask "v0.t"; N must live on
	Op o;
	o.k = NAME;
	o.name = n;
	return o;
}

struct Mnemonic { // looked up once; NAME must live on
	std::string_view name;
	const Insn *insn;
	Mnemonic(std::string_view n) : name(n) {
		auto it = table().t.find(std::string(n));
		if (it == table().t.end())
			refuse("instruction not supported: " + std::string(n));
		insn = &it->second;
	}
	Mnemonic(const char *n) : Mnemonic(std::string_view(n)) {}
};

struct Values { // an Encoder's IN
	std::vector<uint8_t> &b;
	std::string_view name;
	const Op *o;
	size_t count;
	bool rvc;
	size_t at = 0, used = 0;

	[[noreturn]] void bad() { refuse("operands not supported: " + std::string(name)); }
	const Op &op(Kind k) {
		if (at >= count || o[at].k != k)
			bad();
		used = at + 1;
		return o[at];
	}
	bool more() {
		if (at + 1 >= count)
			return false;
		at++;
		return true;
	}
	void comma() {
		if (!more())
			bad();
	}
	bool none() { return !count; }
	bool try_reg(uint32_t &r, int kind = 0) {
		if (at >= count || o[at].k != (kind == 2 ? VREG : kind ? FREG : REG))
			return false;
		r = o[at].r;
		used = at + 1;
		return true;
	}
	int64_t constant() { return op(IMM).v; }
	std::string_view word_name() { return op(NAME).name; }
	uint32_t csr_number() {
		return at < count && o[at].k == IMM ? (uint32_t)Encoder<Values>::range(constant(), 0, 4095) : Encoder<Values>::csr_named(word_name());
	}
	uint32_t offset_register(int64_t &v) {
		const Op &m = op(MEM);
		v = m.v;
		return (uint32_t)m.r << 15;
	}
	uint32_t address() {
		int64_t v;
		const uint32_t r = offset_register(v);
		if (v)
			bad();
		return r;
	}
	bool modifier(char, Value &, uint8_t &) { return false; }
	void field(uint32_t, uint8_t, const Value &) { bad(); }

	void word(uint32_t v) {
		const uint32_t c = rvc ? compress(v, name) : 0;
		emit(c ? c : v, c ? 2 : 4);
	}
	void emit(uint32_t v, int size) {
		for (int i = 0; i < size; i++)
			b.push_back((uint8_t)(v >> (8 * i)));
	}
	void memory(uint32_t insn, uint32_t r, bool store, bool) {
		int64_t v;
		const uint32_t base = offset_register(v);
		if (v < -2048 || v > 2047)
			refuse("offset out of range");
		word(insn | base | (store ? r << 20 | Encoder<Values>::s(v) : r << 7 | Encoder<Values>::i(v)));
	}
	int64_t distance(int bits) {
		const int64_t v = constant();
		if (v & 1 || v < -((int64_t)1 << bits) || v >= (int64_t)1 << bits)
			refuse("branch out of range");
		return v;
	}
	void branch(uint32_t insn) { emit(insn | branch_field(distance(12)), 4); }
	void symbolic(const Insn &x) {
		uint32_t rd = x.form == F_JAL;
		if (x.form != F_J && x.form != F_JAL)
			refuse("a symbol");
		if (x.form == F_JAL && try_reg(rd))
			comma();
		emit(x.op | rd << 7 | jal_field(distance(20)), 4);
	}
};

// Adds the instruction (a macro: its instructions) to B, compressed where GNU as does with RVC. The operands are in the order of the text. A branch,
// j and jal end in the distance in bytes from the instruction, imm(-8), and always take 4 bytes, so that it can be filled in later. A form
// there is no encoding for throws a Refusal, and B is as it was.
template <class Operands = std::initializer_list<Op>>
inline void encode(std::vector<uint8_t> &b, const Mnemonic &m, const Operands &operands = {}, bool rvc = false) {
	const size_t before = b.size();
	Values in{b, m.name, std::data(operands), operands.size(), rvc};
	try {
		Encoder<Values>(in).run(*m.insn);
		if (in.used != in.count)
			in.bad();
	} catch (const Refusal &) {
		b.resize(before);
		throw;
	}
}

} // namespace qbeas::riscv64
