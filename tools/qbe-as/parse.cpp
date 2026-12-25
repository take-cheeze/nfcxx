// The source: statements, expressions and directives.
#include "qbe-as.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>


namespace {

std::string str(std::string_view s) { return std::string(s); }

} // namespace

// ---- symbols and sections ----

Sym *Asm::sym(std::string_view n) {
	lookups++;
	auto r = symtab.try_emplace(n, nullptr);
	if (r.second) {
		syms.emplace_back();
		syms.back().name = n;
		syms.back().local_name = (n.size() > 1 && n[0] == '.' && n[1] == 'L' && format != Format::MACHO) || (format != Format::ELF && !n.empty() && n[0] == 'L');
		r.first->second = &syms.back();
	}
	return r.first->second;
}

Sym *Asm::mark() {
	syms.emplace_back();
	Sym *s = &syms.back();
	s->sec = cur;
	s->off = cur->here();
	s->frag = (uint32_t)cur->frags.size();
	place_atom(s);
	return s;
}

void Asm::label(Sym *s) {
	if (s->name.substr(0, 2) == ".." || (!x86() && s->name.substr(0, 1) == "$"))
		refuse("symbol name not supported: " + str(s->name));
	if (s->sec || s->has_equ || s->common)
		refuse("symbol defined twice: " + str(s->name));
	s->sec = cur;
	s->off = cur->here();
	s->frag = (uint32_t)cur->frags.size();
	place_atom(s);
}

void Asm::place_atom(Sym *s) {
	if (format != Format::MACHO)
		return;
	std::vector<Sym *> &l = cur->last_labels;
	if (!l.empty() && (l[0]->off != s->off || l[0]->frag != s->frag))
		l.clear();
	if (!s->temp()) {
		for (Sym *x : l)
			x->between = true;
		l.clear();
		cur->atoms.push_back(s);
	} else
		l.push_back(s);
	s->atom = cur->atoms.empty() ? nullptr : cur->atoms.back();
}

Section *Asm::section(const std::string &n, const std::string &group, uint32_t type, uint64_t flags, uint32_t entsize) {
	Section *&s = by_name[group.empty() ? n : n + '\n' + group];
	if (!s) {
		sections.emplace_back();
		s = &sections.back();
		s->name = n;
		s->group = group;
		s->type = type;
		s->flags = flags;
		s->entsize = entsize;
		syms.emplace_back();
		s->sym = &syms.back();
		s->sym->sec = s;
		s->sym->section_sym = true;
	} else if (s->type != type || s->flags != flags || s->entsize != entsize)
		refuse("section attributes changed: " + n);
	return s;
}

void Asm::change(Section *s) {
	prev = cur;
	cur = s;
}

void Asm::align(uint64_t bytes, int fill, uint32_t max) {
	if (bytes & (bytes - 1))
		refuse("alignment is not a power of 2");
	if (bytes <= 1)
		return;
	if (bytes > (1u << 28))
		refuse("alignment too large");
	if (!x86()) {
		if (cur->exec() && (fill >= 0 || (bytes < 4 && !rvc) || (max && !rvc && (cur->here() - cur->code_base) % 4)))
			refuse("alignment not supported in code");
		if (rvc && cur->exec()) {
			if (bytes == 2) // instructions have it
				return;
			map('x');
			cur->code_base = cur->here();
			Value v;
			v.c = (int64_t)bytes - 2; // as if after a 2-byte instruction, and whatever max is: the linker takes away what is too much
			cur->fixups.push_back({cur->data.size(), (uint32_t)cur->frags.size(), line, v, 0, V_ALIGN, false});
			emit(1, 2);
			for (uint64_t n = 4; n < bytes; n += 4)
				emit(0x13, 4);
			cur->breaks.push_back(cur->here());
			if (bytes > cur->align)
				cur->align = bytes;
			return;
		}
		if (arch == Arch::RISCV64 && cur->exec() && bytes == 4) { // no alignment to gas: instructions have it
			if (cur->align < 4)
				cur->align = 4;
			return;
		}
		if (arch == Arch::ARM64 || cur->exec())
			map(cur->exec() ? 'x' : 'd');
		cur->code_base = cur->here();
	}
	align_frag(bytes, fill, max);
}

void Asm::align_frag(uint64_t bytes, int fill, uint32_t max) {
	Frag f;
	f.kind = Frag::Align;
	f.code16 = small;
	f.p2 = (uint8_t)__builtin_ctzll(bytes);
	f.code = (fill < 0 || (fill == 0x90 && x86())) && cur->exec();
	f.after_data = cur->after_data;
	f.fill = fill < 0 ? 0 : (uint8_t)fill;
	if (cur->nobits() && f.fill)
		refuse("data in a section with no contents");
	f.max = max;
	f.line = line;
	f.off = cur->here();
	cur->frags.push_back(f);
	if (bytes > cur->align)
		cur->align = bytes;
}

void Asm::fixup(const Value &v, int size, RType type, bool pcrel) {
	cur->fixups.push_back({cur->data.size(), (uint32_t)cur->frags.size(), line, v, (uint8_t)size, type, pcrel});
	emit(0, size);
}

void Asm::data_value(const Value &v, int size, uint8_t rel) {
	if (cur->nobits()) {
		if (!v.constant() || v.c)
			refuse("data in a section with no contents");
		cur->nobits_size += size;
		return;
	}
	if (!x86() && (cur->exec() || cur->mapping == 'x'))
		map('d');
	if (arch == Arch::RISCV64 && (rel || (size < 4 && v.add && !v.sub)))
		refuse("relocation not supported in data");
	if ((rel == R_GOT_HERE || (rel == R_GOTPCREL && format == Format::MACHO)) && size == 4)
		return fixup(v, size, R_GOT_HERE);
	if (elf32() && (rel || (size == 8 && !v.constant())))
		refuse("relocation not supported in data");
	if (rel) {
		if (rel == R_TPOFF32 && size == 8)
			rel = R_TPOFF64;
		else if (rel == R_DTPOFF32 && size == 8)
			rel = R_DTPOFF64;
		else if ((rel != R_TPOFF32 && rel != R_DTPOFF32) || size != 4)
			refuse("relocation not supported in data");
		return fixup(v, size, (RType)rel);
	}
	if (!v.constant())
		return fixup(v, size, size == 8 ? R_64 : size == 4 ? R_32 : size == 2 ? R_16 : R_8);
	if (size < 8 && (v.c >= (int64_t)1 << (8 * size) || v.c < -((int64_t)1 << (8 * size - 1))))
		refuse("value does not fit");
	emit((uint64_t)v.c, size);
}

// ---- lexing ----

void Asm::blanks() {
	for (;;) {
		while (*p == ' ' || *p == '\t' || *p == '\r')
			p++;
		if (*p == ';' && format == Format::MACHO && arch == Arch::ARM64) { // a comment there
			while (*p && *p != '\n')
				p++;
			return;
		}
		if (*p != '/')
			return;
		if (p[1] == '/' && arch == Arch::ARM64) {
			while (*p && *p != '\n')
				p++;
			return;
		}
		if (p[1] != '*')
			return;
		for (p += 2; !(p[0] == '*' && p[1] == '/'); p++) {
			if (!*p)
				refuse("end of file in a comment");
			if (*p == '\n')
				line++;
		}
		p += 2;
	}
}

void Asm::expect(char c) {
	if (!eat(c))
		refuse(std::string("'") + c + "' expected");
}

std::string Asm::string() {
	expect('"');
	std::string s;
	for (;; p++) {
		char c = *p;
		if (c == '"') {
			p++;
			return s;
		}
		if (!c || c == '\n')
			refuse("unterminated string");
		if (c != '\\') {
			s += c;
			continue;
		}
		c = *++p;
		switch (c) {
		case 'n': s += '\n'; break;
		case 't': s += '\t'; break;
		case 'r': s += '\r'; break;
		case 'b': s += '\b'; break;
		case 'f': s += '\f'; break;
		case 'v': s += '\v'; break;
		case '\\': case '"': s += c; break;
		case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
			int v = 0;
			for (int i = 0; i < 3 && *p >= '0' && *p <= '7'; i++, p++)
				v = v * 8 + (*p - '0');
			p--;
			s += (char)v;
			break;
		}
		default: refuse("escape not supported in a string");
		}
	}
}

std::string_view Asm::name() {
	ws();
	if (*p == '"') {
		const char *q = p + 1;
		while (*q && *q != '"' && *q != '\\' && *q != '\n')
			q++;
		if (*q == '"') {
			std::string_view n(p + 1, (size_t)(q - p - 1));
			p = q + 1;
			if (n.empty())
				refuse("empty name");
			return n;
		}
		names.push_back(string());
		return names.back();
	}
	if (!starts_name(*p))
		return {};
	const char *q = p;
	while (in_name(*q))
		q++;
	std::string_view n(p, (size_t)(q - p));
	p = q;
	return n;
}

std::string_view Asm::word() { // up to a blank, a comma or the end of the statement
	ws();
	const char *q = p;
	while (*q && !strchr(" \t\r\n,;#/", *q))
		q++;
	std::string_view w(p, (size_t)(q - p));
	p = q;
	return w;
}

// ---- expressions ----

namespace {

struct Parser {
	Asm &as;
	uint8_t *rel;

	Value term() {
		as.ws();
		char c = *as.p;
		if (c >= '0' && c <= '9')
			return number();
		if (c == '-' || c == '~' || c == '+' || (c == '!' && as.p[1] != '=')) {
			as.p++;
			Value v = term();
			if (c == '+')
				return v;
			if (c == '~' || c == '!') {
				if (!v.constant())
					refuse(std::string(1, c) + " of a symbol");
				v.c = c == '~' ? ~v.c : !v.c;
				return v;
			}
			std::swap(v.add, v.sub);
			v.c = (int64_t)(0 - (uint64_t)v.c);
			return v;
		}
		if (c == '(') {
			as.p++;
			Value v = any();
			as.expect(')');
			return v;
		}
		Value v;
		if (c == '.' && !in_name(as.p[1])) {
			as.p++;
			v.add = as.mark();
			return v;
		}
		std::string_view n = as.name();
		if (n.empty())
			refuse("expression expected");
		v.add = as.sym(n);
		if (*as.p == '@') {
			if (as.format == Format::MACHO)
				return macho(v);
			if (as.format != Format::ELF)
				refuse("relocation not supported");
			if (as.arch == Arch::ARM64)
				refuse("relocation not supported");
			as.p++;
			std::string s;
			for (; in_name(*as.p); as.p++)
				s += (char)(*as.p | 0x20);
			static const struct {
				const char *n;
				uint8_t r;
			} rels[] = {{"plt", R_PLT32}, {"gotpcrel", R_GOTPCREL}, {"tpoff", R_TPOFF32}, {"gottpoff", R_GOTTPOFF},
			            {"tlsgd", R_TLSGD}, {"tlsld", R_TLSLD}, {"dtpoff", R_DTPOFF32}};
			for (auto &r : rels)
				if (s == r.n) {
					if (!rel || *rel || (as.arch != Arch::X86_64 && r.r != R_PLT32))
						break;
					*rel = r.r;
					if (r.r != R_PLT32)
						as.sym("_GLOBAL_OFFSET_TABLE_"); // as gas does
					return v;
				}
			refuse("relocation not supported: @" + s);
		}
		if (v.add->has_equ && v.add->equ.constant())
			return v.add->equ;
		v.add->used = true;
		return v;
	}

	Value macho(Value v) {
		as.p++;
		std::string s;
		for (; in_name(*as.p); as.p++)
			s += (char)(*as.p | 0x20);
		static const struct {
			const char *n;
			uint8_t r;
			Arch arch;
		} rels[] = {{"gotpcrel", R_GOTPCREL, Arch::X86_64}, {"tlvp", R_TLVP, Arch::X86_64}, {"page", A_PAGE21, Arch::ARM64}, {"pageoff", A_ADD_LO12, Arch::ARM64},
		            {"gotpage", A_GOT_PAGE, Arch::ARM64}, {"gotpageoff", A_GOT_LO12, Arch::ARM64}, {"tlvppage", R_TLVP_PAGE, Arch::ARM64},
		            {"tlvppageoff", R_TLVP_LO12, Arch::ARM64}, {"got", R_GOT_HERE, Arch::ARM64}};
		for (auto &r : rels)
			if (s == r.n && as.arch == r.arch && rel && !*rel) {
				*rel = r.r;
				v.add->used = true;
				return v;
			}
		refuse("relocation not supported: @" + s);
	}

	Value number() {
		const char *q = as.p;
		uint64_t n = 0;
		if (q[0] == '0' && (q[1] == 'b' || q[1] == 'B') && (q[2] == '0' || q[2] == '1'))
			refuse("binary number");
		if (*q >= '0' && *q <= '9' && !(q[0] == '0' && (q[1] == 'x' || q[1] == 'X'))) {
			while (*q >= '0' && *q <= '9')
				q++;
			if ((*q == 'b' || *q == 'f') && !in_name(q[1])) {
				int64_t k = strtoll(as.p, nullptr, 10);
				bool back = *q == 'b';
				as.p = q + 1;
				auto &d = as.numbered[k];
				Value v;
				if (back) {
					if (!d.first)
						refuse("no such label before here");
					v.add = d.first;
				} else {
					if (!d.second) {
						as.syms.emplace_back();
						d.second = &as.syms.back();
					}
					v.add = d.second;
				}
				return v;
			}
		}
		char *end;
		errno = 0;
		n = strtoull(as.p, &end, 0);
		if (errno || in_name(*end))
			refuse("bad number");
		as.p = end;
		Value v;
		v.c = (int64_t)n;
		return v;
	}

	Value product() {
		Value a = term();
		for (;;) {
			as.ws();
			char c = *as.p;
			if (c == '*' || c == '%' || c == '/')
				as.p++;
			else if ((c == '<' || c == '>') && as.p[1] == c)
				as.p += 2;
			else
				return a;
			Value b = term();
			if (!a.constant() || !b.constant())
				refuse("operator on a symbol");
			if (c == '*')
				a.c = (int64_t)((uint64_t)a.c * (uint64_t)b.c);
			else if (c == '%') {
				if (b.c <= 0)
					refuse("remainder by zero or less");
				a.c %= b.c;
			} else if (c == '/') {
				if (b.c <= 0)
					refuse("division by zero or less");
				a.c /= b.c;
			} else if (b.c < 0 || b.c > 63)
				refuse("bad shift count");
			else
				a.c = (int64_t)(c == '<' ? (uint64_t)a.c << b.c : (uint64_t)a.c >> b.c);
		}
	}

	Value bits() {
		Value a = product();
		for (;;) {
			as.ws();
			char c = *as.p;
			if ((c != '|' && c != '&' && c != '^') || (c != '^' && as.p[1] == c))
				return a;
			as.p++;
			Value b = product();
			if (!a.constant() || !b.constant())
				refuse("operator on a symbol");
			a.c = c == '|' ? a.c | b.c : c == '&' ? a.c & b.c : a.c ^ b.c;
		}
	}

	Value sum() {
		Value a = bits();
		for (;;) {
			as.ws();
			char c = *as.p;
			if (c != '+' && c != '-')
				return a;
			as.p++;
			Value b = bits();
			if (c == '-') {
				std::swap(b.add, b.sub);
				b.c = (int64_t)(0 - (uint64_t)b.c);
			}
			const bool code_moves = as.arch == Arch::RISCV64; // (the linker subtracts)
			for (const Sym *x : {a.sub, b.sub}) // (clang has rules of its own for these)
				if (x && as.clang() && (x->has_equ || (!x->sec && (a.add == x || b.add == x))))
					refuse("difference of symbols not supported");
			if (a.add && a.add == b.sub && !code_moves)
				a.add = b.sub = nullptr;
			if (a.sub && a.sub == b.add && !code_moves)
				a.sub = b.add = nullptr;
			if ((a.add && b.add) || (a.sub && b.sub))
				refuse("expression with too many symbols");
			if (b.add)
				a.add = b.add;
			if (b.sub)
				a.sub = b.sub;
			a.c = (int64_t)((uint64_t)a.c + (uint64_t)b.c);
			if (a.add && a.sub && !code_moves && !(rel && *rel) && a.add->atom == a.sub->atom && fixed(a.add) && fixed(a.sub) && a.add->sec == a.sub->sec && a.add->frag == a.sub->frag) {
				a.c += (int64_t)(a.add->off - a.sub->off);
				a.add = a.sub = nullptr;
			}
		}
	}

	bool fixed(const Sym *s) const { return s->sec && !s->has_equ && s->frag <= s->sec->frags.size(); }

	Value comparison() {
		Value a = sum();
		for (;;) {
			as.ws();
			const char c = *as.p, d = as.p[1];
			enum { EQ, NE, LT, LE, GT, GE } op;
			if ((c == '=' && d == '='))
				op = EQ;
			else if ((c == '!' && d == '=') || (c == '<' && d == '>'))
				op = NE;
			else if (c == '<')
				op = d == '=' ? LE : LT;
			else if (c == '>')
				op = d == '=' ? GE : GT;
			else
				return a;
			as.p += op == LT || op == GT ? 1 : 2;
			Value b = sum();
			if (!a.constant() || !b.constant())
				refuse("operator on a symbol");
			bool r = op == EQ ? a.c == b.c : op == NE ? a.c != b.c : op == LT ? a.c < b.c : op == LE ? a.c <= b.c : op == GT ? a.c > b.c : a.c >= b.c;
			a.c = r ? -1 : 0;
		}
	}

	Value both(bool either) { // && and, below it, ||
		Value a = either ? both(false) : comparison();
		const char c = either ? '|' : '&';
		for (;;) {
			as.ws();
			if (*as.p != c || as.p[1] != c)
				return a;
			as.p += 2;
			Value b = either ? both(false) : comparison();
			if (!a.constant() || !b.constant())
				refuse("operator on a symbol");
			a.c = either ? a.c || b.c : a.c && b.c;
		}
	}

	Value any() { return both(true); }
};

} // namespace

Value Asm::expr(uint8_t *rel) {
	Parser e{*this, rel};
	ws();
	const char *q = p;
	auto ends = [](char c) { return c == ',' || c == '(' || c == ')' || c == '\n' || !c; };
	// most are one number or one name
	const bool minus = *q == '-';
	if (q += minus; *q >= '1' && *q <= '9') {
		int64_t n = 0;
		const char *d = q;
		while (*q >= '0' && *q <= '9' && q - d < 18)
			n = n * 10 + (*q++ - '0');
		if (ends(*q)) {
			Value v;
			v.c = minus ? -n : n;
			p = q;
			return v;
		}
	} else if (!minus && starts_name(*q) && (*q != '.' || in_name(q[1]))) {
		Value v = e.term();
		if (ends(*p))
			return v;
		p = q;
		if (rel)
			*rel = 0;
	}
	return e.any();
}

int64_t Asm::constant() {
	Value v = expr();
	if (!v.constant())
		refuse("constant expected");
	return v.c;
}

// ---- directives ----

namespace {

// the attributes gas gives the section names it knows
void known_section(const std::string &n, uint32_t &type, uint64_t &flags) {
	auto is = [&](const char *p) {
		size_t k = strlen(p);
		return n.compare(0, k, p) == 0 && (n.size() == k || n[k] == '.');
	};
	type = 1;
	flags = 0;
	if (is(".text") || n == ".init" || n == ".fini")
		flags = 6;
	else if (is(".rodata"))
		flags = 2;
	else if (is(".data") || is(".ctors") || is(".dtors"))
		flags = 3;
	else if (is(".bss"))
		flags = 3, type = 8;
	else if (is(".tdata"))
		flags = 0x403;
	else if (is(".tbss"))
		flags = 0x403, type = 8;
	else if (is(".init_array"))
		flags = 3, type = 14;
	else if (is(".fini_array"))
		flags = 3, type = 15;
	else if (is(".preinit_array"))
		flags = 3, type = 16;
	else if (is(".note") && n != ".note.GNU-stack")
		type = 7;
}

} // namespace

void Asm::section_directive(bool push) {
	std::string n;
	ws();
	if (*p == '"')
		n = str(name());
	else {
		n = str(word());
		for (char c : n)
			if (!in_name(c) && c != '-')
				refuse("section name not supported: " + n);
	}
	if (n.empty())
		refuse("section name expected");
	uint32_t dtype, type = 0, entsize = 0;
	uint64_t dflags, flags = 0;
	std::string group;
	known_section(n, dtype, dflags);
	bool given = false;
	if (eat(',')) {
		given = true;
		for (char c : string())
			switch (c) {
			case 'a': flags |= 2; break;
			case 'w': flags |= 1; break;
			case 'x': flags |= 4; break;
			case 'M': flags |= 0x10; break;
			case 'S': flags |= 0x20; break;
			case 'G': flags |= 0x200; break;
			case 'T': flags |= 0x400; break;
			case 'e': flags |= 0x80000000u; break;
			default: refuse("section flag not supported");
			}
		if (dflags & ~flags)
			refuse("unusual attributes for " + n);
		if (eat(',')) {
			ws();
			if (*p != '@' && *p != '%')
				refuse("section type expected");
			p++;
			std::string_view t = word();
			type = t == "progbits" ? 1 : t == "nobits" ? 8 : t == "note" ? 7 : t == "init_array" ? 14
			       : t == "fini_array" ? 15 : t == "preinit_array" ? 16 : 0;
			if (!type)
				refuse("section type not supported: " + str(t));
			if (type != dtype && dtype != 1)
				refuse("unusual type for " + n);
		}
		if (flags & 0x10) {
			expect(',');
			entsize = (uint32_t)constant();
		}
		if (flags & 0x200) {
			expect(',');
			group = str(name());
			if (group.empty())
				refuse("group name expected");
			expect(',');
			if (word() != "comdat")
				refuse("only comdat groups are supported");
		}
	}
	if (!type)
		type = dtype;
	auto old = by_name.find(group.empty() ? n : n + '\n' + group);
	Section *s;
	if (!given && old != by_name.end())
		s = old->second;
	else {
		if (type >= 14 && type <= 16)
			entsize = (uint32_t)address_size();
		s = section(n, group, type, given ? flags : dflags, entsize);
	}
	if (push)
		stack.push_back({cur, prev});
	change(s);
}

namespace {

enum Dir {
	D_TEXT, D_DATA, D_BSS, D_SECTION, D_PUSH, D_POP, D_PREVIOUS, D_GLOBL, D_WEAK, D_HIDDEN, D_PROTECTED, D_INTERNAL,
	D_LOCAL, D_TYPE, D_SIZE, D_SET, D_COMM, D_1, D_2, D_4, D_8, D_ASCII, D_ASCIZ, D_FILL, D_ZERO, D_BALIGN, D_P2ALIGN,
	D_ULEB, D_SLEB, D_FILE, D_LOC, D_NOTHING, D_INST, D_ARCH, D_CODE16, D_CODE32, D_LTORG,
};

const std::unordered_map<std::string_view, Dir> directives = {
	{".code16gcc", D_CODE16}, {".code32", D_CODE32}, {".text", D_TEXT}, {".data", D_DATA}, {".bss", D_BSS}, {".section", D_SECTION}, {".pushsection", D_PUSH},
	{".popsection", D_POP}, {".previous", D_PREVIOUS}, {".globl", D_GLOBL}, {".global", D_GLOBL}, {".weak", D_WEAK},
	{".hidden", D_HIDDEN}, {".protected", D_PROTECTED}, {".internal", D_INTERNAL}, {".local", D_LOCAL},
	{".type", D_TYPE}, {".size", D_SIZE}, {".set", D_SET}, {".equ", D_SET}, {".comm", D_COMM}, {".byte", D_1},
	{".short", D_2}, {".value", D_2}, {".word", D_2}, {".2byte", D_2}, {".half", D_2}, {".hword", D_2}, {".int", D_4}, {".long", D_4},
	{".4byte", D_4}, {".quad", D_8}, {".8byte", D_8}, {".ascii", D_ASCII}, {".asciz", D_ASCIZ}, {".string", D_ASCIZ},
	{".fill", D_FILL}, {".zero", D_ZERO}, {".skip", D_ZERO}, {".space", D_ZERO}, {".balign", D_BALIGN},
	{".align", D_BALIGN}, {".p2align", D_P2ALIGN}, {".uleb128", D_ULEB}, {".sleb128", D_SLEB}, {".file", D_FILE},
	{".loc", D_LOC}, {".code64", D_NOTHING}, {".xword", D_8}, {".dword", D_8}, {".inst", D_INST}, {".arch", D_ARCH}, {".arch_extension", D_ARCH},
	{".ltorg", D_LTORG}, {".pool", D_LTORG},
};

} // namespace

void Asm::assign(Sym *s) {
	Value v = expr();
	if (s->sec || s->common || (s->has_equ && (s->used || !v.constant())))
		refuse("symbol defined twice: " + str(s->name)); // (or GNU as gives earlier uses the earlier value)
	s->equ = v;
	s->has_equ = true;
}

void Asm::directive(std::string_view d) {
	if (format == Format::COFF && coff_directive(d))
		return;
	if (format == Format::MACHO && macho_directive(d))
		return;
	if (d.substr(0, 5) == ".cfi_" && format == Format::COFF)
		refuse("directive not supported: " + str(d));
	if (d.substr(0, 5) == ".cfi_")
		return cfi_directive(d);
	if (arch == Arch::RISCV64 && d == ".option") { // the vector extension, for all of the file
		ws();
		const bool named = name() == "arch";
		if (named)
			expect(',');
		ws();
		if (!named || strncmp(p, "+v", 2) || (p += 2, !at_end()))
			refuse("option not supported");
		for (const Section &s : sections)
			if (s.said_arch)
				refuse("an option behind code");
		rvv = true;
		return;
	}
	auto it = directives.find(d);
	if (it == directives.end() && macro_directive(d))
		return;
	if (it == directives.end())
		refuse("directive not supported: " + str(d));
	Dir what = it->second;
	if (!x86()) {
		if (d == ".word")
			what = D_4;
		else if (d == ".align")
			what = D_P2ALIGN;
		else if (d == ".value" || d == ".code64")
			refuse("directive not supported: " + str(d));
		if ((what == D_ULEB || what == D_SLEB) && (cur->exec() || cur->mapping == 'x'))
			refuse("directive not supported in code: " + str(d));
		if ((what == D_ASCII || what == D_ASCIZ) && (cur->exec() || cur->mapping == 'x'))
			map('d');
		if (arch == Arch::ARM64 && d == ".half")
			refuse("directive not supported: " + str(d));
		if (arch == Arch::RISCV64 && (what == D_INST || what == D_ARCH || what == D_LTORG || d == ".xword"))
			refuse("directive not supported: " + str(d));
	} else if (d == ".half" || (what == D_NOTHING && arch != Arch::X86_64) || what == D_INST || what == D_ARCH || what == D_LTORG || d == ".xword" || d == ".dword")
		refuse("directive not supported: " + str(d));
	auto symbol = [&]() {
		std::string_view n = name();
		if (n.empty())
			refuse("symbol expected");
		return sym(n);
	};
	auto each = [&](auto f) {
		do
			f(symbol());
		while (eat(','));
	};
	auto ints = [&](int n) {
		if (at_end())
			refuse("value expected");
		do {
			uint8_t rel = 0;
			Value v = expr(&rel);
			data_value(v, n, rel);
		} while (eat(','));
	};
	auto zeros = [&](uint64_t n, uint8_t v) {
		if (n && (arch == Arch::ARM64 || (arch == Arch::RISCV64 && cur->exec())))
			map('d');
		if (n > (uint64_t)1 << 40)
			refuse("size out of range");
		if (cur->nobits()) {
			if (v)
				refuse("data in a section with no contents");
			cur->nobits_size += n;
		} else if (n > INT32_MAX)
			refuse("too much data");
		else {
			cur->data.insert(cur->data.end(), n, v);
			if (n && arch == Arch::RISCV64)
				cur->breaks.push_back(cur->here());
		}
	};
	if ((what >= D_1 && what <= D_ZERO) || what == D_ULEB || what == D_SLEB)
		cur->after_data = true;
	switch (what) {
	case D_CODE16:
	case D_CODE32:
		if (arch != Arch::I386)
			refuse("directive not supported: " + std::string(d));
		small = it->second == D_CODE16;
		break;
	case D_TEXT: change(text); break;
	case D_DATA: change(data); break;
	case D_BSS: change(bss); break;
	case D_SECTION: section_directive(false); break;
	case D_PUSH: section_directive(true); break;
	case D_POP:
		if (stack.empty())
			refuse(".popsection without .pushsection");
		cur = stack.back().first;
		prev = stack.back().second;
		stack.pop_back();
		break;
	case D_PREVIOUS:
		if (!prev)
			refuse(".previous without a section change");
		std::swap(cur, prev);
		break;
	case D_GLOBL:
		each([](Sym *s) {
			if (s->name == ".L")
				refuse("a symbol with no name");
			s->global = true;
		});
		break;
	case D_WEAK: each([](Sym *s) { s->weak = true; }); break;
	case D_INTERNAL: each([](Sym *s) { s->visibility = 1; }); break;
	case D_HIDDEN: each([](Sym *s) { s->visibility = 2; }); break;
	case D_PROTECTED: each([](Sym *s) { s->visibility = 3; }); break;
	case D_LOCAL: each([](Sym *s) { s->local = true; }); break;
	case D_TYPE: {
		Sym *s = symbol();
		eat(',');
		ws();
		if (*p == '@' || *p == '%')
			p++;
		std::string_view t = word();
		if (t == "function" || t == "STT_FUNC")
			s->type = 2;
		else if (t == "object" || t == "STT_OBJECT")
			s->type = 1;
		else if (t == "notype" || t == "STT_NOTYPE")
			s->type = 0;
		else if (t == "tls_object" || t == "STT_TLS")
			s->type = 6;
		else if (t == "gnu_indirect_function") {
			s->type = 10;
			gnu_osabi = true;
		} else if (t == "gnu_unique_object") {
			s->type = 1;
			s->unique = s->global = gnu_osabi = true;
		} else
			refuse("symbol type not supported: " + str(t));
		break;
	}
	case D_SIZE: {
		Sym *s = symbol();
		expect(',');
		if (s->has_size)
			refuse("second .size of " + str(s->name));
		s->size = expr();
		s->has_size = true;
		break;
	}
	case D_SET: {
		Sym *s = symbol();
		if (s->name == ".")
			refuse("an assignment to the location counter");
		expect(',');
		assign(s);
		break;
	}
	case D_COMM: {
		Sym *s = symbol();
		expect(',');
		int64_t n = constant(), a;
		if (!eat(','))
			refuse(".comm without an alignment");
		a = constant();
		if (n < 0 || a <= 0 || (a & (a - 1)))
			refuse("bad .comm");
		if (s->sec || s->has_equ || s->common)
			refuse("symbol defined twice: " + str(s->name));
		if (s->local) { // in .bss
			if (n > (int64_t)1 << 40 || a > 1 << 28)
				refuse("size out of range");
			LocalCommon c = {s, nullptr, (uint64_t)n, (uint64_t)a};
			auto pending = [&](Sym *x) { // in a variable part of its own until it has its place
				x->sec = bss;
				x->off = 0;
				x->frag = UINT32_MAX - (uint32_t)local_commons.size() - (x != s) * (1u << 30);
			};
			if (arch == Arch::ARM64 && bss->mapping != 'd' && a > 1) {
				c.mapping = mark();
				c.mapping->name = "$d";
				c.mapping->mapping = true;
				pending(c.mapping);
				bss->mapping = 'd';
			}
			pending(s);
			local_commons.push_back(c);
		} else {
			s->common = true;
			s->common_size = (uint64_t)n;
			s->common_align = (uint64_t)a;
		}
		s->type = 1;
		s->size = Value{nullptr, nullptr, n};
		s->has_size = true;
		break;
	}
	case D_1: ints(1); break;
	case D_2: ints(2); break;
	case D_4: ints(4); break;
	case D_8: ints(8); break;
	case D_ASCII:
	case D_ASCIZ:
		if (cur->nobits())
			refuse("data in a section with no contents");
		do {
			std::string s = string();
			cur->data.insert(cur->data.end(), s.begin(), s.end());
			if (what == D_ASCIZ)
				byte(0);
		} while (eat(','));
		break;
	case D_FILL: {
		int64_t n = constant(), size = 1, v = 0;
		if (eat(','))
			size = constant();
		if (eat(','))
			v = constant();
		if (n < 0 || (size != 1 && v))
			refuse(".fill form not supported");
		if (size < 0 || size > 8)
			refuse("bad .fill size");
		if (n > ((int64_t)1 << 40))
			refuse("size out of range");
		zeros((uint64_t)n * (uint64_t)size, (uint8_t)v);
		break;
	}
	case D_ZERO: {
		int64_t n = constant(), v = 0;
		if (eat(','))
			v = constant();
		if (n < 0)
			refuse("negative size");
		zeros((uint64_t)n, (uint8_t)v);
		break;
	}
	case D_BALIGN:
	case D_P2ALIGN: {
		int64_t n = constant(), fill = -1, max = 0;
		if (eat(',')) {
			ws();
			if (*p != ',')
				fill = constant() & 0xff;
			if (eat(','))
				max = constant();
		}
		if (n < 0 || max < 0 || (what == D_P2ALIGN && n > 28))
			refuse("bad alignment");
		align(what == D_P2ALIGN ? (uint64_t)1 << n : (uint64_t)n, (int)fill, (uint32_t)max);
		break;
	}
	case D_ULEB:
	case D_SLEB: {
		if (cur->nobits())
			refuse("data in a section with no contents");
		bool sign = what == D_SLEB;
		do {
			Value v = expr();
			if (v.constant()) {
				if (sign)
					put_sleb(cur->data, v.c);
				else
					put_uleb(cur->data, (uint64_t)v.c);
				continue;
			}
			if (arch == Arch::RISCV64 && (sign || !v.add || !v.sub))
				refuse("LEB128 of symbols");
			Frag f;
			f.kind = sign ? Frag::Sleb : Frag::Uleb;
			f.v = v;
			f.line = line;
			f.off = cur->here();
			f.size = 1;
			cur->frags.push_back(f);
		} while (eat(','));
		break;
	}
	case D_INST:
		do {
			int64_t v = constant();
			if (v < 0 || v > UINT32_MAX)
				refuse("value does not fit");
			risc_word((uint32_t)v);
		} while (eat(','));
		break;
	case D_ARCH:
		architecture(d.size() > 5);
		break;
	case D_LTORG: ltorg(); break;
	case D_FILE: file_directive(); break;
	case D_LOC: loc_directive(); break;
	case D_NOTHING: break;
	}
}

void Asm::run(const char *src) {
	p = src;
	rvc &= arch == Arch::RISCV64;
	symtab.reserve(4096);
	if (format == Format::MACHO)
		lse = crc = true, // (Apple's processors have them)
		text = cur = macho_section("__TEXT,__text", 0x80000000);
	else {
		text = cur = section(".text", "", 1, 6, 0);
		data = section(".data", "", 1, 3, 0);
		bss = section(".bss", "", 8, 3, 0);
	}
	if (arch == Arch::RISCV64)
		text->align = rvc ? 2 : 4;
	if (format == Format::COFF)
		text->align = data->align = bss->align = 16;
	const bool plain = x86();
	for (;;) {
		// most lines of a compiler's text: a tab, an instruction's name of small letters and digits, its operands
		if (*p == '\t' && p[1] >= 'a' && p[1] <= 'z' && plain && macros.empty() && inputs.empty() && !skipping()) { // (a macro's name may be an instruction's)
			const char *b = p + 1, *q = b + 1;
			while ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9'))
				q++;
			if (*q == '\n' || (*q == ' ' && q[1] != '=')) {
				p = q;
				instruction({b, (size_t)(q - b)});
				if (*p != '\n' && !at_end())
					refuse("junk at the end of the statement: " + str(word()));
				continue;
			}
		}
		ws();
		char c = *p;
		if (c == '\n') {
			line += inputs.empty();
			after_label = false;
			p++;
			continue;
		}
		if (c == ';') {
			p++;
			after_label = false;
			continue;
		}
		if (c == '#' || (c == '/' && format == Format::COFF)) {
			while (*p && *p != '\n')
				p++;
			continue;
		}
		if (!c) {
			if (conditionals.size() > (inputs.empty() ? 0 : inputs.back().conditionals))
				refuse("missing .endif");
			if (inputs.empty())
				break;
			leave();
			continue;
		}
		if (skipping()) {
			std::string_view n = c == '.' ? name() : std::string_view();
			if (skip_statement(n))
				continue;
			directive(n);
			if (!at_end())
				refuse("junk at the end of the statement: " + str(word()));
			continue;
		}
		if (c >= '0' && c <= '9') { // 1:
			char *end;
			int64_t n = strtoll(p, &end, 10);
			if (*end != ':')
				refuse("statement expected");
			p = end + 1;
			after_label = true;
			auto &d = numbered[n];
			if (d.second) {
				label(d.second);
				d.first = d.second;
				d.second = nullptr;
			} else
				d.first = mark();
			if (arch == Arch::RISCV64) { // its relocations name it
				names.push_back(".L" + std::to_string(n) + '\2' + std::to_string(++numbered_count[n]));
				d.first->name = names.back();
			}
			continue;
		}
		bool quoted = c == '"';
		std::string_view n = name();
		if (n.empty())
			refuse("statement expected");
		if (*p == ':') {
			p++;
			after_label = true;
			label(sym(n));
			continue;
		}
		if (*p == '=' || ((*p == ' ' || *p == '\t') && p[1] == '=')) {
			eat('=');
			assign(sym(n));
		} else if (quoted)
			refuse("statement expected");
		else if (n[0] == '.') {
			// (a compiler's data is mostly one byte a line: ".byte 115")
			if (n.size() == 5 && *p == ' ' && p[1] >= '0' && p[1] <= '9' && x86() && format == Format::ELF && !cur->nobits() && !memcmp(n.data(), ".byte", 5)) {
				const char *q = p + 1;
				unsigned v = 0;
				while (*q >= '0' && *q <= '9' && q - p < 5)
					v = v * 10 + (unsigned)(*q++ - '0');
				if (*q == '\n' && v < 256 && (p[1] != '0' || q - p == 2)) {
					cur->after_data = true;
					cur->data.push_back((uint8_t)v);
					p = q;
					continue;
				}
			}
			size_t depth = inputs.size();
			directive(n);
			if (inputs.size() > depth)
				continue;
		} else if (!macros.empty() && macro_call(n))
			continue;
		else if (arch == Arch::ARM64)
			arm64_instruction(n);
		else if (arch == Arch::RISCV64)
			riscv_instruction(n);
		else
			instruction(n);
		if (!at_end())
			refuse("junk at the end of the statement: " + str(word()));
	}
	for (auto &d : numbered)
		if (d.second.second)
			refuse("a label " + std::to_string(d.first) + "f is not defined");
	if (fde)
		refuse("missing .cfi_endproc");
}

// gas puts them in .bss's subsection 1: after all else there
void Asm::place_local_commons() {
	if (local_commons.empty())
		return;
	cur = bss;
	if (arch == Arch::ARM64)
		map('d');
	for (LocalCommon &c : local_commons) {
		auto place = [&](Sym *s) {
			s->off = cur->here();
			s->frag = (uint32_t)cur->frags.size();
		};
		if (c.mapping)
			place(c.mapping);
		align(c.align, 0, 0);
		place(c.sym);
		cur->nobits_size += c.size;
	}
}

bool Asm::assemble(const std::string &src, std::string &out) {
	try {
		if (memchr(src.data(), 0, src.size()))
			refuse("a NUL byte in the source");
		run(src.c_str());
		place_local_commons();
		for (const LiteralPool &l : literal_pools) {
			cur = l.sec;
			ltorg();
		}
		finish();
		out = write();
		return true;
	} catch (const Refusal &r) {
		out = input + ":" + std::to_string(line) + ": " + r.msg;
		return false;
	}
}
