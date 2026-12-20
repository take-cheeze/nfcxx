// Relaxation, relocations and the ELF object, following gas's relax_segment, md_convert_frag, adjust_reloc_syms and
// md_apply_fix for C-SKY.
#include "csky-as.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

void put_uleb(std::vector<uint8_t> &out, uint64_t v) {
	do {
		uint8_t b = v & 0x7f;
		v >>= 7;
		out.push_back(v ? b | 0x80 : b);
	} while (v);
}

void put_sleb(std::vector<uint8_t> &out, int64_t v) {
	for (;;) {
		uint8_t b = v & 0x7f;
		v >>= 7;
		bool done = (v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40));
		out.push_back(done ? b : b | 0x80);
		if (done)
			return;
	}
}

namespace {

uint32_t pad_to(uint32_t at, int p2, int max) {
	uint32_t n = (0 - at) & ((1u << p2) - 1);
	return max && n > (uint32_t)max ? 0 : n;
}

// A label's (section-relative) address; false for an undefined symbol.
bool address(Asm &as, Sym *s, Section *&sec, int64_t &at) {
	Frag *f;
	int64_t off;
	if (!as.locate(s, sec, f, off))
		return false;
	at = (int64_t)f->addr + off;
	return true;
}

// The value of an expression once frags have addresses: a symbol (or none) plus a constant.
Value settled(Asm &as, Expr *e) {
	Value v = as.eval(e);
	if (v.add && v.sub) {
		Section *a, *b;
		int64_t x, y;
		if (address(as, v.add, a, x) && address(as, v.sub, b, y) && a == b) {
			v.c += x - y;
			v.add = v.sub = nullptr;
		}
	}
	return v;
}

int64_t number(Asm &as, Expr *e, int line) {
	Value v = settled(as, e);
	if (!v.ok || v.add || v.sub) {
		as.lineno = line;
		fatal("expression is not constant");
	}
	return v.c;
}

struct Limit {
	int64_t back, forward;
};
const Limit R10 = {-1024, 1022}, R16 = {-65536, 65534}, LRW16 = {0, 1016};

// the size of a relaxable branch or load at each step
uint32_t var_size(Var v, int state) {
	switch (v) {
	case Var::Jbr: return state == 0 ? 2 : state == 1 ? 4 : 10;
	case Var::Jbt: return state == 0 ? 2 : state == 1 ? 4 : 12;
	case Var::Jcompz: return state == 0 ? 4 : 14;
	case Var::Br:
	case Var::Bcond:
	case Var::Lrw: return state == 0 ? 2 : 4;
	default: return 0;
	}
}

int last_state(Var v) { return v == Var::Jbr || v == Var::Jbt ? 2 : 1; }

int relax_state(Var v, int state, int64_t aim) {
	while (state < last_state(v)) {
		Limit l = v == Var::Lrw ? LRW16 : v == Var::Jcompz || state == 1 ? R16 : R10;
		if (aim < 0 ? aim >= l.back : aim <= l.forward)
			break;
		state++;
	}
	return state;
}

uint32_t cfa_size(int64_t delta) {
	return delta == 0 ? 0 : delta < 0x40 ? 1 : delta < 0x100 ? 2 : delta < 0x10000 ? 3 : 5;
}

} // namespace

static uint32_t measure(Asm &as, Section *sec, Frag &f, int64_t stretch) {
	uint32_t fixed = (uint32_t)f.data.size();
	switch (f.var) {
	case Var::None: return 0;
	case Var::Align: return pad_to(f.addr + fixed, f.p2, f.max);
	case Var::Space: {
		int64_t n = number(as, f.e, f.line);
		return n < 0 ? 0 : (uint32_t)n;
	}
	case Var::Org: {
		Value v = as.eval(f.e);
		int64_t at = v.c;
		Section *s;
		int64_t x;
		if (v.add && address(as, v.add, s, x) && s == sec)
			at += x;
		else if (v.add || v.sub)
			fatal(".org to another section");
		return at < (int64_t)(f.addr + fixed) ? 0 : (uint32_t)(at - f.addr - fixed);
	}
	case Var::Leb: {
		std::vector<uint8_t> b;
		int64_t n = number(as, f.e, f.line);
		if (f.sign)
			put_sleb(b, n);
		else
			put_uleb(b, (uint64_t)n);
		return (uint32_t)b.size();
	}
	case Var::CfaAdvance: return cfa_size(number(as, f.e, f.line) / 2);
	default: {
		Value v = as.eval(f.e);
		Section *s;
		int64_t target;
		Frag *tf;
		int64_t off;
		int64_t aim = 0;
		if (v.add && as.locate(v.add, s, tf, off) && s == sec) {
			target = (int64_t)tf->addr + off + v.c;
			// a target not reached on this pass will move as this frag did, unless an alignment absorbs it
			if (stretch && tf->index > f.index) {
				for (int i = f.index; i < tf->index && stretch; i++)
					if (sec->frags[i].var == Var::Align) {
						int64_t m = (int64_t)1 << sec->frags[i].p2;
						stretch = stretch < 0 ? -(-stretch & ~(m - 1)) : stretch & ~(m - 1);
					}
				target += stretch;
			}
			aim = target - f.addr - fixed;
			f.state = relax_state(f.var, f.state, aim);
		} else
			f.state = last_state(f.var); // another section or undefined
		return var_size(f.var, f.state);
	}
	}
}

void Asm::relax() {
	for (Section *s : sections) {
		uint32_t at = 0;
		int i = 0;
		for (Frag &f : s->frags) {
			f.index = i++;
			f.addr = at;
			at += (uint32_t)f.data.size();
			if (f.var == Var::Align)
				f.size = pad_to(at, f.p2, f.max);
			else if (f.var >= Var::Jbr && f.var <= Var::Lrw) {
				// an external target starts at the longest form
				Value v = eval(f.e);
				Section *t;
				Frag *tf;
				int64_t off;
				if (!(v.add && locate(v.add, t, tf, off) && t == s))
					f.state = last_state(f.var);
				f.size = var_size(f.var, f.state);
			}
			at += f.size;
		}
	}
	bool again = true;
	for (int pass = 0; again; pass++) {
		again = false;
		update_views();
		if (pass > 1000)
			fatal("relaxation does not settle");
		for (Section *s : sections) {
			bool stretched = true;
			for (int inner = 0; stretched; inner++) {
				if (inner > 1000)
					fatal("relaxation does not settle in " + s->name);
				stretched = false;
				int64_t stretch = 0;
				for (Frag &f : s->frags) {
					f.addr = (uint32_t)(f.addr + stretch);
					uint32_t n = measure(*this, s, f, stretch);
					if (n != f.size) {
						stretch += (int64_t)n - f.size;
						f.size = n;
						stretched = again = true;
					}
				}
			}
		}
	}
}

// ---- conversion of the variable parts to bytes ----

static void put16(std::vector<uint8_t> &d, uint32_t v) {
	d.push_back((uint8_t)v);
	d.push_back((uint8_t)(v >> 8));
}
static void put32insn(std::vector<uint8_t> &d, uint32_t v) {
	put16(d, v >> 16);
	put16(d, v & 0xffff);
}

static void convert(Asm &as, Section *sec, Frag &f) {
	uint32_t fixed = (uint32_t)f.data.size();
	std::vector<uint8_t> &d = f.data;
	auto fix = [&](uint32_t off, RType type, bool pcrel, Expr *e) {
		Fixup x;
		x.off = off;
		x.size = 4;
		x.type = type;
		x.pcrel = pcrel;
		x.e = e;
		x.line = f.line;
		f.fixups.push_back(x);
	};
	// the word a long jump loads, aligned, in six bytes filled with 0x1c00
	auto literal = [&](uint32_t pad) {
		if (pad)
			put16(d, 0x1c00);
		fix((uint32_t)d.size(), R_ADDR32, false, f.e);
		d.insert(d.end(), 4, 0);
		if (!pad)
			put16(d, 0x1c00);
	};
	as.lineno = f.line;
	switch (f.var) {
	case Var::None: return;
	case Var::Align:
	case Var::Space:
	case Var::Org:
		d.insert(d.end(), f.size, f.fill);
		return;
	case Var::Leb: {
		int64_t n = number(as, f.e, f.line);
		if (f.sign)
			put_sleb(d, n);
		else
			put_uleb(d, (uint64_t)n);
		return;
	}
	case Var::CfaAdvance: {
		uint64_t n = (uint64_t)number(as, f.e, f.line) / 2;
		switch (f.size) {
		case 1: d.push_back((uint8_t)(0x40 | n)); break;
		case 2: d.push_back(0x02); d.push_back((uint8_t)n); break;
		case 3: d.push_back(0x03); put16(d, (uint32_t)n); break;
		case 5: d.push_back(0x04); put16(d, (uint32_t)n & 0xffff); put16(d, (uint32_t)(n >> 16)); break;
		}
		return;
	}
	default:
		break;
	}

	Value v = as.eval(f.e);
	Section *s = nullptr;
	Frag *tf;
	int64_t off = 0, disp = 0;
	bool local = v.add && as.locate(v.add, s, tf, off) && s == sec;
	if (local)
		disp = (int64_t)tf->addr + off + v.c - f.addr - fixed;

	if (f.var == Var::Lrw) {
		uint32_t op = f.insn;
		uint32_t imm = (uint32_t)((disp + 2) >> 2);
		if (f.state == 0) {
			if (imm >= 0x80)
				put16(d, (op & 0xe0) | ((~((imm >> 5) << 8)) & 0x300) | (~imm & 0x1f));
			else
				put16(d, op | (imm >> 5) << 8 | (imm & 0x1f));
		} else {
			if (disp > 0x10000) // as far as gas lets a relaxed lrw go
				fatal("literal pool out of range");
			if (!local)
				fix((uint32_t)d.size(), R_IMM16BY4, true, f.e);
			put32insn(d, 0xea800000 | ((op & 0xe0) >> 5) << 16 | (imm & 0xffff));
		}
		return;
	}
	if (f.var == Var::Jcompz) {
		uint32_t insn = f.insn;
		if (f.state == 0) {
			put32insn(d, insn | ((disp >> 1) & 0xffff));
			return;
		}
		put32insn(d, (insn ^ 0x00200000) | 7); // the opposite test, over the jump
		uint32_t pad = (f.addr + (uint32_t)d.size()) % 4 ? 2 : 0;
		put32insn(d, 0xeac00000 | ((4 + pad + 2) >> 2));
		literal(pad);
		return;
	}
	uint32_t op = f.insn;
	if (f.state == 0) {
		put16(d, op | ((disp >> 1) & 0x3ff));
		return;
	}
	bool uncond = f.var != Var::Jbt && f.var != Var::Bcond;
	if (f.state == 1) {
		uint32_t insn = uncond ? 0xe8000000 : op == 0x0800 ? 0xe8600000 : 0xe8400000;
		if (!local)
			fix((uint32_t)d.size(), R_IMM16BY2, true, f.e);
		put32insn(d, insn | ((disp >> 1) & 0xffff));
		return;
	}
	if (!uncond) // the opposite test, over the jump
		put16(d, (op == 0x0800 ? 0x0c00 : 0x0800) | ((2 + 4 + 6) >> 1));
	uint32_t pad = (f.addr + (uint32_t)d.size()) % 4 ? 2 : 0;
	put32insn(d, 0xeac00000 | ((4 + pad + 2) >> 2));
	literal(pad);
}

// ---- fixups ----

static void store(std::vector<uint8_t> &out, uint32_t at, uint64_t v, int n) {
	for (int i = 0; i < n; i++)
		out[at + i] = (uint8_t)(v >> (8 * i));
}

static uint32_t insn_at(const std::vector<uint8_t> &out, uint32_t at, int size) {
	uint32_t lo = out[at] | out[at + 1] << 8;
	return size == 2 ? lo : lo << 16 | out[at + 2] | out[at + 3] << 8;
}

static void apply_pcrel(Section *s, uint32_t at, const Fixup &f, int64_t val) {
	std::vector<uint8_t> &out = s->out;
	int shift = f.type == R_IMM16BY4 || f.type == R_IMM7BY4 || f.type == R_FLRW8 ? 2 : 1;
	if (shift == 2)
		val += 2;
	val >>= shift;
	int64_t lo, hi;
	switch (f.type) {
	case R_IMM26BY2: hi = (1 << 25) - 1, lo = -(1 << 25); break;
	case R_IMM18BY2: hi = (1 << 17) - 1, lo = -(1 << 17); break;
	case R_IMM16BY2: hi = 0x7fff, lo = -0x8000; break;
	case R_IMM16BY4: hi = 0xffff, lo = 0; break;
	case R_IMM10BY2: hi = 0x1ff, lo = -0x200; break;
	case R_IMM7BY4: hi = 254, lo = 0; break;
	case R_FLRW8: hi = 255, lo = 0; break;
	default: fatal("relocation not supported");
	}
	if (val < lo || val > hi)
		fatal("branch or literal out of range");
	uint32_t insn = insn_at(out, at, f.size);
	uint32_t mask = f.type == R_IMM26BY2 ? 0x3ffffff : f.type == R_IMM18BY2 ? 0x3ffff
	                : f.type == R_IMM10BY2 ? 0x3ff : f.type == R_IMM7BY4 || f.type == R_FLRW8 ? 0xff : 0xffff;
	uint32_t v = (uint32_t)val & mask;
	if (f.type == R_IMM7BY4)
		insn = v >= 0x80 ? (insn & 0xe0) | ((~v & 0x60) << 3) | (~v & 0x1f) : insn | (v & 0x60) << 3 | (v & 0x1f);
	else if (f.type == R_FLRW8)
		insn |= (v & 0xf) << 4 | (v & 0xf0) << 17;
	else
		insn |= v;
	if (f.size == 2)
		store(out, at, insn, 2);
	else {
		store(out, at, insn >> 16, 2);
		store(out, at + 2, insn & 0xffff, 2);
	}
}

static void apply(Asm &as, Section *s, uint32_t at, const Fixup &f) {
	as.lineno = f.line;
	Value v = settled(as, f.e);
	if (!v.ok)
		fatal("expression not supported");
	RType type = f.type;
	bool pcrel = f.pcrel;
	int64_t addend = v.c;
	if (v.sub) { // x - label_here is pc relative
		Section *t;
		int64_t x;
		if (!v.add || !address(as, v.sub, t, x) || t != s || type != R_ADDR32)
			fatal("difference of symbols in different sections");
		type = R_PCREL32;
		pcrel = true;
		addend += (int64_t)at - x;
	}
	if (!v.add) {
		if (pcrel)
			fatal("branch to a constant");
		if (type == R_HI16 || type == R_LO16)
			fatal("half of a constant");
		int n = f.size;
		if ((n == 1 && (v.c < -256 || v.c > 255)) || (n == 2 && (v.c < -32768 || v.c > 65535)))
			fatal("value does not fit");
		store(s->out, at, (uint64_t)v.c, n);
		return;
	}
	Sym *sym = v.add;
	Section *sec = nullptr;
	Frag *tf;
	int64_t off = 0;
	bool here = as.locate(sym, sec, tf, off);
	bool call = type == R_IMM26BY2 && sym->type == 2; // calls of functions stay relocations (branch stubs)
	if (pcrel && type != R_PCREL32 && here && sec == s && !sym->weak && !sym->global && !call)
		return apply_pcrel(s, at, f, (int64_t)tf->addr + off + addend - at);
	if (type != R_ADDR32 && type != R_PCREL32 && type < R_IMM26BY2)
		fatal("relocation not supported");
	if (type >= R_DATA8)
		fatal("no relocation of this size");
	bool keep = !here || sym->common || sym->weak || sym->global || call || (sec->flags & 0x400) ||
	            (sec != s && !sec->group.empty() && !sym->temp()) || ((sec->flags & 0x10) && addend);
	if (sym->section_sym)
		keep = true;
	if (!keep) {
		addend += (int64_t)tf->addr + off;
		sym = sec->secsym;
	}
	sym->in_reloc = true;
	s->relocs.push_back({at, type, sym, addend});
}

void Asm::resolve() {
	for (Section *s : sections)
		for (Frag &f : s->frags)
			convert(*this, s, f);
	for (Section *s : sections) {
		for (Frag &f : s->frags) {
			if (!s->bss())
				s->out.insert(s->out.end(), f.data.begin(), f.data.end());
			s->size = f.addr + (uint32_t)f.data.size();
		}
	}
	for (Section *s : sections)
		for (Frag &f : s->frags)
			for (const Fixup &x : f.fixups) {
				if (s->bss())
					fatal("data in a section with no contents");
				apply(*this, s, f.addr + x.off, x);
			}
}

// ---- ELF ----

namespace {

struct Strtab {
	std::string s = std::string(1, '\0');
	std::unordered_map<std::string, uint32_t> at;
	uint32_t add(const std::string &n) {
		if (n.empty())
			return 0;
		auto it = at.find(n);
		if (it != at.end())
			return it->second;
		uint32_t o = (uint32_t)s.size();
		s += n;
		s += '\0';
		at[n] = o;
		return o;
	}
};

struct Shdr {
	uint32_t name = 0, type = 0, flags = 0, offset = 0, size = 0, link = 0, info = 0, align = 1, entsize = 0;
	std::string data;
};

void le(std::string &s, uint64_t v, int n) {
	for (int i = 0; i < n; i++)
		s += (char)(v >> (8 * i));
}

} // namespace

void Asm::attributes(Sym *s, int &type, Expr *&size) {
	type = s->type;
	size = s->size;
	std::set<Sym *> seen;
	for (Sym *t = s; t->equ && !t->sec && t->equ->op == 's' && seen.insert(t).second;) {
		t = t->equ->sym;
		if (!type)
			type = t->type;
		if (!size)
			size = t->size;
	}
}

void Asm::write(const std::string &path) {
	// .csky.attributes: arch "ck803", the CPU name gas gives a plain ck803 only, ISA flags and the DSP and FPU tags
	std::string tags("\4ck803\0", 7);
	if (!dsp && !fpu)
		tags += std::string("\5ck803s\0", 8);
	tags += '\6';
	std::vector<uint8_t> isa;
	put_uleb(isa, fpu ? (dsp ? 0xab0a80e : 0xa00a80e) : dsp ? 0xb0a80e : 0xa84e);
	tags.append(isa.begin(), isa.end());
	if (dsp)
		tags += std::string("\10\1", 2);
	if (fpu) {
		tags += std::string("\20\2", 2); // FPUv2
		if (float_abi) {
			tags += '\21';
			tags += (char)float_abi;
		}
		tags += std::string("\25IEEE 754\0\26\2", 12); // single precision
	}
	std::string blob = "A";
	auto word = [&](size_t v) {
		for (int i = 0; i < 4; i++)
			blob += (char)(v >> (8 * i));
	};
	word(tags.size() + 14);
	blob += std::string("csky\0\1", 6);
	word(tags.size() + 5);
	blob += tags;
	Section *attr = section(".csky.attributes", "", 0x70000001, 0, 0);
	attr->out.assign(blob.begin(), blob.end());
	attr->size = (uint32_t)blob.size();

	std::vector<Shdr> sh(1);
	Strtab shstr, str;

	// group sections come first
	std::vector<std::string> groups;
	std::map<std::string, size_t> group_index;
	std::vector<Sym *> group_secsyms;
	for (Section *s : sections)
		if (!s->group.empty() && !group_index.count(s->group)) {
			group_index[s->group] = sh.size();
			groups.push_back(s->group);
			Shdr h;
			h.name = shstr.add(".group");
			h.type = 17;
			h.align = h.entsize = 4;
			sh.push_back(h);
		}
	for (Section *s : sections) {
		s->index = (int)sh.size();
		Shdr h;
		h.name = shstr.add(s->name);
		h.type = s->type;
		h.flags = s->flags;
		h.align = 1u << s->align;
		h.entsize = s->entsize;
		h.size = s->size;
		h.data.assign(s->out.begin(), s->out.end());
		sh.push_back(h);
		if (!s->relocs.empty()) {
			Shdr r;
			r.name = shstr.add(".rela" + s->name);
			r.type = 4;
			r.flags = 0x40 | (s->group.empty() ? 0 : 0x200);
			r.align = 4;
			r.entsize = 12;
			r.info = (uint32_t)s->index;
			sh.push_back(r);
		}
	}

	// the signature of a group is the symbol of its name
	for (const std::string &g : groups) {
		Sym *s = sym(g);
		if (!s->sec && !s->equ && !s->global && !s->weak)
			s->group_at = (int)group_index[g]; // gas defines it in the group section itself
		s->in_reloc = true;
	}

	// symbols: locals first
	struct Out {
		uint32_t name, value, size;
		uint8_t info, other;
		uint16_t shndx;
	};
	std::vector<Out> locals, globals;
	std::vector<std::pair<Sym *, size_t>> glob_syms;
	locals.push_back({0, 0, 0, 0, 0, 0});
	for (const std::string &g : groups) // gas gives the group sections symbols too
		locals.push_back({0, 0, 0, 3, 0, (uint16_t)group_index[g]});
	for (Sym *s : syms)
		if (s->file_sym)
			locals.push_back({str.add(s->name), 0, 0, 4, 0, 0xfff1});
	for (Sym *s : syms) {
		if (s->file_sym)
			continue;
		if (s->section_sym) {
			s->index = (int)locals.size();
			locals.push_back({0, 0, 0, 3, 0, (uint16_t)s->sec->index});
			continue;
		}
		Section *sec = nullptr;
		Frag *f = nullptr;
		int64_t off = 0;
		bool here = locate(s, sec, f, off);
		bool abs = false;
		int64_t value = here ? (int64_t)f->addr + off : 0;
		if (!here && s->equ) {
			Value v = settled(*this, s->equ);
			if (v.ok && !v.add && !v.sub)
				abs = here = true, value = v.c;
			else if (!s->global && !s->weak)
				continue; // another name of an undefined symbol
		}
		bool defined = here || s->common || s->group_at;
		if (s->temp() && !s->in_reloc && !s->mapping)
			continue;
		int bind = s->weak ? 2 : s->global || !defined ? 1 : 0;
		int type;
		Expr *size;
		attributes(s, type, size);
		if (here && sec && (sec->flags & 0x400) && type == 1)
			type = 6;
		int64_t n = 0;
		if (size) {
			Value v = settled(*this, size);
			if (!v.ok || v.add || v.sub)
				fatal(".size of " + s->name + " is not constant");
			n = v.c;
		}
		Out o = {str.add(s->name), (uint32_t)value, (uint32_t)n, (uint8_t)(bind << 4 | type), (uint8_t)s->visibility,
		         (uint16_t)(abs ? 0xfff1 : s->common ? 0xfff2 : here ? sec->index : s->group_at)};
		if (s->common)
			o.value = (uint32_t)s->common_align;
		if (bind) {
			glob_syms.push_back({s, globals.size()});
			globals.push_back(o);
		} else {
			s->index = (int)locals.size();
			locals.push_back(o);
		}
	}
	for (auto &g : glob_syms)
		g.first->index = (int)(locals.size() + g.second);
	for (const std::string &g : groups) {
		Section tmp;
		Shdr &h = sh[group_index[g]];
		h.info = (uint32_t)sym(g)->index;
		le(h.data, 1, 4);
		for (Section *s : sections)
			if (s->group == g) {
				le(h.data, (uint64_t)s->index, 4);
				if (!s->relocs.empty())
					le(h.data, (uint64_t)s->index + 1, 4);
			}
		h.size = (uint32_t)h.data.size();
	}

	uint32_t symtab_index = (uint32_t)sh.size();
	for (Section *s : sections) {
		if (s->relocs.empty())
			continue;
		Shdr &h = sh[s->index + 1];
		h.link = symtab_index;
		std::stable_sort(s->relocs.begin(), s->relocs.end(),
		                 [](const Section::Reloc &a, const Section::Reloc &b) { return a.off < b.off; });
		for (auto &r : s->relocs) {
			le(h.data, r.off, 4);
			le(h.data, (uint64_t)r.sym->index << 8 | r.type, 4);
			le(h.data, (uint64_t)r.addend, 4);
		}
		h.size = (uint32_t)h.data.size();
	}
	for (const std::string &g : groups)
		sh[group_index[g]].link = symtab_index;
	{
		Shdr h;
		h.name = shstr.add(".symtab");
		h.type = 2;
		h.align = 4;
		h.entsize = 16;
		h.link = symtab_index + 1;
		h.info = (uint32_t)locals.size();
		for (auto *v : {&locals, &globals})
			for (const Out &o : *v) {
				le(h.data, o.name, 4);
				le(h.data, o.value, 4);
				le(h.data, o.size, 4);
				le(h.data, o.info, 1);
				le(h.data, o.other, 1);
				le(h.data, o.shndx, 2);
			}
		h.size = (uint32_t)h.data.size();
		sh.push_back(h);
		Shdr st;
		st.name = shstr.add(".strtab");
		st.type = 3;
		st.data = str.s;
		st.size = (uint32_t)st.data.size();
		sh.push_back(st);
		Shdr ss;
		ss.name = shstr.add(".shstrtab");
		ss.type = 3;
		ss.data = shstr.s;
		ss.size = (uint32_t)ss.data.size();
		sh.push_back(ss);
	}

	std::string out(52, '\0');
	for (size_t i = 1; i < sh.size(); i++) {
		while (out.size() % 4)
			out += '\0';
		sh[i].offset = (uint32_t)out.size();
		if (sh[i].type != 8)
			out += sh[i].data;
	}
	while (out.size() % 4)
		out += '\0';
	uint32_t shoff = (uint32_t)out.size();
	for (const Shdr &h : sh)
		for (uint32_t v : {h.name, h.type, h.flags, 0u, h.offset, h.size, h.link, h.info,
		                   h.type ? h.align : 0u, h.entsize})
			le(out, v, 4);
	std::string e("\x7f" "ELF\1\1\1\0\0\0\0\0\0\0\0\0", 16);
	le(e, 1, 2);
	le(e, 252, 2); // EM_CSKY
	le(e, 1, 4);
	le(e, 0, 4);
	le(e, 0, 4);
	le(e, shoff, 4);
	le(e, 0x21000009u | (dsp ? 0x4000 : 0) | (fpu ? 0x2000 : 0), 4); // ABI v2, ck803
	le(e, 52, 2);
	le(e, 0, 2);
	le(e, 0, 2);
	le(e, 40, 2);
	le(e, sh.size(), 2);
	le(e, sh.size() - 1, 2);
	out.replace(0, 52, e);

	FILE *f = fopen(path.c_str(), "wb");
	if (!f)
		fatal("cannot write " + path);
	bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
	if (fclose(f) != 0 || !ok) {
		remove(path.c_str());
		fatal("cannot write " + path);
	}
}

// The end of the source, in gas's order: the last literal pool, then the frame tables.
void Asm::finish() {
	dump_literals(false);
	cfi_finish();
}
