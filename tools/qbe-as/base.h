// What the instruction encoders and the assembler share. A header of its own, so that a program that only wants an encoder
// (x86-encode.h) takes nothing else.
#pragma once
#include <cstdint>
#include <string>

namespace qbeas {

struct Refusal {
	std::string msg;
};
[[noreturn]] inline void refuse(const std::string &msg) { throw Refusal{msg}; } // Asm::assemble adds file:line

struct Sym;
struct Value { // add - sub + c
	Sym *add = nullptr, *sub = nullptr;
	int64_t c = 0;
	bool constant() const { return !add && !sub; }
};

enum RType : uint8_t {
	R_64 = 1, R_PC32 = 2, R_PLT32 = 4, R_GOTPCREL = 9, R_32 = 10, R_32S = 11, R_16 = 12, R_PC16 = 13, R_8 = 14,
	R_PC8 = 15, R_DTPOFF64 = 17, R_TPOFF64 = 18, R_TLSGD = 19, R_TLSLD = 20, R_DTPOFF32 = 21, R_GOTTPOFF = 22,
	R_TPOFF32 = 23, R_PC64 = 24, R_GOTPCRELX = 41, R_REX_GOTPCRELX = 42,
	R_RVA = 90, R_SECREL = 91, // COFF's
	R_TLVP = 92, R_TLVP_PAGE = 93, R_TLVP_LO12 = 94, R_GOT_HERE = 95, R_HERE = 96, // Mach-O's; the last: sym@GOT-. and sym-.
	// a jump: PLT32 or PC32 is chosen when the symbols are known; a call that becomes PLT32 (another is a PC32)
	R_BRANCH = 200, R_CALL = 201,
	// arm64: fields of an instruction (arm64.cpp has their ELF types)
	A_FIRST = 100, A_CALL26 = A_FIRST, A_JUMP26, A_CONDBR19, A_TSTBR14, A_ADR21, A_PAGE21, A_ADD_LO12, A_LD8_LO12, A_LD16_LO12,
	A_LD32_LO12, A_LD64_LO12, A_LD128_LO12, A_GOT_PAGE, A_GOT_LO12, A_TPREL_HI12, A_TPREL_LO12, A_TPREL_LO12_NC,
	A_GOTTPREL_PAGE, A_GOTTPREL_LO12, A_LIT19, A_LAST = A_LIT19,
	// riscv64: the same (riscv64.cpp)
	V_BRANCH = 130, V_JAL, V_CALL, V_GOT_HI, V_PCREL_HI, V_PCREL_LO_I, V_PCREL_LO_S, V_HI20, V_LO12_I, V_LO12_S, V_TPREL_HI,
	V_TPREL_LO_I, V_TPREL_LO_S, V_TPREL_ADD, V_RVC_BRANCH, V_RVC_JUMP,
	V_TLS_IE_HI, // the GOT entry of a thread-local variable's offset
	V_ALIGN, // the padding of an alignment, which the linker shortens
};

} // namespace qbeas
