// The CK803 instructions: operands, encodings and the choice between the 16 and 32 bit forms, as GNU as makes it.
#include "csky-as.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

enum class K {
	Fixed16, Fixed32, Rts, Alu, AddSub, Addc, Mov, Ext, Cmp, CmpSwap, CmpImm, Tst1, Mvcv, Rz32, ClrT, Rz3, RzRx, RzDup,
	ShiftImm, ShiftImm32, ShiftOimm, Bit, Btsti, Imm12, Ori, Movih, Movi, Bmaski, Bgeni, Not, Neg, Rsubi, Rotlc,
	Count1, Ins, BitField, Addi, Subi, Ld, LdIdx, Ldm, Ldq, Push, Jmp, Branch, Bez, Jbr, Jbt, Jbez, Jbsr, Jsri, Jmpi,
	Lrw, Grs, Psr, Mtcr, Mfcr, Sync, ImmAt,
	// DSP
	DspMac, DspRz, DspRx, Mulsw, Mvtc,
	// FPU: frz, frx, fry is 0_3, 16_19, 21_24
	F3, F2, Fx, Fxy, Fmfvr, Fmtvr, Fld, Fldr, Fldm, Fmovis, Flrws,
};

struct Op {
	K kind;
	uint32_t a = 0, b = 0; // the 16 and 32 bit opcodes, or the kind's own values
	int f = 0;
};

enum { COMMUTE = 1, NOTHREE = 2, DUP = 4, ONE = 8 };

const std::unordered_map<std::string, Op> &table() {
	static const std::unordered_map<std::string, Op> t = {
		{"bkpt", {K::Fixed16, 0x0000}}, {"setc", {K::Fixed16, 0x6400}}, {"clrc", {K::Fixed16, 0x6402}},
		{"nop", {K::Fixed16, 0x6c03}}, {"nie", {K::Fixed16, 0x1460}}, {"nir", {K::Fixed16, 0x1461}},
		{"ipush", {K::Fixed16, 0x1462}}, {"ipop", {K::Fixed16, 0x1463}},
		{"wsc", {K::Fixed32, 0xc0003c20}}, {"rte", {K::Fixed32, 0xc0004020, 2}}, {"rfi", {K::Fixed32, 0xc0004420, 2}},
		{"stop", {K::Fixed32, 0xc0004820}}, {"wait", {K::Fixed32, 0xc0004c20}}, {"doze", {K::Fixed32, 0xc0005020}},
		{"idly4", {K::Fixed32, 0xc0601c20}},
		{"rts", {K::Rts, 0x783c}},
		{"sync", {K::Sync, 0xc0000420}},
		{"trap", {K::ImmAt, 0xc0002020, 10, 3}}, {"sce", {K::ImmAt, 0xc0001820, 21, 15}},

		{"addu", {K::AddSub, 0x6000, 0xc4000020, COMMUTE}}, {"add", {K::AddSub, 0x6000, 0xc4000020, COMMUTE}},
		{"subu", {K::AddSub, 0x6002, 0xc4000080}}, {"sub", {K::AddSub, 0x6002, 0xc4000080}},
		{"addc", {K::Addc, 0x6001, 0xc4000040}},
		{"subc", {K::Alu, 0x6003, 0xc4000100}}, {"and", {K::Alu, 0x6800, 0xc4002020, COMMUTE}},
		{"andn", {K::Alu, 0x6801, 0xc4002040}}, {"or", {K::Alu, 0x6c00, 0xc4002420, COMMUTE}},
		{"xor", {K::Alu, 0x6c01, 0xc4002440, COMMUTE}}, {"nor", {K::Alu, 0x6c02, 0xc4002480, COMMUTE}},
		{"lsl", {K::Alu, 0x7000, 0xc4004020}}, {"lsr", {K::Alu, 0x7001, 0xc4004040}},
		{"asr", {K::Alu, 0x7002, 0xc4004080}}, {"rotl", {K::Alu, 0x7003, 0xc4004100}},
		{"mult", {K::Alu, 0x7c00, 0xc4008420, COMMUTE}}, {"mulsh", {K::Alu, 0x7c01, 0xc4009020, COMMUTE}},
		{"mul", {K::Alu, 0x7c00, 0, NOTHREE}}, {"muls.h", {K::Alu, 0x7c01, 0, NOTHREE}},
		{"mov", {K::Mov, 0x6c03, 0xc4004820}},
		{"zextb", {K::Ext, 0x7400, 0xc40054e0}}, {"zexth", {K::Ext, 0x7401, 0xc40055e0}},
		{"sextb", {K::Ext, 0x7402, 0xc40058e0}}, {"sexth", {K::Ext, 0x7403, 0xc40059e0}},
		{"revb", {K::Ext, 0x7802, 0xc4006080, NOTHREE}}, {"revh", {K::Ext, 0x7803, 0xc4006100, NOTHREE}},
		{"cmphs", {K::Cmp, 0x6400, 0xc4000420}}, {"cmplt", {K::Cmp, 0x6401, 0xc4000440}},
		{"cmpne", {K::Cmp, 0x6402, 0xc4000480}}, {"tst", {K::Cmp, 0x6802, 0xc4002080}},
		{"cmpls", {K::CmpSwap, 0x6400, 0xc4000420}}, {"cmpgt", {K::CmpSwap, 0x6401, 0xc4000440}},
		{"cmphsi", {K::CmpImm, 0x3800, 0xeb000000, 1}}, {"cmplti", {K::CmpImm, 0x3820, 0xeb200000, 1}},
		{"cmpnei", {K::CmpImm, 0x3840, 0xeb400000, 0}}, {"cmplei", {K::CmpImm, 0x3820, 0xeb200000, 0}},
		{"tstle", {K::Tst1, 0x3820, 0xeb200000}}, {"tstne", {K::Tst1, 0x3840, 0xeb400000}},
		{"tstnbz", {K::Tst1, 0x6803, 0xc4002100, 1}}, {"tstlt", {K::Tst1, 0, 0xc7e02880, 2}},
		{"mvcv", {K::Mvcv, 0x6403, 0xc4000600}}, {"mvc", {K::Rz32, 0, 0xc4000500}},
		{"clrf", {K::ClrT, 0, 0xc4002c20}}, {"clrt", {K::ClrT, 0, 0xc4002c40}},

		{"ixh", {K::Rz3, 0, 0xc4000820, DUP}}, {"ixw", {K::Rz3, 0, 0xc4000840, DUP}}, {"ixd", {K::Rz3, 0, 0xc4000880}},
		{"divu", {K::Rz3, 0, 0xc4008020, DUP}}, {"divs", {K::Rz3, 0, 0xc4008040, DUP}},
		{"mul.u32", {K::Rz3, 0, 0xf8008000}}, {"mul.s32", {K::Rz3, 0, 0xf8008200}},
		{"mula.u32", {K::Rz3, 0, 0xf8008080}}, {"mula.s32", {K::Rz3, 0, 0xf8008280}},
		{"mula.32.l", {K::Rz3, 0, 0xf8008440}}, {"mulall.s16.s", {K::Rz3, 0, 0xf80081a0}},
		{"rsub", {K::Rz3, 0, 0xc4000080, DUP | 16}},
		{"bgenr", {K::RzRx, 0, 0xc4005040}}, {"brev", {K::RzRx, 0, 0xc4006200, DUP}},
		{"abs", {K::RzRx, 0, 0xc4000200, DUP}}, {"ff0", {K::RzRx, 0, 0xc4007c20}},
		{"ff1", {K::RzRx, 0, 0xc4007c40, DUP}}, {"xtrb0", {K::RzRx, 0, 0xc4007020}},
		{"xtrb1", {K::RzRx, 0, 0xc4007040}}, {"xtrb2", {K::RzRx, 0, 0xc4007080}}, {"xtrb3", {K::RzRx, 0, 0xc4007100}},
		{"movf", {K::RzDup, 0, 0xc4000c20}}, {"movt", {K::RzDup, 0, 0xc4000c40}},

		{"lsli", {K::ShiftImm, 0x4000, 0xc4004820, DUP}}, {"lsri", {K::ShiftImm, 0x4800, 0xc4004840, DUP}},
		{"asri", {K::ShiftImm, 0x5000, 0xc4004880}},
		{"rotli", {K::ShiftImm32, 0, 0xc4004900, DUP}}, {"rotri", {K::ShiftImm32, 1, 0xc4004900, DUP}},
		{"rori", {K::ShiftImm32, 1, 0xc4004900, DUP}},
		{"lslc", {K::ShiftOimm, 1, 0xc4004c20}}, {"lsrc", {K::ShiftOimm, 1, 0xc4004c40}},
		{"asrc", {K::ShiftOimm, 0, 0xc4004c80, DUP}}, {"xsr", {K::ShiftOimm, 1, 0xc4004d00}},
		{"incf", {K::Count1, 0, 0xc4000c20, 0}}, {"inct", {K::Count1, 0, 0xc4000c40, 0}},
		{"decf", {K::Count1, 0, 0xc4000c80, 0}}, {"dect", {K::Count1, 0, 0xc4000d00, 0}},
		{"decgt", {K::Count1, 0, 0xc4001020, 1}}, {"declt", {K::Count1, 0, 0xc4001040, 1}},
		{"decne", {K::Count1, 0, 0xc4001080, 1}},

		{"bclri", {K::Bit, 0x3880, 0xc4002820}}, {"bseti", {K::Bit, 0x38a0, 0xc4002840}},
		{"btsti", {K::Btsti, 0x38c0, 0xc4002880}},
		{"andi", {K::Imm12, 0, 0xe4002000, DUP}}, {"andni", {K::Imm12, 0, 0xe4003000}},
		{"xori", {K::Imm12, 0, 0xe4004000}}, {"ori", {K::Ori, 0, 0xec000000}},
		{"movih", {K::Movih, 0, 0xea200000}}, {"movi", {K::Movi, 0x3000, 0xea000000}},
		{"bmaski", {K::Bmaski, 0x3000, 0xc4005020}}, {"bgeni", {K::Bgeni}},
		{"not", {K::Not}}, {"neg", {K::Neg}}, {"rsubi", {K::Rsubi}}, {"rotlc", {K::Rotlc}},
		{"ins", {K::Ins, 0, 0xc4005c00}}, {"zext", {K::BitField, 0, 0xc4005400}},
		{"sext", {K::BitField, 0, 0xc4005800}},
		{"addi", {K::Addi}}, {"subi", {K::Subi}},

		// a: 16 bit opcode, b: 32 bit opcode, f: log2 of the access size
		{"ld.b", {K::Ld, 0x8000, 0xd8000000, 0}}, {"ldb", {K::Ld, 0x8000, 0xd8000000, 0}},
		{"ld.h", {K::Ld, 0x8800, 0xd8001000, 1}}, {"ldh", {K::Ld, 0x8800, 0xd8001000, 1}},
		{"ld.w", {K::Ld, 0x9000, 0xd8002000, 2}}, {"ldw", {K::Ld, 0x9000, 0xd8002000, 2}},
		{"ld", {K::Ld, 0x9000, 0xd8002000, 2}},
		{"st.b", {K::Ld, 0xa000, 0xdc000000, 0}}, {"stb", {K::Ld, 0xa000, 0xdc000000, 0}},
		{"st.h", {K::Ld, 0xa800, 0xdc001000, 1}}, {"sth", {K::Ld, 0xa800, 0xdc001000, 1}},
		{"st.w", {K::Ld, 0xb000, 0xdc002000, 2}}, {"stw", {K::Ld, 0xb000, 0xdc002000, 2}},
		{"st", {K::Ld, 0xb000, 0xdc002000, 2}},
		{"ld.bs", {K::Ld, 0, 0xd8004000, 0}}, {"ldbs", {K::Ld, 0, 0xd8004000, 0}},
		{"ld.hs", {K::Ld, 0, 0xd8005000, 1}}, {"ldhs", {K::Ld, 0, 0xd8005000, 1}},
		{"ldr.b", {K::LdIdx, 0, 0xd0000000}}, {"ldr.bs", {K::LdIdx, 0, 0xd0001000}},
		{"ldr.h", {K::LdIdx, 0, 0xd0000400}}, {"ldr.hs", {K::LdIdx, 0, 0xd0001400}},
		{"ldr.w", {K::LdIdx, 0, 0xd0000800}}, {"str.b", {K::LdIdx, 0, 0xd4000000}},
		{"str.h", {K::LdIdx, 0, 0xd4000400}}, {"str.w", {K::LdIdx, 0, 0xd4000800}},
		{"ldm", {K::Ldm, 0, 0xd0001c20}}, {"stm", {K::Ldm, 0, 0xd4001c20}},
		{"ldq", {K::Ldq, 0, 0xd0801c23}}, {"stq", {K::Ldq, 0, 0xd4801c23}},
		{"push", {K::Push, 0x14c0, 0xebe00000, 0}}, {"pop", {K::Push, 0x1480, 0xebc00000, 2}},
		{"jmp", {K::Jmp, 0x7800, 0xe8c00000, 1}}, {"jsr", {K::Jmp, 0x7bc1, 0xe8e00000, 0}},

		{"br", {K::Branch, 0x0400, 0xe8000000, 1}}, {"bt", {K::Branch, 0x0800, 0xe8600000}},
		{"bf", {K::Branch, 0x0c00, 0xe8400000}}, {"bsr", {K::Branch, 0, 0xe0000000, 2}},
		{"bez", {K::Bez, 0, 0xe9000000}}, {"bnez", {K::Bez, 0, 0xe9200000}}, {"bhz", {K::Bez, 0, 0xe9400000}},
		{"blsz", {K::Bez, 0, 0xe9600000}}, {"blz", {K::Bez, 0, 0xe9800000}}, {"bhsz", {K::Bez, 0, 0xe9a00000}},
		{"bnezad", {K::Bez, 0, 0xe8200000}},
		{"jbr", {K::Jbr, 0x0400}}, {"jbt", {K::Jbt, 0x0800}}, {"jbf", {K::Jbt, 0x0c00}},
		{"jbez", {K::Jbez, 0, 0xe9000000}}, {"jbnez", {K::Jbez, 0, 0xe9200000}}, {"jbhz", {K::Jbez, 0, 0xe9400000}},
		{"jblsz", {K::Jbez, 0, 0xe9600000}}, {"jblz", {K::Jbez, 0, 0xe9800000}},
		{"jbhsz", {K::Jbez, 0, 0xe9a00000}},
		{"jbsr", {K::Jbsr}}, {"jsri", {K::Jsri}}, {"jmpi", {K::Jmpi}}, {"lrw", {K::Lrw}}, {"grs", {K::Grs}},
		{"psrclr", {K::Psr, 0, 0xc0007020}}, {"psrset", {K::Psr, 0, 0xc0007420}},
		{"mtcr", {K::Mtcr}}, {"mfcr", {K::Mfcr}}, {"idly", {K::ImmAt, 0xc0001c20, 21, -1}},
		// DSP (ck803e, ck803ef)
		{"mulu", {K::DspMac, 0, 0xc4008820}}, {"mulua", {K::DspMac, 0, 0xc4008840}},
		{"mulus", {K::DspMac, 0, 0xc4008880}}, {"muls", {K::DspMac, 0, 0xc4008c20}},
		{"mulsa", {K::DspMac, 0, 0xc4008c40}}, {"mulss", {K::DspMac, 0, 0xc4008c80}},
		{"mulsha", {K::DspMac, 0, 0xc4009040}}, {"mulshs", {K::DspMac, 0, 0xc4009080}},
		{"mulswa", {K::DspMac, 0, 0xc4009440}}, {"mulsws", {K::DspMac, 0, 0xc4009500}},
		{"vmulsh", {K::DspMac, 0, 0xc400b020}}, {"vmulsha", {K::DspMac, 0, 0xc400b040}},
		{"vmulshs", {K::DspMac, 0, 0xc400b080}}, {"vmulsw", {K::DspMac, 0, 0xc400b420}},
		{"vmulswa", {K::DspMac, 0, 0xc400b440}}, {"vmulsws", {K::DspMac, 0, 0xc400b480}},
		{"mfhis", {K::DspRz, 0, 0xc4009820}}, {"mflos", {K::DspRz, 0, 0xc4009880}},
		{"mfhi", {K::DspRz, 0, 0xc4009c20}}, {"mflo", {K::DspRz, 0, 0xc4009c80}},
		{"mthi", {K::DspRx, 0, 0xc4009c40}}, {"mtlo", {K::DspRx, 0, 0xc4009d00}},
		{"mulsw", {K::Mulsw, 0, 0xc4009420}}, {"mvtc", {K::Mvtc, 0, 0xc4009a00}},
		// FPUv2, single precision (ck803f, ck803ef)
		{"fadds", {K::F3, 0, 0xf4000000}}, {"fsubs", {K::F3, 0, 0xf4000020}}, {"fmuls", {K::F3, 0, 0xf4000200}},
		{"fnmuls", {K::F3, 0, 0xf4000220}}, {"fmacs", {K::F3, 0, 0xf4000280}}, {"fmscs", {K::F3, 0, 0xf40002a0}},
		{"fnmacs", {K::F3, 0, 0xf40002c0}}, {"fnmscs", {K::F3, 0, 0xf40002e0}}, {"fdivs", {K::F3, 0, 0xf4000300}},
		{"fmovs", {K::F2, 0, 0xf4000080}}, {"fabss", {K::F2, 0, 0xf40000c0}}, {"fnegs", {K::F2, 0, 0xf40000e0}},
		{"frecips", {K::F2, 0, 0xf4000320}}, {"fsqrts", {K::F2, 0, 0xf4000340}},
		{"fstosi.rn", {K::F2, 0, 0xf4001800}}, {"fstosi.rz", {K::F2, 0, 0xf4001820}},
		{"fstosi.rpi", {K::F2, 0, 0xf4001840}}, {"fstosi.rni", {K::F2, 0, 0xf4001860}},
		{"fstoui.rn", {K::F2, 0, 0xf4001880}}, {"fstoui.rz", {K::F2, 0, 0xf40018a0}},
		{"fstoui.rpi", {K::F2, 0, 0xf40018c0}}, {"fstoui.rni", {K::F2, 0, 0xf40018e0}},
		{"fsitos", {K::F2, 0, 0xf4001a00}}, {"fuitos", {K::F2, 0, 0xf4001a20}},
		{"fcmpzhss", {K::Fx, 0, 0xf4000100}}, {"fcmpzlss", {K::Fx, 0, 0xf4000120}},
		{"fcmpznes", {K::Fx, 0, 0xf4000140}}, {"fcmpzuos", {K::Fx, 0, 0xf4000160}},
		{"fcmphss", {K::Fxy, 0, 0xf4000180}}, {"fcmplts", {K::Fxy, 0, 0xf40001a0}},
		{"fcmpnes", {K::Fxy, 0, 0xf40001c0}}, {"fcmpuos", {K::Fxy, 0, 0xf40001e0}},
		{"fmfvrl", {K::Fmfvr, 0, 0xf4001b20}}, {"fmtvrl", {K::Fmtvr, 0, 0xf4001b60}},
		{"flds", {K::Fld, 0, 0xf4002000}}, {"fsts", {K::Fld, 0, 0xf4002400}},
		{"fldrs", {K::Fldr, 0, 0xf4002800}}, {"fstrs", {K::Fldr, 0, 0xf4002c00}},
		{"fldms", {K::Fldm, 0, 0xf4003000}}, {"fstms", {K::Fldm, 0, 0xf4003400}},
		{"fmovis", {K::Fmovis, 0, 0xf4001c00}}, {"flrws", {K::Flrws, 0, 0xf4003800}},
	};
	return t;
}

// vr0..vr15, also written fr0..fr15
int freg_of(const std::string &s) {
	if (s.size() < 3 || s.size() > 4 || s[1] != 'r' || (s[0] != 'v' && s[0] != 'f'))
		return -1;
	for (size_t i = 2; i < s.size(); i++)
		if (!isdigit((unsigned char)s[i]))
			return -1;
	int n = atoi(s.c_str() + 2);
	return n < 16 ? n : -1;
}

int reg_of(const std::string &s) {
	static const std::unordered_map<std::string, int> names = [] {
		std::unordered_map<std::string, int> m;
		const char *abi[] = {"a0", "a1", "a2", "a3", "l0", "l1", "l2", "l3", "l4", "l5", "l6", "l7", "t0", "t1", "sp",
		                     "lr", "l8", "l9", "t2", "t3", "t4", "t5", "t6", "t7", "t8", "t9"};
		for (int i = 0; i < 32; i++)
			m["r" + std::to_string(i)] = i;
		for (int i = 0; i < 26; i++)
			m[abi[i]] = i;
		m["gb"] = m["rgb"] = m["rdb"] = 28;
		m["tb"] = m["rtb"] = 29;
		m["svbr"] = 30;
		m["tls"] = 31;
		m["fp"] = 23;
		m["top"] = 24;
		m["bsp"] = 25;
		return m;
	}();
	auto it = names.find(s);
	return it == names.end() ? -1 : it->second;
}

struct Args {
	std::vector<std::string> v;
	size_t n() const { return v.size(); }
};

int need_reg(const std::string &s) {
	int r = reg_of(s);
	if (r < 0)
		fatal("register expected: " + s);
	return r;
}

// "(a, b)" -> {a, b}
std::vector<std::string> in_parens(const std::string &s) {
	if (s.size() < 2 || s.front() != '(' || s.back() != ')')
		fatal("memory operand expected: " + s);
	std::vector<std::string> v = split_args(s.substr(1, s.size() - 2));
	if (v.empty() || v.size() > 2)
		fatal("memory operand expected: " + s);
	return v;
}

std::vector<int> reg_list(const std::vector<std::string> &items) {
	std::vector<int> out;
	for (const std::string &it : items) {
		size_t dash = it.find('-');
		int a = need_reg(trim(it.substr(0, dash)));
		int b = dash == std::string::npos ? a : need_reg(trim(it.substr(dash + 1)));
		if (b < a)
			fatal("bad register range: " + it);
		for (int r = a; r <= b; r++)
			out.push_back(r);
	}
	return out;
}

struct Enc {
	Asm &as;
	const Op &op;
	const std::vector<std::string> &a;
	int force; // 0, 16 or 32

	Enc(Asm &as, const Op &op, const std::vector<std::string> &a, int force) : as(as), op(op), a(a), force(force) {}

	void count(size_t n) {
		if (a.size() != n)
			fatal("wrong number of operands");
	}
	int r(size_t i) { return need_reg(a[i]); }
	int f(size_t i) {
		int n = freg_of(a[i]);
		if (n < 0)
			fatal("FPU register expected: " + a[i]);
		return n;
	}
	double number(const std::string &s) {
		char *end;
		double v = strtod(s.c_str(), &end);
		if (s.empty() || *end || (s.size() > 1 && s[0] == '0' && isalpha((unsigned char)s[1])))
			fatal("floating point constant expected: " + s);
		return v;
	}
	int64_t imm(size_t i, int64_t lo, int64_t hi) {
		int64_t v;
		if (!as.constant(parse_expr(as, a[i]), v))
			fatal("constant expected: " + a[i]);
		if (v < lo || v > hi)
			fatal("operand out of range: " + a[i]);
		return v;
	}
	bool ok16() { return force != 32; }
	bool ok32() { return force != 16; }

	void done(int len, int transfer = 0, unsigned worst = 0) { as.check_literals(transfer, worst ? worst : len); }
	void w16(uint32_t insn, int transfer = 0) {
		if (force == 32)
			fatal("no 32 bit form");
		as.emit(insn, 2);
		done(2, transfer);
	}
	void w32(uint32_t insn, int transfer = 0) {
		if (force == 16)
			fatal("operands do not fit the 16 bit form");
		// 32 bit instructions are two halfwords, the high one first
		as.emit(insn >> 16, 2);
		as.emit(insn & 0xffff, 2);
		done(4, transfer);
	}
	void fix(RType type, Expr *e, int size) {
		Fixup f;
		f.off = as.cur->here();
		f.size = (uint8_t)size;
		f.type = type;
		f.pcrel = true;
		f.e = e;
		f.line = as.lineno;
		as.cur->cur().fixups.push_back(f);
	}
	Expr *label(size_t i) {
		Expr *e = parse_expr(as, a[i]);
		if (e->op == 'n')
			fatal("label expected: " + a[i]);
		return e;
	}
	void relaxed(Var kind, uint16_t insn, Expr *e, unsigned worst, int transfer) {
		Frag &f = as.var(kind, 2);
		f.e = e;
		f.insn = insn;
		done(2, transfer, worst);
	}
	// a 32 bit instruction that loads from the pool
	void literal32(uint32_t insn, Expr *e, bool pcrel = false, int transfer = 0) {
		uint32_t off = as.enter_literal(e, pcrel);
		fix(R_IMM16BY4, binop('+', symref(as.pool_sym), num(off)), 4);
		w32(insn, transfer);
	}
	void movi(int rz, int64_t v) {
		if (rz < 8 && v <= 0xff && ok16())
			w16(0x3000 | rz << 8 | (uint32_t)v);
		else
			w32(0xea000000 | rz << 16 | (uint32_t)v);
	}
	void addi(int rz, int rx, int64_t v, bool three) {
		if (!three) {
			if (rz == 14 && v >= 0 && v <= 0x1fc && !(v & 3) && ok16())
				return w16(0x1400 | ((v >> 2) & 0x1f) | ((v << 1) & 0x300));
			if (rz < 8 && v >= 1 && v <= 0x100 && ok16())
				return w16(0x2000 | rz << 8 | (uint32_t)(v - 1));
			if (v >= 1 && v <= 0x10000 && ok32())
				return w32(0xe4000000 | rz << 21 | rz << 16 | (uint32_t)(v - 1));
			fatal("operands do not fit");
		}
		if (rz == 14 && rx == 14 && v >= 0 && v <= 0x1fc && !(v & 3) && ok16())
			return w16(0x1400 | ((v >> 2) & 0x1f) | ((v << 1) & 0x300));
		if (rz < 8 && rx == 14 && v >= 0 && v <= 0x3fc && !(v & 3) && ok16())
			return w16(0x1800 | rz << 8 | (uint32_t)(v >> 2));
		if (rz < 8 && rz == rx && v >= 1 && v <= 0x100 && ok16())
			return w16(0x2000 | rz << 8 | (uint32_t)(v - 1));
		if (rz < 8 && rx < 8 && v >= 1 && v <= 8 && ok16())
			return w16(0x5802 | rz << 5 | rx << 8 | (uint32_t)(v - 1) << 2);
		if (rx == 28 && v >= 1 && v <= 0x40000 && ok32())
			return w32(0xcc1c0000 | rz << 21 | (uint32_t)(v - 1));
		if (v >= 1 && v <= 0x1000 && ok32())
			return w32(0xe4000000 | rz << 21 | rx << 16 | (uint32_t)(v - 1));
		fatal("operands do not fit");
	}
	// (gas truncates "subi sp, n" above 0x1fc into the 16 bit form; this does not)
	void subi(int rz, int rx, int64_t v, bool three) {
		if (!three) {
			if (rz == 14 && v >= 0 && v <= 0x1fc && !(v & 3) && ok16())
				return w16(0x1420 | ((v >> 2) & 0x1f) | ((v << 1) & 0x300));
			if (rz < 8 && v >= 1 && v <= 0x100 && ok16())
				return w16(0x2800 | rz << 8 | (uint32_t)(v - 1));
			if (v >= 1 && v <= 0x10000 && ok32())
				return w32(0xe4001000 | rz << 21 | rz << 16 | (uint32_t)(v - 1));
			fatal("operands do not fit");
		}
		if (rz == 14 && rx == 14 && v >= 0 && v <= 0x1fc && !(v & 3) && ok16())
			return w16(0x1420 | ((v >> 2) & 0x1f) | ((v << 1) & 0x300));
		if (rz < 8 && rz == rx && v >= 1 && v <= 0x100 && ok16())
			return w16(0x2800 | rz << 8 | (uint32_t)(v - 1));
		if (rz < 8 && rx < 8 && v >= 1 && v <= 8 && ok16())
			return w16(0x5803 | rz << 5 | rx << 8 | (uint32_t)(v - 1) << 2);
		if (v >= 1 && v <= 0x1000 && ok32())
			return w32(0xe4001000 | rz << 21 | rx << 16 | (uint32_t)(v - 1));
		fatal("operands do not fit");
	}
	void addc_like(int rz, int rx, int ry, bool three, uint32_t i16, uint32_t i32, bool commute) {
		if (!three) {
			if (rz < 16 && ry < 16 && ok16())
				return w16(i16 | rz << 6 | ry << 2);
			return w32(i32 | rz | rz << 16 | ry << 21);
		}
		if (rz < 16 && rx < 16 && ry < 16 && ok16() && (rz == rx || (commute && rz == ry)))
			return w16(i16 | rz << 6 | (rz == rx ? ry : rx) << 2);
		w32(i32 | rz | rx << 16 | ry << 21);
	}

	void run() {
		uint32_t i16 = op.a, i32 = op.b;
		switch (op.kind) {
		case K::Fixed16:
			count(0);
			return w16(i16);
		case K::Fixed32:
			count(0);
			return w32(i16, (int)i32);
		case K::Rts:
			count(0);
			return force == 32 ? w32(0xe8cf0000, 2) : w16(0x783c, 2);
		case K::Sync:
			if (a.size() > 1)
				count(1);
			return w32(i16 | (a.empty() ? 0 : (uint32_t)imm(0, 0, 31) << 21));
		case K::ImmAt: {
			count(1);
			uint32_t v;
			if (op.f < 0) { // idly n: 0..3 as 4, else n - 1
				int64_t n = imm(0, 0, 32);
				v = n < 4 ? 3 : (uint32_t)n - 1;
			} else
				v = (uint32_t)imm(0, 0, op.f);
			return w32(i16 | v << i32);
		}
		case K::AddSub: {
			if (a.size() == 2)
				return addc_like(r(0), r(0), r(1), false, i16, i32, false);
			count(3);
			int rz = r(0), rx = r(1), ry = r(2);
			bool commute = op.f & COMMUTE;
			if (rz < 16 && rx < 16 && ry < 16 && (rz == rx || (commute && rz == ry)) && ok16())
				return w16(i16 | rz << 6 | (rz == rx ? ry : rx) << 2);
			if (rz < 8 && rx < 8 && ry < 8 && ok16())
				return w16((i16 == 0x6000 ? 0x5800 : 0x5801) | rz << 5 | rx << 8 | ry << 2);
			return w32(i32 | rz | rx << 16 | ry << 21);
		}
		case K::Addc:
			if (a.size() == 2) { // gas puts rz second in the 32 bit form
				int rz = r(0), ry = r(1);
				if (rz < 16 && ry < 16 && ok16())
					return w16(i16 | rz << 6 | ry << 2);
				return w32(i32 | rz | ry << 16 | rz << 21);
			}
			count(3);
			return addc_like(r(0), r(1), r(2), true, i16, i32, true);
		case K::Alu:
			if (a.size() == 2) {
				if (op.f & NOTHREE) {
					count(2);
					if (r(0) > 15 || r(1) > 15)
						fatal("register out of range");
					return w16(i16 | r(0) << 6 | r(1) << 2);
				}
				return addc_like(r(0), r(0), r(1), false, i16, i32, false);
			}
			count(3);
			if (op.f & NOTHREE)
				fatal("wrong number of operands");
			return addc_like(r(0), r(1), r(2), true, i16, i32, op.f & COMMUTE);
		case K::Mov:
		case K::Ext: {
			int rz = r(0), rx;
			if (a.size() == 1 && op.kind == K::Ext && !(op.f & NOTHREE))
				rx = rz;
			else {
				count(2);
				rx = r(1);
			}
			if (rz < 16 && rx < 16 && ok16())
				return w16(i16 | rz << 6 | rx << 2);
			return w32(i32 | rz | rx << 16);
		}
		case K::Cmp:
		case K::CmpSwap: {
			count(2);
			int rx = r(0), ry = r(1);
			if (op.kind == K::CmpSwap)
				std::swap(rx, ry);
			if (rx < 16 && ry < 16 && ok16())
				return w16(i16 | rx << 2 | ry << 6);
			return w32(i32 | rx << 16 | ry << 21);
		}
		case K::CmpImm: {
			count(2);
			int rx = r(0);
			int64_t v = imm(1, op.f, 0xffff + op.f) - op.f;
			if (rx < 8 && v < 32 && ok16())
				return w16(i16 | rx << 8 | (uint32_t)v);
			return w32(i32 | rx << 16 | (uint32_t)v);
		}
		case K::Tst1: {
			count(1);
			int rx = r(0);
			if (op.f == 2)
				return w32(i32 | rx << 16);
			if (op.f == 1) {
				if (rx < 16 && ok16())
					return w16(i16 | rx << 2);
			} else if (rx < 8 && ok16())
				return w16(i16 | rx << 8);
			return w32(i32 | rx << 16);
		}
		case K::Mvcv: {
			count(1);
			int rz = r(0);
			if (rz < 16 && ok16())
				return w16(i16 | rz << 6);
			return w32(i32 | rz);
		}
		case K::Rz32:
			count(1);
			return w32(i32 | r(0));
		case K::ClrT:
			count(1);
			return w32(i32 | r(0) << 21);
		case K::Rz3: {
			int rz = r(0), rx, ry;
			if (a.size() == 2 && (op.f & DUP)) {
				rx = rz;
				ry = r(1);
			} else {
				count(3);
				rx = r(1);
				ry = r(2);
			}
			if (op.f & 16) { // rsub rz, ry, rx
				if (a.size() == 2)
					return w32(i32 | rz | rz << 21 | ry << 16);
				std::swap(rx, ry);
			}
			return w32(i32 | rz | rx << 16 | ry << 21);
		}
		case K::RzRx: {
			int rz = r(0), rx;
			if (a.size() == 1 && (op.f & DUP))
				rx = rz;
			else {
				count(2);
				rx = r(1);
			}
			return w32(i32 | rz | rx << 16);
		}
		case K::RzDup:
			count(2);
			return w32(i32 | r(0) << 21 | r(1) << 16);
		case K::ShiftImm: {
			int rz = r(0), rx;
			size_t k = 2;
			if (a.size() == 2 && (op.f & DUP))
				rx = rz, k = 1;
			else {
				count(3);
				rx = r(1);
			}
			uint32_t v = (uint32_t)imm(k, 0, 31);
			if (rz < 8 && rx < 8 && ok16())
				return w16(i16 | rz << 5 | rx << 8 | v);
			return w32(i32 | rz | rx << 16 | v << 21);
		}
		case K::ShiftImm32:
		case K::ShiftOimm: {
			int rz = r(0), rx;
			size_t k = 2;
			if (a.size() == 1 && op.kind == K::ShiftOimm) { // lslc rz
				rx = rz;
				return w32(i32 | rz | rx << 16);
			}
			if (a.size() == 2 && (op.f & DUP))
				rx = rz, k = 1;
			else {
				count(3);
				rx = r(1);
			}
			uint32_t v;
			if (op.kind == K::ShiftOimm)
				v = (uint32_t)imm(k, 1, 32) - 1;
			else
				v = i16 ? (32 - (uint32_t)imm(k, 1, 32)) & 31 : (uint32_t)imm(k, 0, 31);
			return w32(i32 | rz | rx << 16 | v << 21);
		}
		case K::Count1: {
			int rz = r(0), rx = rz;
			uint32_t v = 1;
			if (a.size() != 1) {
				count(3);
				rx = r(1);
				v = (uint32_t)imm(2, 0, 31);
			}
			if (op.f) // decgt/declt/decne rz, rx, imm
				return w32(i32 | rz | rx << 16 | v << 21);
			return w32(i32 | rz << 21 | rx << 16 | v);
		}
		case K::Bit: {
			int rz = r(0), rx = rz;
			if (a.size() == 3)
				rx = r(1);
			else
				count(2);
			uint32_t v = (uint32_t)imm(a.size() - 1, 0, 31);
			if (rz < 8 && rz == rx && ok16())
				return w16(i16 | rz << 8 | v);
			return w32(i32 | rz | rx << 16 | v << 21);
		}
		case K::Btsti: {
			count(2);
			int rx = r(0);
			uint32_t v = (uint32_t)imm(1, 0, 31);
			if (rx < 8 && ok16())
				return w16(i16 | rx << 8 | v);
			return w32(i32 | rx << 16 | v << 21);
		}
		case K::Imm12: {
			int rz = r(0), rx = rz;
			if (!(a.size() == 2 && (op.f & DUP))) {
				count(3);
				rx = r(1);
			}
			return w32(i32 | rz << 21 | rx << 16 | (uint32_t)imm(a.size() - 1, 0, 0xfff));
		}
		case K::Ori:
		case K::Movih: {
			bool ori = op.kind == K::Ori;
			count(ori ? 3 : 2);
			int rz = r(0);
			uint32_t insn = i32 | (ori ? rz << 21 | r(1) << 16 : rz << 16);
			Expr *e = parse_expr(as, a.back());
			int64_t v;
			if (as.constant(e, v)) {
				if (v < 0 || v > 0xffff)
					fatal("operand out of range");
				return w32(insn | (uint32_t)v);
			}
			// ori rz, rx, sym & 0xffff and movih rz, sym >> 16
			if (e->op != (ori ? '&' : 'r') || e->b->op != 'n' || e->b->n != (ori ? 0xffff : 16))
				fatal("constant, or half of a symbol, expected: " + a.back());
			Fixup f;
			f.off = as.cur->here();
			f.type = ori ? R_LO16 : R_HI16;
			f.e = e->a;
			f.line = as.lineno;
			as.cur->cur().fixups.push_back(f);
			return w32(insn);
		}
		case K::Movi:
			count(2);
			return movi(r(0), imm(1, 0, 0xffff));
		case K::Bmaski: {
			count(2);
			int rz = r(0);
			int64_t n = imm(1, 0, 32);
			if (rz < 8 && n >= 1 && n <= 8 && ok16())
				return w16(i16 | rz << 8 | (uint32_t)((1u << n) - 1));
			if (n > 1 && n < 17)
				return w32(0xea000000 | rz << 16 | (uint32_t)((1u << n) - 1));
			return w32(i32 | rz | (uint32_t)((n - 1) & 31) << 21);
		}
		case K::Bgeni: {
			count(2);
			int rz = r(0);
			int64_t n = imm(1, 0, 31);
			if (n < 16)
				return w32(0xea000000 | rz << 16 | 1u << n);
			return w32(0xea200000 | rz << 16 | 1u << (n - 16));
		}
		case K::Not: {
			int rz = r(0), rx = rz;
			if (a.size() == 2)
				rx = r(1);
			else
				count(1);
			if (rz == rx && rz < 16 && ok16())
				return w16(0x6c02 | rz << 6 | rz << 2);
			return w32(0xc4002480 | rz | rx << 16 | rx << 21);
		}
		case K::Neg:
		case K::Rsubi: {
			// gas's macros: not rz; addi rz, n + 1
			bool neg = op.kind == K::Neg;
			count(neg ? 1 : 2);
			int rz = r(0);
			int64_t v = neg ? 1 : imm(1, 0, 0xffff) + 1;
			if (rz < 16)
				w16(0x6c02 | rz << 6 | rz << 2);
			else
				w32(0xc4002480 | rz | rz << 16 | rz << 21);
			return addi(rz, rz, v, false);
		}
		case K::Rotlc: {
			count(2);
			int rz = r(0);
			imm(1, 1, 1);
			if (rz < 16 && ok16())
				return w16(0x6001 | rz << 6 | rz << 2);
			return w32(0xc4000040 | rz | rz << 16 | rz << 21);
		}
		case K::Ins: {
			count(4);
			int rz = r(0), rx = r(1);
			uint32_t msb = (uint32_t)imm(2, 0, 31), lsb = (uint32_t)imm(3, 0, msb);
			return w32(i32 | rz << 21 | rx << 16 | (msb - lsb) << 5 | lsb);
		}
		case K::BitField: {
			count(4);
			int rz = r(0), rx = r(1);
			uint32_t msb = (uint32_t)imm(2, 0, 31), lsb = (uint32_t)imm(3, 0, msb);
			return w32(i32 | rz | rx << 16 | msb << 5 | lsb << 21);
		}
		case K::Addi:
		case K::Subi: {
			int rz = r(0), rx = rz;
			if (a.size() == 3)
				rx = r(1);
			else
				count(2);
			int64_t v = imm(a.size() - 1, 0, 0x40000);
			if (op.kind == K::Addi)
				return addi(rz, rx, v, a.size() == 3);
			return subi(rz, rx, v, a.size() == 3);
		}
		case K::Ld: {
			count(2);
			int rz = r(0);
			std::vector<std::string> m = in_parens(a[1]);
			int rx = need_reg(m[0]);
			int64_t off = 0;
			if (m.size() > 1 && !as.constant(parse_expr(as, m[1]), off))
				fatal("constant offset expected");
			int sh = op.f;
			if (off < 0 || (off & ((1 << sh) - 1)) || off >> sh > 0xfff)
				fatal("offset out of range");
			uint32_t s = (uint32_t)(off >> sh);
			if (i16 && ok16() && rz < 8) {
				if (rx < 8 && s < 32)
					return w16(i16 | rz << 5 | rx << 8 | s);
				if (rx == 14 && sh == 2 && s < 256)
					return w16((i16 + 0x800) | rz << 5 | (s & 31) | (s >> 5) << 8);
			}
			return w32(i32 | rz << 21 | rx << 16 | s);
		}
		case K::LdIdx: {
			count(2);
			int rz = r(0);
			std::vector<std::string> m = in_parens(a[1]);
			if (m.size() != 2)
				fatal("index expected");
			int rx = need_reg(m[0]);
			int64_t sh = 0;
			std::string idx = m[1];
			size_t p = idx.find("<<");
			if (p != std::string::npos) {
				if (!as.constant(parse_expr(as, idx.substr(p + 2)), sh) || sh < 0 || sh > 3)
					fatal("shift out of range");
				idx = trim(idx.substr(0, p));
			}
			return w32(i32 | rz | rx << 16 | need_reg(idx) << 21 | (1u << sh) << 5);
		}
		case K::Ldm: {
			count(2);
			std::vector<int> l = reg_list({a[0]});
			if (l.size() < 2 && a[0].find('-') == std::string::npos)
				fatal("register range expected");
			return w32(i32 | l[0] << 21 | (uint32_t)(l.size() - 1) | need_reg(in_parens(a[1])[0]) << 16);
		}
		case K::Ldq:
			count(2);
			if (a[0] != "r4-r7")
				fatal("r4-r7 expected");
			return w32(i32 | need_reg(in_parens(a[1])[0]) << 16);
		case K::Push: {
			// r4..r11 and r15 have a 16 bit form; r16..r17 and r28 need 32 bits
			std::vector<int> l = reg_list(a);
			int low = 0, high = 0;
			bool lr = false, gb = false;
			for (int reg : l) {
				if (reg >= 4 && reg <= 11) {
					if (reg != 4 + low)
						fatal("register list must start at r4");
					low++;
				} else if (reg == 15)
					lr = true;
				else if (reg == 16 || reg == 17) {
					if (reg != 16 + high)
						fatal("register list must start at r16");
					high++;
				} else if (reg == 28)
					gb = true;
				else
					fatal("register cannot be pushed");
			}
			uint32_t v = low | (lr ? 0x10 : 0);
			if (!high && !gb && ok16())
				return w16(i16 | v, op.f);
			return w32(i32 | v | high << 5 | (gb ? 0x100 : 0), op.f);
		}
		case K::Jmp: {
			count(1);
			int rx = r(0);
			if (rx < 16 && ok16())
				return w16(i16 + (rx << 2), op.f);
			return w32(i32 | rx << 16, op.f);
		}
		case K::Branch: {
			count(1);
			Expr *e = label(0);
			if (op.f == 2 || force == 32) {
				fix(op.f == 2 ? R_IMM26BY2 : R_IMM16BY2, e, 4);
				return w32(i32, op.f == 1);
			}
			if (force == 16) {
				fix(R_IMM10BY2, e, 2);
				return w16(i16, op.f == 1);
			}
			// br, bt and bf grow to 32 bits, but no further
			return relaxed(op.f == 1 ? Var::Br : Var::Bcond, (uint16_t)i16, e, 2, op.f == 1);
		}
		case K::Bez: {
			count(2);
			int rx = r(0);
			fix(R_IMM16BY2, label(1), 4);
			return w32(i32 | rx << 16);
		}
		case K::Jbr:
			count(1);
			return relaxed(Var::Jbr, (uint16_t)i16, label(0), 10, 1);
		case K::Jbt:
			count(1);
			return relaxed(Var::Jbt, (uint16_t)i16, label(0), 12, 0);
		case K::Jbez: {
			count(2);
			uint32_t insn = i32 | r(0) << 16;
			Frag &f = as.var(Var::Jcompz, 4);
			f.e = label(1);
			f.insn = insn;
			return done(4, 0, 14);
		}
		case K::Jbsr:
			count(1);
			fix(R_IMM26BY2, label(0), 4);
			return w32(0xe0000000);
		case K::Jsri:
			count(1);
			return literal32(0xeae00000, parse_expr(as, a[0]), true);
		case K::Jmpi:
			count(1);
			if (a[0].size() > 2 && a[0][0] == '[') { // the word at a label
				fix(R_IMM16BY4, parse_expr(as, a[0].substr(1, a[0].size() - 2)), 4);
				return w32(0xeac00000, 1);
			}
			return literal32(0xeac00000, parse_expr(as, a[0]), true, 1);
		case K::Grs:
			count(2);
			{
				int rz = r(0);
				fix(R_IMM18BY2, label(1), 4);
				return w32(0xcc0c0000 | rz << 21);
			}
		case K::Lrw: {
			count(2);
			int rz = r(0);
			Expr *e = parse_expr(as, a[1]);
			int64_t v;
			if (as.constant(e, v)) {
				uint64_t u = (uint64_t)v;
				if (u <= 0xff && rz < 8)
					return as.emit(0x3000 | rz << 8 | u, 2), done(2);
				if (u <= 0xffff)
					return as.emit(0xea00 | rz, 2), as.emit(u, 2), done(4);
				if (u <= 0xffffffffu && !(u & 0xffff))
					return as.emit(0xea20 | rz, 2), as.emit(u >> 16, 2), done(4);
				e = num(v);
			}
			if (force == 32 || (rz >= 8 && force != 16))
				return literal32(0xea800000 | rz << 16, e);
			if (rz >= 8)
				fatal("register out of range");
			uint32_t off = as.enter_literal(e);
			Expr *ref = binop('+', symref(as.pool_sym), num(off));
			if (force == 16) {
				fix(R_IMM7BY4, ref, 2);
				as.emit(0x1000 | rz << 5, 2);
				return done(2, 0, 4);
			}
			Frag &f = as.var(Var::Lrw, 2);
			f.e = ref;
			f.insn = 0x1000 | rz << 5;
			return done(2, 0, 4);
		}
		case K::Psr: {
			static const std::pair<const char *, int> bits[] = {
				{"ee", 8}, {"ie", 4}, {"fe", 2}, {"af", 1}, {"sie", 0x10}};
			if (a.empty())
				fatal("PSR bits expected");
			uint32_t v = 0;
			for (const std::string &s : a) {
				int b = 0;
				for (auto &p : bits)
					if (s == p.first)
						b = p.second;
				if (!b)
					fatal("unknown PSR bit " + s);
				v |= b;
			}
			return w32(i32 | v << 21);
		}
		case K::Mtcr:
		case K::Mfcr: {
			count(2);
			int rn, sel;
			creg(a[1], rn, sel);
			if (op.kind == K::Mtcr)
				return w32(0xc0006420 | r(0) << 16 | rn | sel << 21);
			return w32(0xc0006020 | r(0) | rn << 16 | sel << 21);
		}
		case K::DspMac:
			count(2);
			return w32(i32 | r(0) << 16 | r(1) << 21);
		case K::DspRz:
			count(1);
			return w32(i32 | r(0));
		case K::DspRx:
			count(1);
			return w32(i32 | r(0) << 16);
		case K::Mulsw: {
			int rz = r(0), rx = rz;
			if (a.size() == 3)
				rx = r(1);
			else
				count(2);
			return w32(i32 | rz | rx << 16 | r(a.size() - 1) << 21);
		}
		case K::Mvtc:
			count(0);
			return w32(i32);
		case K::F3:
			count(3);
			return w32(i32 | f(0) | f(1) << 16 | f(2) << 21);
		case K::F2:
			count(2);
			return w32(i32 | f(0) | f(1) << 16);
		case K::Fx:
			count(1);
			return w32(i32 | f(0) << 16);
		case K::Fxy:
			count(2);
			return w32(i32 | f(0) << 16 | f(1) << 21);
		case K::Fmfvr:
			count(2);
			return w32(i32 | r(0) | f(1) << 16);
		case K::Fmtvr:
			count(2);
			return w32(i32 | f(0) | r(1) << 16);
		case K::Fld: {
			count(2);
			int frz = f(0);
			std::vector<std::string> m = in_parens(a[1]);
			int64_t off = 0;
			if (m.size() > 1 && !as.constant(parse_expr(as, m[1]), off))
				fatal("constant offset expected");
			if (off < 0 || off > 1020 || off % 4)
				fatal("offset out of range");
			uint32_t s = (uint32_t)off / 4;
			return w32(i32 | frz | need_reg(m[0]) << 16 | (s & 0xf) << 4 | (s >> 4) << 21);
		}
		case K::Fldr: {
			count(2);
			int frz = f(0);
			std::vector<std::string> m = in_parens(a[1]);
			size_t p = m.back().find("<<");
			int64_t sh = 0;
			if (m.size() != 2 || p == std::string::npos ||
			    !as.constant(parse_expr(as, m[1].substr(p + 2)), sh) || sh < 0 || sh > 3)
				fatal("(rx, ry << n) expected");
			return w32(i32 | frz | need_reg(m[0]) << 16 | need_reg(trim(m[1].substr(0, p))) << 21 | (uint32_t)sh << 5);
		}
		case K::Fldm: {
			count(2);
			size_t dash = a[0].find('-');
			if (dash == std::string::npos)
				fatal("register range expected");
			int lo = freg_of(trim(a[0].substr(0, dash))), hi = freg_of(trim(a[0].substr(dash + 1)));
			if (lo < 0 || hi < lo)
				fatal("bad register range: " + a[0]);
			return w32(i32 | lo | (hi - lo) << 21 | need_reg(in_parens(a[1])[0]) << 16);
		}
		case K::Fmovis: {
			// +-(256 + m) * 2^(-n - 8) with m and n small: the top mantissa bits and the exponent of the double
			count(2);
			int frz = f(0);
			double v = number(a[1]);
			uint64_t bits;
			memcpy(&bits, &v, 8);
			int exp = 11 - (int)(((bits >> 52) & 0x7ff) - 1023);
			if ((bits & 0x00000fffffffffffull) || exp < 0 || exp > 15)
				fatal("constant out of range");
			uint32_t mant = (bits >> 44) & 0xff;
			return w32(i32 | frz | (mant & 0xf) << 4 | (mant & 0xf0) << 17 | exp << 16 | (uint32_t)(bits >> 63) << 20);
		}
		case K::Flrws: {
			count(2);
			int frz = f(0);
			Expr *ref;
			if (a[1].size() > 2 && a[1].front() == '[' && a[1].back() == ']')
				ref = parse_expr(as, a[1].substr(1, a[1].size() - 2));
			else {
				float v = (float)number(a[1]);
				uint32_t bits;
				memcpy(&bits, &v, 4);
				// (gas never shares the entry of a file's first instruction here: its reloc type is still unset)
				uint32_t off = as.enter_literal(num(bits), false, as.first_insn);
				ref = binop('+', symref(as.pool_sym), num(off));
			}
			fix(R_FLRW8, ref, 4);
			return w32(i32 | frz);
		}
		}
	}

	void creg(const std::string &s, int &rn, int &sel) {
		static const std::pair<const char *, int> names[] = {
			{"psr", 0}, {"vbr", 1}, {"epsr", 2}, {"fpsr", 3}, {"epc", 4}, {"fpc", 5}, {"ss0", 6}, {"ss1", 7},
			{"ss2", 8}, {"ss3", 9}, {"ss4", 10}, {"gcr", 11}, {"gsr", 12}, {"cpid", 13}, {"dcsr", 14},
			{"cfr", 17}, {"ccr", 18}, {"capr", 19}, {"pacr", 20}, {"prsr", 21}, {"cir", 22}, {"ccr2", 23},
			{"cer2", 25}, {"rvbr", 28}, {"rmr", 29}, {"mpid", 30}, {"chr", 31}};
		static const std::pair<const char *, int> fpu_names[] = {{"fid", 0}, {"fcr", 1}, {"fesr", 2}}; // bank 2
		for (auto &p : fpu_names)
			if (s == p.first) {
				rn = p.second;
				sel = 2;
				return;
			}
		sel = 0;
		for (auto &p : names)
			if (s == p.first) {
				rn = p.second;
				return;
			}
		if (s.size() > 4 && s.compare(0, 3, "cr<") == 0 && s.back() == '>') {
			std::vector<std::string> v = split_args(s.substr(3, s.size() - 4));
			int64_t x, y = 0;
			if (as.constant(parse_expr(as, v[0]), x) && (v.size() < 2 || as.constant(parse_expr(as, v[1]), y))) {
				rn = (int)x & 31;
				sel = (int)y & 31;
				return;
			}
		}
		fatal("control register expected: " + s);
	}
};

} // namespace

void Asm::instruction(const std::string &name, const std::string &args) {
	int force = 0;
	auto it = table().find(name);
	if (it == table().end() && name.size() > 2) {
		std::string tail = name.substr(name.size() - 2);
		if (tail == "16" || tail == "32") {
			it = table().find(name.substr(0, name.size() - 2));
			force = tail == "16" ? 16 : 32;
		}
	}
	if (it == table().end())
		fatal("unknown instruction " + name);
	K kind = it->second.kind;
	// the 32 bit multiplies are of release 1, which gas gives a plain ck803 only
	bool r1 = it->first.compare(0, 4, "mul.") == 0 || it->first.compare(0, 5, "mula.") == 0 ||
	          it->first.compare(0, 7, "mulall.") == 0;
	if (r1 && (dsp || fpu))
		fatal(name + " is not on -mcpu=ck803e, ck803f or ck803ef");
	if ((kind >= K::DspMac && kind <= K::Mvtc && !dsp) || (kind >= K::F3 && !fpu))
		fatal(name + " needs a CPU with " + (kind >= K::F3 ? "an FPU (-mcpu=ck803ef)" : "DSP (-mcpu=ck803e)"));
	mapping(1);
	line_insn();
	std::vector<std::string> a = split_args(args);
	Enc(*this, it->second, a, force).run();
	first_insn = false;
}
