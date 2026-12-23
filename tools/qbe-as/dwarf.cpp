// Call frame information (.eh_frame) and line tables, laid out as gas's dw2gencfi.c and dwarf2dbg.c do. Both are written
// once the code's addresses are known, so they hold plain bytes and relocations only.
#include "qbe-as.h"

#include <climits>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace {

enum { ADVANCE = 0x40, OFFSET = 0x80, RESTORE = 0xc0, RAW = 0x100 };

int cfi_register(Asm &as) {
	as.ws();
	if (as.arch == Arch::ARM64 && !(*as.p >= '0' && *as.p <= '9')) {
		std::string_view n = as.name();
		int r = arm64_dwarf_register(n);
		if (r < 0)
			refuse("register not supported: " + std::string(n));
		return r;
	}
	if (*as.p != '%') {
		int64_t n = as.constant();
		if (n < 0 || n > 200)
			refuse("bad register number");
		return (int)n;
	}
	as.p++;
	std::string_view r = as.word();
	static const char *regs[] = {"rax", "rdx", "rcx", "rbx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10", "r11", "r12",
	                             "r13", "r14", "r15", "rip"};
	static const char *regs32[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "eip"};
	if (as.arch == Arch::I386) {
		for (int i = 0; i < 9; i++)
			if (r == regs32[i])
				return i;
	} else {
		for (int i = 0; i < 17; i++)
			if (r == regs[i])
				return i;
	}
	refuse("register not supported: " + std::string(r));
}

} // namespace

void Asm::cfi_directive(std::string_view d) {
	d.remove_prefix(5);
	if (arch == Arch::RISCV64) // gas leaves most of the table to the linker
		refuse("directive not supported: .cfi_" + std::string(d));
	if (d == "startproc") {
		if (fde)
			refuse("nested .cfi_startproc");
		if (!at_end())
			refuse(".cfi_startproc with an argument");
		fdes.emplace_back();
		fdes.back().cfa_offset = arch == Arch::ARM64 ? 0 : address_size();
		fde = &fdes.back();
		fde->start = fde->last = mark();
		fde->line = line;
		fde_sec = cur;
		return;
	}
	if (!fde)
		refuse(".cfi_" + std::string(d) + " outside .cfi_startproc");
	if (d == "personality" || d == "lsda") {
		int64_t enc = constant();
		Value v;
		if (enc != 0xff) {
			expect(',');
			v = expr();
			if (!v.add || v.sub)
				refuse("symbol expected");
			if ((enc & 0x1f) != 0x1b) // pcrel sdata4, the form QBE writes
				refuse("pointer encoding not supported");
		}
		(d == "lsda" ? fde->lsda_enc : fde->per_enc) = (int)enc;
		(d == "lsda" ? fde->lsda : fde->per) = v;
		return;
	}
	if (cur != fde_sec)
		refuse(".cfi_" + std::string(d) + " in another section than .cfi_startproc");
	if (d == "endproc") {
		fde->end = mark();
		fde = nullptr;
		return;
	}
	CfiInsn i;
	auto two = [&](int op) {
		i.op = op;
		i.a = cfi_register(*this);
		expect(',');
		i.b = constant();
	};
	if (d == "def_cfa") {
		two(0x0c);
		fde->cfa_offset = i.b;
	} else if (d == "def_cfa_register") {
		i.op = 0x0d;
		i.a = cfi_register(*this);
	} else if (d == "def_cfa_offset") {
		i.op = 0x0e;
		i.a = fde->cfa_offset = constant();
	} else if (d == "adjust_cfa_offset") {
		i.op = 0x0e;
		i.a = fde->cfa_offset += constant();
	} else if (d == "offset")
		two(OFFSET);
	else if (d == "rel_offset") {
		two(OFFSET);
		i.b -= fde->cfa_offset;
	} else if (d == "restore") {
		i.op = RESTORE;
		i.a = cfi_register(*this);
	} else if (d == "undefined") {
		i.op = 0x07;
		i.a = cfi_register(*this);
	} else if (d == "same_value") {
		i.op = 0x08;
		i.a = cfi_register(*this);
	} else if (d == "remember_state") {
		i.op = 0x0a;
		fde->saved.push_back(fde->cfa_offset);
	} else if (d == "restore_state") {
		i.op = 0x0b;
		if (fde->saved.empty())
			refuse(".cfi_restore_state without .cfi_remember_state");
		fde->cfa_offset = fde->saved.back();
		fde->saved.pop_back();
	} else if (d == "escape") {
		i.op = RAW;
		do
			i.raw += (char)constant();
		while (eat(','));
	} else
		refuse("directive not supported: .cfi_" + std::string(d));
	if ((i.op == OFFSET && i.b % address_size()) || ((i.op == 0x0c || i.op == 0x0e) && (i.op == 0x0c ? i.b : i.a) < 0))
		refuse("offset not supported in .cfi_" + std::string(d));
	if (fde->last->off != cur->here() || fde->last->frag != cur->frags.size()) {
		CfiInsn a;
		a.op = ADVANCE;
		a.at = fde->last = mark();
		fde->insns.push_back(a);
	}
	fde->insns.push_back(std::move(i));
}

namespace {

void uleb(Asm &as, uint64_t v) { put_uleb(as.cur->data, v); }
void sleb(Asm &as, int64_t v) { put_sleb(as.cur->data, v); }

// instructions gas moves into the CIE when every FDE that uses it starts with them
bool initial(const CfiInsn &i, const CfiInsn *j) {
	if (j && i.op != j->op)
		return false;
	switch (i.op) {
	case OFFSET: case 0x0c: case 0x0d: case RESTORE: case 0x07: case 0x08: case 0x0e:
		return !j || (i.a == j->a && i.b == j->b);
	default: return false;
	}
}

struct Frames {
	Asm &as;
	uint64_t code_align;
	uint64_t at = 0; // the address of the last advance

	void insn(const CfiInsn &i) {
		switch (i.op) {
		case ADVANCE: {
			uint64_t n = as.addr(i.at) - at;
			at += n;
			if (!n)
				return;
			if (n % code_align)
				refuse("unaligned code in .cfi_startproc");
			n /= code_align;
			if (n < 0x40)
				as.byte(ADVANCE | (int)n);
			else if (n < 0x100) {
				as.byte(2);
				as.emit(n, 1);
			} else if (n < 0x10000) {
				as.byte(3);
				as.emit(n, 2);
			} else {
				as.byte(4);
				as.emit(n, 4);
			}
			return;
		}
		case RAW:
			for (char c : i.raw)
				as.byte(c);
			return;
		case OFFSET: {
			int64_t n = i.b / -as.address_size();
			if (n < 0) {
				as.byte(0x11);
				uleb(as, (uint64_t)i.a);
				sleb(as, n);
			} else if (i.a < 0x40) {
				as.byte(OFFSET | (int)i.a);
				uleb(as, (uint64_t)n);
			} else {
				as.byte(5);
				uleb(as, (uint64_t)i.a);
				uleb(as, (uint64_t)n);
			}
			return;
		}
		case RESTORE:
			if (i.a < 0x40)
				as.byte(RESTORE | (int)i.a);
			else {
				as.byte(6);
				uleb(as, (uint64_t)i.a);
			}
			return;
		case 0x0a: case 0x0b: as.byte(i.op); return;
		case 0x0c:
			as.byte(i.op);
			uleb(as, (uint64_t)i.a);
			uleb(as, (uint64_t)i.b);
			return;
		default: as.byte(i.op); uleb(as, (uint64_t)i.a);
		}
	}

	size_t begin() {
		size_t p = as.cur->data.size();
		as.emit(0, 4);
		return p;
	}
	void end(size_t p, bool last) {
		std::vector<uint8_t> &d = as.cur->data;
		while (d.size() % (last ? (size_t)as.address_size() : 4))
			d.push_back(0);
		uint32_t n = (uint32_t)(d.size() - p - 4);
		for (int i = 0; i < 4; i++)
			d[p + i] = (uint8_t)(n >> (8 * i));
	}
};

struct Cie {
	const Fde *fde; // the first one that used it
	size_t n;       // its instructions that are in the CIE
	size_t start;
};

bool same(const Value &a, const Value &b) { return a.add == b.add && a.c == b.c; }

} // namespace

void Asm::write_frames() {
	if (fdes.empty())
		return;
	if (by_name.count(".eh_frame"))
		refuse("both .cfi_startproc and an .eh_frame section");
	cur = section(".eh_frame", "", 1, 2, 0);
	cur->align = (uint64_t)address_size();
	bool arm64 = arch == Arch::ARM64;
	Frames w{*this, arm64 ? 4u : 1u};
	std::vector<Cie> cies;
	size_t left = fdes.size();
	for (const Fde &f : fdes) {
		line = f.line;
		const Cie *cie = nullptr;
		for (size_t c = cies.size(); c-- && !cie;) {
			const Cie &x = cies[c];
			if (x.fde->per_enc != f.per_enc || x.fde->lsda_enc != f.lsda_enc || !same(x.fde->per, f.per))
				continue;
			size_t i = 0;
			while (i < x.n && i < f.insns.size() && initial(x.fde->insns[i], &f.insns[i]))
				i++;
			if (i == x.n)
				cie = &x;
		}
		if (!cie) {
			Cie x = {&f, 0, cur->data.size()};
			while (x.n < f.insns.size() && initial(f.insns[x.n], nullptr))
				x.n++;
			size_t p = w.begin();
			emit(0, 4);
			byte(1); // version
			byte('z');
			if (f.per_enc != 0xff)
				byte('P');
			if (f.lsda_enc != 0xff)
				byte('L');
			byte('R');
			byte(0);
			uleb(*this, w.code_align);
			sleb(*this, -address_size()); // data alignment
			byte(arm64 ? 30 : elf32() ? 8 : 16); // return column
			uleb(*this, 1 + (f.lsda_enc != 0xff) + (f.per_enc != 0xff ? 5 : 0));
			if (f.per_enc != 0xff) {
				byte(f.per_enc);
				fixup(f.per, 4, R_PC32, true);
			}
			if (f.lsda_enc != 0xff)
				byte(f.lsda_enc);
			byte(0x1b); // pcrel sdata4
			if (arm64)
				w.insn({0x0c, 31, 0, nullptr, {}});
			else {
				w.insn({0x0c, elf32() ? 4 : 7, address_size(), nullptr, {}});
				w.insn({OFFSET, elf32() ? 8 : 16, -address_size(), nullptr, {}});
			}
			for (size_t i = 0; i < x.n; i++)
				w.insn(f.insns[i]);
			if (arm64)
				map('d'); // (as gas: at the padding of the first CIE, not before it)
			w.end(p, false);
			cies.push_back(x);
			cie = &cies.back();
		}
		size_t p = w.begin();
		emit(p + 4 - cie->start, 4);
		Value v;
		v.add = f.start;
		fixup(v, 4, R_PC32, true);
		emit(addr(f.end) - addr(f.start), 4);
		uleb(*this, f.lsda_enc == 0xff ? 0 : 4);
		if (f.lsda_enc != 0xff)
			fixup(f.lsda, 4, R_PC32, true);
		w.at = addr(f.start);
		for (size_t i = cie->n; i < f.insns.size(); i++)
			w.insn(f.insns[i]);
		w.end(p, !--left);
	}
}

// ---- line tables ----

static std::string cwd() {
	const char *p = getenv("PWD");
	struct stat a = {}, b = {};
	if (p && p[0] == '/' && !stat(p, &a) && !stat(".", &b) && a.st_ino == b.st_ino && a.st_dev == b.st_dev)
		return p;
	std::vector<char> buf(1 << 16);
	if (!getcwd(buf.data(), buf.size()))
		refuse("cannot find the working directory");
	return buf.data();
}

void Asm::file_directive() {
	ws();
	if (*p == '"') {
		file_syms.push_back(name());
		return;
	}
	int64_t num = constant();
	if (num < 1 || num > 100000)
		refuse("file number not supported");
	std::string n = string();
	if (!at_end())
		refuse(".file form not supported");
	size_t slash = n.rfind('/');
	std::string dir;
	if (slash != std::string::npos && slash != 0) {
		dir = n.substr(0, slash);
		n = n.substr(slash + 1);
	}
	if (dirs.empty())
		dirs.emplace_back(); // 0: the compilation's
	int di = 0;
	if (!dir.empty()) {
		for (di = 1; di < (int)dirs.size() && dirs[(size_t)di] != dir; di++)
			;
		if (di == (int)dirs.size())
			dirs.push_back(dir);
	}
	if (files.size() <= (size_t)num)
		files.resize((size_t)num + 1);
	LineFile &f = files[(size_t)num];
	if (f.used && (f.name != n || f.dir != di))
		refuse("file number already in use");
	f.name = n;
	f.dir = di;
	f.used = true;
}

void Asm::loc_directive() {
	if (arch == Arch::RISCV64)
		refuse("directive not supported: .loc");
	if (loc_pending)
		line_insn();
	auto number = [&]() {
		int64_t v = constant();
		if (v < 0 || v > UINT32_MAX)
			refuse("number out of range");
		return (unsigned)v;
	};
	loc.file = number();
	loc.line = number();
	loc.discriminator = 0;
	if (!loc.line)
		refuse(".loc with line 0");
	if (loc.file >= files.size() || !files[loc.file].used)
		refuse("unassigned file number");
	ws();
	if (*p >= '0' && *p <= '9')
		loc.column = number();
	while (!at_end()) {
		std::string_view w = word();
		if (w == "is_stmt") {
			unsigned v = number();
			if (v > 1)
				refuse("is_stmt is not 0 or 1");
			loc.flags = (loc.flags & ~1u) | v;
		} else if (w == "discriminator")
			loc.discriminator = number();
		else if (w == "basic_block")
			loc.flags |= 2;
		else if (w == "prologue_end")
			loc.flags |= 4;
		else if (w == "epilogue_begin")
			loc.flags |= 8;
		else
			refuse(".loc option not supported: " + std::string(w));
	}
	loc_pending = true;
}

void Asm::line_insn() {
	if (!loc_pending)
		return;
	if ((cur->flags & 6) != 6)
		refuse(".loc outside code");
	size_t i = lines.size();
	while (i-- && lines[i].first != cur)
		;
	if (i == (size_t)-1) {
		lines.push_back({cur, {}});
		i = lines.size() - 1;
	}
	LineEntry e = loc;
	e.at = mark();
	lines[i].second.push_back(e);
	loc_pending = false;
	loc.flags &= 1;
	loc.discriminator = 0;
}

namespace {

enum { END_SEQUENCE = INT_MAX };

void advance(Asm &as, int64_t line, uint64_t addr) {
	const int base = -5, range = 14, opcode_base = 13;
	const uint64_t special = (255 - opcode_base) / range;
	if (line == END_SEQUENCE) {
		if (addr == special)
			as.byte(8);
		else if (addr) {
			as.byte(2);
			uleb(as, addr);
		}
		as.byte(0);
		as.byte(1);
		as.byte(1);
		return;
	}
	uint64_t tmp = (uint64_t)(line - base);
	bool copy = false;
	if (tmp >= range) {
		as.byte(3);
		sleb(as, line);
		line = 0;
		tmp = (uint64_t)-base;
		copy = true;
	}
	if (line == 0 && addr == 0) {
		as.byte(1);
		return;
	}
	tmp += opcode_base;
	if (addr < 256 + special) {
		uint64_t op = tmp + addr * range;
		if (op <= 255) {
			as.byte((int)op);
			return;
		}
		op = tmp + (addr - special) * range;
		if (op <= 255) {
			as.byte(8);
			as.byte((int)op);
			return;
		}
	}
	as.byte(2);
	uleb(as, addr);
	as.byte(copy ? 1 : (int)tmp);
}

size_t begin_length(Asm &as) {
	size_t p = as.cur->data.size();
	as.emit(0, 4);
	return p;
}
void end_length(Asm &as, size_t p) {
	uint32_t n = (uint32_t)(as.cur->data.size() - p - 4);
	for (int i = 0; i < 4; i++)
		as.cur->data[p + i] = (uint8_t)(n >> (8 * i));
}

void put_string(Asm &as, std::string_view s) {
	as.cur->data.insert(as.cur->data.end(), s.begin(), s.end());
	as.byte(0);
}

void refer(Asm &as, Sym *s, int64_t add, int size) {
	Value v;
	v.add = s;
	v.c = add;
	as.fixup(v, size, size == 8 ? R_64 : R_32);
}

} // namespace

void Asm::write_lines() {
	if (loc_pending || !files.empty())
		for (const char *n : {".debug_line", ".debug_info", ".debug_abbrev", ".debug_str", ".debug_aranges", ".debug_ranges"})
			if (by_name.count(n))
				refuse("both .loc and debug sections");
	if (lines.empty() && files.empty())
		return;
	line = 0;
	for (size_t i = 1; i < files.size(); i++)
		if (!files[i].used)
			refuse("unassigned file number");
	if (lines.empty())
		return; // files, but no code of theirs

	const int word = address_size();
	const int version = 3; // gas's default for a source without .file 0 or md5
	Section *line_sec = cur = section(".debug_line", "", 1, 0, 0);
	size_t total = begin_length(*this);
	emit(version, 2);
	size_t header = begin_length(*this);
	const uint64_t min_insn = arch == Arch::ARM64 ? 4 : 1;
	byte((int)min_insn); // minimum instruction length
	byte(1); // is_stmt
	byte(-5);
	byte(14);
	byte(13);
	for (int n : {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1})
		byte(n);
	for (size_t i = 1; i < dirs.size(); i++)
		put_string(*this, dirs[i]);
	byte(0);
	for (size_t i = 1; i < files.size(); i++) {
		put_string(*this, files[i].name);
		uleb(*this, (uint64_t)files[i].dir);
		byte(0); // time
		byte(0); // size
	}
	byte(0);
	end_length(*this, header);
	for (auto &seg : lines) {
		unsigned file = 1, ln = 1, column = 0, flags = 1;
		uint64_t last = 0;
		bool first = true;
		for (const LineEntry &e : seg.second) {
			if (file != e.file) {
				byte(4);
				uleb(*this, file = e.file);
			}
			if (column != e.column) {
				byte(5);
				uleb(*this, column = e.column);
			}
			if (e.discriminator) {
				std::vector<uint8_t> d;
				put_uleb(d, e.discriminator);
				byte(0);
				uleb(*this, 1 + d.size());
				byte(4);
				uleb(*this, e.discriminator);
			}
			if ((e.flags ^ flags) & 1) {
				flags = e.flags;
				byte(6);
			}
			if (e.flags & 2)
				byte(7);
			if (e.flags & 4)
				byte(10);
			if (e.flags & 8)
				byte(11);
			int64_t delta = (int64_t)e.line - ln;
			uint64_t at = addr(e.at);
			if (first) {
				byte(0);
				byte(1 + word);
				byte(2); // set_address
				refer(*this, e.at, 0, word);
				advance(*this, delta, 0);
			} else
				advance(*this, delta, (at - last) / min_insn);
			if ((at - last) % min_insn)
				refuse("unaligned code with .loc");
			first = false;
			ln = e.line;
			last = at;
		}
		advance(*this, END_SEQUENCE, (seg.first->size() - last) / min_insn);
	}
	end_length(*this, total);

	// gas's stub unit for a source that brings only .loc
	Section *info = section(".debug_info", "", 1, 0, 0), *abbrev = section(".debug_abbrev", "", 1, 0, 0);
	Section *aranges = section(".debug_aranges", "", 1, 0, 0), *strs = section(".debug_str", "", 1, 0x30, 1);
	aranges->align = 2 * (uint64_t)word;
	bool one = lines.size() == 1;
	Section *ranges = nullptr;
	if (!one) {
		cur = ranges = section(".debug_ranges", "", 1, 0, 0);
		cur->align = 2 * (uint64_t)word;
		emit(~(uint64_t)0, word);
		emit(0, word);
		for (auto &seg : lines) {
			refer(*this, seg.first->sym, 0, word);
			refer(*this, seg.first->sym, (int64_t)seg.first->size(), word);
		}
		emit(0, word);
		emit(0, word);
	}

	cur = aranges;
	size_t len = begin_length(*this);
	emit(2, 2);
	refer(*this, info->sym, 0, 4);
	byte(word);
	byte(0);
	emit(0, 4);
	for (auto &seg : lines) {
		refer(*this, seg.first->sym, 0, word);
		emit(seg.first->size(), word);
	}
	emit(0, word);
	emit(0, word);
	end_length(*this, len);

	std::vector<std::pair<Sym *, int64_t>> functions;
	bool external = false;
	for (Sym &s : syms) {
		if (s.type != 2 || !s.has_size || !s.sec)
			continue;
		Value v = settle(s.size);
		if (!v.constant() || (!v.c && !(s.size.add && s.size.sub && s.size.add->frag != s.size.sub->frag)))
			continue; // (an empty one with an alignment in it was not known to be empty when gas read its .size)
		functions.push_back({&s, v.c});
		external |= s.global && !s.weak; // weak is not "external" to gas
	}

	cur = abbrev;
	auto attr = [&](int name, int form) {
		uleb(*this, (uint64_t)name);
		uleb(*this, (uint64_t)form);
	};
	uleb(*this, 1);
	uleb(*this, 0x11); // compile_unit
	byte(!functions.empty());
	attr(0x10, 0x06); // stmt_list
	if (one) {
		attr(0x11, 0x01);
		attr(0x12, 0x01);
	} else
		attr(0x55, 0x06); // ranges
	attr(0x03, 0x0e);
	attr(0x1b, 0x0e);
	attr(0x25, 0x0e);
	attr(0x13, 0x05);
	attr(0, 0);
	if (!functions.empty()) {
		uleb(*this, 2);
		uleb(*this, 0x2e); // subprogram
		byte(0);
		attr(0x03, 0x0e);
		if (external)
			attr(0x3f, 0x0c);
		attr(0x49, 0x15); // type
		attr(0x11, 0x01);
		attr(0x12, 0x01);
		attr(0, 0);
		uleb(*this, 3);
		uleb(*this, 0x3b); // unspecified_type
		byte(0);
		attr(0, 0);
	}
	byte(0);

	cur = strs;
	auto add_string = [&](const std::string &s) {
		int64_t at = (int64_t)cur->data.size();
		put_string(*this, s);
		return at;
	};
	const LineFile &f1 = files[1];
	int64_t unit = add_string(f1.dir ? dirs[(size_t)f1.dir] + "/" + f1.name : f1.name);
	int64_t dir = add_string(cwd());
	int64_t producer = add_string("qbe-as 1.0");
	std::vector<int64_t> function_names;
	for (auto &f : functions)
		function_names.push_back(add_string(std::string(f.first->name)));

	cur = info;
	len = begin_length(*this);
	emit(version, 2);
	refer(*this, abbrev->sym, 0, 4);
	byte(word);
	uleb(*this, 1);
	refer(*this, line_sec->sym, 0, 4);
	if (one) {
		refer(*this, lines[0].first->sym, 0, word);
		refer(*this, lines[0].first->sym, (int64_t)lines[0].first->size(), word);
	} else
		refer(*this, ranges->sym, 0, 4);
	refer(*this, strs->sym, unit, 4);
	refer(*this, strs->sym, dir, 4);
	refer(*this, strs->sym, producer, 4);
	emit(0x8001, 2); // DW_LANG_Mips_Assembler
	if (!functions.empty()) {
		// DW_AT_type is the offset of the tag after the functions, whose size depends on the offset's
		size_t start = cur->data.size(), nfix = cur->fixups.size();
		for (uint64_t tag = 0;;) {
			cur->data.resize(start);
			cur->fixups.resize(nfix);
			for (size_t i = 0; i < functions.size(); i++) {
				Sym *s = functions[i].first;
				uleb(*this, 2);
				refer(*this, strs->sym, function_names[i], 4);
				if (external)
					byte(s->global && !s->weak);
				uleb(*this, tag);
				refer(*this, s, 0, word);
				refer(*this, s, functions[i].second, word);
			}
			if (tag == cur->data.size())
				break;
			tag = cur->data.size();
		}
		uleb(*this, 3);
		byte(0);
	}
	end_length(*this, len);
}
