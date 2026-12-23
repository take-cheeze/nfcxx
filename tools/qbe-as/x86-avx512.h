// AVX-512 in EVEX, the mask registers, and the AVX2, FMA and other VEX instructions that x86-encode.h does not have. A table row has
// the encoding; the operands' shapes are few.
#pragma once
#include "x86-encode.h"

namespace qbeas::x86 {

enum Shape : uint8_t {
	V_RVM,   // rm, vvvv, reg
	V_RM,    // rm, reg
	V_MR,    // reg, rm: a store
	V_VM,    // rm, vvvv, with an opcode extension (a shift by an immediate)
	V_COUNT, // V_RVM, whose rm is xmm or 16 bytes
	V_GPR,   // V_RM of a general register
	V_KVEC,  // a mask register to a vector
	V_VECK,  // and back
	V_K3, V_K2, V_KSHIFT, V_KMOV, // of mask registers only, in VEX
	V_MOVD, V_MOVQ, V_MOVSCALAR, V_MASKBITS,
	V_INSERT, V_EXTRACT, // a general register or an element in memory, with an immediate
	V_FROMINT, V_TOINT,  // conversions of a scalar
	V_MASKSTORE,
	V_BLEND,             // V_RVM and a fourth register in the immediate's place
};
// how wide what is in memory is, and so rm as a register: the vector's, a part of it, or a number of bytes
enum Tuple : uint8_t { T_FULL, T_HALF, T_QUARTER, T_EIGHTH, T_ONE, T_16, T_32, T_DUP };
enum : uint32_t {
	F_IMM = 1, F_K = 2 /* the destination is a mask register */, F_ROUND = 4, F_SAE = 8, F_SCALAR = 16,
	F_VEX = 32 /* there is a VEX form too */, F_VEXW0 = 64 /* with W 0 */, F_ONLYVEX = 128, F_NOMASK = 256, F_WIDE = 512 /* no xmm */,
	F_NARROW = 1024 /* the destination is half as wide */, F_MEM = 2048 /* rm is memory */, F_B = 4096 /* {1toN} */,
	F_ONLYY = 8192 /* ymm */, F_NOZERO = 16384, F_REG = 32768,
};

struct VInsn {
	Shape shape;
	uint8_t pp, map, op, w, ext;
	Tuple tuple;
	uint32_t flags;
	int8_t predicate = -1; // an immediate that the name says
	uint8_t elem = 0;      // T_ONE: its bytes (else 4 or 8 by W)
};

struct VTable {
	std::unordered_map<std::string, VInsn> t; // with a "$" at the end: with an immediate first, of a name that has both
	void add(const std::string &n, const VInsn &i) { t.emplace(n, i); }
	// NAMEps and NAMEpd (NAMEss and NAMEsd: with 0xf3 and 0xf2 in place of 0 and 0x66)
	void fp(const std::string &n, uint8_t map, uint8_t op, Shape s, uint32_t f, bool prefixed = false, const char *sfx = "ps pd") {
		add(n + std::string(sfx, 2), {s, (uint8_t)(prefixed ? 1 : 0), map, op, 0, 0, T_FULL, f | F_B});
		add(n + std::string(sfx + 3, 2), {s, 1, map, op, 1, 0, T_FULL, f | F_B});
	}
	void scalar(const std::string &n, uint8_t map, uint8_t op, Shape s, uint32_t f, bool prefixed = false) {
		add(n + "ss", {s, (uint8_t)(prefixed ? 1 : 2), map, op, 0, 0, T_ONE, f | F_SCALAR});
		add(n + "sd", {s, (uint8_t)(prefixed ? 1 : 3), map, op, 1, 0, T_ONE, f | F_SCALAR});
	}
	// NAMEd and NAMEq
	void dq(const std::string &n, uint8_t map, uint8_t op, Shape s, uint32_t f = 0, uint8_t pp = 1, uint8_t ext = 0) {
		add(n + "d", {s, pp, map, op, 0, ext, T_FULL, f | F_B});
		add(n + "q", {s, pp, map, op, 1, ext, T_FULL, f | F_B});
	}
	void one(const std::string &n, uint8_t pp, uint8_t map, uint8_t op, uint8_t w, Shape s, uint32_t f = 0, Tuple t = T_FULL, uint8_t ext = 0) {
		add(n, {s, pp, map, op, w, ext, t, f});
	}

	VTable() {
		for (auto &a : {std::pair<const char *, int>{"vadd", 0x58}, {"vmul", 0x59}, {"vsub", 0x5c}, {"vdiv", 0x5e}, {"vmin", 0x5d}, {"vmax", 0x5f}}) {
			uint32_t f = (uint32_t)(a.second == 0x5d || a.second == 0x5f ? F_SAE : F_ROUND);
			fp(a.first, 1, (uint8_t)a.second, V_RVM, f);
			scalar(a.first, 1, (uint8_t)a.second, V_RVM, f);
		}
		fp("vsqrt", 1, 0x51, V_RM, F_ROUND);
		scalar("vsqrt", 1, 0x51, V_RVM, F_ROUND);
		for (auto &a : {std::pair<const char *, int>{"vand", 0x54}, {"vandn", 0x55}, {"vor", 0x56}, {"vxor", 0x57}, {"vunpckl", 0x14}, {"vunpckh", 0x15}})
			fp(a.first, 1, (uint8_t)a.second, V_RVM, 0);
		for (auto &a : {std::pair<const char *, int>{"vucomis", 0x2e}, {"vcomis", 0x2f}}) {
			add(std::string(a.first) + "s", {V_RM, 0, 1, (uint8_t)a.second, 0, 0, T_ONE, F_SAE | F_SCALAR | F_NOMASK | F_VEX});
			add(std::string(a.first) + "d", {V_RM, 1, 1, (uint8_t)a.second, 1, 0, T_ONE, F_SAE | F_SCALAR | F_NOMASK | F_VEX | F_VEXW0});
		}
		static const struct {
			const char *n;
			uint8_t op;
			bool scalar;
		} fma[] = {{"vfmaddsub", 0x96, false}, {"vfmsubadd", 0x97, false}, {"vfmadd", 0x98, true}, {"vfmsub", 0x9a, true}, {"vfnmadd", 0x9c, true}, {"vfnmsub", 0x9e, true}};
		for (auto &a : fma)
			for (int k = 0; k < 3; k++) {
				std::string n = std::string(a.n) + (k == 0 ? "132" : k == 1 ? "213" : "231");
				fp(n, 2, (uint8_t)(a.op + 16 * k), V_RVM, F_ROUND | F_VEX, true);
				if (a.scalar)
					scalar(n, 2, (uint8_t)(a.op + 1 + 16 * k), V_RVM, F_ROUND | F_VEX, true);
			}
		// conversions
		one("vcvtdq2ps", 0, 1, 0x5b, 0, V_RM, F_ROUND | F_B);
		one("vcvtudq2ps", 3, 1, 0x7a, 0, V_RM, F_ROUND | F_B);
		one("vcvtps2dq", 1, 1, 0x5b, 0, V_RM, F_ROUND | F_B);
		one("vcvttps2dq", 2, 1, 0x5b, 0, V_RM, F_SAE | F_B);
		one("vcvtps2udq", 0, 1, 0x79, 0, V_RM, F_ROUND | F_B);
		one("vcvttps2udq", 0, 1, 0x78, 0, V_RM, F_SAE | F_B);
		one("vcvtpd2qq", 1, 1, 0x7b, 1, V_RM, F_ROUND | F_B);
		one("vcvttpd2qq", 1, 1, 0x7a, 1, V_RM, F_SAE | F_B);
		one("vcvtpd2uqq", 1, 1, 0x79, 1, V_RM, F_ROUND | F_B);
		one("vcvttpd2uqq", 1, 1, 0x78, 1, V_RM, F_SAE | F_B);
		one("vcvtqq2pd", 2, 1, 0xe6, 1, V_RM, F_ROUND | F_B);
		one("vcvtuqq2pd", 2, 1, 0x7a, 1, V_RM, F_ROUND | F_B);
		one("vcvtps2pd", 0, 1, 0x5a, 0, V_RM, F_SAE | F_VEX | F_VEXW0 | F_B, T_HALF);
		one("vcvtdq2pd", 2, 1, 0xe6, 0, V_RM, F_VEX | F_VEXW0 | F_B, T_HALF);
		one("vcvtudq2pd", 2, 1, 0x7a, 0, V_RM, F_B, T_HALF);
		one("vcvtps2qq", 1, 1, 0x7b, 0, V_RM, F_ROUND | F_B, T_HALF);
		one("vcvttps2qq", 1, 1, 0x7a, 0, V_RM, F_SAE | F_B, T_HALF);
		one("vcvtps2uqq", 1, 1, 0x79, 0, V_RM, F_ROUND | F_B, T_HALF);
		one("vcvttps2uqq", 1, 1, 0x78, 0, V_RM, F_SAE | F_B, T_HALF);
		one("vcvtpd2ps", 1, 1, 0x5a, 1, V_RM, F_ROUND | F_VEX | F_VEXW0 | F_B | F_NARROW);
		one("vcvtpd2dq", 3, 1, 0xe6, 1, V_RM, F_ROUND | F_VEX | F_VEXW0 | F_B | F_NARROW);
		one("vcvttpd2dq", 1, 1, 0xe6, 1, V_RM, F_SAE | F_VEX | F_VEXW0 | F_B | F_NARROW);
		one("vcvtpd2udq", 0, 1, 0x79, 1, V_RM, F_ROUND | F_B | F_NARROW);
		one("vcvttpd2udq", 0, 1, 0x78, 1, V_RM, F_SAE | F_B | F_NARROW);
		one("vcvtqq2ps", 0, 1, 0x5b, 1, V_RM, F_ROUND | F_B | F_NARROW);
		one("vcvtuqq2ps", 3, 1, 0x7a, 1, V_RM, F_ROUND | F_B | F_NARROW);
		one("vcvtph2ps", 1, 2, 0x13, 0, V_RM, F_SAE | F_VEX, T_HALF);
		one("vcvtps2ph", 1, 3, 0x1d, 0, V_MR, F_SAE | F_VEX | F_IMM, T_HALF);
		add("vcvtss2sd", {V_RVM, 2, 1, 0x5a, 0, 0, T_ONE, F_SAE | F_SCALAR});
		add("vcvtsd2ss", {V_RVM, 3, 1, 0x5a, 1, 0, T_ONE, F_ROUND | F_SCALAR});

		// integers of bytes and words: the width of an element is only the mask's
		static const struct {
			const char *n;
			uint8_t map, op;
		} narrow[] = {
			{"vpaddb", 1, 0xfc}, {"vpaddw", 1, 0xfd}, {"vpsubb", 1, 0xf8}, {"vpsubw", 1, 0xf9}, {"vpaddsb", 1, 0xec}, {"vpaddsw", 1, 0xed},
			{"vpaddusb", 1, 0xdc}, {"vpaddusw", 1, 0xdd}, {"vpsubsb", 1, 0xe8}, {"vpsubsw", 1, 0xe9}, {"vpsubusb", 1, 0xd8}, {"vpsubusw", 1, 0xd9},
			{"vpmullw", 1, 0xd5}, {"vpmulhw", 1, 0xe5}, {"vpmulhuw", 1, 0xe4}, {"vpmaddwd", 1, 0xf5}, {"vpmaddubsw", 2, 0x04}, {"vpmulhrsw", 2, 0x0b},
			{"vpavgb", 1, 0xe0}, {"vpavgw", 1, 0xe3}, {"vpacksswb", 1, 0x63}, {"vpackuswb", 1, 0x67}, {"vpunpcklbw", 1, 0x60}, {"vpunpcklwd", 1, 0x61},
			{"vpunpckhbw", 1, 0x68}, {"vpunpckhwd", 1, 0x69}, {"vpshufb", 2, 0x00}, {"vpminsb", 2, 0x38}, {"vpminsw", 1, 0xea}, {"vpminub", 1, 0xda},
			{"vpminuw", 2, 0x3a}, {"vpmaxsb", 2, 0x3c}, {"vpmaxsw", 1, 0xee}, {"vpmaxub", 1, 0xde}, {"vpmaxuw", 2, 0x3e},
		};
		for (auto &r : narrow)
			one(r.n, 1, r.map, r.op, 0, V_RVM, r.map == 2 && (r.op == 0x04 || r.op == 0x0b) ? (uint32_t)F_VEX : 0);
		one("vpsadbw", 1, 1, 0xf6, 0, V_RVM, F_NOMASK);
		one("vpabsb", 1, 2, 0x1c, 0, V_RM);
		one("vpabsw", 1, 2, 0x1d, 0, V_RM);
		one("vpabsd", 1, 2, 0x1e, 0, V_RM, F_B);
		one("vpabsq", 1, 2, 0x1f, 1, V_RM, F_B);
		static const struct {
			const char *n;
			uint8_t map, op, w;
		} wider[] = {
			{"vpaddd", 1, 0xfe, 0}, {"vpaddq", 1, 0xd4, 1}, {"vpsubd", 1, 0xfa, 0}, {"vpsubq", 1, 0xfb, 1}, {"vpmulld", 2, 0x40, 0}, {"vpmullq", 2, 0x40, 1},
			{"vpmuludq", 1, 0xf4, 1}, {"vpmuldq", 2, 0x28, 1}, {"vpackssdw", 1, 0x6b, 0}, {"vpackusdw", 2, 0x2b, 0}, {"vpunpckldq", 1, 0x62, 0},
			{"vpunpckhdq", 1, 0x6a, 0}, {"vpunpcklqdq", 1, 0x6c, 1}, {"vpunpckhqdq", 1, 0x6d, 1}, {"vpminsd", 2, 0x39, 0}, {"vpminsq", 2, 0x39, 1},
			{"vpminud", 2, 0x3b, 0}, {"vpminuq", 2, 0x3b, 1}, {"vpmaxsd", 2, 0x3d, 0}, {"vpmaxsq", 2, 0x3d, 1}, {"vpmaxud", 2, 0x3f, 0}, {"vpmaxuq", 2, 0x3f, 1},
		};
		for (auto &r : wider)
			one(r.n, 1, r.map, r.op, r.w, V_RVM, F_B);
		dq("vpand", 1, 0xdb, V_RVM);
		dq("vpandn", 1, 0xdf, V_RVM);
		dq("vpor", 1, 0xeb, V_RVM);
		dq("vpxor", 1, 0xef, V_RVM);
		dq("vpsllv", 2, 0x47, V_RVM, F_VEX);
		dq("vpsrlv", 2, 0x45, V_RVM, F_VEX);
		one("vpsravd", 1, 2, 0x46, 0, V_RVM, F_B | F_VEX);
		one("vpsravq", 1, 2, 0x46, 1, V_RVM, F_B);
		dq("vprolv", 2, 0x15, V_RVM);
		dq("vprorv", 2, 0x14, V_RVM);
		one("vpsllvw", 1, 2, 0x12, 1, V_RVM);
		one("vpsrlvw", 1, 2, 0x10, 1, V_RVM);
		one("vpsravw", 1, 2, 0x11, 1, V_RVM);
		static const struct {
			const char *n;
			uint8_t count, by, ext, w;
			uint32_t f;
		} shifts[] = {{"vpsllw", 0xf1, 0x71, 6, 0, F_VEX}, {"vpslld", 0xf2, 0x72, 6, 0, F_VEX | F_B}, {"vpsllq", 0xf3, 0x73, 6, 1, F_VEX | F_VEXW0 | F_B},
		              {"vpsrlw", 0xd1, 0x71, 2, 0, F_VEX}, {"vpsrld", 0xd2, 0x72, 2, 0, F_VEX | F_B}, {"vpsrlq", 0xd3, 0x73, 2, 1, F_VEX | F_VEXW0 | F_B},
		              {"vpsraw", 0xe1, 0x71, 4, 0, F_VEX}, {"vpsrad", 0xe2, 0x72, 4, 0, F_VEX | F_B}, {"vpsraq", 0xe2, 0x72, 4, 1, F_B},
		              {"vprold", 0, 0x72, 1, 0, F_B}, {"vprolq", 0, 0x72, 1, 1, F_B}, {"vprord", 0, 0x72, 0, 0, F_B}, {"vprorq", 0, 0x72, 0, 1, F_B},
		              {"vpslldq", 0, 0x73, 7, 0, F_VEX | F_NOMASK}, {"vpsrldq", 0, 0x73, 3, 0, F_VEX | F_NOMASK}};
		for (auto &s : shifts) {
			one(std::string(s.n) + "$", 1, 1, s.by, s.w, V_VM, s.f | F_IMM, T_FULL, s.ext);
			if (s.count)
				one(s.n, 1, 1, s.count, s.w, V_COUNT, s.f & ~F_B, T_16);
		}

		// comparisons into a mask register
		one("vpcmpeqb", 1, 1, 0x74, 0, V_RVM, F_K);
		one("vpcmpeqw", 1, 1, 0x75, 0, V_RVM, F_K);
		one("vpcmpeqd", 1, 1, 0x76, 0, V_RVM, F_K | F_B);
		one("vpcmpeqq", 1, 2, 0x29, 1, V_RVM, F_K | F_B);
		one("vpcmpgtb", 1, 1, 0x64, 0, V_RVM, F_K);
		one("vpcmpgtw", 1, 1, 0x65, 0, V_RVM, F_K);
		one("vpcmpgtd", 1, 1, 0x66, 0, V_RVM, F_K | F_B);
		one("vpcmpgtq", 1, 2, 0x37, 1, V_RVM, F_K | F_B);
		static const struct {
			const char *n;
			uint8_t op, w;
			uint32_t f;
		} kinds[] = {{"b", 0x3f, 0, 0}, {"ub", 0x3e, 0, 0}, {"w", 0x3f, 1, 0}, {"uw", 0x3e, 1, 0}, {"d", 0x1f, 0, F_B}, {"ud", 0x1e, 0, F_B}, {"q", 0x1f, 1, F_B}, {"uq", 0x1e, 1, F_B}};
		static const char *tests[] = {"eq", "lt", "le", nullptr, "neq", "nlt", "nle"};
		for (auto &k : kinds) {
			one(std::string("vpcmp") + k.n + "$", 1, 3, k.op, k.w, V_RVM, F_K | F_IMM | k.f);
			for (int i = 0; i < 7; i++)
				if (tests[i])
					add(std::string("vpcmp") + tests[i] + k.n, {V_RVM, 1, 3, k.op, k.w, 0, T_FULL, F_K | k.f, (int8_t)i});
		}
		static const char *relations[] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord", "eq_uq", "nge", "ngt", "false", "neq_oq", "ge", "gt", "true",
		                                  "eq_os", "lt_oq", "le_oq", "unord_s", "neq_us", "nlt_uq", "nle_uq", "ord_s", "eq_us", "nge_uq", "ngt_uq", "false_os",
		                                  "neq_os", "ge_oq", "gt_oq", "true_us"};
		static const struct {
			const char *n;
			uint8_t pp, w;
			uint32_t f;
		} floats[] = {{"ps", 0, 0, F_B}, {"pd", 1, 1, F_B}, {"ss", 2, 0, F_SCALAR}, {"sd", 3, 1, F_SCALAR}};
		for (auto &k : floats) {
			Tuple t = k.f == F_SCALAR ? T_ONE : T_FULL;
			one(std::string("vcmp") + k.n + "$", k.pp, 1, 0xc2, k.w, V_RVM, F_K | F_IMM | F_SAE | k.f, t);
			for (int i = 0; i < 32; i++)
				add(std::string("vcmp") + relations[i] + k.n, {V_RVM, k.pp, 1, 0xc2, k.w, 0, t, F_K | F_SAE | F_VEX | F_VEXW0 | k.f, (int8_t)i});
		}
		one("vptestmb", 1, 2, 0x26, 0, V_RVM, F_K);
		one("vptestmw", 1, 2, 0x26, 1, V_RVM, F_K);
		dq("vptestm", 2, 0x27, V_RVM, F_K);
		one("vptestnmb", 2, 2, 0x26, 0, V_RVM, F_K);
		one("vptestnmw", 2, 2, 0x26, 1, V_RVM, F_K);
		dq("vptestnm", 2, 0x27, V_RVM, F_K, 2);
		one("vfpclassss$", 1, 3, 0x67, 0, V_RM, F_K | F_IMM | F_SCALAR, T_ONE);
		one("vfpclasssd$", 1, 3, 0x67, 1, V_RM, F_K | F_IMM | F_SCALAR, T_ONE);

		// blends, permutations, shuffles
		one("vpblendmb", 1, 2, 0x66, 0, V_RVM);
		one("vpblendmw", 1, 2, 0x66, 1, V_RVM);
		dq("vpblendm", 2, 0x64, V_RVM);
		fp("vblendm", 2, 0x65, V_RVM, 0, true);
		one("vpermd", 1, 2, 0x36, 0, V_RVM, F_B | F_WIDE | F_VEX);
		one("vpermq", 1, 2, 0x36, 1, V_RVM, F_B | F_WIDE);
		one("vpermps", 1, 2, 0x16, 0, V_RVM, F_B | F_WIDE | F_VEX);
		one("vpermpd", 1, 2, 0x16, 1, V_RVM, F_B | F_WIDE);
		one("vpermq$", 1, 3, 0x00, 1, V_RM, F_B | F_WIDE | F_VEX | F_IMM);
		one("vpermpd$", 1, 3, 0x01, 1, V_RM, F_B | F_WIDE | F_VEX | F_IMM);
		one("vpermb", 1, 2, 0x8d, 0, V_RVM);
		one("vpermw", 1, 2, 0x8d, 1, V_RVM);
		for (int i = 0; i < 2; i++) {
			std::string n = i ? "vpermt2" : "vpermi2";
			uint8_t op = i ? 0x7d : 0x75;
			one(n + "b", 1, 2, op, 0, V_RVM);
			one(n + "w", 1, 2, op, 1, V_RVM);
			dq(n, 2, (uint8_t)(op + 1), V_RVM);
			fp(n, 2, (uint8_t)(op + 2), V_RVM, 0, true);
		}
		one("vpermilps", 1, 2, 0x0c, 0, V_RVM, F_B | F_VEX);
		one("vpermilpd", 1, 2, 0x0d, 1, V_RVM, F_B | F_VEX | F_VEXW0);
		one("vpermilps$", 1, 3, 0x04, 0, V_RM, F_B | F_VEX | F_IMM);
		one("vpermilpd$", 1, 3, 0x05, 1, V_RM, F_B | F_VEX | F_VEXW0 | F_IMM);
		one("vpshufd$", 1, 1, 0x70, 0, V_RM, F_B | F_IMM);
		one("vpshufhw$", 2, 1, 0x70, 0, V_RM, F_IMM);
		one("vpshuflw$", 3, 1, 0x70, 0, V_RM, F_IMM);
		one("vshufps$", 0, 1, 0xc6, 0, V_RVM, F_B | F_IMM);
		one("vshufpd$", 1, 1, 0xc6, 1, V_RVM, F_B | F_IMM);
		one("vpalignr$", 1, 3, 0x0f, 0, V_RVM, F_IMM);
		one("valignd$", 1, 3, 0x03, 0, V_RVM, F_B | F_IMM);
		one("valignq$", 1, 3, 0x03, 1, V_RVM, F_B | F_IMM);
		one("vshuff32x4$", 1, 3, 0x23, 0, V_RVM, F_B | F_IMM | F_WIDE);
		one("vshuff64x2$", 1, 3, 0x23, 1, V_RVM, F_B | F_IMM | F_WIDE);
		one("vshufi32x4$", 1, 3, 0x43, 0, V_RVM, F_B | F_IMM | F_WIDE);
		one("vshufi64x2$", 1, 3, 0x43, 1, V_RVM, F_B | F_IMM | F_WIDE);
		one("vpternlogd$", 1, 3, 0x25, 0, V_RVM, F_B | F_IMM);
		one("vpternlogq$", 1, 3, 0x25, 1, V_RVM, F_B | F_IMM);
		one("vperm2i128$", 1, 3, 0x46, 0, V_RVM, F_IMM | F_ONLYVEX | F_ONLYY);
		one("vperm2f128$", 1, 3, 0x06, 0, V_RVM, F_IMM | F_ONLYVEX | F_ONLYY);
		one("vpblendd$", 1, 3, 0x02, 0, V_RVM, F_IMM | F_ONLYVEX);
		for (int i = 0; i < 2; i++) { // the parts of a vector
			std::string c = i ? "i" : "f";
			uint8_t d = i ? 0x20 : 0;
			one("vinsert" + c + "128$", 1, 3, (uint8_t)(0x18 + d), 0, V_RVM, F_IMM | F_ONLYVEX | F_ONLYY, T_16);
			static const struct {
				const char *n;
				uint8_t op, w;
				Tuple t;
				bool z;
			} parts[] = {{"32x4", 0, 0, T_16, false}, {"64x2", 0, 1, T_16, false}, {"32x8", 2, 0, T_32, true}, {"64x4", 2, 1, T_32, true}};
			for (auto &p : parts) {
				one("vinsert" + c + p.n + "$", 1, 3, (uint8_t)(0x18 + d + p.op), p.w, V_RVM, F_IMM | F_WIDE, p.t);
				one("vextract" + c + p.n + "$", 1, 3, (uint8_t)(0x19 + d + p.op), p.w, V_MR, F_IMM | F_WIDE, p.t);
				one("vbroadcast" + c + p.n, 1, 2, (uint8_t)((i ? 0x5a : 0x1a) + p.op / 2), p.w, V_RM, F_WIDE | F_MEM, p.t);
			}
			one("vbroadcast" + c + "128", 1, 2, i ? 0x5a : 0x1a, 0, V_RM, F_ONLYVEX | F_ONLYY | F_MEM, T_16);
			const uint32_t wide = i ? 0u : F_WIDE + 0u;
			add("vbroadcast" + c + "32x2", {V_RM, 1, 2, (uint8_t)(i ? 0x59 : 0x19), 0, 0, T_ONE, wide, -1, 8});
		}
		static const struct {
			const char *n;
			uint8_t op, w, elem, from; // from: the opcode of a general register's
			uint32_t f;
		} casts[] = {{"vbroadcastss", 0x18, 0, 4, 0, 0}, {"vbroadcastsd", 0x19, 1, 8, 0, F_WIDE}, {"vpbroadcastb", 0x78, 0, 1, 0x7a, 0},
		             {"vpbroadcastw", 0x79, 0, 2, 0x7b, 0}, {"vpbroadcastd", 0x58, 0, 4, 0x7c, 0}, {"vpbroadcastq", 0x59, 1, 8, 0x7c, 0}};
		for (auto &c : casts) {
			add(c.n, {V_RM, 1, 2, c.op, c.w, 0, T_ONE, c.f, -1, c.elem});
			if (c.from)
				one(std::string(c.n) + "%", 1, 2, c.from, c.w, V_GPR);
		}

		// moves
		static const struct {
			const char *n;
			uint8_t pp, load, store, w;
		} moves[] = {{"vmovups", 0, 0x10, 0x11, 0}, {"vmovupd", 1, 0x10, 0x11, 1}, {"vmovaps", 0, 0x28, 0x29, 0}, {"vmovapd", 1, 0x28, 0x29, 1},
		             {"vmovdqa32", 1, 0x6f, 0x7f, 0}, {"vmovdqa64", 1, 0x6f, 0x7f, 1}, {"vmovdqu8", 3, 0x6f, 0x7f, 0}, {"vmovdqu16", 3, 0x6f, 0x7f, 1},
		             {"vmovdqu32", 2, 0x6f, 0x7f, 0}, {"vmovdqu64", 2, 0x6f, 0x7f, 1}};
		for (auto &m : moves) {
			one(m.n, m.pp, 1, m.load, m.w, V_RM);
			one(std::string(m.n) + ">", m.pp, 1, m.store, m.w, V_MR, F_MEM | F_NOZERO);
		}
		one("vmovntps>", 0, 1, 0x2b, 0, V_MR, F_MEM | F_NOMASK | F_VEX);
		one("vmovntpd>", 1, 1, 0x2b, 1, V_MR, F_MEM | F_NOMASK | F_VEX | F_VEXW0);
		one("vmovntdq>", 1, 1, 0xe7, 0, V_MR, F_MEM | F_NOMASK | F_VEX);
		one("vmovntdqa", 1, 2, 0x2a, 0, V_RM, F_MEM | F_NOMASK | F_VEX);
		one("vmovshdup", 2, 1, 0x16, 0, V_RM, F_VEX);
		one("vmovsldup", 2, 1, 0x12, 0, V_RM, F_VEX);
		one("vmovddup", 3, 1, 0x12, 1, V_RM, F_VEX | F_VEXW0, T_DUP);
		add("vmovd", {V_MOVD, 1, 1, 0, 0, 0, T_ONE, F_NOMASK | F_VEX});
		add("vmovq", {V_MOVQ, 1, 1, 0, 1, 0, T_ONE, F_NOMASK | F_VEX});
		scalar("vmov", 1, 0x10, V_MOVSCALAR, F_VEX);
		one("vmovmskps", 0, 1, 0x50, 0, V_MASKBITS, F_ONLYVEX);
		one("vmovmskpd", 1, 1, 0x50, 0, V_MASKBITS, F_ONLYVEX);
		one("vpmovmskb", 1, 1, 0xd7, 0, V_MASKBITS, F_ONLYVEX);
		static const struct {
			const char *n;
			uint8_t op;
			Tuple t;
		} extends[] = {{"bw", 0, T_HALF}, {"bd", 1, T_QUARTER}, {"bq", 2, T_EIGHTH}, {"wd", 3, T_HALF}, {"wq", 4, T_QUARTER}, {"dq", 5, T_HALF}};
		for (auto &e : extends) {
			one(std::string("vpmovsx") + e.n, 1, 2, (uint8_t)(0x20 + e.op), 0, V_RM, F_VEX, e.t);
			one(std::string("vpmovzx") + e.n, 1, 2, (uint8_t)(0x30 + e.op), 0, V_RM, F_VEX, e.t);
			std::string from{e.n[1], e.n[0]};
			one("vpmov" + from, 2, 2, (uint8_t)(0x30 + e.op), 0, V_MR, F_NOZERO, e.t);
			one("vpmovs" + from, 2, 2, (uint8_t)(0x20 + e.op), 0, V_MR, F_NOZERO, e.t);
			one("vpmovus" + from, 2, 2, (uint8_t)(0x10 + e.op), 0, V_MR, F_NOZERO, e.t);
		}
		static const struct {
			const char *load, *store;
			uint8_t lop, sop, w, elem;
		} packed[] = {{"vpexpandb", "vpcompressb", 0x62, 0x63, 0, 1}, {"vpexpandw", "vpcompressw", 0x62, 0x63, 1, 2}, {"vpexpandd", "vpcompressd", 0x89, 0x8b, 0, 4},
		              {"vpexpandq", "vpcompressq", 0x89, 0x8b, 1, 8}, {"vexpandps", "vcompressps", 0x88, 0x8a, 0, 4}, {"vexpandpd", "vcompresspd", 0x88, 0x8a, 1, 8}};
		for (auto &p : packed) {
			add(p.load, {V_RM, 1, 2, p.lop, p.w, 0, T_ONE, F_REG, -1, p.elem});
			add(p.store, {V_MR, 1, 2, p.sop, p.w, 0, T_ONE, F_REG | F_NOZERO, -1, p.elem});
		}

		// the rest
		one("vrndscaleps", 1, 3, 0x08, 0, V_RM, F_IMM | F_SAE | F_B);
		one("vrndscalepd", 1, 3, 0x09, 1, V_RM, F_IMM | F_SAE | F_B);
		one("vrndscaless", 1, 3, 0x0a, 0, V_RVM, F_IMM | F_SAE | F_SCALAR, T_ONE);
		one("vrndscalesd", 1, 3, 0x0b, 1, V_RVM, F_IMM | F_SAE | F_SCALAR, T_ONE);
		fp("vgetexp", 2, 0x42, V_RM, F_SAE, true);
		scalar("vgetexp", 2, 0x43, V_RVM, F_SAE, true);
		fp("vgetmant", 3, 0x26, V_RM, F_IMM | F_SAE, true);
		scalar("vgetmant", 3, 0x27, V_RVM, F_IMM | F_SAE, true);
		fp("vscalef", 2, 0x2c, V_RVM, F_ROUND, true);
		scalar("vscalef", 2, 0x2d, V_RVM, F_ROUND, true);
		fp("vrcp14", 2, 0x4c, V_RM, 0, true);
		scalar("vrcp14", 2, 0x4d, V_RVM, 0, true);
		fp("vrsqrt14", 2, 0x4e, V_RM, 0, true);
		scalar("vrsqrt14", 2, 0x4f, V_RVM, 0, true);
		fp("vrange", 3, 0x50, V_RVM, F_IMM | F_SAE, true);
		scalar("vrange", 3, 0x51, V_RVM, F_IMM | F_SAE, true);
		fp("vreduce", 3, 0x56, V_RM, F_IMM | F_SAE, true);
		scalar("vreduce", 3, 0x57, V_RVM, F_IMM | F_SAE, true);
		fp("vfixupimm", 3, 0x54, V_RVM, F_IMM | F_SAE, true);
		scalar("vfixupimm", 3, 0x55, V_RVM, F_IMM | F_SAE, true);
		dq("vplzcnt", 2, 0x44, V_RM);
		dq("vpconflict", 2, 0xc4, V_RM);
		one("vpopcntb", 1, 2, 0x54, 0, V_RM);
		one("vpopcntw", 1, 2, 0x54, 1, V_RM);
		dq("vpopcnt", 2, 0x55, V_RM);
		one("vpmultishiftqb", 1, 2, 0x83, 1, V_RVM, F_B);
		one("vpmadd52luq", 1, 2, 0xb4, 1, V_RVM, F_B);
		one("vpmadd52huq", 1, 2, 0xb5, 1, V_RVM, F_B);
		one("vpdpbusd", 1, 2, 0x50, 0, V_RVM, F_B);
		one("vpdpbusds", 1, 2, 0x51, 0, V_RVM, F_B);
		one("vpdpwssd", 1, 2, 0x52, 0, V_RVM, F_B);
		one("vpdpwssds", 1, 2, 0x53, 0, V_RVM, F_B);
		one("vgf2p8mulb", 1, 2, 0xcf, 0, V_RVM, F_VEX);
		one("vgf2p8affineqb$", 1, 3, 0xce, 1, V_RVM, F_VEX | F_IMM | F_B);
		one("vgf2p8affineinvqb$", 1, 3, 0xcf, 1, V_RVM, F_VEX | F_IMM | F_B);
		one("vaesenc", 1, 2, 0xdc, 0, V_RVM, F_VEX | F_NOMASK);
		one("vaesenclast", 1, 2, 0xdd, 0, V_RVM, F_VEX | F_NOMASK);
		one("vaesdec", 1, 2, 0xde, 0, V_RVM, F_VEX | F_NOMASK);
		one("vaesdeclast", 1, 2, 0xdf, 0, V_RVM, F_VEX | F_NOMASK);
		one("vpclmulqdq$", 1, 3, 0x44, 0, V_RVM, F_VEX | F_IMM | F_NOMASK);
		for (int w = 0; w < 2; w++) {
			one(w ? "vpmovm2w" : "vpmovm2b", 2, 2, 0x28, (uint8_t)w, V_KVEC, F_NOMASK);
			one(w ? "vpmovm2q" : "vpmovm2d", 2, 2, 0x38, (uint8_t)w, V_KVEC, F_NOMASK);
			one(w ? "vpmovw2m" : "vpmovb2m", 2, 2, 0x29, (uint8_t)w, V_VECK, F_NOMASK);
			one(w ? "vpmovq2m" : "vpmovd2m", 2, 2, 0x39, (uint8_t)w, V_VECK, F_NOMASK);
		}

		// with general registers; the width of theirs is in the name's end, or the register says it
		static const struct {
			const char *n;
			uint8_t map, op, w, elem, out;
		} lanes[] = {{"b", 3, 0x20, 0, 1, 0x14}, {"w", 1, 0xc4, 0, 2, 0x15}, {"d", 3, 0x22, 0, 4, 0x16}, {"q", 3, 0x22, 1, 8, 0x16}};
		for (auto &l : lanes) {
			add(std::string("vpinsr") + l.n + "$", {V_INSERT, 1, l.map, l.op, l.w, 0, T_ONE, F_IMM | F_NOMASK | F_VEX, -1, l.elem});
			add(std::string("vpextr") + l.n + "$", {V_EXTRACT, 1, 3, l.out, l.w, 0, T_ONE, F_IMM | F_NOMASK | F_VEX, -1, l.elem});
		}
		add("vextractps$", {V_EXTRACT, 1, 3, 0x17, 0, 0, T_ONE, F_IMM | F_NOMASK | F_VEX, -1, 4});
		add("vinsertps$", {V_RVM, 1, 3, 0x21, 0, 0, T_ONE, F_IMM | F_SCALAR | F_NOMASK | F_VEX});
		for (int d = 0; d < 2; d++) {
			const uint8_t pp = (uint8_t)(2 + d);
			const std::string s = d ? "sd" : "ss";
			for (const char *g : {"", "l", "q"}) {
				const uint8_t w = *g == 'q';
				const int8_t any = *g ? -1 : -2; // -2: the register says it
				add("vcvtsi2" + s + g, {V_FROMINT, pp, 1, 0x2a, w, 0, T_ONE, F_SCALAR | F_NOMASK | F_VEX, any});
				add("vcvtusi2" + s + g, {V_FROMINT, pp, 1, 0x7b, w, 0, T_ONE, F_SCALAR | F_NOMASK, any});
				add("vcvt" + s + "2si" + g, {V_TOINT, pp, 1, 0x2d, w, 0, T_ONE, F_SCALAR | F_NOMASK | F_VEX | F_ROUND, any, (uint8_t)(d ? 8 : 4)});
				add("vcvtt" + s + "2si" + g, {V_TOINT, pp, 1, 0x2c, w, 0, T_ONE, F_SCALAR | F_NOMASK | F_VEX | F_SAE, any, (uint8_t)(d ? 8 : 4)});
				if (*g)
					continue; // (no such names)
				add("vcvt" + s + "2usi" + g, {V_TOINT, pp, 1, 0x79, w, 0, T_ONE, F_SCALAR | F_NOMASK | F_ROUND, any, (uint8_t)(d ? 8 : 4)});
				add("vcvtt" + s + "2usi" + g, {V_TOINT, pp, 1, 0x78, w, 0, T_ONE, F_SCALAR | F_NOMASK | F_SAE, any, (uint8_t)(d ? 8 : 4)});
			}
		}

		// what has no EVEX form
		static const struct {
			const char *n;
			uint8_t pp, map, op;
			Shape s;
			uint32_t f;
		} old[] = {{"vaddsubps", 3, 1, 0xd0, V_RVM, 0}, {"vaddsubpd", 1, 1, 0xd0, V_RVM, 0}, {"vhaddps", 3, 1, 0x7c, V_RVM, 0}, {"vhaddpd", 1, 1, 0x7c, V_RVM, 0},
		           {"vhsubps", 3, 1, 0x7d, V_RVM, 0}, {"vhsubpd", 1, 1, 0x7d, V_RVM, 0}, {"vphaddw", 1, 2, 0x01, V_RVM, 0}, {"vphaddd", 1, 2, 0x02, V_RVM, 0},
		           {"vphaddsw", 1, 2, 0x03, V_RVM, 0}, {"vphsubw", 1, 2, 0x05, V_RVM, 0}, {"vphsubd", 1, 2, 0x06, V_RVM, 0}, {"vphsubsw", 1, 2, 0x07, V_RVM, 0},
		           {"vpsignb", 1, 2, 0x08, V_RVM, 0}, {"vpsignw", 1, 2, 0x09, V_RVM, 0}, {"vpsignd", 1, 2, 0x0a, V_RVM, 0}, {"vtestps", 1, 2, 0x0e, V_RM, 0},
		           {"vtestpd", 1, 2, 0x0f, V_RM, 0}, {"vptest", 1, 2, 0x17, V_RM, 0}, {"vlddqu", 3, 1, 0xf0, V_RM, F_MEM}, {"vdpps$", 1, 3, 0x40, V_RVM, F_IMM},
		           {"vdppd$", 1, 3, 0x41, V_RVM, F_IMM | F_SCALAR}, {"vmpsadbw$", 1, 3, 0x42, V_RVM, F_IMM}, {"vblendps$", 1, 3, 0x0c, V_RVM, F_IMM},
		           {"vblendpd$", 1, 3, 0x0d, V_RVM, F_IMM}, {"vpblendw$", 1, 3, 0x0e, V_RVM, F_IMM}, {"vblendvps", 1, 3, 0x4a, V_BLEND, 0},
		           {"vblendvpd", 1, 3, 0x4b, V_BLEND, 0}, {"vpblendvb", 1, 3, 0x4c, V_BLEND, 0}, {"vrcpps", 0, 1, 0x53, V_RM, 0}, {"vrsqrtps", 0, 1, 0x52, V_RM, 0},
		           {"vaesimc", 1, 2, 0xdb, V_RM, F_SCALAR}, {"vaeskeygenassist$", 1, 3, 0xdf, V_RM, F_IMM | F_SCALAR}, {"vphminposuw", 1, 2, 0x41, V_RM, F_SCALAR},
		           {"vmaskmovps", 1, 2, 0x2c, V_RVM, F_MEM}, {"vmaskmovpd", 1, 2, 0x2d, V_RVM, F_MEM}, {"vpmaskmovd", 1, 2, 0x8c, V_RVM, F_MEM}};
		for (auto &x : old)
			one(x.n, x.pp, x.map, x.op, 0, x.s, x.f | F_ONLYVEX);
		one("vmaskmovps>", 1, 2, 0x2e, 0, V_MASKSTORE, F_ONLYVEX);
		one("vmaskmovpd>", 1, 2, 0x2f, 0, V_MASKSTORE, F_ONLYVEX);
		one("vpmaskmovd>", 1, 2, 0x8e, 0, V_MASKSTORE, F_ONLYVEX);
		one("vpmaskmovq>", 1, 2, 0x8e, 1, V_MASKSTORE, F_ONLYVEX);
		one("vpmaskmovq", 1, 2, 0x8c, 1, V_RVM, F_MEM | F_ONLYVEX);
		add("vrcpss", {V_RVM, 2, 1, 0x53, 0, 0, T_ONE, F_ONLYVEX | F_SCALAR});
		add("vrsqrtss", {V_RVM, 2, 1, 0x52, 0, 0, T_ONE, F_ONLYVEX | F_SCALAR});

		// the mask registers' own
		for (const char *c = "bwdq"; *c; c++) {
			uint8_t pp = *c == 'b' || *c == 'd', w = *c == 'd' || *c == 'q';
			std::string s(1, *c);
			static const struct {
				const char *n;
				uint8_t op;
			} three[] = {{"kand", 0x41}, {"kandn", 0x42}, {"kor", 0x45}, {"kxnor", 0x46}, {"kxor", 0x47}, {"kadd", 0x4a}},
			  two[] = {{"knot", 0x44}, {"kortest", 0x98}, {"ktest", 0x99}};
			for (auto &k : three)
				one(k.n + s, pp, 1, k.op, w, V_K3);
			for (auto &k : two)
				one(k.n + s, pp, 1, k.op, w, V_K2);
			one("kshiftl" + s + "$", 1, 3, (uint8_t)(0x32 + w), *c == 'w' || *c == 'q', V_KSHIFT, F_IMM);
			one("kshiftr" + s + "$", 1, 3, (uint8_t)(0x30 + w), *c == 'w' || *c == 'q', V_KSHIFT, F_IMM);
			one("kmov" + s, pp, 1, 0x90, w, V_KMOV);
		}
		one("kunpckbw", 1, 1, 0x4b, 0, V_K3);
		one("kunpckwd", 0, 1, 0x4b, 0, V_K3);
		one("kunpckdq", 0, 1, 0x4b, 1, V_K3);
	}
	static const VTable &get() {
		static const VTable t;
		return t;
	}
};

template <class Out> struct VectorEncoder {
	Encoder<Out> &e;
	const VInsn &i;
	int rounding; // -1: none; 0 to 3: {rn-sae} {rd-sae} {ru-sae} {rz-sae}; 4: {sae}

	[[noreturn]] void bad() { e.bad(); }
	static bool vec(const Op &o) { return o.is(XMM) || o.is(YMM) || o.is(ZMM); }
	static int bytes(Class c) { return c == ZMM ? 64 : c == YMM ? 32 : 16; }
	static Class of(int b) { return b >= 64 ? ZMM : b == 32 ? YMM : XMM; }

	// The instruction: REG and VVVV by number, RM, of vectors of LEN bytes. MASKED: the operand with {%k1}{z}.
	void put(int reg, int vvvv, const Op &rm, int len, const Op &masked, bool evex, int disp8n, uint8_t op) {
		const int trailing = (i.flags & F_IMM) || i.predicate >= 0;
		if (e.lock || e.rep)
			bad();
		if (rm.kind == Op::Mem && rm.seg)
			e.as.byte(rm.seg);
		if (!evex) {
			static const uint8_t pfx[] = {0, 0x66, 0xf3, 0xf2};
			Op r;
			r.num = (uint8_t)reg;
			Op m = rm;
			m.seg = 0;
			return e.vex(pfx[i.pp], i.map, len == 32, op, r, vvvv, m, i.w && !(i.flags & F_VEXW0), trailing);
		}
		bool mem = rm.kind == Op::Mem;
		int x = mem ? rm.index >= 8 : rm.num >> 4 & 1, b = mem ? rm.base >= 8 : rm.num >> 3 & 1;
		e.as.byte(0x62);
		e.as.byte(!(reg & 8) << 7 | !x << 6 | !b << 5 | !(reg & 16) << 4 | i.map);
		e.as.byte(i.w << 7 | (~vvvv & 15) << 3 | 4 | i.pp);
		int ll = len == 64 ? 2 : len == 32 ? 1 : 0;
		if (i.flags & F_SCALAR)
			ll = 0;
		if (rounding >= 0)
			ll = rounding & 3;
		e.as.byte(masked.zero << 7 | ll << 5 | (rm.broadcast || rounding >= 0) << 4 | !(vvvv & 16) << 3 | masked.mask);
		e.as.byte(op);
		e.modrm(reg, rm, trailing, false, disp8n);
	}

	void run(bool evex) {
		Op *o = e.ops;
		int n = e.n;
		if (i.shape == V_VM && n > 1 && o[1].mem())
			evex = true;
		int imm = i.predicate;
		if (i.flags & F_IMM) {
			if (n < 1)
				bad();
			imm = e.byte_immediate(o[0]);
			o++, n--;
		}
		if (n < 1)
			bad();
		const Op &d = o[n - 1];
		for (int k = 0; k < n; k++)
			if ((k != n - 1 && (o[k].mask || o[k].zero)) || (o[k].broadcast && (k || !(i.flags & F_B))) || o[k].star)
				bad();
		if ((d.mask && (i.flags & F_NOMASK)) || (d.zero && ((i.flags & (F_NOZERO | F_K)) && d.mem())) || (d.zero && (d.mem() || (i.flags & F_K))))
			bad();
		if (i.shape >= V_K3 && i.shape <= V_KMOV) {
			masks(o, n);
			if (imm >= 0)
				e.as.byte(imm);
			return;
		}
		if (i.shape == V_MOVD || i.shape == V_MOVQ)
			return movdq(o, n, evex);
		if (i.shape == V_MOVSCALAR)
			return move(o, n, evex);
		if (i.shape == V_MASKBITS) {
			if (n != 2 || evex || !(o[0].is(XMM) || o[0].is(YMM)) || !(o[1].is(R32) || (o[1].is(R64) && !e.i386)))
				bad();
			return put(o[1].num, 0, o[0], bytes(o[0].cls), d, false, 1, i.op);
		}
		if (i.shape >= V_INSERT) {
			general(o, n, evex);
			if (imm >= 0)
				e.as.byte(imm);
			return;
		}
		// which operands are which
		const bool three = i.shape == V_RVM || i.shape == V_COUNT, store = i.shape == V_MR;
		if (n != (three ? 3 : 2))
			bad();
		const Op &rm = store ? o[1] : o[0], &r = store ? o[0] : i.shape == V_VM ? o[1] : i.shape == V_VECK ? o[1] : o[n - 1];
		int len;
		if (i.shape == V_KVEC || i.shape == V_VECK) {
			const Op &v = i.shape == V_KVEC ? o[1] : o[0], &k = i.shape == V_KVEC ? o[0] : o[1];
			if (!vec(v) || !k.is(MASK) || rounding >= 0)
				bad();
			len = bytes(v.cls);
			return put(o[1].num, 0, o[0], len, d, true, 1, i.op);
		}
		if (three) {
			if (!vec(o[1]))
				bad();
			len = bytes(o[1].cls);
			if ((i.flags & F_K) && evex ? !r.is(MASK) : !r.is(o[1].cls))
				bad();
		} else if (i.flags & F_K) {
			if (!r.is(MASK) || (!vec(rm) && !(i.flags & F_SCALAR)))
				bad();
			len = rm.mem() ? 16 : bytes(rm.cls);
		} else if (i.flags & F_NARROW) {
			if (rm.mem() ? !rm.broadcast && !r.is(YMM) : !vec(rm))
				bad(); // (memory for xmm: of which size)
			if (rm.mem())
				evex = true;
			len = !rm.mem() ? bytes(rm.cls) : rm.broadcast ? rm.broadcast * 8 : 64;
			if (len > 64 || !r.is(of(len / 2)))
				bad();
		} else {
			if (!vec(r))
				bad();
			len = bytes(r.cls);
		}
		if (((i.flags & F_SCALAR) && len != 16) || ((i.flags & F_WIDE) && len == 16) || ((i.flags & F_ONLYY) && len != 32))
			bad();
		// rm
		const int elem = i.elem ? i.elem : i.w ? 8 : 4;
		int size = len; // in memory
		Class c = of(len);
		switch (i.tuple) {
		case T_FULL: break;
		case T_HALF: size = len / 2, c = of(size); break;
		case T_QUARTER: size = len / 4, c = of(size); break;
		case T_EIGHTH: size = len / 8, c = of(size); break;
		case T_ONE: size = elem, c = i.flags & F_REG ? of(len) : XMM; break;
		case T_16: size = 16, c = XMM; break;
		case T_32: size = 32, c = YMM; break;
		case T_DUP: size = len == 16 ? 8 : len; break;
		}
		if ((i.tuple == T_16 || i.tuple == T_32) && size >= len && i.shape != V_COUNT)
			bad();
		if (i.shape == V_GPR) {
			if (!rm.is(i.w ? R64 : R32))
				bad();
		} else if (!rm.mem() && (!rm.is(c) || (i.flags & F_MEM)))
			bad();
		if (rm.broadcast) {
			if (rm.broadcast * elem != size)
				bad();
			size = elem;
		}
		if (rounding >= 0) {
			if (rm.mem() || (len != 64 && !(i.flags & F_SCALAR)) || !(i.flags & (uint32_t)(rounding == 4 ? F_SAE : F_ROUND)))
				bad();
		}
		if (three && !evex)
			e.uncommuted(i.map, o[1], rm);
		if (i.shape == V_VM)
			put(i.ext, r.num, rm, len, d, evex, size, i.op);
		else
			put(r.num, three ? o[1].num : 0, rm, len, d, evex, size, i.op);
		if (imm >= 0)
			e.as.byte(imm);
	}

	void general(Op *o, int n, bool evex) {
		const Op &a = o[0], &b = o[n - 1];
		if (rounding >= 0 && (i.shape != V_TOINT || a.mem() || !(i.flags & (uint32_t)(rounding == 4 ? F_SAE : F_ROUND))))
			bad();
		if (i.shape == V_MASKSTORE) {
			if (n != 3 || !vec(a) || !o[1].is(a.cls) || !b.mem())
				bad();
			return put(a.num, o[1].num, b, bytes(a.cls), a, false, 1, i.op);
		}
		if (i.shape == V_BLEND) {
			if (n != 4 || !vec(b) || !a.is(b.cls) || !o[2].is(b.cls) || (!o[1].mem() && !o[1].is(b.cls)))
				bad();
			Op r;
			r.num = b.num;
			Op m = o[1];
			if (m.seg)
				e.as.byte(m.seg);
			m.seg = 0;
			e.vex(0x66, 3, bytes(b.cls) == 32, i.op, r, o[2].num, m, false, 1);
			return e.as.byte(a.num << 4);
		}
		VInsn x = i;
		VectorEncoder s{e, x, rounding};
		x.predicate = -1;
		auto width = [&](const Op &g) {
			if (i.predicate == -2 && g.is(R64))
				x.w = 1;
			if (i.predicate == -2 ? !g.is(R32) && !g.is(R64) : !g.is(i.w ? R64 : R32))
				bad();
		};
		if (e.i386 && (i.w || a.is(R64) || b.is(R64)))
			bad();
		const int elem = i.elem ? i.elem : i.w ? 8 : 4;
		switch (i.shape) {
		case V_INSERT:
			if (n != 3 || !o[1].is(XMM) || !b.is(XMM) || (!a.mem() && !a.is(i.w ? R64 : R32) && !(a.is(R64) && elem <= 2)))
				bad();
			return s.put(b.num, o[1].num, a, 16, b, evex, elem, i.op);
		case V_EXTRACT:
			if (n != 2 || !a.is(XMM))
				bad();
			if (!b.mem() && !b.is(i.w ? R64 : R32) && !(b.is(R64) && elem <= 4 && !(i.op == 0x16)))
				bad();
			if (i.op == 0x15 && !b.mem()) { // (the older form)
				x.map = 1;
				return s.put(b.num, 0, a, 16, b, evex, elem, 0xc5);
			}
			return s.put(a.num, 0, b, 16, b, evex, elem, i.op);
		case V_FROMINT:
			if (n != 3 || !o[1].is(XMM) || !b.is(XMM))
				bad();
			if (!a.mem())
				width(a);
			return s.put(b.num, o[1].num, a, 16, b, evex, i.w ? 8 : 4, i.op);
		default:
			if (n != 2 || (!a.mem() && !a.is(XMM)))
				bad();
			width(b);
			return s.put(b.num, 0, a, 16, b, evex, elem, i.op);
		}
	}

	void masks(Op *o, int n) {
		const Op &a = o[0], &b = o[n - 1];
		if (rounding >= 0 || b.mask)
			bad();
		Op none;
		auto vex = [&](uint8_t pp, uint8_t op, bool w, int len, int reg, int vvvv, const Op &rm) {
			static const uint8_t pfx[] = {0, 0x66, 0xf3, 0xf2};
			Op r;
			r.num = (uint8_t)reg;
			e.vex(pfx[pp], i.map, len == 32, op, r, vvvv, rm, w, i.shape == V_KSHIFT);
		};
		if (i.shape == V_KMOV) {
			const char c = e.name.back();
			const bool big = c == 'd' || c == 'q';
			if (n != 2)
				bad();
			if (b.is(MASK) && (a.is(MASK) || a.mem()))
				return vex(i.pp, 0x90, i.w, 16, b.num, 0, a);
			if (a.is(MASK) && b.mem())
				return vex(i.pp, 0x91, i.w, 16, a.num, 0, b);
			const Class g = c == 'q' ? R64 : R32;
			const uint8_t pp = big ? 3 : i.pp;
			if (b.is(MASK) && a.is(g))
				return vex(pp, 0x92, c == 'q', 16, b.num, 0, a);
			if (a.is(MASK) && b.is(g))
				return vex(pp, 0x93, c == 'q', 16, b.num, 0, a);
			bad();
		}
		if (n != (i.shape == V_K3 ? 3 : 2))
			bad();
		for (int k = 0; k < n; k++)
			if (!o[k].is(MASK))
				bad();
		vex(i.pp, i.op, i.w, i.shape == V_K3 ? 32 : 16, b.num, i.shape == V_K3 ? o[1].num : 0, a);
	}

	void movdq(Op *o, int n, bool evex) {
		if (n != 2 || rounding >= 0)
			bad();
		const Op &a = o[0], &b = o[1];
		const bool q = i.shape == V_MOVQ;
		VInsn x = i;
		VectorEncoder s{e, x, -1};
		if (a.is(R64) || b.is(R64)) { // (vmovd too, in VEX)
			if (evex && !q)
				bad();
			x.w = 1;
		}
		const Class g = x.w ? R64 : R32;
		const int size = q ? 8 : 4;
		if (e.i386 && (a.is(R64) || b.is(R64)))
			bad();
		if (b.is(XMM) && (a.is(g) || (a.mem() && (!q || evex))))
			return s.put(b.num, 0, a, 16, b, evex, size, 0x6e);
		if (a.is(XMM) && (b.is(g) || (b.mem() && (!q || evex))))
			return s.put(a.num, 0, b, 16, a, evex, size, 0x7e);
		if (!q)
			bad();
		x.flags |= F_VEXW0;
		if (b.is(XMM) && (a.is(XMM) || a.mem())) {
			if (!evex && a.is(XMM) && a.num >= 8 && b.num < 8) // the store form needs no third prefix byte
				return s.put(a.num, 0, b, 16, b, false, size, 0xd6);
			x.pp = 2;
			return s.put(b.num, 0, a, 16, b, evex, size, 0x7e);
		}
		if (a.is(XMM) && b.mem())
			return s.put(a.num, 0, b, 16, a, evex, size, 0xd6);
		bad();
	}

	void move(Op *o, int n, bool evex) { // vmovss and vmovsd
		if (rounding >= 0)
			bad();
		VInsn x = i;
		x.flags |= F_VEXW0;
		VectorEncoder s{e, x, -1};
		const int size = i.w ? 8 : 4;
		const Op &d = o[n - 1];
		if (n == 2 && o[0].mem() && d.is(XMM))
			return s.put(d.num, 0, o[0], 16, d, evex, size, 0x10);
		if (n == 2 && o[0].is(XMM) && d.mem())
			return s.put(o[0].num, 0, d, 16, d, evex, size, 0x11);
		if (n != 3 || !o[0].is(XMM) || !o[1].is(XMM) || !d.is(XMM))
			bad();
		if (!evex && o[0].num >= 8 && d.num < 8)
			return s.put(o[0].num, o[1].num, d, 16, d, false, size, 0x11);
		s.put(d.num, o[1].num, o[0], 16, d, evex, size, 0x10);
	}
};

// The instruction that E has read, when it is one of these. EVEX: an operand asks for that (zmm, xmm16, {%k1}, ...).
template <class Out> bool vector_instruction(Encoder<Out> &e, bool evex, int rounding) {
	const auto &t = VTable::get().t;
	std::string n(e.name);
	auto it = t.end();
	if (e.n && e.ops[0].imm())
		it = t.find(n + "$");
	else if (e.n && e.ops[0].gpr())
		it = t.find(n + "%");
	else if (e.n && e.ops[e.n - 1].mem())
		it = t.find(n + ">");
	if (it == t.end())
		it = t.find(n);
	if (it == t.end() && e.n && e.ops[0].imm()) // the rows of a family have no mark
		return false;
	if (it == t.end())
		return false;
	const VInsn &i = it->second;
	const bool k = i.shape >= V_K3 && i.shape <= V_KMOV;
	if (!evex && !k)
		evex = !(i.flags & (F_VEX | F_ONLYVEX));
	else if (evex && (i.flags & F_ONLYVEX))
		e.bad();
	if ((evex || k) && e.as.clang())
		refuse("AVX-512 for macOS"); // (where clang's choices differ)
	VectorEncoder<Out>{e, i, rounding}.run(evex);
	return true;
}

} // namespace qbeas::x86
