// qbe-as: the ELF assembler for the assembly QBE (amd64_sysv, i386, arm64, rv64) and Path B write. What it accepts it assembles as
// GNU as does; anything else it refuses, for the caller to hand to another assembler. The command is main.cpp (a refusal
// is exit status 3), the library lib.cpp (libqbe-as.h).
#pragma once
#include "base.h"
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>


enum class Arch : uint8_t { X86_64, I386, ARM64, RISCV64, RISCV32 };
enum class Format : uint8_t { ELF, COFF, MACHO };
#if defined(__aarch64__)
constexpr Arch HOST_ARCH = Arch::ARM64;
#elif defined(__riscv)
constexpr Arch HOST_ARCH = Arch::RISCV64;
#else
constexpr Arch HOST_ARCH = Arch::X86_64;
#endif

using namespace qbeas;
struct Section;

struct Chars {
	uint8_t t[256] = {}; // 1: in a name, 2: starts one
	constexpr Chars() {
		for (int c = 0; c < 256; c++) {
			bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.' || c >= 0x80;
			t[c] = alpha ? 3 : (c >= '0' && c <= '9') || c == '$' ? 1 : 0;
		}
	}
};
inline constexpr Chars chars;
inline bool in_name(char c) { return chars.t[(uint8_t)c] & 1; }
inline bool starts_name(char c) { return chars.t[(uint8_t)c] & 2; }


struct qbeas::Sym {
	std::string_view name; // empty: a position the assembler marked itself
	Section *sec = nullptr;
	uint64_t off = 0;  // in the section's bytes, without its variable parts
	uint32_t frag = 0; // how many of the section's variable parts come before it
	int64_t plus = 0;  // an alias: past the label it names
	Value equ;         // .set
	Value size;
	uint8_t type = 0, visibility = 0;
	bool has_equ = false, has_size = false, abs = false, resolving = false;
	bool global = false, weak = false, local = false, unique = false, common = false;
	bool used = false;    // an expression names it, not its value
	bool mapping = false; // $x, $d
	bool section_sym = false, in_reloc = false, tls = false;
	uint64_t common_size = 0, common_align = 0;
	int index = 0; // in .symtab
	int group = 0; // the group section of a signature that nothing else defines
	uint16_t coff_type = 0;
	Sym *atom = nullptr; // Mach-O: what the linker moves it with
	uint16_t desc = 0;   // the same
	bool private_extern = false, named = false;
	bool between = false; // between two atoms: clang's is the one or the other
	uint8_t coff_class = 0;
	bool local_name = false; // by the format's rule
	bool temp() const { return name.empty() || local_name; }
	bool ifunc() const { return type == 10; }
};


struct Fixup {
	uint64_t off;
	uint32_t frag;
	int line;
	Value v;
	uint8_t size, type;
	bool pcrel;
};

// A part of a section whose size relaxation finds; `off` bytes of the section's fixed bytes come before it.
struct Frag {
	enum Kind : uint8_t { Align, Jmp, Jcc, Uleb, Sleb, RvBranch, RvJump } kind;
	uint8_t cc = 0;     // Jcc
	uint8_t p2 = 0;     // Align
	bool code = false;  // Align: fill with nops
	bool after_data = false; // Align: the last thing before it is data, not an instruction
	uint8_t fill = 0;
	bool wide = false;  // a branch in its 32-bit form
	uint32_t max = 0;   // Align: at most this much, 0: any
	uint32_t region = 0;
	uint32_t word = 0;  // RvBranch, RvJump: the instruction
	bool rvc = false;   // the same: it has a compressed form
	bool code16 = false; // Align, Jmp, Jcc: of 16-bit code
	int line = 0;
	uint64_t off = 0, size = 0;
	Value v;
};

struct Reloc {
	uint64_t off;
	uint32_t type;
	Sym *sym;
	int64_t addend;
};

struct Section {
	std::string name, group;
	uint32_t type = 1, entsize = 0;
	uint64_t flags = 0;
	uint64_t align = 1;
	std::vector<uint8_t> data; // the fixed bytes
	uint64_t nobits_size = 0;
	std::vector<Frag> frags;
	std::vector<uint64_t> before; // the size of the first N variable parts
	std::vector<Fixup> fixups;
	std::vector<uint64_t> breaks; // riscv64: where gas starts a new frag though the size before it is known
	std::vector<Reloc> relocs;
	std::vector<uint8_t> out;
	Sym *sym = nullptr;
	int index = 0;
	bool after_data = false;
	char mapping = 0;       // arm64, riscv64: what the last mapping symbol says, 'x' or 'd'
	bool said_arch = false; // riscv64: the first $x names the architecture
	uint32_t macho = 0;   // Mach-O: its type and attributes
	uint64_t address = 0; // the same
	std::vector<Sym *> atoms, last_labels; // the same; last_labels: those at one place that are in no atom's name
	uint8_t comdat = 0; // COFF: the kind of selection
	uint64_t code_base = 0; // arm64, riscv64: where the fixed bytes were last known to be 4-aligned
	bool nobits() const { return type == 8; }
	bool exec() const { return flags & 4; }
	uint64_t here() const { return nobits() ? nobits_size : data.size(); }
	uint64_t size() const { return here() + (before.empty() ? 0 : before.back()); }
};

struct CfiInsn {
	int op; // DW_CFA_*, or one of dwarf.cpp's
	int64_t a = 0, b = 0;
	Sym *at = nullptr; // advance_loc
	bool linked = false; // the same: riscv64's linker may change the distance
	std::string raw;   // .cfi_escape
};

struct Fde {
	Sym *start = nullptr, *end = nullptr;
	std::vector<CfiInsn> insns;
	int per_enc = 0xff, lsda_enc = 0xff;
	Value per, lsda;
	Sym *last = nullptr;
	size_t last_breaks = 0; // riscv64: of Section::breaks, those before it
	int64_t cfa_offset = 8;
	std::vector<int64_t> saved; // .cfi_remember_state
	int line = 0;
};

struct LineEntry {
	Sym *at;
	unsigned file, line, column, isa, discriminator, flags;
};

struct Macro {
	enum Kind : uint8_t { OPTIONAL, REQUIRED, VARARG };
	struct Formal {
		std::string name, def, actual;
		Kind kind = OPTIONAL;
	};
	std::string name, body;
	std::vector<Formal> formals;
};

struct Conditional {
	bool dead;  // nothing more of it counts
	bool skip;
	bool other; // past its .else
};

struct Asm {
	// options
	Arch arch = HOST_ARCH;
	Format format = Format::ELF;
	std::string input, comp_dir;
	bool relax_relocs = true, noexecstack = false;
	bool compact_frames = true; // Mach-O: a function whose frame __compact_unwind can say has no entry in __eh_frame
	bool rvc = false; // riscv64: compressed instructions, and a linker that relaxes (as cc -c has it)
	bool riscv() const { return arch == Arch::RISCV64 || arch == Arch::RISCV32; }
	bool elf32() const { return arch == Arch::I386 || arch == Arch::RISCV32; }
	unsigned float_abi = 0; // riscv32: -mabi=, as e_flags has it (2 ilp32f, 4 ilp32d)
	unsigned used = 0;      // riscv32: the extensions whose instructions were seen (1 M, 2 A, 4 F, 8 D), for the attributes
	bool x86() const { return arch == Arch::X86_64 || arch == Arch::I386; }
	int address_size() const { return elf32() ? 4 : 8; }

	const char *p = nullptr; // the cursor
	int line = 1;
	std::deque<Sym> syms; // in creation order
	std::unordered_map<std::string_view, Sym *> symtab;
	std::deque<std::string> names; // the text of names that are not in the source as such
	std::deque<Section> sections;
	std::unordered_map<std::string, Section *> by_name;
	struct LocalCommon {
		Sym *sym, *mapping;
		uint64_t size, align;
	};
	std::vector<LocalCommon> local_commons;
	Section *cur = nullptr, *prev = nullptr, *text = nullptr, *data = nullptr, *bss = nullptr;
	std::vector<std::pair<Section *, Section *>> stack;
	std::unordered_map<int64_t, std::pair<Sym *, Sym *>> numbered; // 1: the last definition, and the next one
	std::unordered_map<int64_t, int> numbered_count;
	bool gnu_osabi = false;
	bool rvv = false; // riscv64: `.option arch, +v`, before all code
	bool names_csr = false; // riscv64: gas then notes the version of the privileged specification
	std::vector<std::string_view> file_syms;

	std::deque<Fde> fdes;
	Fde *fde = nullptr;
	Section *fde_sec = nullptr;

	struct LineFile {
		std::string name;
		int dir = 0;
		bool used = false;
	};
	std::vector<std::string> dirs;
	std::vector<LineFile> files;
	std::vector<std::pair<Section *, std::vector<LineEntry>>> lines;
	bool loc_pending = false;
	LineEntry loc = {nullptr, 1, 1, 0, 0, 0, 1};

	struct Input { // where the text of a macro began
		const char *p;
		size_t conditionals;
		bool macro;
	};
	std::vector<Input> inputs;
	std::vector<Conditional> conditionals;
	std::unordered_map<std::string, Macro> macros;
	unsigned macro_number = 0;
	size_t expanded = 0;
	bool after_label = false; // in the same statement

	// macro.cpp
	bool skipping() const { return !conditionals.empty() && conditionals.back().skip; }
	std::string rest();
	std::string body(bool macro);
	void enter(std::string text, bool macro);
	void leave();
	bool macro_call(std::string_view n);
	bool macro_directive(std::string_view d);
	bool skip_statement(std::string_view n);

	// parse.cpp
	// The object of SRC, whose text must outlive the call. False: refused, with the reason in out.
	bool assemble(const std::string &src, std::string &out);
	void run(const char *src);
	void place_local_commons();
	void ws() {
		if ((unsigned char)*p <= ' ' || *p == '/' || *p == ';')
			blanks();
	}
	void blanks();
	bool eat(char c) {
		ws();
		if (*p != c)
			return false;
		p++;
		return true;
	}
	bool at_end() {
		ws();
		return *p == '\n' || *p == ';' || (*p == '#' && arch != Arch::ARM64) || !*p;
	}
	void expect(char c);
	std::string_view name(); // a symbol's or section's, quotes removed; empty if there is none
	std::string string();
	std::string_view word();
	Value expr(uint8_t *rel = nullptr); // rel: the @suffix, as an RType
	int64_t constant();
	void directive(std::string_view d);
	void section_directive(bool push);
	void label(Sym *s);
	void assign(Sym *s); // NAME = expression

	Sym *sym(std::string_view name);
	void place_atom(Sym *s);
	Sym *mark(); // a symbol at the current position
	Section *section(const std::string &name, const std::string &group, uint32_t type, uint64_t flags, uint32_t entsize);
	void change(Section *s);
	void align(uint64_t bytes, int fill, uint32_t max);
	void align_frag(uint64_t bytes, int fill, uint32_t max);
	void byte(int v) { cur->data.push_back((uint8_t)v); }
	void emit(uint64_t v, int n) {
		uint8_t b[8];
		for (int i = 0; i < n; i++)
			b[i] = (uint8_t)(v >> (8 * i));
		cur->data.insert(cur->data.end(), b, b + n);
	}
	void fixup(const Value &v, int size, RType type, bool pcrel = false); // and its place
	void data_value(const Value &v, int size, uint8_t rel = 0);

	// x86.cpp
	void instruction(std::string_view name);
	void encode(std::string_view name);
	// The bytes of the instructions that name no symbol, by their text: a compiler writes the same few hundred lines again and again.
	struct KnownInsn {
		uint64_t hash;
		uint32_t text, length, bytes, count; // (text and bytes: where in insns_text)
	};
	std::vector<KnownInsn> insns;
	std::vector<uint32_t> insns_at; // a hash table: an index of insns + 1
	std::vector<char> insns_text;
	uint64_t lookups = 0; // of symbols by name
	void branch(uint8_t op, bool call, int cc, Value v, uint8_t rel);
	void branch_to(uint8_t op, bool call, int cc, Value v, uint8_t rel);
	// A jump or a call to a label, "jne .L5": what a name means is found once, from what the general way did with it.
	struct Jump {
		uint64_t key = 0; // the name
		uint8_t op = 0, known = 0; // known: 1 it is one, 2 it is none
		bool call = false;
		int8_t cc = 0;
	} jumps[64];
	struct { // of the last instruction: its branch
		int calls = 0;
		size_t at = 0, end = 0;
		uint8_t op = 0, rel = 0;
		bool call = false;
		int cc = 0;
		Value v;
	} branched;
	bool i386() const { return arch == Arch::I386; }
	bool small = false; // after .code16gcc
	bool code16() const { return small; }
	bool clang() const { return format == Format::MACHO; }
	static constexpr bool numeric_rip = false;
	size_t place() const { return cur->data.size(); }

	// arm64.cpp
	struct LiteralPool { // ldr x0, =5
		Section *sec;
		int size;
		Sym *sym; // null: empty
		std::vector<std::pair<Value, bool>> values; // with: written with a sign
	};
	std::vector<LiteralPool> literal_pools;
	bool lse = false, crc = false, sve = false; // what .arch and .arch_extension say
	void ltorg();
	void architecture(bool extension);
	void arm64_instruction(std::string_view name);
	bool sve_instruction(std::string_view name); // sve.cpp
	void risc_place();           // the place of an instruction, here
	void risc_word(uint32_t v);  // an instruction
	void risc_field(uint32_t w, const Value &v, uint8_t type, bool pcrel); // one with a relocation
	void map(char state);        // a mapping symbol here, when the kind of contents changes
	void drop_mappings();        // those that gas drops: nothing follows them

	// riscv64.cpp
	void riscv_instruction(std::string_view name);

	// coff.cpp
	struct Seh { // a .seh_proc
		struct Code {
			Sym *at;
			uint32_t v;
			uint8_t op, slots;
		};
		Section *sec = nullptr, *data = nullptr;
		Sym *start = nullptr, *prologue = nullptr, *handler = nullptr;
		std::vector<Code> codes;
		uint8_t frame = 0, flags = 0;
	} seh;
	std::deque<Section> parts; // of .xdata, and in joins where they go
	std::vector<std::pair<Section *, Section *>> joins;
	Sym *defining = nullptr; // .def
	Section *coff_section(const std::string &name, uint64_t flags, bool nobits);
	void coff_section_directive();
	bool coff_directive(std::string_view d);
	Section *seh_section(const char *base);
	bool seh_directive(std::string_view d);
	void seh_end();
	void join_parts();
	void coff_reloc(Section &s, uint64_t at, Value v, int size, uint8_t type);
	std::string write_coff();

	// macho.cpp
	bool subsections = false;    // .subsections_via_symbols
	uint32_t macos = 11 << 16; // the oldest one it is for
	Section *macho_section(const std::string &name, uint32_t flags);
	const Sym *atom_at(const Section &s, uint32_t frag, uint64_t off) const;
	bool macho_directive(std::string_view d);
	void macho_layout();
	void macho_reloc(Section &s, uint64_t at, Value v, int size, uint8_t type, bool pcrel);
	std::string write_macho();

	// dwarf.cpp
	void write_macho_frames();
	void cfi_directive(std::string_view d);
	void file_directive();
	void loc_directive();
	void line_insn(); // a pending .loc is of the code that comes now
	void write_frames();
	void write_lines();

	// object.cpp
	void finish();
	uint64_t addr(const Sym *s) const { return s->off + s->sec->before[s->frag] + (uint64_t)s->plus; }
	Value settle(Value v, bool fold = true) const; // once addresses are known; fold: differences in a section
	std::string write(); // the object file
};

// The bytes of field TYPE (A_*) with the value X into the instruction at P. False: out of range.
bool arm64_field(uint8_t type, int64_t x, uint8_t *p);
uint32_t arm64_reloc(uint8_t type); // the ELF relocation of an RType
int arm64_dwarf_register(std::string_view name); // or -1

const char *riscv_arch(bool rvc, bool rvv);
std::string riscv32_arch(unsigned used);
uint32_t riscv_reloc(uint8_t type);
int riscv_dwarf_register(std::string_view n); // -1: none
bool riscv_relaxable(uint8_t type); // the linker may change the instruction
uint32_t riscv_branch(int64_t x), riscv_jal(int64_t x), riscv_cbranch(int64_t x), riscv_cj(int64_t x); // the bits of a displacement

void put_uleb(std::vector<uint8_t> &out, uint64_t v);
void put_sleb(std::vector<uint8_t> &out, int64_t v);
