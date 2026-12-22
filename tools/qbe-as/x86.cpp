// x86-64 and i386 instructions in AT&T syntax, with the encodings GNU as chooses.
#include "qbe-as.h"

#include <climits>
#include <cstring>

namespace {

enum Class : uint8_t { NONE, R8, R16, R32, R64, XMM, YMM, ST };

struct Op {
	enum Kind : uint8_t { Reg, Imm, Mem } kind = Reg;
	Class cls = NONE; // Reg
	uint8_t num = 0;
	bool high = false;   // ah, ch, dh, bh
	bool star = false;   // *%rax, *8(%rax)
	Value v;             // immediate or displacement
	uint8_t rel = 0;     // its @suffix
	int8_t base = -1, index = -1; // -1: none
	uint8_t scale = 0;   // log2
	bool rip = false;
	uint8_t seg = 0;     // the prefix
	bool disp = false;   // a displacement was written
	bool is(Class c) const { return kind == Reg && cls == c; }
	bool gpr() const { return kind == Reg && cls >= R8 && cls <= R64; }
	bool mem() const { return kind == Mem; }
	bool imm() const { return kind == Imm; }
};

enum Form : uint8_t {
	F_NONE,    // no operands: the bytes are in Insn::raw
	F_ALU, F_TEST, F_MOV, F_MOVABS, F_MOVX, F_LEA, F_IMUL, F_SHIFT, F_SHLD, F_UNARY, F_XCHG, F_XADD, F_BT, F_SETCC,
	F_LOAD,    // r/m to register: cmov, bsf, popcnt
	F_JCC, F_JMP, F_CALL, F_PUSH, F_POP, F_BSWAP, F_RET, F_PREFIX, F_RM, F_INT,
	F_SSE,     // xmm/m to xmm
	F_SSEI,    // the same with an immediate
	F_SSEMOV,  // load and store forms
	F_SSESTORE, // xmm to m only
	F_SSESHIFT, // by an immediate or xmm/m
	F_MOVD, F_MOVQ, F_CVTSI2, F_CVT2SI, F_MOVMSK,
	F_X87ST,   // an operand st(i), or none for st(1)
	F_VSSE, F_VSSEI, F_VMOV, F_VZERO, F_VEXTRACT, F_VBROADCAST, F_VMOVD,
};

struct Insn {
	Form form = F_NONE;
	uint8_t size = 0;  // operand size in bytes, 0: from the operands
	uint8_t pfx = 0;   // 0x66, 0xf2, 0xf3
	uint8_t map = 0;   // 0: one byte, 1: 0f, 2: 0f 38, 3: 0f 3a
	uint8_t op = 0, op2 = 0;
	uint8_t ext = 0;   // in ModRM.reg, or a source size
	uint8_t flags = 0;
	const char *raw = nullptr;
	uint8_t nraw = 0;
};
enum { LOCK = 1, REP = 2, UNARY = 4, SCALAR = 8, ONLY64 = 16, ONLY32 = 32 };

const struct {
	const char *n;
	int cc;
} conditions[] = {
	{"o", 0}, {"no", 1}, {"b", 2}, {"c", 2}, {"nae", 2}, {"nb", 3}, {"nc", 3}, {"ae", 3}, {"e", 4}, {"z", 4}, {"ne", 5},
	{"nz", 5}, {"be", 6}, {"na", 6}, {"nbe", 7}, {"a", 7}, {"s", 8}, {"ns", 9}, {"p", 10}, {"pe", 10}, {"np", 11},
	{"po", 11}, {"l", 12}, {"nge", 12}, {"nl", 13}, {"ge", 13}, {"le", 14}, {"ng", 14}, {"nle", 15}, {"g", 15},
};

struct SseRow {
	const char *n;
	uint8_t pfx, map, op, flags;
};
const SseRow sse[] = {
	{"sqrtps", 0, 1, 0x51, UNARY}, {"sqrtpd", 0x66, 1, 0x51, UNARY}, {"sqrtss", 0xf3, 1, 0x51, SCALAR},
	{"sqrtsd", 0xf2, 1, 0x51, SCALAR}, {"rsqrtps", 0, 1, 0x52, UNARY}, {"rcpps", 0, 1, 0x53, UNARY},
	{"andps", 0, 1, 0x54, 0}, {"andpd", 0x66, 1, 0x54, 0}, {"andnps", 0, 1, 0x55, 0}, {"andnpd", 0x66, 1, 0x55, 0},
	{"orps", 0, 1, 0x56, 0}, {"orpd", 0x66, 1, 0x56, 0}, {"xorps", 0, 1, 0x57, 0}, {"xorpd", 0x66, 1, 0x57, 0},
	{"unpcklps", 0, 1, 0x14, 0}, {"unpcklpd", 0x66, 1, 0x14, 0}, {"unpckhps", 0, 1, 0x15, 0},
	{"unpckhpd", 0x66, 1, 0x15, 0}, {"ucomiss", 0, 1, 0x2e, UNARY | SCALAR}, {"ucomisd", 0x66, 1, 0x2e, UNARY | SCALAR},
	{"comiss", 0, 1, 0x2f, UNARY | SCALAR}, {"comisd", 0x66, 1, 0x2f, UNARY | SCALAR},
	{"cvtdq2ps", 0, 1, 0x5b, UNARY}, {"cvtps2dq", 0x66, 1, 0x5b, UNARY}, {"cvttps2dq", 0xf3, 1, 0x5b, UNARY},
	{"cvtps2pd", 0, 1, 0x5a, UNARY | SCALAR}, {"cvtpd2ps", 0x66, 1, 0x5a, UNARY | SCALAR},
	{"cvtss2sd", 0xf3, 1, 0x5a, SCALAR}, {"cvtsd2ss", 0xf2, 1, 0x5a, SCALAR},
	{"cvtdq2pd", 0xf3, 1, 0xe6, UNARY | SCALAR}, {"cvttpd2dq", 0x66, 1, 0xe6, UNARY | SCALAR},
	{"cvtpd2dq", 0xf2, 1, 0xe6, UNARY | SCALAR},
	{"haddps", 0xf2, 1, 0x7c, 0}, {"haddpd", 0x66, 1, 0x7c, 0},
	{"punpcklbw", 0x66, 1, 0x60, 0}, {"punpcklwd", 0x66, 1, 0x61, 0}, {"punpckldq", 0x66, 1, 0x62, 0},
	{"packsswb", 0x66, 1, 0x63, 0}, {"pcmpgtb", 0x66, 1, 0x64, 0}, {"pcmpgtw", 0x66, 1, 0x65, 0},
	{"pcmpgtd", 0x66, 1, 0x66, 0}, {"packuswb", 0x66, 1, 0x67, 0}, {"punpckhbw", 0x66, 1, 0x68, 0},
	{"punpckhwd", 0x66, 1, 0x69, 0}, {"punpckhdq", 0x66, 1, 0x6a, 0}, {"packssdw", 0x66, 1, 0x6b, 0},
	{"punpcklqdq", 0x66, 1, 0x6c, 0}, {"punpckhqdq", 0x66, 1, 0x6d, 0}, {"pcmpeqb", 0x66, 1, 0x74, 0},
	{"pcmpeqw", 0x66, 1, 0x75, 0}, {"pcmpeqd", 0x66, 1, 0x76, 0}, {"paddq", 0x66, 1, 0xd4, 0},
	{"pmullw", 0x66, 1, 0xd5, 0}, {"psubusb", 0x66, 1, 0xd8, 0}, {"psubusw", 0x66, 1, 0xd9, 0},
	{"pminub", 0x66, 1, 0xda, 0}, {"pand", 0x66, 1, 0xdb, 0}, {"paddusb", 0x66, 1, 0xdc, 0},
	{"paddusw", 0x66, 1, 0xdd, 0}, {"pmaxub", 0x66, 1, 0xde, 0}, {"pandn", 0x66, 1, 0xdf, 0}, {"pavgb", 0x66, 1, 0xe0, 0},
	{"pavgw", 0x66, 1, 0xe3, 0}, {"pmulhuw", 0x66, 1, 0xe4, 0}, {"pmulhw", 0x66, 1, 0xe5, 0}, {"psubsb", 0x66, 1, 0xe8, 0},
	{"psubsw", 0x66, 1, 0xe9, 0}, {"pminsw", 0x66, 1, 0xea, 0}, {"por", 0x66, 1, 0xeb, 0}, {"paddsb", 0x66, 1, 0xec, 0},
	{"paddsw", 0x66, 1, 0xed, 0}, {"pmaxsw", 0x66, 1, 0xee, 0}, {"pxor", 0x66, 1, 0xef, 0}, {"pmuludq", 0x66, 1, 0xf4, 0},
	{"pmaddwd", 0x66, 1, 0xf5, 0}, {"psadbw", 0x66, 1, 0xf6, 0}, {"psubb", 0x66, 1, 0xf8, 0}, {"psubw", 0x66, 1, 0xf9, 0},
	{"psubd", 0x66, 1, 0xfa, 0}, {"psubq", 0x66, 1, 0xfb, 0}, {"paddb", 0x66, 1, 0xfc, 0}, {"paddw", 0x66, 1, 0xfd, 0},
	{"paddd", 0x66, 1, 0xfe, 0}, {"pshufb", 0x66, 2, 0x00, 0}, {"phaddw", 0x66, 2, 0x01, 0}, {"phaddd", 0x66, 2, 0x02, 0},
	{"pabsb", 0x66, 2, 0x1c, UNARY}, {"pabsw", 0x66, 2, 0x1d, UNARY}, {"pabsd", 0x66, 2, 0x1e, UNARY},
	{"ptest", 0x66, 2, 0x17, UNARY}, {"pmuldq", 0x66, 2, 0x28, 0}, {"pcmpeqq", 0x66, 2, 0x29, 0},
	{"packusdw", 0x66, 2, 0x2b, 0}, {"pcmpgtq", 0x66, 2, 0x37, 0}, {"pminsb", 0x66, 2, 0x38, 0},
	{"pminsd", 0x66, 2, 0x39, 0}, {"pminuw", 0x66, 2, 0x3a, 0}, {"pminud", 0x66, 2, 0x3b, 0}, {"pmaxsb", 0x66, 2, 0x3c, 0},
	{"pmaxsd", 0x66, 2, 0x3d, 0}, {"pmaxuw", 0x66, 2, 0x3e, 0}, {"pmaxud", 0x66, 2, 0x3f, 0}, {"pmulld", 0x66, 2, 0x40, 0},
	{"pmovsxbw", 0x66, 2, 0x20, UNARY | SCALAR}, {"pmovsxwd", 0x66, 2, 0x23, UNARY | SCALAR},
	{"pmovsxdq", 0x66, 2, 0x25, UNARY | SCALAR}, {"pmovzxbw", 0x66, 2, 0x30, UNARY | SCALAR},
	{"pmovzxwd", 0x66, 2, 0x33, UNARY | SCALAR}, {"pmovzxdq", 0x66, 2, 0x35, UNARY | SCALAR},
};

struct Raw {
	const char *n, *bytes;
	uint8_t len, flags;
};
#define RAW(n, s, f) {n, s, sizeof(s) - 1, f}
const Raw raws[] = {
	RAW("leave", "\xc9", 0), RAW("leaveq", "\xc9", ONLY64), RAW("leavel", "\xc9", ONLY32), RAW("ud2", "\x0f\x0b", 0), RAW("nop", "\x90", REP),
	RAW("endbr64", "\xf3\x0f\x1e\xfa", 0), RAW("mfence", "\x0f\xae\xf0", 0), RAW("lfence", "\x0f\xae\xe8", 0),
	RAW("sfence", "\x0f\xae\xf8", 0), RAW("pause", "\xf3\x90", 0), RAW("rdtsc", "\x0f\x31", 0),
	RAW("rdtscp", "\x0f\x01\xf9", 0), RAW("cpuid", "\x0f\xa2", 0), RAW("syscall", "\x0f\x05", ONLY64), RAW("hlt", "\xf4", 0),
	RAW("int3", "\xcc", 0), RAW("cld", "\xfc", 0), RAW("std", "\xfd", 0), RAW("clc", "\xf8", 0), RAW("stc", "\xf9", 0),
	RAW("cmc", "\xf5", 0), RAW("cli", "\xfa", 0), RAW("sti", "\xfb", 0), RAW("lahf", "\x9f", 0), RAW("sahf", "\x9e", 0),
	RAW("cltd", "\x99", 0), RAW("cdq", "\x99", 0), RAW("cqto", "\x48\x99", ONLY64), RAW("cqo", "\x48\x99", ONLY64),
	RAW("cwtd", "\x66\x99", 0), RAW("cltq", "\x48\x98", ONLY64), RAW("cdqe", "\x48\x98", ONLY64), RAW("cwtl", "\x98", 0),
	RAW("cbtw", "\x66\x98", 0), RAW("pushf", "\x9c", 0), RAW("pushfq", "\x9c", ONLY64), RAW("pushfl", "\x9c", ONLY32), RAW("popf", "\x9d", 0),
	RAW("popfq", "\x9d", ONLY64), RAW("popfl", "\x9d", ONLY32), RAW("pushal", "\x60", ONLY32),
	RAW("popal", "\x61", ONLY32), RAW("movsb", "\xa4", REP), RAW("movsl", "\xa5", REP), RAW("movsq", "\x48\xa5", REP | ONLY64),
	RAW("stosb", "\xaa", REP), RAW("stosl", "\xab", REP), RAW("stosq", "\x48\xab", REP | ONLY64), RAW("lodsb", "\xac", REP),
	RAW("lodsl", "\xad", REP), RAW("lodsq", "\x48\xad", REP | ONLY64), RAW("scasb", "\xae", REP), RAW("scasl", "\xaf", REP),
	RAW("scasq", "\x48\xaf", REP | ONLY64), RAW("cmpsb", "\xa6", REP), RAW("cmpsl", "\xa7", REP), RAW("cmpsq", "\x48\xa7", REP | ONLY64),
	RAW("emms", "\x0f\x77", 0), RAW("fnop", "\xd9\xd0", 0), RAW("fchs", "\xd9\xe0", 0), RAW("fabs", "\xd9\xe1", 0),
	RAW("ftst", "\xd9\xe4", 0), RAW("fxam", "\xd9\xe5", 0), RAW("fld1", "\xd9\xe8", 0), RAW("fldl2t", "\xd9\xe9", 0),
	RAW("fldl2e", "\xd9\xea", 0), RAW("fldpi", "\xd9\xeb", 0), RAW("fldlg2", "\xd9\xec", 0), RAW("fldln2", "\xd9\xed", 0),
	RAW("fldz", "\xd9\xee", 0), RAW("f2xm1", "\xd9\xf0", 0), RAW("fyl2x", "\xd9\xf1", 0), RAW("fptan", "\xd9\xf2", 0),
	RAW("fpatan", "\xd9\xf3", 0), RAW("fprem1", "\xd9\xf5", 0), RAW("fprem", "\xd9\xf8", 0), RAW("fyl2xp1", "\xd9\xf9", 0),
	RAW("fsqrt", "\xd9\xfa", 0), RAW("fsincos", "\xd9\xfb", 0), RAW("frndint", "\xd9\xfc", 0), RAW("fscale", "\xd9\xfd", 0),
	RAW("fsin", "\xd9\xfe", 0), RAW("fcos", "\xd9\xff", 0), RAW("fnclex", "\xdb\xe2", 0), RAW("fninit", "\xdb\xe3", 0),
};

struct Table {
	std::unordered_map<std::string_view, Insn> t;
	std::deque<std::string> names;

	Insn &add(const std::string &n, const Insn &i) {
		names.push_back(n);
		return t.emplace(names.back(), i).first->second; // the first one stays
	}
	// NAME, NAMEb, NAMEw, NAMEl, NAMEq
	void sized(const std::string &n, Insn i, bool byte = true) {
		add(n, i);
		static const struct {
			char c;
			uint8_t s;
		} sizes[] = {{'b', 1}, {'w', 2}, {'l', 4}, {'q', 8}};
		for (auto &s : sizes) {
			if (s.s == 1 && !byte)
				continue;
			i.size = s.s;
			add(n + s.c, i);
		}
	}
	static Insn make(Form f, uint8_t pfx, uint8_t map, uint8_t op, uint8_t ext = 0, uint8_t flags = 0, uint8_t op2 = 0) {
		Insn i;
		i.form = f;
		i.pfx = pfx;
		i.map = map;
		i.op = op;
		i.ext = ext;
		i.flags = flags;
		i.op2 = op2;
		return i;
	}

	Table() {
		t.reserve(2048);
		for (const Raw &r : raws) {
			Insn i;
			i.raw = r.bytes;
			i.nraw = r.len;
			i.flags = r.flags;
			add(r.n, i);
		}
		for (auto &c : conditions) { // the plain names first: cmovl is "less", not a suffix
			std::string n = c.n;
			add("j" + n, make(F_JCC, 0, 0, (uint8_t)c.cc));
			add("set" + n, make(F_SETCC, 0, 1, (uint8_t)(0x90 + c.cc)));
			add("cmov" + n, make(F_LOAD, 0, 1, (uint8_t)(0x40 + c.cc)));
		}
		for (auto &c : conditions)
			sized(std::string("cmov") + c.n, make(F_LOAD, 0, 1, (uint8_t)(0x40 + c.cc)), false);
		const char *alu[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
		for (int i = 0; i < 8; i++)
			sized(alu[i], make(F_ALU, 0, 0, 0, (uint8_t)i, i == 7 ? 0 : LOCK));
		sized("test", make(F_TEST, 0, 0, 0));
		sized("mov", make(F_MOV, 0, 0, 0));
		sized("movabs", make(F_MOVABS, 0, 0, 0), false);
		sized("lea", make(F_LEA, 0, 0, 0x8d), false);
		static const struct {
			const char *n;
			uint8_t from, to, op, map;
		} ext[] = {{"movzbw", 1, 2, 0xb6, 1}, {"movzbl", 1, 4, 0xb6, 1}, {"movzbq", 1, 8, 0xb6, 1}, {"movzwl", 2, 4, 0xb7, 1},
		           {"movzwq", 2, 8, 0xb7, 1}, {"movsbw", 1, 2, 0xbe, 1}, {"movsbl", 1, 4, 0xbe, 1}, {"movsbq", 1, 8, 0xbe, 1},
		           {"movswl", 2, 4, 0xbf, 1}, {"movswq", 2, 8, 0xbf, 1}, {"movslq", 4, 8, 0x63, 0}};
		for (auto &e : ext)
			add(e.n, make(F_MOVX, 0, e.map, e.op, e.from)).size = e.to;
		sized("imul", make(F_IMUL, 0, 0, 0, 5));
		static const struct {
			const char *n;
			uint8_t ext;
		} shifts[] = {{"rol", 0}, {"ror", 1}, {"rcl", 2}, {"rcr", 3}, {"shl", 4}, {"sal", 4}, {"shr", 5}, {"sar", 7}};
		for (auto &s : shifts)
			sized(s.n, make(F_SHIFT, 0, 0, 0, s.ext));
		sized("shld", make(F_SHLD, 0, 1, 0xa4), false);
		sized("shrd", make(F_SHLD, 0, 1, 0xac), false);
		sized("not", make(F_UNARY, 0, 0, 0xf6, 2, LOCK));
		sized("neg", make(F_UNARY, 0, 0, 0xf6, 3, LOCK));
		sized("mul", make(F_UNARY, 0, 0, 0xf6, 4));
		sized("div", make(F_UNARY, 0, 0, 0xf6, 6));
		sized("idiv", make(F_UNARY, 0, 0, 0xf6, 7));
		sized("inc", make(F_UNARY, 0, 0, 0xfe, 0, LOCK));
		sized("dec", make(F_UNARY, 0, 0, 0xfe, 1, LOCK));
		sized("xchg", make(F_XCHG, 0, 0, 0x86, 0, LOCK));
		sized("xadd", make(F_XADD, 0, 1, 0xc0, 0, LOCK));
		sized("cmpxchg", make(F_XADD, 0, 1, 0xb0, 0, LOCK));
		sized("bt", make(F_BT, 0, 1, 0xa3, 4), false);
		sized("bts", make(F_BT, 0, 1, 0xab, 5, LOCK), false);
		sized("btr", make(F_BT, 0, 1, 0xb3, 6, LOCK), false);
		sized("btc", make(F_BT, 0, 1, 0xbb, 7, LOCK), false);
		sized("bsf", make(F_LOAD, 0, 1, 0xbc), false);
		sized("bsr", make(F_LOAD, 0, 1, 0xbd), false);
		sized("popcnt", make(F_LOAD, 0xf3, 1, 0xb8), false);
		sized("tzcnt", make(F_LOAD, 0xf3, 1, 0xbc), false);
		sized("lzcnt", make(F_LOAD, 0xf3, 1, 0xbd), false);
		add("cmpxchg8b", make(F_RM, 0, 1, 0xc7, 1, LOCK));
		add("cmpxchg16b", make(F_RM, 0, 1, 0xc7, 1, LOCK)).size = 8;
		static const struct {
			const char *suffix;
			uint8_t only;
		} words[] = {{"", 0}, {"q", ONLY64}, {"l", ONLY32}};
		for (auto &w : words) {
			std::string x = w.suffix;
			add("jmp" + x, make(F_JMP, 0, 0, 0xe9, 4, w.only));
			add("call" + x, make(F_CALL, 0, 0, 0xe8, 2, w.only));
			add("push" + x, make(F_PUSH, 0, 0, 0xff, 6, w.only));
			add("pop" + x, make(F_POP, 0, 0, 0x8f, 0, w.only));
			add("ret" + x, make(F_RET, 0, 0, 0xc3, 0, REP | w.only));
		}
		for (const char *n : {"bswap", "bswapl", "bswapq"})
			add(n, make(F_BSWAP, 0, 1, 0xc8)).size = n[5] == 'l' ? 4 : n[5] == 'q' ? 8 : 0;
		add("int", make(F_INT, 0, 0, 0xcd));
		add("lock", make(F_PREFIX, 0, 0, 0xf0));
		for (const char *n : {"rep", "repe", "repz"})
			add(n, make(F_PREFIX, 0, 0, 0xf3));
		for (const char *n : {"repne", "repnz"})
			add(n, make(F_PREFIX, 0, 0, 0xf2));
		add("data16", make(F_PREFIX, 0, 0, 0x66));
		add("rex64", make(F_PREFIX, 0, 0, 0x48, 0, ONLY64));
		static const struct {
			const char *n;
			uint8_t map, op, ext;
		} rm[] = {{"prefetchnta", 1, 0x18, 0}, {"prefetcht0", 1, 0x18, 1}, {"prefetcht1", 1, 0x18, 2},
		          {"prefetcht2", 1, 0x18, 3}, {"ldmxcsr", 1, 0xae, 2}, {"stmxcsr", 1, 0xae, 3}, {"clflush", 1, 0xae, 7},
		          {"fnstcw", 0, 0xd9, 7}, {"fldcw", 0, 0xd9, 5}, {"fldt", 0, 0xdb, 5}, {"fstpt", 0, 0xdb, 7},
		          {"flds", 0, 0xd9, 0}, {"fldl", 0, 0xdd, 0}, {"fsts", 0, 0xd9, 2}, {"fstl", 0, 0xdd, 2},
		          {"fstps", 0, 0xd9, 3}, {"fstpl", 0, 0xdd, 3}, {"filds", 0, 0xdf, 0}, {"fildl", 0, 0xdb, 0},
		          {"fildq", 0, 0xdf, 5}, {"fildll", 0, 0xdf, 5}, {"fistps", 0, 0xdf, 3}, {"fistpl", 0, 0xdb, 3},
		          {"fistpq", 0, 0xdf, 7}, {"fistpll", 0, 0xdf, 7}, {"fisttps", 0, 0xdf, 1}, {"fisttpl", 0, 0xdb, 1},
		          {"fisttpq", 0, 0xdd, 1}, {"fisttpll", 0, 0xdd, 1}};
		for (auto &r : rm)
			add(r.n, make(F_RM, 0, r.map, r.op, r.ext));
		add("fld", make(F_X87ST, 0, 0, 0xd9, 0xc0, UNARY));
		add("fstp", make(F_X87ST, 0, 0, 0xdd, 0xd8, UNARY));
		add("fxch", make(F_X87ST, 0, 0, 0xd9, 0xc8));

		static const struct {
			const char *n;
			uint8_t op;
		} arith[] = {{"add", 0x58}, {"mul", 0x59}, {"sub", 0x5c}, {"min", 0x5d}, {"div", 0x5e}, {"max", 0x5f}};
		auto both = [&](const std::string &n, uint8_t pfx, uint8_t map, uint8_t op, uint8_t flags) {
			add(n, make(F_SSE, pfx, map, op, 0, flags));
			add("v" + n, make(F_VSSE, pfx, map, op, 0, flags));
		};
		for (auto &a : arith) {
			std::string n = a.n;
			both(n + "ps", 0, 1, a.op, 0);
			both(n + "pd", 0x66, 1, a.op, 0);
			both(n + "ss", 0xf3, 1, a.op, SCALAR);
			both(n + "sd", 0xf2, 1, a.op, SCALAR);
		}
		for (const SseRow &r : sse)
			both(r.n, r.pfx, r.map, r.op, r.flags);
		static const SseRow immediate[] = {
			{"shufps", 0, 1, 0xc6, 0}, {"shufpd", 0x66, 1, 0xc6, 0}, {"pshufd", 0x66, 1, 0x70, UNARY},
			{"pshuflw", 0xf2, 1, 0x70, UNARY}, {"pshufhw", 0xf3, 1, 0x70, UNARY}, {"cmpps", 0, 1, 0xc2, 0},
			{"cmppd", 0x66, 1, 0xc2, 0}, {"cmpss", 0xf3, 1, 0xc2, SCALAR}, {"cmpsd", 0xf2, 1, 0xc2, SCALAR},
			{"roundps", 0x66, 3, 0x08, UNARY}, {"roundpd", 0x66, 3, 0x09, UNARY}, {"roundss", 0x66, 3, 0x0a, SCALAR},
			{"roundsd", 0x66, 3, 0x0b, SCALAR}, {"palignr", 0x66, 3, 0x0f, 0}, {"blendps", 0x66, 3, 0x0c, 0},
			{"pblendw", 0x66, 3, 0x0e, 0}};
		for (const SseRow &r : immediate) {
			add(r.n, make(F_SSEI, r.pfx, r.map, r.op, 0, r.flags));
			add(std::string("v") + r.n, make(F_VSSEI, r.pfx, r.map, r.op, 0, r.flags));
		}
		static const struct {
			const char *n;
			uint8_t pfx, load, store, flags;
		} moves[] = {{"movups", 0, 0x10, 0x11, 0}, {"movupd", 0x66, 0x10, 0x11, 0}, {"movaps", 0, 0x28, 0x29, 0},
		             {"movapd", 0x66, 0x28, 0x29, 0}, {"movdqa", 0x66, 0x6f, 0x7f, 0}, {"movdqu", 0xf3, 0x6f, 0x7f, 0},
		             {"movss", 0xf3, 0x10, 0x11, SCALAR}, {"movsd", 0xf2, 0x10, 0x11, SCALAR}};
		for (auto &m : moves) {
			add(m.n, make(F_SSEMOV, m.pfx, 1, m.load, 0, m.flags, m.store));
			add(std::string("v") + m.n, make(F_VMOV, m.pfx, 1, m.load, 0, m.flags, m.store));
		}
		static const struct {
			const char *n;
			uint8_t pfx, load, store;
		} halves[] = {{"movlps", 0, 0x12, 0x13}, {"movlpd", 0x66, 0x12, 0x13}, {"movhps", 0, 0x16, 0x17},
		              {"movhpd", 0x66, 0x16, 0x17}};
		for (auto &m : halves)
			add(m.n, make(F_SSEMOV, m.pfx, 1, m.load, 0, UNARY, m.store)); // UNARY here: no register to register
		add("movhlps", make(F_SSE, 0, 1, 0x12, 0, REP)); // REP here: no memory operand
		add("movlhps", make(F_SSE, 0, 1, 0x16, 0, REP));
		add("movntps", make(F_SSESTORE, 0, 1, 0x2b));
		add("movntpd", make(F_SSESTORE, 0x66, 1, 0x2b));
		add("movntdq", make(F_SSESTORE, 0x66, 1, 0xe7));
		static const struct {
			const char *n;
			uint8_t by, op, ext;
		} vshift[] = {{"psrlw", 0xd1, 0x71, 2}, {"psrld", 0xd2, 0x72, 2}, {"psrlq", 0xd3, 0x73, 2}, {"psraw", 0xe1, 0x71, 4},
		              {"psrad", 0xe2, 0x72, 4}, {"psllw", 0xf1, 0x71, 6}, {"pslld", 0xf2, 0x72, 6}, {"psllq", 0xf3, 0x73, 6},
		              {"psrldq", 0, 0x73, 3}, {"pslldq", 0, 0x73, 7}};
		for (auto &s : vshift)
			add(s.n, make(F_SSESHIFT, 0x66, 1, s.by, s.ext, 0, s.op));
		add("movd", make(F_MOVD, 0x66, 1, 0x6e));
		add("vmovd", make(F_VMOVD, 0x66, 1, 0x6e));
		for (const char *k : {"ss", "sd"}) {
			uint8_t pfx = k[1] == 's' ? 0xf3 : 0xf2;
			std::string n = std::string("cvtsi2") + k;
			add(n, make(F_CVTSI2, pfx, 1, 0x2a));
			add(n + "l", make(F_CVTSI2, pfx, 1, 0x2a)).size = 4;
			add(n + "q", make(F_CVTSI2, pfx, 1, 0x2a)).size = 8;
			for (int trunc = 0; trunc < 2; trunc++) {
				n = std::string(trunc ? "cvtt" : "cvt") + k + "2si";
				uint8_t op = trunc ? 0x2c : 0x2d;
				add(n, make(F_CVT2SI, pfx, 1, op));
				add(n + "l", make(F_CVT2SI, pfx, 1, op)).size = 4;
				add(n + "q", make(F_CVT2SI, pfx, 1, op)).size = 8;
			}
		}
		add("movmskps", make(F_MOVMSK, 0, 1, 0x50));
		add("movmskpd", make(F_MOVMSK, 0x66, 1, 0x50));
		add("pmovmskb", make(F_MOVMSK, 0x66, 1, 0xd7));
		add("vzeroupper", make(F_VZERO, 0, 1, 0x77));
		add("vextracti128", make(F_VEXTRACT, 0x66, 3, 0x39));
		add("vextractf128", make(F_VEXTRACT, 0x66, 3, 0x19));
		add("vbroadcastss", make(F_VBROADCAST, 0x66, 2, 0x18));
		add("vbroadcastsd", make(F_VBROADCAST, 0x66, 2, 0x19, 0, REP)); // to ymm only
		add("vpbroadcastb", make(F_VBROADCAST, 0x66, 2, 0x78));
		add("vpbroadcastw", make(F_VBROADCAST, 0x66, 2, 0x79));
		add("vpbroadcastd", make(F_VBROADCAST, 0x66, 2, 0x58));
		add("vpbroadcastq", make(F_VBROADCAST, 0x66, 2, 0x59));
	}
} table;

struct Encoder {
	Asm &as;
	std::string_view name;
	uint8_t lock = 0, rep = 0;
	Op ops[4];
	int n = 0;
	const bool i386 = as.arch == Arch::I386;
	const Class address = i386 ? R32 : R64;
	Encoder(Asm &a, std::string_view i) : as(a), name(i) {}
	bool relaxed_got = false; // the instruction is one of those whose GOT load the linker may rewrite
	bool is_lea = false;

	[[noreturn]] void bad() { refuse("operands not supported: " + std::string(name)); }

	// ---- operands ----

	Op reg_operand() {
		as.p++; // %
		const char *q = as.p;
		while ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9'))
			q++;
		std::string_view r(as.p, (size_t)(q - as.p));
		as.p = q;
		Op o;
		if (!lookup(r, o)) {
			if (r == "st") {
				o.cls = ST;
				if (*as.p == '(') {
					if (as.p[1] < '0' || as.p[1] > '7' || as.p[2] != ')')
						refuse("bad register");
					o.num = (uint8_t)(as.p[1] - '0');
					as.p += 3;
				}
				return o;
			}
			if ((r == "fs" || r == "gs") && *as.p == ':') {
				as.p++;
				o = mem_operand();
				o.seg = r == "fs" ? 0x64 : 0x65;
				return o;
			}
			refuse("register not supported: %" + std::string(r));
		}
		if (i386 && (o.cls == R64 || o.num > 7 || (o.cls == R8 && o.num > 3 && !o.high)))
			refuse("register not supported on i386: %" + std::string(r));
		return o;
	}

	static bool lookup(std::string_view r, Op &o) {
		size_t k = r.size();
		if (k < 2 || k > 5)
			return false;
		auto num = [](std::string_view s, uint8_t &v) {
			if (s.size() == 1 && s[0] >= '0' && s[0] <= '9')
				v = (uint8_t)(s[0] - '0');
			else if (s.size() == 2 && s[0] == '1' && s[1] >= '0' && s[1] <= '5')
				v = (uint8_t)(10 + s[1] - '0');
			else
				return false;
			return true;
		};
		if (r[0] == 'x' || r[0] == 'y') {
			o.cls = r[0] == 'x' ? XMM : YMM;
			return k >= 4 && r[1] == 'm' && r[2] == 'm' && num(r.substr(3), o.num);
		}
		if (r[0] == 'r' && r[1] >= '0' && r[1] <= '9') {
			char c = r[k - 1];
			o.cls = c == 'd' ? R32 : c == 'w' ? R16 : c == 'b' ? R8 : R64;
			return num(r.substr(1, k - 1 - (o.cls != R64)), o.num) && o.num >= 8;
		}
		static const char names[8][3] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
		if (k == 3 && (r[0] == 'r' || r[0] == 'e')) {
			o.cls = r[0] == 'r' ? R64 : R32;
			for (int i = 0; i < 8; i++)
				if (r[1] == names[i][0] && r[2] == names[i][1]) {
					o.num = (uint8_t)i;
					return true;
				}
			// fall through: no 3-letter byte register starts with r or e
			return false;
		}
		if (k == 2) {
			for (int i = 0; i < 8; i++)
				if (r[0] == names[i][0] && r[1] == names[i][1]) {
					o.cls = R16;
					o.num = (uint8_t)i;
					return true;
				}
			for (int i = 0; i < 4; i++)
				if (r[0] == names[i][0] && (r[1] == 'l' || r[1] == 'h')) {
					o.cls = R8;
					o.high = r[1] == 'h';
					o.num = (uint8_t)(i + (o.high ? 4 : 0));
					return true;
				}
			return false;
		}
		if (k == 3 && r[2] == 'l')
			for (int i = 4; i < 8; i++)
				if (r[0] == names[i][0] && r[1] == names[i][1]) {
					o.cls = R8;
					o.num = (uint8_t)i;
					return true;
				}
		return false;
	}

	Op mem_operand() {
		Op o;
		o.kind = Op::Mem;
		as.ws();
		bool paren = false;
		if (*as.p == '(') { // a base or an index, or a parenthesized expression
			const char *q = as.p + 1;
			while (*q == ' ' || *q == '\t')
				q++;
			paren = *q == '%' || *q == ',';
		}
		if (!paren) {
			o.v = as.expr(&o.rel);
			o.disp = true;
			if (i386 && o.v.constant() && o.v.c > INT32_MAX && o.v.c <= (int64_t)UINT32_MAX)
				o.v.c = (int32_t)o.v.c;
		}
		if (!as.eat('('))
			return o;
		as.ws();
		auto address_reg = [&]() {
			as.ws();
			if (*as.p != '%')
				refuse("register expected");
			if (!i386 && !strncmp(as.p, "%rip", 4)) {
				as.p += 4;
				o.rip = true;
				return (int8_t)-1;
			}
			Op r = reg_operand();
			if (r.cls != address)
				refuse("address register not supported");
			return (int8_t)r.num;
		};
		if (*as.p != ',' && *as.p != ')')
			o.base = address_reg();
		if (as.eat(',')) {
			o.index = address_reg();
			if (o.rip || o.index == 4)
				refuse("bad index register");
			if (as.eat(',')) {
				int64_t s = as.constant();
				o.scale = s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : s == 8 ? 3 : 9;
				if (o.scale == 9)
					refuse("bad scale");
			}
		}
		if (!o.rip && o.base < 0 && o.index < 0)
			refuse("empty address");
		as.expect(')');
		return o;
	}

	void operands() {
		if (as.at_end())
			return;
		do {
			if (n == 4)
				refuse("too many operands");
			as.ws();
			bool star = as.eat('*');
			as.ws();
			Op &o = ops[n];
			if (*as.p == '$') {
				as.p++;
				o = Op();
				o.kind = Op::Imm;
				o.v = as.expr(&o.rel);
			} else if (*as.p == '%')
				o = reg_operand();
			else
				o = mem_operand();
			o.star = star;
			n++;
		} while (as.eat(','));
	}

	// ---- encoding ----

	static int size_of(const Op &o) {
		return o.cls == R8 ? 1 : o.cls == R16 ? 2 : o.cls == R32 ? 4 : o.cls == R64 ? 8 : 0;
	}
	static Class class_of(int size) { return size == 1 ? R8 : size == 2 ? R16 : size == 4 ? R32 : R64; }

	// the operand size: the suffix's, and all general registers must agree with it
	int size(const Insn &i, int first, int last) {
		int s = i.size;
		for (int k = first; k <= last; k++)
			if (ops[k].gpr()) {
				if (s && s != size_of(ops[k]))
					bad();
				s = size_of(ops[k]);
			} else if (ops[k].kind == Op::Reg)
				bad();
		if (i386 && s == 8)
			bad();
		if (!s)
			refuse("operand size not known: " + std::string(name));
		return s;
	}

	void prefixes(const Op *rm, int size, uint8_t pfx) {
		if (rm && rm->seg)
			as.byte(rm->seg);
		if (size == 2 || pfx == 0x66)
			as.byte(0x66);
		if (rep)
			as.byte(rep);
		if (lock)
			as.byte(lock);
		if (pfx && pfx != 0x66)
			as.byte(pfx);
	}

	// REX from W and the operands. reg may be null (an opcode extension, or none).
	void rex(bool w, const Op *reg, const Op *rm) {
		int r = w ? 8 : 0;
		bool need = w, high = false;
		auto byte_reg = [&](const Op *o) {
			if (o->is(R8)) {
				high |= o->high;
				need |= !o->high && o->num >= 4;
			}
		};
		if (reg) {
			byte_reg(reg);
			if (reg->num >= 8)
				r |= 4;
		}
		if (rm) {
			if (rm->kind == Op::Reg) {
				byte_reg(rm);
				if (rm->num >= 8)
					r |= 1;
			} else {
				if (rm->base >= 8)
					r |= 1;
				if (rm->index >= 8)
					r |= 2;
			}
		}
		if (r || need) {
			if (high)
				refuse("a high byte register with a REX prefix");
			as.byte(0x40 | r);
		}
	}

	void opcode(uint8_t map, uint8_t op) {
		if (map)
			as.byte(0x0f);
		if (map == 2)
			as.byte(0x38);
		if (map == 3)
			as.byte(0x3a);
		as.byte(op);
	}

	void displacement(const Op &m, int trailing, bool rex) {
		uint8_t rel = m.rel;
		Value v = m.v;
		if (m.rip) {
			if (v.constant())
				refuse("a constant relative to rip"); // gas makes it relative to the instruction, with a warning
			RType t = R_PC32;
			if (rel == R_GOTPCREL)
				t = !relaxed_got || !as.relax_relocs ? R_GOTPCREL : rex ? R_REX_GOTPCRELX : R_GOTPCRELX;
			else if ((rel == R_GOTTPOFF && relaxed_got && rex) || ((rel == R_TLSGD || rel == R_TLSLD) && is_lea))
				t = (RType)rel;
			else if (rel)
				refuse("relocation not supported in an address");
			v.c -= 4 + trailing;
			as.fixup(v, 4, t, true);
			return;
		}
		if (rel && rel != R_TPOFF32 && rel != R_DTPOFF32)
			refuse("relocation not supported in an address");
		if (v.constant()) {
			if (v.c < INT32_MIN || v.c > INT32_MAX)
				refuse("displacement out of range");
			as.emit((uint64_t)v.c, 4);
		} else
			as.fixup(v, 4, rel ? (RType)rel : R_32S);
	}

	// ModRM, SIB and displacement. trailing: the size of the immediate that follows.
	void modrm(int reg, const Op &rm, int trailing, bool rex = false) {
		reg = (reg & 7) << 3;
		if (rm.kind == Op::Reg) {
			as.byte(0xc0 | reg | (rm.num & 7));
			return;
		}
		if (rm.kind != Op::Mem)
			bad();
		if (rm.rip) {
			as.byte(reg | 5);
			return displacement(rm, trailing, rex);
		}
		if (rm.rel == R_GOTPCREL)
			refuse("@gotpcrel without %rip");
		if (i386 && rm.base < 0 && rm.index < 0) {
			as.byte(reg | 5);
			return displacement(rm, trailing, rex);
		}
		int scale = rm.scale << 6, index = rm.index < 0 ? 4 : rm.index & 7;
		if (rm.base < 0) {
			as.byte(reg | 4);
			as.byte(scale | index << 3 | 5);
			return displacement(rm, trailing, rex);
		}
		int base = rm.base & 7, mod = 2;
		if (rm.v.constant())
			mod = !rm.v.c && base != 5 ? 0 : rm.v.c >= -128 && rm.v.c <= 127 ? 1 : 2;
		if (rm.index >= 0 || base == 4) {
			as.byte(mod << 6 | reg | 4);
			as.byte(scale | index << 3 | base);
		} else
			as.byte(mod << 6 | reg | base);
		if (mod == 1)
			as.byte((int)rm.v.c);
		else if (mod == 2)
			displacement(rm, trailing, rex);
	}

	// an instruction with a register (or extension) and a register or memory operand
	void emit(int size, uint8_t pfx, uint8_t map, uint8_t op, const Op *reg, int ext, const Op &rm, int trailing = 0) {
		prefixes(rm.kind == Op::Mem ? &rm : nullptr, size, pfx);
		size_t at = as.cur->data.size();
		rex(size == 8, reg, &rm);
		bool has_rex = as.cur->data.size() != at;
		opcode(map, op);
		modrm(reg ? reg->num : ext, rm, trailing, has_rex);
	}

	// an immediate of an instruction of the given operand size, as gas takes it: wrapped to the size, sign extended
	int64_t wrap(int64_t v, int size) {
		if (size <= 2 && v > INT32_MAX && v <= (int64_t)UINT32_MAX)
			v = (int32_t)v; // QBE writes a negative halfword as an unsigned word
		bool fits = size == 1 ? v >= -128 && v <= 255 : size == 2 ? v >= -32768 && v <= 65535
		            : size == 4 ? v >= INT32_MIN && v <= (int64_t)UINT32_MAX : true;
		if (!fits)
			refuse("immediate out of range");
		return size == 1 ? (int8_t)v : size == 2 ? (int16_t)v : size == 4 ? (int32_t)v : v;
	}
	bool imm8(const Op &o, int size) {
		if (!o.v.constant())
			return false;
		int64_t v = wrap(o.v.c, size);
		return v >= -128 && v <= 127;
	}
	void immediate(const Op &o, int size) { // size 8: a sign-extended 32-bit one
		if (o.v.constant()) {
			int64_t v = wrap(o.v.c, size);
			if (size == 8 && (v < INT32_MIN || v > INT32_MAX))
				refuse("immediate out of range");
			as.emit((uint64_t)v, size == 8 ? 4 : size);
			return;
		}
		RType t = size == 8 ? R_32S : size == 4 ? R_32 : size == 2 ? R_16 : R_8;
		if (o.rel) {
			if ((o.rel != R_TPOFF32 && o.rel != R_DTPOFF32) || size < 4)
				refuse("relocation not supported in an immediate");
			t = (RType)o.rel;
		}
		as.fixup(o.v, size == 8 ? 4 : size, t);
	}
	uint8_t byte_immediate(const Op &o) {
		if (!o.imm() || !o.v.constant() || o.v.c < -128 || o.v.c > 255)
			bad();
		return (uint8_t)o.v.c;
	}

	// ---- VEX ----

	void vex(uint8_t pfx, uint8_t map, bool wide, uint8_t op, const Op &reg, int vvvv, const Op &rm, bool w = false,
	         int trailing = 0) {
		if (lock || rep)
			bad();
		if (rm.kind == Op::Mem && rm.seg)
			as.byte(rm.seg);
		bool r = reg.num >= 8, x = rm.kind == Op::Mem && rm.index >= 8;
		bool b = rm.kind == Op::Mem ? rm.base >= 8 : rm.num >= 8;
		int pp = pfx == 0x66 ? 1 : pfx == 0xf3 ? 2 : pfx == 0xf2 ? 3 : 0;
		int last = (~vvvv & 15) << 3 | wide << 2 | pp;
		if (!x && !b && !w && map == 1) {
			as.byte(0xc5);
			as.byte(!r << 7 | last);
		} else {
			as.byte(0xc4);
			as.byte(!r << 7 | !x << 6 | !b << 5 | map);
			as.byte(w << 7 | last);
		}
		as.byte(op);
		modrm(reg.num, rm, trailing);
	}

	static bool vector(const Op &o, Class c) { return o.is(c) || o.mem(); }

	void vex_instruction(const Insn &i) {
		Op *o = ops;
		uint8_t imm = 0;
		bool has_imm = i.form == F_VSSEI || i.form == F_VEXTRACT;
		if (has_imm) {
			if (n < 1)
				bad();
			imm = byte_immediate(ops[0]);
			o++;
		}
		int k = n - has_imm;
		switch (i.form) {
		case F_VSSE:
		case F_VSSEI: {
			bool unary = i.flags & UNARY;
			if (k != (unary ? 2 : 3))
				bad();
			Class c = o[k - 1].cls;
			if (o[k - 1].kind != Op::Reg || (c != XMM && c != YMM) || ((i.flags & SCALAR) && c == YMM) || !vector(o[0], c) ||
			    (!unary && !o[1].is(c)))
				bad();
			if (o[0].mem() && ((i.pfx == 0x66 && i.op == 0x5a) || (i.op == 0xe6 && i.pfx != 0xf3)))
				bad(); // vcvtpd2ps, vcvtpd2dq and vcvttpd2dq of memory need a size
			vex(i.pfx, i.map, c == YMM, i.op, o[k - 1], unary ? 0 : o[1].num, o[0], false, has_imm);
			break;
		}
		case F_VMOV: {
			if (k != 2)
				bad();
			bool store = o[1].mem();
			const Op &r = store ? o[0] : o[1], &m = store ? o[1] : o[0];
			Class c = r.cls;
			if (r.kind != Op::Reg || (c != XMM && c != YMM) || !vector(m, c))
				bad();
			if ((i.flags & SCALAR) && (c == YMM || !m.mem()))
				bad();
			if (!m.mem() && m.num >= 8 && r.num < 8) // the store form needs no third prefix byte
				vex(i.pfx, 1, c == YMM, i.op2, m, 0, r);
			else
				vex(i.pfx, 1, c == YMM, store ? i.op2 : i.op, r, 0, m);
			break;
		}
		case F_VEXTRACT:
			if (k != 2 || !o[0].is(YMM) || !vector(o[1], XMM))
				bad();
			vex(i.pfx, i.map, true, i.op, o[0], 0, o[1], false, 1);
			break;
		case F_VBROADCAST:
			if (k != 2 || !vector(o[0], XMM) || !(o[1].is(YMM) || (o[1].is(XMM) && !(i.flags & REP))))
				bad();
			vex(i.pfx, i.map, o[1].cls == YMM, i.op, o[1], 0, o[0]);
			break;
		case F_VMOVD:
			if (k != 2)
				bad();
			if (o[1].is(XMM) && (o[0].mem() || o[0].is(R32)))
				vex(i.pfx, 1, false, 0x6e, o[1], 0, o[0]);
			else if (o[0].is(XMM) && (o[1].mem() || o[1].is(R32)))
				vex(i.pfx, 1, false, 0x7e, o[0], 0, o[1]);
			else
				bad();
			break;
		case F_VZERO:
			if (k)
				bad();
			as.emit(0x77f8c5, 3);
			break;
		default: bad();
		}
		if (has_imm)
			as.byte(imm);
	}

	// ---- instructions ----

	// i386: between %al, %ax or %eax and an address
	bool short_mov(const Op &m, const Op &r, int s, uint8_t op) {
		if (!i386 || !m.mem() || m.base >= 0 || m.index >= 0 || r.num)
			return false;
		prefixes(&m, s, 0);
		as.byte(op | (s > 1));
		displacement(m, 0, false);
		return true;
	}

	void want(int k) {
		if (n != k)
			bad();
	}

	void branch(const Insn &i, int cc) {
		want(1);
		Op &t = ops[0];
		if (t.star || t.kind != Op::Mem) {
			if (!t.star || cc >= 0 || t.imm() || (t.kind == Op::Reg && t.cls != address))
				bad();
			relaxed_got = true;
			emit(4, 0, 0, 0xff, nullptr, i.ext, t); // 64-bit without REX.W
			return;
		}
		if (t.base >= 0 || t.index >= 0 || t.rip || t.seg || !t.v.add || t.v.sub || (t.rel && (t.rel != R_PLT32 || t.v.c)))
			bad();
		if (i.form != F_CALL && !t.rel) {
			Frag f;
			f.kind = cc >= 0 ? Frag::Jcc : Frag::Jmp;
			f.cc = (uint8_t)(cc >= 0 ? cc : 0);
			f.v = t.v;
			f.line = as.line;
			f.off = as.cur->here();
			as.cur->frags.push_back(f);
			return;
		}
		if (cc >= 0) {
			as.byte(0x0f);
			as.byte(0x80 + cc);
		} else
			as.byte(i.op);
		// gas chooses by what it knows of the symbol at this point
		const Sym *s = t.v.add;
		const Sym *d = s;
		for (int k = 0; d->has_equ && d->equ.add && k < 100; k++)
			d = d->equ.add;
		bool defined = d->sec || d->has_equ || d->common;
		if (i386) {
			if (t.rel && defined)
				refuse("@plt of a symbol defined here");
			t.v.c -= 4;
			return as.fixup(t.v, 4, t.rel ? R_PLT32 : R_PC32, true);
		}
		bool plt = t.rel || (!t.v.c && (s->weak || !defined || s->global || s->common));
		t.v.c -= 4;
		as.fixup(t.v, 4, plt ? R_CALL : R_PC32, true);
	}

	void run(const Insn &i) {
		Op &a = ops[0], &b = ops[1];
		if (i.flags & (i386 ? ONLY64 : ONLY32))
			refuse("instruction not supported: " + std::string(name));
		if (i386 && i.size == 8 && i.form != F_MOV)
			bad();
		if (lock && !((i.flags & LOCK) && i.form != F_SSE && n && (ops[n - 1].mem() || (i.form == F_XCHG && a.mem()))))
			refuse("lock " + std::string(name) + " is not supported");
		if (rep && (!(i.flags & REP) || (i.form != F_NONE && i.form != F_RET)))
			refuse("rep " + std::string(name) + " is not supported");
		for (int k = 0; k < n; k++)
			if (ops[k].star && i.form != F_JMP && i.form != F_CALL)
				bad();
		if (i.form >= F_VSSE)
			return vex_instruction(i);
		switch (i.form) {
		case F_NONE:
			want(0);
			if (rep)
				as.byte(rep);
			for (int k = 0; k < i.nraw; k++)
				as.byte((uint8_t)i.raw[k]);
			return;
		case F_RET:
			if (n) {
				want(1);
				if (!a.imm() || !a.v.constant() || a.v.c < 0 || a.v.c > 65535 || rep)
					bad();
				as.byte(0xc2);
				as.emit((uint64_t)a.v.c, 2);
				return;
			}
			if (rep)
				as.byte(rep);
			as.byte(0xc3);
			return;
		case F_INT: {
			want(1);
			uint8_t v = byte_immediate(a);
			if (v == 3)
				return as.byte(0xcc);
			as.byte(0xcd);
			as.byte(v);
			return;
		}
		case F_ALU: {
			want(2);
			int s = size(i, a.imm() ? 1 : 0, 1);
			if (a.imm()) {
				if (s > 1 && imm8(a, s)) {
					emit(s, 0, 0, 0x83, nullptr, i.ext, b, 1);
					as.byte((int)a.v.c);
				} else {
					if (b.gpr() && b.num == 0) {
						prefixes(nullptr, s, 0);
						rex(s == 8, nullptr, nullptr);
						as.byte(i.ext << 3 | (s > 1 ? 5 : 4));
					} else
						emit(s, 0, 0, s > 1 ? 0x81 : 0x80, nullptr, i.ext, b, s == 8 ? 4 : s);
					immediate(a, s);
				}
			} else if (a.mem()) {
				if (!b.gpr())
					bad();
				relaxed_got = s >= 4;
				emit(s, 0, 0, (uint8_t)(i.ext << 3 | 2 | (s > 1)), &b, 0, a);
			} else
				emit(s, 0, 0, (uint8_t)(i.ext << 3 | (s > 1)), &a, 0, b);
			return;
		}
		case F_TEST: {
			want(2);
			int s = size(i, a.imm() ? 1 : 0, 1);
			if (a.imm()) {
				if (b.gpr() && b.num == 0) {
					prefixes(nullptr, s, 0);
					rex(s == 8, nullptr, nullptr);
					as.byte(s > 1 ? 0xa9 : 0xa8);
				} else
					emit(s, 0, 0, s > 1 ? 0xf7 : 0xf6, nullptr, 0, b, s == 8 ? 4 : s);
				immediate(a, s);
				return;
			}
			bool swap = a.mem();
			if (swap && !b.gpr())
				bad();
			relaxed_got = s >= 4;
			emit(s, 0, 0, s > 1 ? 0x85 : 0x84, swap ? &b : &a, 0, swap ? a : b);
			return;
		}
		case F_MOV: {
			want(2);
			if (i.size == 8 && (a.is(XMM) || b.is(XMM)))
				return movq();
			int s = size(i, a.imm() ? 1 : 0, 1);
			if (a.imm()) {
				if (b.gpr()) {
					bool wide = s == 8 && a.v.constant() && (a.v.c < INT32_MIN || a.v.c > INT32_MAX);
					if (s == 8 && !wide)
						emit(8, 0, 0, 0xc7, nullptr, 0, b, 4);
					else {
						prefixes(nullptr, s, 0);
						rex(s == 8, nullptr, &b);
						as.byte((s > 1 ? 0xb8 : 0xb0) | (b.num & 7));
						if (wide) {
							as.emit((uint64_t)a.v.c, 8);
							return;
						}
					}
				} else
					emit(s, 0, 0, s > 1 ? 0xc7 : 0xc6, nullptr, 0, b, s == 8 ? 4 : s);
				immediate(a, s);
			} else if (a.mem()) {
				if (!b.gpr())
					bad();
				if (short_mov(a, b, s, 0xa0))
					return;
				relaxed_got = s >= 4;
				emit(s, 0, 0, s > 1 ? 0x8b : 0x8a, &b, 0, a);
			} else if (!short_mov(b, a, s, 0xa2))
				emit(s, 0, 0, s > 1 ? 0x89 : 0x88, &a, 0, b);
			return;
		}
		case F_MOVABS:
			want(2);
			if (!a.imm() || !b.is(R64) || (i.size && i.size != 8) || a.rel)
				bad();
			rex(true, nullptr, &b);
			as.byte(0xb8 | (b.num & 7));
			if (a.v.constant())
				as.emit((uint64_t)a.v.c, 8);
			else
				as.fixup(a.v, 8, R_64);
			return;
		case F_MOVX:
			want(2);
			if (!b.is(class_of(i.size)) || !(a.mem() || a.is(class_of(i.ext))))
				bad();
			emit(i.size, 0, i.map, i.op, &b, 0, a);
			return;
		case F_LEA:
			want(2);
			if (!a.mem() || a.seg || !b.gpr() || b.is(R8))
				bad();
			if (!i386 && !a.rip && !b.is(R64) && (!a.v.constant() || (a.base < 0 && a.index < 0))) // gas picks another relocation
				bad();
			is_lea = true;
			emit(size(i, 1, 1), 0, 0, 0x8d, &b, 0, a);
			return;
		case F_IMUL: {
			if (n == 1)
				return emit(size(i, 0, 0), 0, 0, i.size == 1 || a.is(R8) ? 0xf6 : 0xf7, nullptr, 5, a);
			if (a.imm()) {
				if (n != 2 && n != 3)
					bad();
				const Op &src = b, &dst = ops[n - 1];
				int s = size(i, 1, n - 1);
				if (!dst.gpr() || s == 1)
					bad();
				bool small = imm8(a, s);
				emit(s, 0, 0, small ? 0x6b : 0x69, &dst, 0, src, small ? 1 : s == 8 ? 4 : s);
				if (small)
					as.byte((int)a.v.c);
				else
					immediate(a, s);
				return;
			}
			want(2);
			int s = size(i, 0, 1);
			if (!b.gpr() || s == 1)
				bad();
			emit(s, 0, 1, 0xaf, &b, 0, a);
			return;
		}
		case F_SHIFT: {
			if (n == 1) {
				int s = size(i, 0, 0);
				return emit(s, 0, 0, s > 1 ? 0xd1 : 0xd0, nullptr, i.ext, a);
			}
			want(2);
			int s = size(i, 1, 1);
			if (a.is(R8) && a.num == 1 && !a.high)
				return emit(s, 0, 0, s > 1 ? 0xd3 : 0xd2, nullptr, i.ext, b);
			uint8_t v = byte_immediate(a);
			if (a.v.c < 0)
				bad(); // gas takes some of these
			if (v == 1)
				return emit(s, 0, 0, s > 1 ? 0xd1 : 0xd0, nullptr, i.ext, b);
			emit(s, 0, 0, s > 1 ? 0xc1 : 0xc0, nullptr, i.ext, b, 1);
			as.byte(v);
			return;
		}
		case F_SHLD: {
			want(3);
			int s = size(i, 1, 2);
			if (!b.gpr() || s == 1)
				bad();
			if (a.is(R8) && a.num == 1 && !a.high)
				return emit(s, 0, 1, i.op + 1, &b, 0, ops[2]);
			uint8_t v = byte_immediate(a);
			emit(s, 0, 1, i.op, &b, 0, ops[2], 1);
			as.byte(v);
			return;
		}
		case F_UNARY: {
			want(1);
			int s = size(i, 0, 0);
			if (a.imm())
				bad();
			if (i386 && i.op == 0xfe && a.gpr() && s > 1) {
				prefixes(nullptr, s, 0);
				as.byte(0x40 | i.ext << 3 | a.num);
				return;
			}
			return emit(s, 0, 0, i.op | (s > 1), nullptr, i.ext, a);
		}
		case F_XCHG: {
			want(2);
			if (a.imm() || b.imm() || (a.mem() && b.mem()))
				bad();
			int s = size(i, 0, 1);
			if (a.gpr() && b.gpr() && s > 1 && (a.num == 0 || b.num == 0)) {
				const Op &o = a.num == 0 ? b : a;
				if (o.num || s != 4 || i386) { // xchgl %eax, %eax clears the upper half: not a nop
					if (!o.num && s == 8) { // xchgq %rax, %rax is gas's nop
						as.byte(0x90);
						return;
					}
					prefixes(nullptr, s, 0);
					rex(s == 8, nullptr, &o);
					as.byte(0x90 | (o.num & 7));
					return;
				}
			}
			bool swap = a.mem();
			emit(s, 0, 0, s > 1 ? 0x87 : 0x86, swap ? &b : &a, 0, swap ? a : b);
			return;
		}
		case F_XADD: {
			want(2);
			int s = size(i, 0, 1);
			if (!a.gpr())
				bad();
			return emit(s, 0, 1, i.op | (s > 1), &a, 0, b);
		}
		case F_BT: {
			want(2);
			if (a.imm()) {
				int s = size(i, 1, 1);
				if (s == 1)
					bad();
				uint8_t v = byte_immediate(a);
				if (a.v.c < 0)
					bad();
				emit(s, 0, 1, 0xba, nullptr, i.ext, b, 1);
				as.byte(v);
				return;
			}
			int s = size(i, 0, 1);
			if (!a.gpr() || s == 1)
				bad();
			return emit(s, 0, 1, i.op, &a, 0, b);
		}
		case F_SETCC:
			want(1);
			if (!a.is(R8) && !a.mem())
				bad();
			return emit(1, 0, 1, i.op, nullptr, 0, a);
		case F_LOAD: {
			want(2);
			int s = size(i, 0, 1);
			if (!b.gpr() || s == 1 || a.imm())
				bad();
			return emit(s, i.pfx, 1, i.op, &b, 0, a);
		}
		case F_JCC: return branch(i, i.op);
		case F_JMP:
		case F_CALL: return branch(i, -1);
		case F_PUSH:
			want(1);
			if (a.imm()) {
				const int s = i386 ? 4 : 8;
				if (imm8(a, s)) {
					as.byte(0x6a);
					as.byte((int)a.v.c);
				} else {
					as.byte(0x68);
					immediate(a, s);
				}
				return;
			}
			[[fallthrough]];
		case F_POP:
			want(1);
			if (a.is(address)) {
				rex(false, nullptr, &a);
				as.byte((i.form == F_PUSH ? 0x50 : 0x58) | (a.num & 7));
			} else if (a.mem())
				emit(4, 0, 0, i.op, nullptr, i.ext, a);
			else
				bad();
			return;
		case F_BSWAP: {
			want(1);
			int s = size(i, 0, 0);
			if (!a.gpr() || s < 4)
				bad();
			rex(s == 8, nullptr, &a);
			as.byte(0x0f);
			as.byte(0xc8 | (a.num & 7));
			return;
		}
		case F_RM:
			want(1);
			if (!a.mem())
				bad();
			return emit(i.size == 8 ? 8 : 4, 0, i.map, i.op, nullptr, i.ext, a);
		case F_X87ST:
			if (!n && (i.flags & UNARY))
				bad();
			if (n > 1 || (n && !a.is(ST)))
				bad();
			as.byte(i.op);
			as.byte(i.ext + (n ? a.num : 1));
			return;
		case F_SSE:
			want(2);
			if (!b.is(XMM) || !vector(a, XMM) || ((i.flags & REP) && a.mem()))
				bad();
			return emit(4, i.pfx, i.map, i.op, &b, 0, a);
		case F_SSEI: {
			want(3);
			uint8_t v = byte_immediate(a);
			if (!ops[2].is(XMM) || !vector(b, XMM))
				bad();
			emit(4, i.pfx, i.map, i.op, &ops[2], 0, b, 1);
			as.byte(v);
			return;
		}
		case F_SSEMOV:
			want(2);
			if (b.is(XMM) && (a.mem() || (a.is(XMM) && !(i.flags & UNARY))))
				return emit(4, i.pfx, 1, i.op, &b, 0, a);
			if (a.is(XMM) && b.mem())
				return emit(4, i.pfx, 1, i.op2, &a, 0, b);
			bad();
		case F_SSESTORE:
			want(2);
			if (!a.is(XMM) || !b.mem())
				bad();
			return emit(4, i.pfx, 1, i.op, &a, 0, b);
		case F_SSESHIFT: {
			want(2);
			if (!b.is(XMM))
				bad();
			if (a.imm()) {
				uint8_t v = byte_immediate(a);
				if (a.v.c < 0)
					bad();
				emit(4, i.pfx, 1, i.op2, nullptr, i.ext, b, 1);
				as.byte(v);
				return;
			}
			if (!i.op || !vector(a, XMM))
				bad();
			return emit(4, i.pfx, 1, i.op, &b, 0, a);
		}
		case F_MOVD: {
			want(2);
			if (b.is(XMM) && (a.mem() || a.is(R32) || a.is(R64)))
				return emit(a.is(R64) ? 8 : 4, 0x66, 1, 0x6e, &b, 0, a);
			if (a.is(XMM) && (b.mem() || b.is(R32) || b.is(R64)))
				return emit(b.is(R64) ? 8 : 4, 0x66, 1, 0x7e, &a, 0, b);
			bad();
		}
		case F_CVTSI2: {
			want(2);
			if (!b.is(XMM) || a.imm())
				bad();
			int s = i.size;
			if (a.gpr()) {
				if (s && s != size_of(a))
					bad();
				s = size_of(a);
			} else if (!a.mem())
				bad();
			if (!s)
				s = 4;
			if (s < 4)
				bad();
			return emit(s, i.pfx, 1, i.op, &b, 0, a);
		}
		case F_CVT2SI: {
			want(2);
			int s = size(i, 1, 1);
			if (!b.gpr() || s < 4 || !vector(a, XMM))
				bad();
			return emit(s, i.pfx, 1, i.op, &b, 0, a);
		}
		case F_MOVMSK:
			want(2);
			if (!a.is(XMM) || !(b.is(R32) || b.is(R64)))
				bad();
			return emit(4, i.pfx, 1, i.op, &b, 0, a);
		default: bad();
		}
	}

	void movq() { // with an xmm register
		Op &a = ops[0], &b = ops[1];
		if (b.is(XMM)) {
			if (vector(a, XMM))
				return emit(4, 0xf3, 1, 0x7e, &b, 0, a);
			if (a.is(R64))
				return emit(8, 0x66, 1, 0x6e, &b, 0, a);
		} else if (b.mem())
			return emit(4, 0x66, 1, 0xd6, &a, 0, b);
		else if (b.is(R64))
			return emit(8, 0x66, 1, 0x7e, &a, 0, b);
		bad();
	}
};

} // namespace

void Asm::instruction(std::string_view name) {
	if (cur->nobits())
		refuse("code in a section with no contents");
	line_insn();
	cur->after_data = false;
	Encoder e(*this, name);
	for (;;) {
		if (*p != ' ' && *p != '\t' && !at_end())
			refuse("instruction not supported: " + std::string(e.name) + *p);
		auto it = table.t.find(e.name);
		if (it == table.t.end())
			refuse("instruction not supported: " + std::string(e.name));
		const Insn &i = it->second;
		if (i.form == F_PREFIX) {
			if ((i.flags & ONLY64) && arch == Arch::I386)
				refuse("instruction not supported: " + std::string(e.name));
			if (at_end()) { // on its own
				if (e.lock || e.rep)
					refuse("two prefixes");
				byte(i.op);
				cur->after_data = true;
				return;
			}
			if (i.op == 0xf0 && !e.lock)
				e.lock = i.op;
			else if ((i.op == 0xf3 || i.op == 0xf2) && !e.rep)
				e.rep = i.op;
			else
				refuse("prefix not supported before an instruction: " + std::string(e.name));
			e.name = this->name();
			if (e.name.empty())
				refuse("instruction expected");
			continue;
		}
		e.operands();
		e.run(i);
		return;
	}
}
