// Call frame information (.eh_frame, .debug_frame) and line tables, laid out as gas's dw2gencfi.c and dwarf2dbg.c do.
#include "csky-as.h"

#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace {

enum { OFFSET = 0x80, RESTORE = 0xc0, ADVANCE = -2, RAW = -1 };

bool int_arg(Asm &as, const std::string &s, int64_t &v) { return as.constant(parse_expr(as, s), v); }

int64_t reg_arg(Asm &as, const std::string &s) {
	static const char *abi[] = {"a0", "a1", "a2", "a3", "l0", "l1", "l2", "l3", "l4", "l5", "l6", "l7", "t0", "t1",
	                            "sp", "lr"};
	for (int i = 0; i < 16; i++)
		if (s == abi[i])
			return i;
	if (s.size() > 1 && s[0] == 'r' && isdigit((unsigned char)s[1]))
		return atoi(s.c_str() + 1);
	int64_t v;
	if (!int_arg(as, s, v))
		fatal("register expected: " + s);
	return v;
}

} // namespace

void Asm::cfi_directive(const std::string &d, const std::string &args) {
	std::vector<std::string> a = split_args(args);
	auto need = [&](size_t n) {
		if (a.size() < n)
			fatal(d + ": missing argument");
	};
	auto value = [&](size_t i) {
		need(i + 1);
		int64_t v;
		if (!int_arg(*this, a[i], v))
			fatal("constant expected: " + a[i]);
		return v;
	};
	auto reg = [&](size_t i) {
		need(i + 1);
		return reg_arg(*this, a[i]);
	};
	if (d == ".cfi_sections") {
		eh_frame = debug_frame = false;
		for (const std::string &s : a)
			if (s == ".eh_frame")
				eh_frame = true;
			else if (s == ".debug_frame")
				debug_frame = true;
			else
				fatal(".cfi_sections: " + s + " is not supported");
		return;
	}
	if (d == ".cfi_startproc") {
		if (fde)
			fatal("nested .cfi_startproc");
		fdes.emplace_back();
		fde = &fdes.back();
		fde->sec = cur;
		fde->start = fde->last = here_sym();
		if (a.empty() || a[0] != "simple")
			fde->insns.push_back({0x0d, 14, 0, nullptr, nullptr, {}}); // def_cfa_register sp
		cfi_stack.clear();
		return;
	}
	if (!fde)
		fatal(d + " outside .cfi_startproc");
	if (d == ".cfi_personality" || d == ".cfi_lsda") {
		int enc = (int)value(0);
		Expr *e = nullptr;
		if (enc != 0xff) {
			need(2);
			e = parse_expr(*this, a[1]);
			if ((enc & 7) != 0 && (enc & 7) != 3)
				fatal("pointer encoding not supported");
		}
		if (d == ".cfi_lsda") {
			fde->lsda_enc = enc;
			fde->lsda = e;
		} else {
			fde->per_enc = enc;
			fde->per = e;
		}
		return;
	}
	if (cur != fde->sec)
		fatal(d + " in another section than .cfi_startproc");
	if (d == ".cfi_endproc") {
		fde->end = here_sym();
		fde = nullptr;
		return;
	}
	if (fde->last->frag != &cur->cur() || fde->last->off != cur->here()) {
		CfiInsn i = {ADVANCE, 0, 0, here_sym(), fde->last, {}};
		fde->insns.push_back(i);
		fde->last = i.label;
	}
	auto add = [&](int op, int64_t x = 0, int64_t y = 0) {
		fde->insns.push_back({op, x, y, nullptr, nullptr, {}});
	};
	auto offset = [&](int64_t v) {
		if (v % 4)
			fatal("frame offset not a multiple of 4");
		return v;
	};
	if (d == ".cfi_def_cfa")
		add(0x0c, reg(0), fde->cfa_offset = value(1));
	else if (d == ".cfi_def_cfa_register")
		add(0x0d, reg(0));
	else if (d == ".cfi_def_cfa_offset")
		add(0x0e, fde->cfa_offset = value(0));
	else if (d == ".cfi_adjust_cfa_offset")
		add(0x0e, fde->cfa_offset += value(0));
	else if (d == ".cfi_offset")
		add(OFFSET, reg(0), offset(value(1)));
	else if (d == ".cfi_rel_offset")
		add(OFFSET, reg(0), offset(value(1) - fde->cfa_offset));
	else if (d == ".cfi_val_offset")
		add(0x14, reg(0), offset(value(1)));
	else if (d == ".cfi_register")
		add(0x09, reg(0), reg(1));
	else if (d == ".cfi_restore")
		for (size_t i = 0; i < a.size(); i++)
			add(RESTORE, reg(i));
	else if (d == ".cfi_undefined")
		for (size_t i = 0; i < a.size(); i++)
			add(0x07, reg(i));
	else if (d == ".cfi_same_value")
		for (size_t i = 0; i < a.size(); i++)
			add(0x08, reg(i));
	else if (d == ".cfi_remember_state") {
		add(0x0a);
		cfi_stack.push_back({{0, fde->cfa_offset, 0, nullptr, nullptr, {}}});
	} else if (d == ".cfi_restore_state") {
		if (cfi_stack.empty())
			fatal(".cfi_restore_state without .cfi_remember_state");
		fde->cfa_offset = cfi_stack.back()[0].a;
		cfi_stack.pop_back();
		add(0x0b);
	} else if (d == ".cfi_escape") {
		add(RAW);
		for (size_t i = 0; i < a.size(); i++)
			fde->insns.back().raw.push_back((uint8_t)value(i));
	} else
		fatal("unknown directive " + d);
}

namespace {

void uleb(Asm &as, uint64_t v) {
	std::vector<uint8_t> b;
	put_uleb(b, v);
	for (uint8_t x : b)
		as.emit8(x);
}
void sleb(Asm &as, int64_t v) {
	std::vector<uint8_t> b;
	put_sleb(b, v);
	for (uint8_t x : b)
		as.emit8(x);
}

Expr *diff(Sym *a, Sym *b) { return binop('-', symref(a), symref(b)); }

void cfi_insn(Asm &as, const CfiInsn &i) {
	switch (i.op) {
	case ADVANCE: {
		Frag &f = as.var(Var::CfaAdvance, 0);
		f.e = diff(i.label, i.prev);
		return;
	}
	case RAW:
		for (uint8_t x : i.raw)
			as.emit8(x);
		return;
	case OFFSET: {
		int64_t n = i.b / -4;
		if (n < 0) {
			as.emit8(0x11);
			uleb(as, i.a);
			sleb(as, n);
		} else if (i.a <= 63) {
			as.emit8((uint8_t)(0x80 | i.a));
			uleb(as, n);
		} else {
			as.emit8(0x05);
			uleb(as, i.a);
			uleb(as, n);
		}
		return;
	}
	case RESTORE:
		if (i.a <= 63)
			as.emit8((uint8_t)(0xc0 | i.a));
		else {
			as.emit8(0x06);
			uleb(as, i.a);
		}
		return;
	case 0x0c:
		as.emit8(i.b < 0 ? 0x12 : 0x0c);
		uleb(as, i.a);
		if (i.b < 0)
			sleb(as, i.b / -4);
		else
			uleb(as, i.b);
		return;
	case 0x0e:
		as.emit8(i.a < 0 ? 0x13 : 0x0e);
		if (i.a < 0)
			sleb(as, i.a / -4);
		else
			uleb(as, i.a);
		return;
	case 0x14:
		as.emit8(0x14);
		uleb(as, i.a);
		uleb(as, i.b / -4);
		return;
	}
	as.emit8((uint8_t)i.op);
	if (i.op == 0x0d || i.op == 0x07 || i.op == 0x08 || i.op == 0x09)
		uleb(as, i.a);
	if (i.op == 0x09)
		uleb(as, i.b);
}

// instructions gas moves into the CIE when every FDE starts with them
bool initial(const CfiInsn &i, const CfiInsn *j) {
	if (j && i.op != j->op)
		return false;
	switch (i.op) {
	case OFFSET: case 0x0c: case 0x14: case 0x09: case 0x0d: case RESTORE: case 0x07: case 0x08: case 0x0e:
		return !j || (i.a == j->a && i.b == j->b);
	default:
		return false;
	}
}

bool same_expr(const Expr *a, const Expr *b) {
	if (!a || !b)
		return a == b;
	if (a->op != b->op || a->sym != b->sym || a->n != b->n)
		return false;
	return same_expr(a->a, b->a) && same_expr(a->b, b->b);
}

void pointer(Asm &as, int enc, Expr *e) {
	if (enc == 0xff)
		return;
	Fixup f;
	f.off = as.cur->here();
	f.type = enc & 0x10 ? R_PCREL32 : R_ADDR32;
	f.pcrel = enc & 0x10;
	f.e = e;
	f.line = as.lineno;
	as.cur->cur().fixups.push_back(f);
	as.emit(0, 4);
}

struct Cie {
	const Fde *fde; // the first one that used it
	size_t n;       // its instructions that are in the CIE
	Sym *start;
};

void frames(Asm &as, bool eh) {
	Section *s = as.section(eh ? ".eh_frame" : ".debug_frame", "", 1, eh ? 2 : 0, 0);
	as.cur = s;
	std::vector<Cie> cies;
	for (const Fde &f : as.fdes) {
		const Cie *cie = nullptr;
		size_t skip = 0;
		for (size_t c = cies.size(); c-- && !cie;) {
			const Cie &x = cies[c];
			// .debug_frame has no personality or LSDA to tell CIEs apart
			if (eh && (x.fde->per_enc != f.per_enc || x.fde->lsda_enc != f.lsda_enc || !same_expr(x.fde->per, f.per)))
				continue;
			size_t i = 0;
			while (i < x.n && i < f.insns.size() && initial(x.fde->insns[i], &f.insns[i]))
				i++;
			if (i == x.n) {
				cie = &x;
				skip = i;
			}
		}
		if (!cie) {
			Cie x;
			x.fde = &f;
			x.n = 0;
			while (x.n < f.insns.size() && initial(f.insns[x.n], nullptr))
				x.n++;
			x.start = as.here_sym();
			Sym *after = as.temp_sym(), *end = as.temp_sym();
			as.emit_expr(diff(end, after), 4);
			as.define(after);
			as.emit(eh ? 0 : 0xffffffffu, 4);
			as.emit8(1); // version
			if (eh) {
				as.emit8('z');
				if (f.per_enc != 0xff)
					as.emit8('P');
				if (f.lsda_enc != 0xff)
					as.emit8('L');
				as.emit8('R');
			}
			as.emit8(0);
			uleb(as, 2);  // code alignment
			sleb(as, -4); // data alignment
			as.emit8(15); // return column
			if (eh) {
				uleb(as, 1 + (f.lsda_enc != 0xff) + (f.per_enc != 0xff ? 5 : 0));
				if (f.per_enc != 0xff) {
					as.emit8((uint8_t)f.per_enc);
					pointer(as, f.per_enc, f.per);
				}
				if (f.lsda_enc != 0xff)
					as.emit8((uint8_t)f.lsda_enc);
				as.emit8(0x1b); // pcrel sdata4
			}
			for (size_t i = 0; i < x.n; i++)
				cfi_insn(as, f.insns[i]);
			as.align_to(2, 0, 0);
			as.define(end);
			skip = x.n;
			cies.push_back(x);
			cie = &cies.back();
		}
		Sym *after = as.temp_sym(), *end = as.temp_sym();
		as.emit_expr(diff(end, after), 4);
		as.define(after);
		if (eh) {
			as.emit_expr(diff(after, cie->start), 4);
			pointer(as, 0x1b, symref(f.start));
		} else {
			as.emit_expr(symref(cie->start), 4);
			as.emit_expr(symref(f.start), 4);
		}
		as.emit_expr(diff(f.end, f.start), 4);
		if (eh) {
			uleb(as, f.lsda_enc == 0xff ? 0 : 4);
			pointer(as, f.lsda_enc, f.lsda);
		}
		for (size_t i = skip; i < f.insns.size(); i++)
			cfi_insn(as, f.insns[i]);
		as.align_to(2, 0, 0);
		as.define(end);
	}
}

} // namespace

void Asm::cfi_finish() {
	if (fde)
		fatal("missing .cfi_endproc");
	if (fdes.empty())
		return;
	Section *save = cur;
	if (eh_frame)
		frames(*this, true);
	if (debug_frame)
		frames(*this, false);
	cur = save;
}

// ---- line tables ----

static std::string cwd() {
	const char *p = getenv("PWD");
	struct stat a, b;
	if (p && p[0] == '/' && !stat(p, &a) && !stat(".", &b) && a.st_ino == b.st_ino && a.st_dev == b.st_dev)
		return p;
	std::vector<char> buf(1 << 16);
	if (!getcwd(buf.data(), buf.size()))
		fatal("cannot find the working directory");
	return buf.data();
}

static int dir_entry(Asm &as, std::string dir, const std::string *file0_dir, bool zero) {
	if (dir.empty())
		return 0;
	if (dir.back() == '/') {
		dir.pop_back();
		if (dir.empty())
			return 0;
	}
	size_t d;
	for (d = 0; d < as.dirs.size(); d++)
		if (as.dirs[d] == dir)
			return (int)d;
	if (zero) {
		if (as.dirs.empty() || as.dirs[0].empty()) {
			std::string pwd = file0_dir ? *file0_dir : cwd();
			if (as.dwarf_version >= 5 && dir != pwd) {
				dir_entry(as, pwd, &pwd, true);
				d = as.dirs.size();
			} else
				d = 0;
		}
	} else if (d == 0)
		d = 1;
	if (d >= as.dirs.size())
		as.dirs.resize(d + 1);
	as.dirs[d] = dir;
	return (int)d;
}

void Asm::file_directive(const std::string &args) {
	Cursor c(args);
	if (c.eat('"')) {
		c.p--;
		Sym *s = temp_sym();
		s->name = parse_string(c);
		s->file_sym = true;
		return;
	}
	Expr *ne = parse_expr(*this, c);
	int64_t num;
	if (!constant(ne, num) || num < 0 || num > 100000)
		fatal("bad file number");
	if (num == 0 && dwarf_version < 5)
		dwarf_version = 5;
	std::string name = parse_string(c), dir;
	bool have_dir = false;
	c.ws();
	if (*c.p == '"') {
		dir = name;
		have_dir = true;
		name = parse_string(c);
		c.ws();
	}
	LineFile f;
	if (!strncmp(c.p, "md5", 3)) {
		c.p += 3;
		c.ws();
		if (strncmp(c.p, "0x", 2))
			fatal("md5 expected");
		std::string hex;
		for (c.p += 2; isxdigit((unsigned char)*c.p); c.p++)
			hex += *c.p;
		if (hex.size() > 32)
			fatal("md5 too long");
		hex.insert(0, 32 - hex.size(), '0');
		for (int i = 0; i < 16; i++)
			f.md5[i] = (uint8_t)strtoul(hex.substr(2 * i, 2).c_str(), nullptr, 16);
		f.has_md5 = true;
	}
	if (!c.end())
		fatal("junk after .file");
	size_t slash = name.rfind('/');
	std::string base = slash == std::string::npos || slash == 0 ? name : name.substr(slash + 1);
	std::string prefix = name.substr(0, name.size() - base.size());
	auto old = files.find((unsigned)num);
	if (old != files.end()) {
		if (old->second.name != base && old->second.name != name)
			fatal("file number already in use");
		return;
	}
	const std::string *file0 = nullptr;
	if (num == 0) {
		file0 = have_dir ? &dir : nullptr;
		if (!(have_dir && base == name))
			dir = prefix;
		name = base;
	} else if (!have_dir) {
		dir = prefix;
		name = base;
	}
	std::string keep = file0 ? *file0 : "";
	f.dir = dir_entry(*this, dir, file0 ? &keep : nullptr, num == 0);
	f.name = name;
	f.used = true;
	files[(unsigned)num] = f;
}

void Asm::loc_directive(const std::string &args) {
	if (loc_pending)
		line_insn();
	Cursor c(args);
	auto number = [&]() {
		c.ws();
		char *end;
		long long v = strtoll(c.p, &end, 0);
		if (end == c.p || v < 0)
			fatal(".loc: number expected");
		c.p = end;
		return (unsigned)v;
	};
	auto word = [&]() {
		c.ws();
		const char *q = c.p;
		while (*q && *q != ' ' && *q != '\t')
			q++;
		std::string w(c.p, q);
		c.p = q;
		return w;
	};
	loc.file = number();
	loc.line = number();
	loc.discriminator = 0;
	if (!files.count(loc.file))
		fatal(".loc: unassigned file number");
	c.ws();
	if (isdigit((unsigned char)*c.p))
		loc.column = number();
	bool view = false;
	while (!c.end()) {
		std::string w = word();
		if (w == "basic_block")
			loc.flags |= 2;
		else if (w == "prologue_end" || w == "epilogue_begin") {
			loc.flags |= w[0] == 'p' ? 4 : 8;
			if (dwarf_version < 3)
				dwarf_version = 3;
		} else if (w == "is_stmt")
			loc.flags = (loc.flags & ~1u) | (number() & 1);
		else if (w == "isa")
			loc.isa = number();
		else if (w == "discriminator")
			loc.discriminator = number();
		else if (w == "view") {
			view = true;
			std::string v = word();
			if (v == "0" || v == "-0")
				loc.reset_view = v[0] == '-';
			else
				loc.view = sym(v);
		} else
			fatal(".loc: unknown " + w);
	}
	loc_pending = true;
	if (view)
		line_insn(); // a view names the current position
}

void Asm::line_insn() {
	if (!loc_pending || (cur->flags & 6) != 6)
		return;
	LineSeg *seg = nullptr;
	for (LineSeg &s : lines)
		if (s.sec == cur)
			seg = &s;
	if (!seg) {
		lines.push_back({cur, {}});
		seg = &lines.back();
	}
	LineEntry e = loc;
	e.label = here_sym();
	seg->entries.push_back(e);
	loc_pending = false;
	loc.flags &= 1;
	loc.discriminator = 0;
	loc.view = nullptr;
	loc.reset_view = false;
}

static uint32_t at(const Sym *s) { return s->frag->addr + s->off; }

void Asm::update_views() {
	for (LineSeg &s : lines) {
		uint32_t prev = 0;
		int64_t view = 0;
		for (size_t i = 0; i < s.entries.size(); i++) {
			LineEntry &e = s.entries[i];
			uint32_t a = at(e.label);
			view = !i || e.reset_view || a > prev ? 0 : view + 1;
			prev = a;
			if (e.view)
				e.view->equ = num(view);
		}
	}
}

namespace {

enum { END_SEQUENCE = 0x7fffffff };

void advance(Asm &as, int64_t line, uint64_t addr) {
	const int base = -5, range = 14, opcode_base = 13;
	const uint64_t special = (255 - opcode_base) / range;
	addr /= 2; // minimum instruction length
	if (line == END_SEQUENCE) {
		if (addr == special)
			as.emit8(8);
		else if (addr) {
			as.emit8(2);
			uleb(as, addr);
		}
		as.emit8(0);
		as.emit8(1);
		as.emit8(1);
		return;
	}
	uint64_t tmp = (uint64_t)(line - base);
	bool copy = false;
	if (tmp >= range) {
		as.emit8(3);
		sleb(as, line);
		line = 0;
		tmp = (uint64_t)-base;
		copy = true;
	}
	if (line == 0 && addr == 0) {
		as.emit8(1);
		return;
	}
	tmp += opcode_base;
	if (addr < 256 + special) {
		uint64_t op = tmp + addr * range;
		if (op <= 255) {
			as.emit8((uint8_t)op);
			return;
		}
		op = tmp + (addr - special) * range;
		if (op <= 255) {
			as.emit8(8);
			as.emit8((uint8_t)op);
			return;
		}
	}
	as.emit8(2);
	uleb(as, addr);
	as.emit8(copy ? 1 : (uint8_t)tmp);
}

// a length field to be filled in by end_length
uint32_t begin_length(Asm &as) {
	uint32_t p = as.cur->here();
	as.emit(0, 4);
	return p;
}
void end_length(Asm &as, uint32_t p) {
	uint32_t n = as.cur->here() - p - 4;
	for (int i = 0; i < 4; i++)
		as.cur->cur().data[p + i] = (uint8_t)(n >> (8 * i));
}

// Sections written after relaxation are a single frag, at address 0 of the section.
Section *debug_section(Asm &as, const char *name, uint32_t flags, uint32_t entsize) {
	Section *s = as.section(name, "", 1, flags, entsize);
	as.cur = s;
	return s;
}

void address_of(Asm &as, Sym *s, int64_t add = 0) {
	Expr *e = symref(s);
	if (add)
		e = binop('+', e, num(add));
	as.emit_expr(e, 4);
}

} // namespace

void Asm::line_finish() {
	if (lines.empty())
		return;
	lineno = 0;
	int version = dwarf_version ? dwarf_version : 3;
	Section *info = by_name.count({".debug_info", ""}) ? by_name[{".debug_info", ""}] : nullptr;
	Section *line = debug_section(*this, ".debug_line", 0, 0);
	if (!line->empty() && !info)
		fatal("both .loc and a .debug_line section");
	if (!line->empty())
		return;

	// .debug_line_str: merged by hand, as each string is written once
	Section *strs = nullptr;
	auto line_str = [&](const std::string &s) {
		Section *save = cur;
		cur = strs;
		Sym *at = here_sym();
		for (char ch : s)
			emit8((uint8_t)ch);
		emit8(0);
		cur = save;
		return at;
	};

	uint32_t total = begin_length(*this);
	emit(version, 2);
	if (version >= 5) {
		emit8(4);
		emit8(0);
	}
	uint32_t header = begin_length(*this);
	emit8(2); // minimum instruction length
	if (version >= 4)
		emit8(1);
	emit8(1); // is_stmt
	emit8((uint8_t)-5);
	emit8(14);
	emit8(13);
	for (int n : {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1})
		emit8((uint8_t)n);

	unsigned nfiles = files.empty() ? 0 : files.rbegin()->first + 1;
	for (unsigned i = 1; i < nfiles; i++)
		if (!files.count(i))
			fatal("unassigned file number");
	if (version >= 5) {
		emit8(1);
		uleb(*this, 1);    // path
		uleb(*this, 0x1f); // line_strp
		uleb(*this, dirs.empty() && nfiles ? 1 : dirs.size());
		strs = section(".debug_line_str", "", 1, 0x30, 1);
		address_of(*this, line_str(!dirs.empty() && !dirs[0].empty() ? dirs[0] : cwd()));
		for (size_t i = 1; i < dirs.size(); i++)
			address_of(*this, line_str(dirs[i]));
		bool md5 = false;
		for (auto &f : files)
			md5 |= f.second.has_md5;
		emit8(md5 ? 3 : 2);
		uleb(*this, 1);
		uleb(*this, 0x1f);
		uleb(*this, 2);    // directory index
		uleb(*this, 0x0f); // udata
		if (md5) {
			uleb(*this, 5);
			uleb(*this, 0x1e); // data16
		}
		uleb(*this, nfiles);
		bool zero_is_one = !files.count(0) && files.count(1);
		if (zero_is_one)
			files[0] = files[1];
		Sym *first = nullptr;
		for (unsigned i = 0; i < nfiles; i++) {
			LineFile &f = files[i];
			Sym *s = i == 1 && first ? first : line_str(f.name);
			first = i == 0 && zero_is_one ? s : nullptr;
			address_of(*this, s);
			uleb(*this, f.dir);
			if (md5)
				for (uint8_t b : f.md5)
					emit8(b);
		}
	} else {
		for (size_t i = 1; i < dirs.size(); i++) {
			for (char ch : dirs[i])
				emit8((uint8_t)ch);
			emit8(0);
		}
		emit8(0);
		for (unsigned i = 1; i < nfiles; i++) {
			for (char ch : files[i].name)
				emit8((uint8_t)ch);
			emit8(0);
			uleb(*this, files[i].dir);
			emit8(0); // time
			emit8(0); // size
		}
		emit8(0);
	}
	end_length(*this, header);

	auto text_end = [](Section *s) { return s->frags.back().addr + (uint32_t)s->frags.back().data.size(); };
	for (LineSeg &seg : lines) {
		unsigned file = 1, ln = 1, column = 0, isa = 0, flags = 1;
		Frag *last_frag = nullptr;
		uint32_t last_off = 0, last = 0;
		for (LineEntry &e : seg.entries) {
			if (file != e.file) {
				emit8(4);
				uleb(*this, file = e.file);
			}
			if (column != e.column) {
				emit8(5);
				uleb(*this, column = e.column);
			}
			if (e.discriminator) {
				std::vector<uint8_t> d;
				put_uleb(d, e.discriminator);
				emit8(0);
				uleb(*this, 1 + d.size());
				emit8(4);
				uleb(*this, e.discriminator);
			}
			if (isa != e.isa) {
				emit8(12);
				uleb(*this, isa = e.isa);
			}
			if ((e.flags ^ flags) & 1) {
				flags = e.flags;
				emit8(6);
			}
			if (e.flags & 2)
				emit8(7);
			if (e.flags & 4)
				emit8(10);
			if (e.flags & 8)
				emit8(11);
			int64_t delta = (int64_t)e.line - ln;
			Frag *f = e.label->frag;
			uint32_t off = e.label->off, a = at(e.label);
			bool reset = e.reset_view &&
			             (f == last_frag ? last_off == off : off == 0 && last_frag && last_off >= last_frag->data.size());
			if (!last_frag || reset) {
				emit8(0);
				emit8(5);
				emit8(2); // set_address
				address_of(*this, e.label);
				advance(*this, delta, 0);
			} else
				advance(*this, delta, a - last);
			ln = e.line;
			last_frag = f;
			last_off = off;
			last = a;
		}
		advance(*this, END_SEQUENCE, text_end(seg.sec) - last);
	}
	end_length(*this, total);

	if (info && !info->empty())
		return;

	// gas's stub unit for a source that brings only .loc
	Section *in = debug_section(*this, ".debug_info", 0, 0);
	Section *abbrev = debug_section(*this, ".debug_abbrev", 0, 0);
	Section *aranges = debug_section(*this, ".debug_aranges", 0, 0);
	Section *str = debug_section(*this, ".debug_str", 0x30, 1);
	aranges->align = 3;

	std::vector<std::pair<Sym *, Sym *>> ranges; // a label at each end of each code section
	for (LineSeg &seg : lines) {
		Sym *a = temp_sym(), *b = temp_sym();
		a->sec = b->sec = seg.sec;
		a->frag = &seg.sec->frags.front();
		b->frag = &seg.sec->frags.back();
		b->off = (uint32_t)b->frag->data.size();
		ranges.push_back({a, b});
	}
	bool one = ranges.size() == 1;
	Sym *range_list = nullptr;
	if (!one) {
		if (version < 5) {
			debug_section(*this, ".debug_ranges", 0, 0)->align = 3;
			range_list = here_sym();
			emit(0xffffffffu, 4);
			emit(0, 4);
			for (auto &r : ranges) {
				address_of(*this, r.first);
				address_of(*this, r.second);
			}
			emit(0, 8);
		} else {
			debug_section(*this, ".debug_rnglists", 0, 0);
			uint32_t len = begin_length(*this);
			emit(5, 2);
			emit8(4);
			emit8(0);
			emit(0, 4);
			range_list = here_sym();
			for (auto &r : ranges) {
				emit8(7); // start_length
				address_of(*this, r.first);
				uleb(*this, at(r.second) - at(r.first));
			}
			emit8(0);
			end_length(*this, len);
		}
	}

	cur = aranges;
	uint32_t len = begin_length(*this);
	emit(2, 2);
	address_of(*this, in->secsym);
	emit8(4);
	emit8(0);
	emit(0, 4);
	for (auto &r : ranges) {
		address_of(*this, r.first);
		emit(at(r.second) - at(r.first), 4);
	}
	emit(0, 8);
	end_length(*this, len);

	// the functions, in the order gas's symbol chain has them
	struct Fn {
		Sym *s;
		int64_t size;
	};
	std::vector<Fn> fns;
	bool external = false, internal = false;
	for (Sym *s : syms) {
		int64_t size = 0;
		int type;
		Expr *e;
		Section *sec;
		Frag *frag;
		int64_t off;
		attributes(s, type, e);
		if (type != 2 || !e || !locate(s, sec, frag, off))
			continue;
		Value v = eval(e);
		if (v.add && v.sub && v.add->frag && v.sub->frag)
			size = (int64_t)at(v.add) - at(v.sub) + v.c;
		else if (!v.add && !v.sub)
			size = v.c;
		if (!size)
			continue;
		fns.push_back({s, size});
		(s->global && !s->weak ? external : internal) = true; // weak is not "external" to gas
	}

	cur = abbrev;
	auto attr = [&](int name, int form) {
		uleb(*this, name);
		uleb(*this, form);
	};
	int secoff = version < 4 ? 0x06 : 0x17;
	int ext_form = 0;
	uleb(*this, 1);
	uleb(*this, 0x11); // compile_unit
	emit8(!fns.empty());
	attr(0x10, secoff); // stmt_list
	if (one) {
		attr(0x11, 0x01);
		attr(0x12, version < 4 ? 0x01 : 0x0f);
	} else
		attr(0x55, secoff); // ranges
	attr(0x03, 0x0e);
	attr(0x1b, 0x0e);
	attr(0x25, 0x0e);
	attr(0x13, 0x05);
	attr(0, 0);
	if (!fns.empty()) {
		uleb(*this, 2);
		uleb(*this, 0x2e); // subprogram
		emit8(0);
		attr(0x03, 0x0e);
		if (external) {
			ext_form = internal || version < 4 ? 0x0c : 0x19;
			attr(0x3f, ext_form);
		}
		if (version > 2)
			attr(0x49, 0x15); // type
		attr(0x11, 0x01);
		attr(0x12, version < 4 ? 0x01 : 0x0f);
		attr(0, 0);
		if (version > 2) {
			uleb(*this, 3);
			uleb(*this, 0x3b); // unspecified_type
			emit8(0);
			attr(0, 0);
		}
	}
	emit8(0);

	cur = str;
	unsigned main_file = version > 4 && files.count(0) ? 0 : 1;
	Sym *name = here_sym();
	if (files.count(main_file)) {
		const LineFile &f = files[main_file];
		if (f.dir) {
			for (char ch : dirs[f.dir])
				emit8((uint8_t)ch);
			emit8('/');
		}
		for (char ch : f.name)
			emit8((uint8_t)ch);
	}
	emit8(0);
	auto string = [&](const std::string &s) {
		Sym *at = here_sym();
		for (char ch : s)
			emit8((uint8_t)ch);
		emit8(0);
		return at;
	};
	Sym *dir = string(cwd());
	Sym *producer = string("csky-as 1.0");
	std::vector<Sym *> names;
	for (Fn &f : fns)
		names.push_back(string(f.s->name));

	cur = in;
	len = begin_length(*this);
	emit(version, 2);
	if (version < 5) {
		address_of(*this, abbrev->secsym);
		emit8(4);
	} else {
		emit8(1); // DW_UT_compile
		emit8(4);
		address_of(*this, abbrev->secsym);
	}
	uleb(*this, 1);
	address_of(*this, line->secsym);
	if (one) {
		address_of(*this, ranges[0].first);
		if (version < 4)
			address_of(*this, ranges[0].second);
		else
			uleb(*this, at(ranges[0].second) - at(ranges[0].first));
	} else
		address_of(*this, range_list);
	address_of(*this, name);
	address_of(*this, dir);
	address_of(*this, producer);
	emit(0x8001, 2); // DW_LANG_Mips_Assembler
	if (!fns.empty()) {
		// DW_AT_type is the offset of the tag after the functions, whose size depends on the offset's
		uint32_t tag = 0, start = cur->here();
		size_t fixups = cur->cur().fixups.size();
		for (;;) {
			cur->cur().data.resize(start);
			cur->cur().fixups.resize(fixups);
			for (size_t i = 0; i < fns.size(); i++) {
				uleb(*this, 2);
				address_of(*this, names[i]);
				if (ext_form == 0x0c)
					emit8(fns[i].s->global && !fns[i].s->weak);
				if (version > 2)
					uleb(*this, tag);
				address_of(*this, fns[i].s);
				if (version < 4)
					address_of(*this, fns[i].s, fns[i].size);
				else
					uleb(*this, (uint64_t)fns[i].size);
			}
			if (version <= 2 || tag == cur->here())
				break;
			tag = cur->here();
		}
		if (version > 2)
			uleb(*this, 3);
		emit8(0);
	}
	end_length(*this, len);
}
