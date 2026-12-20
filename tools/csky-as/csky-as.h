// csky-as: the CK803 (ABI v2, little endian) assembler. It writes what GNU as -mcpu=ck803 writes, byte for byte,
// so literal pool placement, relaxation and symbol handling follow gas's rules.
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

[[noreturn]] void fatal(const std::string &msg); // prefixed with file:line

struct Frag;
struct Section;
struct Sym;

struct Expr {
	char op; // 'n' constant, 's' symbol, 'u' negate, '~', or a binary operator ('l' <<, 'r' >>)
	Expr *a = nullptr, *b = nullptr;
	Sym *sym = nullptr;
	int64_t n = 0;
};
Expr *num(int64_t n);
Expr *symref(Sym *s);
Expr *binop(char op, Expr *a, Expr *b);

struct Value {
	Sym *add = nullptr, *sub = nullptr;
	int64_t c = 0;
	bool ok = true; // false: an operator the symbols do not allow
};

struct Sym {
	std::string name;
	Section *sec = nullptr; // defining section; null: undefined (or equ)
	Frag *frag = nullptr;
	uint32_t off = 0;
	Expr *equ = nullptr; // .set value
	Expr *size = nullptr;
	int type = 0, visibility = 0;
	bool global = false, weak = false, local = false, common = false, section_sym = false, file_sym = false;
	bool in_reloc = false, mapping = false, resolving = false;
	uint64_t common_size = 0, common_align = 0;
	int index = 0; // in .symtab
	int group_at = 0; // the group section of a signature defined nowhere else
	bool temp() const { return name.empty() || name.compare(0, 2, ".L") == 0; }
	bool defined() const { return sec || equ; }
};

enum RType {
	R_NONE = 0, R_ADDR32 = 1, R_PCREL32 = 5, R_IMM26BY2 = 19, R_IMM16BY2 = 20, R_IMM16BY4 = 21, R_IMM10BY2 = 22,
	R_HI16 = 24, R_LO16 = 25, R_IMM18BY2 = 43, R_IMM7BY4 = 50, R_FLRW8 = 59,
	// resolved here or rejected, never written
	R_DATA8 = 200, R_DATA16, R_DATA64,
};

struct Fixup {
	uint32_t off = 0; // in the frag's fixed bytes
	uint8_t size = 4;
	RType type = R_ADDR32;
	bool pcrel = false;
	Expr *e = nullptr;
	int line = 0;
};

enum class Var { None, Align, Jbr, Jbt, Jcompz, Br, Bcond, Lrw, Leb, Space, Org, CfaAdvance };

// A run of fixed bytes followed by one part whose size is found by relaxation (gas's frag).
struct Frag {
	std::vector<uint8_t> data;
	std::vector<Fixup> fixups;
	Var var = Var::None;
	uint32_t addr = 0;
	uint32_t size = 0; // of the variable part
	int state = 0;     // relaxation step
	int p2 = 0, max = 0;
	uint8_t fill = 0;
	bool sign = false;          // .sleb128
	int index = 0;              // in the section, while relaxing
	uint32_t insn = 0;          // the short form of a relaxable instruction
	Expr *e = nullptr;          // branch or pool target, leb value, space count, label difference
	int line = 0;
};

struct Lit {
	Expr *e;
	Sym *sym;
	int64_t c;
	bool pcrel; // jsri and jmpi do not share with lrw
	bool first;  // never shared
};

struct Section {
	std::string name, group;
	uint32_t type = 1, flags = 0, entsize = 0;
	int align = 0;
	bool bss() const { return type == 8; }
	std::deque<Frag> frags;
	Sym *secsym = nullptr;
	int map_state = 0; // 0 none, 1 $t, 2 $d
	std::vector<uint8_t> out;
	uint32_t size = 0;
	struct Reloc {
		uint32_t off, type;
		Sym *sym;
		int64_t addend;
	};
	std::vector<Reloc> relocs;
	int index = 0;
	Frag &cur() { return frags.back(); }
	uint32_t here() const { return (uint32_t)frags.back().data.size(); }
	bool empty() const { return frags.size() == 1 && frags.back().data.empty(); }
};

struct CfiInsn {
	int op;         // DW_CFA_*, or -1 for raw bytes
	int64_t a = 0, b = 0;
	Sym *label = nullptr, *prev = nullptr; // advance_loc
	std::vector<uint8_t> raw;
};

struct Fde {
	Sym *start = nullptr, *end = nullptr;
	Section *sec = nullptr;
	std::vector<CfiInsn> insns;
	int per_enc = 0xff, lsda_enc = 0xff;
	Expr *per = nullptr, *lsda = nullptr;
	Sym *last = nullptr; // label of the last advance
	int64_t cfa_offset = 0;
};

struct LineEntry {
	Sym *label, *view;
	bool reset_view;
	unsigned file, line, column, isa, discriminator, flags;
};

struct LineSeg {
	Section *sec;
	std::vector<LineEntry> entries;
};

struct LineFile {
	std::string name;
	int dir = 0;
	bool used = false, has_md5 = false;
	uint8_t md5[16] = {};
};

struct Asm {
	bool first_insn = true;
	bool dsp = false, fpu = false; // -mcpu=ck803e, ck803f, ck803ef
	int float_abi = 0;             // -mfloat-abi: 1 soft, 2 softfp, 3 hard
	std::vector<Section *> sections;
	std::map<std::pair<std::string, std::string>, Section *> by_name; // name, group
	std::unordered_map<std::string, Sym *> symtab;
	std::vector<Sym *> syms; // in creation order
	Section *cur = nullptr, *prev = nullptr;
	std::vector<std::pair<Section *, Section *>> stack; // .pushsection
	Section *text = nullptr, *data = nullptr, *bss = nullptr;
	std::string file = "<stdin>";
	int lineno = 0;

	// literal pool (gas's)
	std::vector<Lit> pool;
	Sym *pool_sym = nullptr;
	unsigned poolspan = 0;

	std::vector<Fde> fdes;
	Fde *fde = nullptr;
	std::vector<std::vector<CfiInsn>> cfi_stack;
	bool eh_frame = true, debug_frame = false;

	std::vector<std::string> dirs;
	std::map<unsigned, LineFile> files;
	std::vector<LineSeg> lines;
	bool loc_pending = false;
	LineEntry loc = {nullptr, nullptr, false, 1, 1, 0, 0, 0, 1};
	int dwarf_version = 0; // 0: from the input
	std::vector<std::string> idents;

	struct Macro {
		std::vector<std::pair<std::string, std::string>> params; // name, default
		std::vector<std::string> body;
	};
	std::unordered_map<std::string, Macro> macros;
	unsigned expansions = 0; // \@
	int depth = 0;

	typedef std::vector<std::pair<int, std::string>> Lines; // line number, statement
	bool run(const Lines &lines); // false: .end
	void expand(const Macro &m, const std::string &args);

	Sym *sym(const std::string &name);
	Sym *temp_sym();
	Sym *here_sym(); // a label at the current position
	void define(Sym *s);
	Section *section(const std::string &name, const std::string &group, uint32_t type, uint32_t flags,
	                 uint32_t entsize);
	void set_section(Section *s);
	Value eval(Expr *e);
	// follows .set chains to a (symbol, offset) pair; a defined alias of a defined symbol stays itself
	bool locate(Sym *s, Section *&sec, Frag *&frag, int64_t &off);
	bool constant(Expr *e, int64_t &v); // known now
	void attributes(Sym *s, int &type, Expr *&size); // an alias takes those of what it names

	void emit8(uint8_t v) { cur->cur().data.push_back(v); }
	void emit(uint64_t v, int n) {
		for (int i = 0; i < n; i++)
			emit8((uint8_t)(v >> (8 * i)));
	}
	void emit_expr(Expr *e, int n);
	Frag &var(Var kind, uint32_t size); // close the current frag with a variable part
	void align_to(int p2, uint8_t fill, int max);
	void mapping(int state);
	void dump_literals(bool force);
	uint32_t enter_literal(Expr *e, bool pcrel = false, bool unshared = false); // offset of the entry from pool_sym
	void check_literals(int transfer, unsigned len);

	void statement(const std::string &stmt);
	void directive(const std::string &name, const std::string &args);
	void instruction(const std::string &name, const std::string &args);
	void cfi_directive(const std::string &name, const std::string &args);
	void loc_directive(const std::string &args);
	void file_directive(const std::string &args);
	void line_insn(); // record the pending .loc at the current position

	void finish();
	void cfi_finish();
	void line_finish(); // after relaxation: .debug_line and the unit stubs
	void update_views();
	void relax();
	void resolve();
	void write(const std::string &path);
};

// parsing helpers
struct Cursor {
	const char *p;
	explicit Cursor(const std::string &s) : p(s.c_str()) {}
	explicit Cursor(const char *s) : p(s) {}
	void ws() {
		while (*p == ' ' || *p == '\t')
			p++;
	}
	bool eat(char c) {
		ws();
		if (*p != c)
			return false;
		p++;
		return true;
	}
	bool end() {
		ws();
		return !*p;
	}
};
Expr *parse_expr(Asm &as, Cursor &c);
Expr *parse_expr(Asm &as, const std::string &s);
std::vector<std::string> split_args(const std::string &s);
std::string parse_string(Cursor &c);
std::string trim(const std::string &s);
void put_uleb(std::vector<uint8_t> &out, uint64_t v);
void put_sleb(std::vector<uint8_t> &out, int64_t v);
