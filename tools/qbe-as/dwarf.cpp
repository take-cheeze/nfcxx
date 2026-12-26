// Call frame information (.eh_frame) and line tables, laid out as gas's dw2gencfi.c and dwarf2dbg.c do. Both are written
// once the code's addresses are known, so they hold plain bytes and relocations only.
#include "qbe-as.h"

#include "../../be/nfcxx_repro.h"

#include <algorithm>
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
	if (as.arch == Arch::RISCV64 && !(*as.p >= '0' && *as.p <= '9')) {
		std::string_view n = as.name();
		int r = riscv_dwarf_register(n);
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
	const bool macho = format == Format::MACHO;
	const bool riscv = arch == Arch::RISCV64;
	if (d == "startproc") {
		if (fde)
			refuse("nested .cfi_startproc");
		if (!at_end())
			refuse(".cfi_startproc with an argument");
		fdes.emplace_back();
		fdes.back().cfa_offset = arch == Arch::ARM64 || riscv ? 0 : address_size();
		fde = &fdes.back();
		fde->start = fde->last = mark();
		fde->last_breaks = cur->breaks.size();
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
			if (macho ? enc != (d == "lsda" ? 0x10 : 0x9b) : (enc & 0x1f) != 0x1b) // pcrel sdata4, the form QBE writes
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
	if ((i.op == OFFSET && i.b % (riscv ? 4 : address_size())) || ((i.op == 0x0c || i.op == 0x0e) && (i.op == 0x0c ? i.b : i.a) < 0))
		refuse("offset not supported in .cfi_" + std::string(d));
	const bool moved = fde->last->frag != cur->frags.size() || (riscv && fde->last_breaks != cur->breaks.size());
	if (moved || fde->last->off != cur->here()) {
		CfiInsn a;
		a.op = ADVANCE;
		a.linked = riscv && moved;
		a.at = fde->last = mark();
		fde->last_breaks = cur->breaks.size();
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
	Sym *last = nullptr; // and its symbol

	// riscv64: a relocation of the bytes that come next
	void relocate(uint32_t type, const Value &x) {
		Value v = as.settle(x, false);
		if (!v.add || v.sub)
			refuse("symbol expected");
		if (v.add->name.empty())
			v.add->name = ".L0 "; // as gas names its own
		v.add->in_reloc = true;
		as.cur->relocs.push_back({as.cur->here(), type, v.add, v.c});
	}
	void relocate(uint32_t type, Sym *s) {
		Value v;
		v.add = s;
		relocate(type, v);
	}
	void pointer(const Value &v) { // relative to its place
		if (as.arch != Arch::RISCV64)
			return as.fixup(v, 4, R_PC32, true);
		relocate(57, v); // R_RISCV_32_PCREL
		as.emit(0, 4);
	}

	void insn(const CfiInsn &i) {
		switch (i.op) {
		case ADVANCE: {
			uint64_t n = as.addr(i.at) - at;
			at += n;
			Sym *const from = last;
			last = i.at;
			if (n && i.linked) { // R_RISCV_SET6 and SUB6, SET8 and SUB8, ...
				const int k = n < 0x40 ? 0 : n < 0x100 ? 1 : n < 0x10000 ? 2 : 3;
				if (k)
					as.byte(1 + k);
				relocate(k ? 53 + (uint32_t)k : 53, i.at);
				relocate(k ? 36 + (uint32_t)k : 52, from);
				if (k)
					as.emit(n, 1 << (k - 1));
				else
					as.byte(ADVANCE | (int)n);
				return;
			}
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
			int64_t n = i.b / (as.arch == Arch::RISCV64 ? -4 : -as.address_size());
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
	const bool arm64 = arch == Arch::ARM64, riscv = arch == Arch::RISCV64;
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
			byte(riscv ? 3 : 1); // version
			byte('z');
			if (f.per_enc != 0xff)
				byte('P');
			if (f.lsda_enc != 0xff)
				byte('L');
			byte('R');
			byte(0);
			uleb(*this, w.code_align);
			sleb(*this, riscv ? -4 : -address_size()); // data alignment
			byte(riscv ? 1 : arm64 ? 30 : elf32() ? 8 : 16); // return column
			uleb(*this, 1 + (f.lsda_enc != 0xff) + (f.per_enc != 0xff ? 5 : 0));
			if (f.per_enc != 0xff) {
				byte(f.per_enc);
				w.pointer(f.per);
			}
			if (f.lsda_enc != 0xff)
				byte(f.lsda_enc);
			byte(0x1b); // pcrel sdata4
			if (riscv)
				w.insn({0x0d, 2, 0, nullptr, false, {}});
			else if (arm64)
				w.insn({0x0c, 31, 0, nullptr, false, {}});
			else {
				w.insn({0x0c, elf32() ? 4 : 7, address_size(), nullptr, false, {}});
				w.insn({OFFSET, elf32() ? 8 : 16, -address_size(), nullptr, false, {}});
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
		w.pointer(v);
		if (riscv) {
			w.relocate(35, f.end); // R_RISCV_ADD32, R_RISCV_SUB32
			w.relocate(39, f.start);
			emit(0, 4);
		} else
			emit(addr(f.end) - addr(f.start), 4);
		uleb(*this, f.lsda_enc == 0xff ? 0 : 4);
		if (f.lsda_enc != 0xff)
			w.pointer(f.lsda);
		w.at = addr(f.start);
		w.last = f.start;
		for (size_t i = cie->n; i < f.insns.size(); i++)
			w.insn(f.insns[i]);
		w.end(p, !--left);
	}
}

// Of __TEXT,__eh_frame and __LD,__compact_unwind

// The unwinder's own form of a frame, or that of one that needs the table.
static uint32_t compact_frame(const Fde &f, bool arm) {
	const uint32_t table = arm ? 0x03000000 : 0x04000000, frameless = 0x02000000, frame = arm ? 0x04000000 : 0x01000000;
	if (!f.insns.empty() && f.per.add && f.per.add->name != "___gxx_personality_v0" && f.per.add->name != "___objc_personality_v0")
		return table;
	if (!arm) { // rbp, then the registers below it, the lowest first: clang believes the order of the directives
		uint32_t regs = 0, n = 0;
		int64_t stack = 0, top = INT64_MAX;
		bool rbp = false, others = false;
		for (const CfiInsn &i : f.insns)
			if (i.op == 0x0d) {
				if (i.a != 6)
					return table;
				rbp = true, others = false, regs = n = 0, top = INT64_MAX;
			} else if (i.op == 0x0e)
				stack = i.a / 8;
			else if (i.op == OFFSET) {
				if (n == 6)
					return table;
				const uint32_t k = i.a == 3 ? 1 : i.a >= 12 && i.a <= 15 ? (uint32_t)i.a - 10 : i.a == 6 ? 6 : 0;
				others = others || !k;
				regs |= k << 3 * n++;
				top = std::min(top, i.b < 0 ? -i.b : i.b);
			} else if (i.op != ADVANCE)
				return table;
		if (rbp)
			return (n && top != 24) || others ? table : frame | n << 16 | (regs & 0x7fff);
		if (f.insns.empty())
			return 0;
		if (n || stack > 255)
			refuse("a frame without %rbp");
		return frameless | (uint32_t)stack << 16;
	}
	std::vector<const CfiInsn *> n;
	for (const CfiInsn &i : f.insns)
		if (i.op != ADVANCE)
			n.push_back(&i);
	uint32_t e = 0;
	int64_t stack = 0, at = 0;
	bool fp = false;
	for (size_t k = 0; k < n.size(); k++) {
		const CfiInsn &i = *n[k], *j = k + 1 < n.size() ? n[k + 1] : nullptr;
		if (i.op == 0x0c) { // the frame pointer, then where x30 and x29 are
			if (i.a != 29 || k + 2 >= n.size() || j->op != OFFSET || n[k + 2]->op != OFFSET || j->a != 30 || n[k + 2]->a != 29 || n[k + 2]->b + 8 != j->b)
				return table;
			at = n[k + 2]->b;
			e |= frame;
			fp = true;
			k += 2;
		} else if (i.op == 0x0e) {
			if (stack)
				return table;
			stack = i.a < 0 ? -i.a : i.a;
		} else if (i.op == OFFSET) { // pairs, one below the other
			if (!j || (at && i.b != at - 8) || j->op != OFFSET || j->b != i.b - 8)
				return table;
			at = j->b;
			k++;
			uint32_t bit;
			if (i.a >= 19 && i.a <= 27 && i.a % 2)
				bit = 1u << (i.a - 19) / 2;
			else if (i.a >= 72 && i.a <= 78 && i.a % 2 == 0)
				bit = 0x100u << (i.a - 72) / 2;
			else
				return table;
			if (j->a != i.a + 1 || (e & 0xf1f) >= bit)
				return table;
			e |= bit;
		} else
			return table;
	}
	if (fp)
		return e;
	return stack > 65520 ? table : e | frameless | (uint32_t)(stack / 16) << 12;
}

void Asm::write_macho_frames() {
	if (fdes.empty())
		return;
	const bool arm = arch == Arch::ARM64; // (on x86-64 all are in the table, too)
	const uint32_t table = arm ? 0x03000000 : 0x04000000;
	auto pointer = [&](Sym *s) {
		Value v;
		v.add = s;
		fixup(v, 8, R_64);
	};
	std::vector<uint32_t> form;
	std::vector<const Fde *> left;
	for (const Fde &f : fdes) {
		line = f.line;
		if ((f.lsda_enc != 0xff) != (f.per_enc != 0xff))
			refuse(".cfi_lsda without .cfi_personality");
		if (f.lsda.c || f.per.c)
			refuse("symbol expected");
		uint32_t e = compact_frames ? compact_frame(f, arm) : 0;
		if (e == table || !arm || !compact_frames)
			left.push_back(&f);
		if (!e) // (nothing to say)
			continue;
		cur = macho_section("__LD,__compact_unwind", 0x02000000);
		cur->align = 8;
		const bool own = e != table;
		pointer(f.start);
		emit(addr(f.end) - addr(f.start), 4);
		emit(e | (own && f.lsda.add ? 0x40000000 : 0), 4);
		if (own && f.per.add)
			pointer(f.per.add);
		else
			emit(0, 8);
		if (own && f.lsda.add)
			pointer(f.lsda.add);
		else
			emit(0, 8);
	}
	if (left.empty())
		return;
	cur = macho_section("__TEXT,__eh_frame", 0x6800000b);
	cur->align = 8;
	Frames w{*this, 1};
	auto name = [](const Fde *f) { return f->per.add ? f->per.add->name : std::string_view(); };
	std::stable_sort(left.begin(), left.end(), [&](const Fde *a, const Fde *b) { return name(a) < name(b); });
	size_t cie = 0;
	const auto pad = [&](size_t p, size_t to) {
		std::vector<uint8_t> &d = cur->data;
		while (d.size() % to)
			d.push_back(0);
		const uint32_t n = (uint32_t)(d.size() - p - 4);
		for (size_t i = 0; i < 4; i++)
			d[p + i] = (uint8_t)(n >> (8 * i));
	};
	auto here = [&](Sym *s) { // relative to its place
		Value v;
		v.add = s;
		v.sub = mark();
		return v;
	};
	for (size_t k = 0; k < left.size(); k++) {
		const Fde &f = *left[k];
		line = f.line;
		if (!k || name(&f) != name(left[k - 1])) {
			cie = w.begin();
			emit(0, 4);
			byte(1);
			for (const char *c = f.per.add ? "zPLR" : "zR"; *c; c++)
				byte(*c);
			byte(0);
			uleb(*this, 1);
			sleb(*this, -8);
			byte(arm ? 30 : 16);
			uleb(*this, f.per.add ? 7 : 1);
			if (f.per.add) {
				byte(f.per_enc);
				Value v = here(f.per.add);
				if (!arm)
					v.sub = nullptr, v.c = 4;
				fixup(v, 4, R_GOT_HERE);
				byte(f.lsda_enc);
			}
			byte(0x10); // pcrel
			if (arm)
				w.insn({0x0c, 31, 0, nullptr, false, {}});
			else
				w.insn({0x0c, 7, 8, nullptr, false, {}}), w.insn({OFFSET, 16, -8, nullptr, false, {}});
			pad(cie, 4);
		}
		size_t p = w.begin();
		emit(p + 4 - cie, 4);
		fixup(here(f.start), 8, arm ? R_64 : R_HERE);
		emit(addr(f.end) - addr(f.start), 8);
		uleb(*this, f.lsda.add ? 8 : 0);
		if (f.lsda.add)
			fixup(here(f.lsda.add), 8, arm ? R_64 : R_HERE);
		w.at = addr(f.start);
		for (const CfiInsn &i : f.insns)
			w.insn(i);
		pad(p, 8);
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
	int64_t dir = add_string(nfcxx_map_name(cwd().c_str(), "debug")); // -fdebug-prefix-map, -ffile-prefix-map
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
