// Reading the source: statements, expressions, directives and the literal pool.
#include "csky-as.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>

static Asm *g_as;

void fatal(const std::string &msg) {
	if (g_as && g_as->lineno)
		fprintf(stderr, "%s:%d: Error: %s\n", g_as->file.c_str(), g_as->lineno, msg.c_str());
	else
		fprintf(stderr, "csky-as: Error: %s\n", msg.c_str());
	exit(1);
}

static std::deque<Expr> exprs;

static Expr *node(char op, Expr *a, Expr *b, Sym *s, int64_t n) {
	exprs.push_back({op, a, b, s, n});
	return &exprs.back();
}
Expr *num(int64_t n) { return node('n', nullptr, nullptr, nullptr, n); }
Expr *symref(Sym *s) { return node('s', nullptr, nullptr, s, 0); }
Expr *binop(char op, Expr *a, Expr *b) {
	if (a->op == 'n' && (!b || b->op == 'n')) {
		int64_t x = a->n, y = b ? b->n : 0;
		switch (op) {
		case 'u': return num((int64_t)(0 - (uint64_t)x));
		case '~': return num(~x);
		case '+': return num((int64_t)((uint64_t)x + (uint64_t)y));
		case '-': return num((int64_t)((uint64_t)x - (uint64_t)y));
		case '*': return num((int64_t)((uint64_t)x * (uint64_t)y));
		case '/': if (!y) fatal("division by zero"); return num(x / y);
		case '%': if (!y) fatal("division by zero"); return num(x % y);
		case 'l': return num((int64_t)((uint64_t)x << (y & 63)));
		case 'r': return num((int64_t)((uint64_t)x >> (y & 63)));
		case '&': return num(x & y);
		case '|': return num(x | y);
		case '^': return num(x ^ y);
		}
	}
	return node(op, a, b, nullptr, 0);
}

static std::deque<Sym> symstore;

Sym *Asm::sym(const std::string &name) {
	auto it = symtab.find(name);
	if (it != symtab.end())
		return it->second;
	symstore.emplace_back();
	Sym *s = &symstore.back();
	s->name = name;
	symtab[name] = s;
	syms.push_back(s);
	return s;
}

Sym *Asm::temp_sym() {
	symstore.emplace_back();
	Sym *s = &symstore.back();
	syms.push_back(s);
	return s;
}

void Asm::define(Sym *s) {
	s->sec = cur;
	s->frag = &cur->cur();
	s->off = cur->here();
}

Sym *Asm::here_sym() {
	Sym *s = temp_sym();
	define(s);
	return s;
}

Section *Asm::section(const std::string &name, const std::string &group, uint32_t type, uint32_t flags,
                      uint32_t entsize) {
	auto key = std::make_pair(name, group);
	auto it = by_name.find(key);
	if (it != by_name.end())
		return it->second;
	Section *s = new Section();
	s->name = name;
	s->group = group;
	s->type = type;
	s->flags = flags;
	s->entsize = entsize;
	s->frags.emplace_back();
	sections.push_back(s);
	by_name[key] = s;
	s->secsym = temp_sym();
	s->secsym->section_sym = true;
	s->secsym->sec = s;
	s->secsym->frag = &s->frags.front();
	return s;
}

void Asm::set_section(Section *s) {
	prev = cur;
	cur = s;
}

bool Asm::locate(Sym *s, Section *&sec, Frag *&frag, int64_t &off) {
	if (s->sec) {
		sec = s->sec;
		frag = s->frag;
		off = s->off;
		return true;
	}
	if (!s->equ)
		return false;
	Value v = eval(s->equ);
	if (!v.ok || v.sub || !v.add || v.add == s)
		return false;
	if (s->resolving)
		fatal("recursive definition of " + s->name);
	s->resolving = true;
	bool ok = locate(v.add, sec, frag, off);
	s->resolving = false;
	off += v.c;
	return ok;
}

Value Asm::eval(Expr *e) {
	Value v;
	switch (e->op) {
	case 'n':
		v.c = e->n;
		return v;
	case 's': {
		Sym *s = e->sym;
		if (s->equ && !s->sec) {
			if (s->resolving)
				fatal("recursive definition of " + s->name);
			s->resolving = true;
			Value t = eval(s->equ);
			s->resolving = false;
			// a .set of a symbol stays a symbol of its own; only constants and differences are folded away
			Section *sec;
			Frag *f;
			int64_t off;
			if (t.ok && (!t.add || t.sub))
				return t;
			if (!locate(s, sec, f, off))
				return t; // equated to an undefined symbol: that symbol is meant
		}
		v.add = s;
		return v;
	}
	}
	Value a = eval(e->a), b;
	if (e->b)
		b = eval(e->b);
	v.ok = a.ok && b.ok;
	if (e->op == '-') {
		// symbol differences in one frag are known before layout
		auto fold = [](Sym *&x, Sym *&y, int64_t &c) {
			if (x && y && x->sec && x->sec == y->sec && x->frag == y->frag) {
				c += (int64_t)x->off - (int64_t)y->off;
				x = y = nullptr;
			}
		};
		std::swap(b.add, b.sub);
		b.c = -b.c;
		fold(a.add, b.sub, a.c);
		fold(b.add, a.sub, a.c);
	}
	if (e->op == '+' || e->op == '-') {
		if ((a.add && b.add) || (a.sub && b.sub))
			v.ok = false;
		v.add = a.add ? a.add : b.add;
		v.sub = a.sub ? a.sub : b.sub;
		v.c = a.c + b.c;
		return v;
	}
	if (a.add || a.sub || b.add || b.sub) {
		v.ok = false;
		return v;
	}
	Expr x = {'n', nullptr, nullptr, nullptr, a.c}, y = {'n', nullptr, nullptr, nullptr, b.c};
	v.c = binop(e->op, &x, e->b ? &y : nullptr)->n;
	return v;
}

bool Asm::constant(Expr *e, int64_t &out) {
	if (e->op == 'n') {
		out = e->n;
		return true;
	}
	Value v = eval(e);
	if (!v.ok || v.add || v.sub)
		return false;
	out = v.c;
	return true;
}

// ---- expressions ----

std::string trim(const std::string &s) {
	size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
	return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static bool name_start(char c) { return isalpha((unsigned char)c) || c == '_' || c == '.' || c == '$' || (c & 0x80); }
static bool name_char(char c) { return name_start(c) || isdigit((unsigned char)c); }

static std::map<int, int> local_counts;
static std::string local_name(int n, int count) {
	return ".L$" + std::to_string(n) + "\2" + std::to_string(count);
}

static int escape(const char *&p) {
	char c = *p++;
	switch (c) {
	case 'n': return '\n';
	case 't': return '\t';
	case 'r': return '\r';
	case 'b': return '\b';
	case 'f': return '\f';
	case 'x': {
		int v = 0;
		while (isxdigit((unsigned char)*p)) {
			v = v * 16 + (isdigit((unsigned char)*p) ? *p - '0' : (tolower(*p) - 'a' + 10));
			p++;
		}
		return v & 255;
	}
	default:
		if (c >= '0' && c <= '7') {
			int v = c - '0';
			for (int i = 0; i < 2 && *p >= '0' && *p <= '7'; i++)
				v = v * 8 + (*p++ - '0');
			return v & 255;
		}
		return c;
	}
}

std::string parse_string(Cursor &c) {
	if (!c.eat('"'))
		fatal("string expected");
	std::string s;
	while (*c.p && *c.p != '"') {
		if (*c.p == '\\') {
			c.p++;
			s += (char)escape(c.p);
		} else
			s += *c.p++;
	}
	if (*c.p != '"')
		fatal("unterminated string");
	c.p++;
	return s;
}

static Expr *parse_level(Asm &as, Cursor &c, int level);

static Expr *parse_primary(Asm &as, Cursor &c) {
	c.ws();
	char ch = *c.p;
	if (ch == '(') {
		c.p++;
		Expr *e = parse_level(as, c, 0);
		if (!c.eat(')'))
			fatal("missing )");
		return e;
	}
	if (ch == '-') {
		c.p++;
		return binop('u', parse_primary(as, c), nullptr);
	}
	if (ch == '~') {
		c.p++;
		return binop('~', parse_primary(as, c), nullptr);
	}
	if (ch == '+') {
		c.p++;
		return parse_primary(as, c);
	}
	if (ch == '\'') {
		c.p++;
		int v = *c.p == '\\' ? (c.p++, escape(c.p)) : (unsigned char)*c.p++;
		if (*c.p == '\'')
			c.p++;
		return num(v);
	}
	if (isdigit((unsigned char)ch)) {
		const char *q = c.p;
		while (isdigit((unsigned char)*q))
			q++;
		if ((*q == 'f' || *q == 'b') && !name_char(q[1])) { // local label
			int n = atoi(c.p);
			bool fwd = *q == 'f';
			c.p = q + 1;
			int count = local_counts[n];
			if (!fwd && !count)
				fatal("undefined local label");
			return symref(as.sym(local_name(n, fwd ? count + 1 : count)));
		}
		char *end;
		uint64_t v;
		if (ch == '0' && (c.p[1] == 'b' || c.p[1] == 'B'))
			v = strtoull(c.p + 2, &end, 2);
		else
			v = strtoull(c.p, &end, 0);
		c.p = end;
		return num((int64_t)v);
	}
	if (ch == '"')
		return symref(as.sym(parse_string(c)));
	if (name_start(ch)) {
		const char *q = c.p;
		while (name_char(*q))
			q++;
		std::string n(c.p, q);
		c.p = q;
		if (n == ".")
			return symref(as.here_sym());
		if (*c.p == '@')
			fatal("relocation suffixes are not supported");
		return symref(as.sym(n));
	}
	fatal(std::string("bad expression near '") + c.p + "'");
}

static Expr *parse_level(Asm &as, Cursor &c, int level) {
	if (level == 3)
		return parse_primary(as, c);
	Expr *e = parse_level(as, c, level + 1);
	for (;;) {
		c.ws();
		char op = 0;
		int len = 1;
		if (level == 0 && (*c.p == '+' || *c.p == '-'))
			op = *c.p;
		else if (level == 1 && (*c.p == '&' || *c.p == '|' || *c.p == '^'))
			op = *c.p;
		else if (level == 2) {
			if (*c.p == '*' || *c.p == '/' || *c.p == '%')
				op = *c.p;
			else if (c.p[0] == '<' && c.p[1] == '<')
				op = 'l', len = 2;
			else if (c.p[0] == '>' && c.p[1] == '>')
				op = 'r', len = 2;
		}
		if (!op)
			return e;
		c.p += len;
		e = binop(op, e, parse_level(as, c, level + 1));
	}
}

Expr *parse_expr(Asm &as, Cursor &c) { return parse_level(as, c, 0); }

Expr *parse_expr(Asm &as, const std::string &s) {
	Cursor c(s);
	Expr *e = parse_expr(as, c);
	if (!c.end())
		fatal("junk after expression: " + s);
	return e;
}

std::vector<std::string> split_args(const std::string &s) {
	std::vector<std::string> out;
	int depth = 0;
	bool str = false;
	std::string cur;
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (str) {
			if (c == '\\' && i + 1 < s.size()) {
				cur += c;
				c = s[++i];
			} else if (c == '"')
				str = false;
		} else if (c == '"')
			str = true;
		else if (c == '(' || (c == '<' && s[i + 1] != '<' && (!i || s[i - 1] != '<')))
			depth++; // <> brackets control register and coprocessor operands; << and >> shift
		else if (c == ')' || (c == '>' && depth && s[i + 1] != '>' && (!i || s[i - 1] != '>')))
			depth--;
		else if (c == ',' && !depth) {
			out.push_back(trim(cur));
			cur.clear();
			continue;
		}
		cur += c;
	}
	if (!out.empty() || !trim(cur).empty())
		out.push_back(trim(cur));
	return out;
}

// ---- emission ----

void Asm::emit_expr(Expr *e, int n) {
	int64_t v;
	if (constant(e, v)) {
		if (cur->bss() && v)
			fatal("data in a section with no contents");
		emit((uint64_t)v, n);
		return;
	}
	Fixup f;
	f.off = cur->here();
	f.size = (uint8_t)n;
	f.type = n == 4 ? R_ADDR32 : n == 2 ? R_DATA16 : n == 1 ? R_DATA8 : R_DATA64;
	f.e = e;
	f.line = lineno;
	cur->cur().fixups.push_back(f);
	emit(0, n);
}

Frag &Asm::var(Var kind, uint32_t size) {
	Frag &f = cur->cur();
	f.var = kind;
	f.size = size;
	f.line = lineno;
	cur->frags.emplace_back();
	return f;
}

void Asm::align_to(int p2, uint8_t fill, int max) {
	if (p2 < 0 || p2 > 30)
		fatal("alignment too large");
	if (p2) {
		Frag &f = var(Var::Align, 0);
		f.p2 = p2;
		f.fill = fill;
		f.max = max;
	}
	cur->align = std::max(cur->align, p2);
}

void Asm::mapping(int state) {
	if (cur->map_state == state || (!cur->map_state && state == 2))
		return;
	auto mark = [&](const char *name, Frag *f, uint32_t off) {
		Sym *s = temp_sym();
		s->name = name;
		s->mapping = true;
		s->sec = cur;
		s->frag = f;
		s->off = off;
	};
	if (!cur->map_state && !cur->empty())
		mark("$d", &cur->frags.front(), 0);
	cur->map_state = state;
	mark(state == 1 ? "$t" : "$d", &cur->cur(), cur->here());
}

// ---- literal pool ----

static const unsigned SPANPANIC = 1020, SPANCLOSE = 992, SPANEXIT = 904;
static const size_t MAX_POOL = 256;

void Asm::dump_literals(bool force) {
	if (pool.empty())
		return;
	std::vector<Lit> lits;
	lits.swap(pool);
	Sym *over = nullptr;
	if (force) {
		over = temp_sym();
		mapping(1);
		Frag &br = var(Var::Br, 2);
		br.e = symref(over);
		br.insn = 0x0400;
	}
	mapping(2);
	align_to(2, 0, 3);
	define(pool_sym);
	for (Lit &l : lits)
		emit_expr(l.e, 4);
	if (force) {
		mapping(1);
		emit(0x6c03, 2); // a nop after the pool, for the disassembler
		define(over);
	}
}

uint32_t Asm::enter_literal(Expr *e, bool pcrel, bool unshared) {
	if (pool.size() >= MAX_POOL - 2)
		dump_literals(true);
	if (pool.empty()) {
		pool_sym = temp_sym();
		poolspan = 0;
	}
	// gas shares entries of the same symbol and addend
	Lit l = {e, nullptr, 0, pcrel, unshared};
	bool shared = true;
	if (e->op == 'n')
		l.c = e->n;
	else if (e->op == 's')
		l.sym = e->sym;
	else if ((e->op == '+' || e->op == '-') && e->a->op == 's' && e->b->op == 'n') {
		l.sym = e->a->sym;
		l.c = e->op == '+' ? e->b->n : -e->b->n;
	} else
		shared = false;
	if (shared)
		for (size_t i = 0; i < pool.size(); i++)
			if ((pool[i].e->op == 'n' || pool[i].sym) && pool[i].sym == l.sym && pool[i].c == l.c &&
			    pool[i].pcrel == pcrel && !pool[i].first)
				return (uint32_t)i * 4;
	pool.push_back(l);
	return (uint32_t)(pool.size() - 1) * 4;
}

void Asm::check_literals(int transfer, unsigned len) {
	poolspan += len;
	if (poolspan > SPANEXIT && transfer > 1)
		dump_literals(false);
	else if (poolspan > SPANCLOSE && transfer > 0)
		dump_literals(false);
	else if (poolspan >= SPANPANIC)
		dump_literals(true);
}

// ---- directives ----

static int64_t need_constant(Asm &as, const std::string &s) {
	int64_t v;
	if (!as.constant(parse_expr(as, s), v))
		fatal("constant expected: " + s);
	return v;
}

static std::string unquote(const std::string &s) {
	if (s.size() && s[0] == '"') {
		Cursor c(s);
		return parse_string(c);
	}
	return s;
}

static void change_section(Asm &as, const std::vector<std::string> &a) {
	if (a.empty())
		fatal("section name expected");
	std::string name = unquote(a[0]), group, f;
	uint32_t type = 0, flags = 0, entsize = 0;
	bool has_flags = a.size() > 1;
	size_t i = 1;
	if (has_flags) {
		f = unquote(a[i++]);
		for (char c : f)
			switch (c) {
			case 'a': flags |= 2; break;
			case 'w': flags |= 1; break;
			case 'x': flags |= 4; break;
			case 'M': flags |= 0x10; break;
			case 'S': flags |= 0x20; break;
			case 'G': flags |= 0x200; break;
			case 'T': flags |= 0x400; break;
			case 'R': flags |= 0x200000; break;
			case 'e': flags |= 0x80000000u; break;
			default: fatal("section flag not supported: " + f);
			}
		if (i < a.size() && (a[i][0] == '@' || a[i][0] == '%')) {
			std::string t = a[i++].substr(1);
			type = t == "progbits" ? 1 : t == "nobits" ? 8 : t == "note" ? 7 : t == "init_array" ? 14
			       : t == "fini_array" ? 15 : t == "preinit_array" ? 16 : 0;
			if (!type)
				fatal("section type not supported: " + t);
		}
		if (flags & 0x10) {
			if (i >= a.size())
				fatal("entity size expected");
			entsize = (uint32_t)need_constant(as, a[i++]);
		}
		if (flags & 0x200) {
			if (i >= a.size())
				fatal("group name expected");
			group = unquote(a[i++]);
			if (i >= a.size() || a[i] != "comdat")
				fatal("only comdat groups are supported");
			i++;
		}
	}
	if (i < a.size())
		fatal("section arguments not supported");
	// the attributes gas gives the names it knows
	auto is = [&](const char *p) {
		size_t n = strlen(p);
		return name.compare(0, n, p) == 0 && (name.size() == n || name[n] == '.');
	};
	uint32_t dtype = 1, dflags = 0;
	if (is(".text") || name == ".init" || name == ".fini")
		dflags = 6;
	else if (is(".rodata"))
		dflags = 2;
	else if (is(".data") || is(".ctors") || is(".dtors"))
		dflags = 3;
	else if (is(".bss"))
		dflags = 3, dtype = 8;
	else if (is(".tdata"))
		dflags = 0x403;
	else if (is(".tbss"))
		dflags = 0x403, dtype = 8;
	else if (is(".init_array"))
		dflags = 3, dtype = 14;
	else if (is(".fini_array"))
		dflags = 3, dtype = 15;
	else if (is(".preinit_array"))
		dflags = 3, dtype = 16;
	else if (is(".note") && name != ".note.GNU-stack")
		dtype = 7;
	if (!type)
		type = dtype;
	if (!has_flags)
		flags = dflags;
	if (type >= 14 && type <= 16)
		entsize = 4;
	Section *s = as.section(name, group, type, flags, entsize);
	as.set_section(s);
}

void Asm::directive(const std::string &d, const std::string &args) {
	std::vector<std::string> a = split_args(args);
	auto need = [&](size_t n) {
		if (a.size() < n)
			fatal(d + ": missing argument");
	};
	auto in_text = [&]() { return cur == text; };
	auto ints = [&](int n) {
		mapping(2);
		for (const std::string &s : a) {
			emit_expr(parse_expr(*this, s), n);
			if (in_text())
				poolspan += n;
		}
	};
	auto binding = [&](void (*f)(Sym *)) {
		for (const std::string &s : a)
			f(sym(unquote(s)));
	};

	if (d == ".align" || d == ".p2align" || d == ".balign") {
		need(1);
		int64_t n = need_constant(*this, a[0]);
		if (d == ".balign") {
			if (n & (n - 1))
				fatal(".balign: not a power of two");
			int p = 0;
			while ((int64_t)1 << p < n)
				p++;
			n = p;
		} else if (d == ".align") {
			if (n > 30)
				fatal("alignment too large");
			check_literals(0, n > 0 ? (1u << n) - 1 : 0);
		}
		uint8_t fill = a.size() > 1 && !a[1].empty() ? (uint8_t)need_constant(*this, a[1]) : 0;
		int max = a.size() > 2 ? (int)need_constant(*this, a[2]) : 0;
		align_to((int)n, fill, max);
	} else if (d == ".byte")
		ints(1);
	else if (d == ".short" || d == ".2byte" || d == ".hword" || d == ".half")
		ints(2);
	else if (d == ".long" || d == ".word" || d == ".int" || d == ".4byte")
		ints(4);
	else if (d == ".quad" || d == ".8byte")
		ints(8);
	else if (d == ".ascii" || d == ".asciz" || d == ".string") {
		Cursor c(args);
		size_t start = cur->here();
		Frag *f = &cur->cur();
		while (!c.end()) {
			std::string s = parse_string(c);
			for (char ch : s)
				emit8((uint8_t)ch);
			if (d != ".ascii")
				emit8(0);
			c.eat(',');
		}
		if (in_text())
			poolspan += (unsigned)(cur->here() - (f == &cur->cur() ? start : 0));
		check_literals(2, 0);
	} else if (d == ".base64") {
		for (const std::string &q : a) {
			std::string s = unquote(q);
			uint32_t v = 0;
			int bits = 0;
			for (char ch : s) {
				if (ch == '=')
					break;
				int x = isupper((unsigned char)ch) ? ch - 'A' : islower((unsigned char)ch) ? ch - 'a' + 26
				        : isdigit((unsigned char)ch) ? ch - '0' + 52 : ch == '+' ? 62 : ch == '/' ? 63 : -1;
				if (x < 0)
					fatal(".base64: bad character");
				v = v << 6 | x;
				if ((bits += 6) >= 8)
					emit8((uint8_t)(v >> (bits -= 8)));
			}
		}
	} else if (d == ".incbin") {
		need(1);
		std::ifstream in(unquote(a[0]), std::ios::binary);
		if (!in)
			fatal("cannot open " + a[0]);
		std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		size_t skip = a.size() > 1 ? (size_t)need_constant(*this, a[1]) : 0;
		size_t len = a.size() > 2 ? (size_t)need_constant(*this, a[2]) : std::string::npos;
		for (char ch : s.substr(std::min(skip, s.size()), len))
			emit8((uint8_t)ch);
	} else if (d == ".fill") {
		need(1);
		int64_t n = need_constant(*this, a[0]);
		int64_t size = a.size() > 1 ? need_constant(*this, a[1]) : 1;
		int64_t v = a.size() > 2 ? need_constant(*this, a[2]) : 0;
		if (size < 0 || size > 8)
			fatal(".fill: size not supported");
		for (int64_t i = 0; i < n; i++)
			emit((uint64_t)(uint32_t)v, (int)size);
		if (in_text() && n > 0)
			poolspan += (unsigned)(n * size);
		check_literals(2, 0);
	} else if (d == ".zero" || d == ".space" || d == ".skip") {
		need(1);
		Expr *e = parse_expr(*this, a[0]);
		uint8_t fill = a.size() > 1 ? (uint8_t)need_constant(*this, a[1]) : 0;
		int64_t n;
		if (constant(e, n))
			for (int64_t i = 0; i < n; i++)
				emit8(fill);
		else {
			Frag &f = var(Var::Space, 0);
			f.e = e;
			f.fill = fill;
		}
	} else if (d == ".org") {
		need(1);
		Frag &f = var(Var::Org, 0);
		f.e = parse_expr(*this, a[0]);
		f.fill = a.size() > 1 ? (uint8_t)need_constant(*this, a[1]) : 0;
	} else if (d == ".uleb128" || d == ".sleb128") {
		for (const std::string &s : a) {
			Expr *e = parse_expr(*this, s);
			bool sign = d == ".sleb128";
			int64_t v;
			if (constant(e, v)) {
				std::vector<uint8_t> b;
				if (sign)
					put_sleb(b, v);
				else
					put_uleb(b, (uint64_t)v);
				for (uint8_t x : b)
					emit8(x);
			} else {
				Frag &f = var(Var::Leb, 1);
				f.e = e;
				f.sign = sign;
			}
		}
	} else if (d == ".section" || d == ".sect") {
		dump_literals(false);
		change_section(*this, a);
	} else if (d == ".pushsection") {
		stack.push_back({cur, prev});
		change_section(*this, a);
	} else if (d == ".popsection") {
		if (stack.empty())
			fatal(".popsection without .pushsection");
		cur = stack.back().first;
		prev = stack.back().second;
		stack.pop_back();
	} else if (d == ".previous") {
		if (!prev)
			fatal(".previous without a previous section");
		std::swap(cur, prev);
	} else if (d == ".text" || d == ".data" || d == ".bss") {
		if (!a.empty())
			fatal("subsections are not supported");
		dump_literals(false);
		set_section(d == ".text" ? text : d == ".data" ? data : bss);
	} else if (d == ".global" || d == ".globl")
		binding([](Sym *s) { s->global = true; });
	else if (d == ".weak")
		binding([](Sym *s) { s->weak = true; });
	else if (d == ".local")
		binding([](Sym *s) { s->local = true; });
	else if (d == ".internal")
		binding([](Sym *s) { s->visibility = 1; });
	else if (d == ".hidden")
		binding([](Sym *s) { s->visibility = 2; });
	else if (d == ".protected")
		binding([](Sym *s) { s->visibility = 3; });
	else if (d == ".type") {
		need(2);
		std::string t = a[1];
		if (!t.empty() && (t[0] == '@' || t[0] == '%' || t[0] == '#'))
			t = t.substr(1);
		t = unquote(t);
		Sym *s = sym(unquote(a[0]));
		if (t == "function" || t == "STT_FUNC")
			s->type = 2;
		else if (t == "object" || t == "STT_OBJECT")
			s->type = 1;
		else if (t == "tls_object" || t == "STT_TLS")
			s->type = 6;
		else if (t == "notype" || t == "STT_NOTYPE")
			s->type = 0;
		else
			fatal(".type: " + t + " is not supported");
	} else if (d == ".size") {
		need(2);
		sym(unquote(a[0]))->size = parse_expr(*this, a[1]);
	} else if (d == ".set" || d == ".equ" || d == ".equiv") {
		need(2);
		Sym *s = sym(unquote(a[0]));
		if (s->sec)
			fatal(a[0] + " is already defined");
		s->equ = parse_expr(*this, a[1]);
		int64_t v;
		if (constant(s->equ, v))
			s->equ = num(v);
	} else if (d == ".comm" || d == ".lcomm") {
		need(2);
		if (d == ".comm")
			dump_literals(false);
		Sym *s = sym(unquote(a[0]));
		int64_t size = need_constant(*this, a[1]);
		int64_t align = a.size() > 2 ? need_constant(*this, a[2]) : 0;
		if (s->sec)
			fatal(a[0] + " is already defined");
		if (!s->type)
			s->type = 1;
		s->size = num(size);
		if (s->local || d == ".lcomm") {
			Section *save = cur, *psave = prev;
			cur = bss;
			int p = 0;
			if (a.size() > 2)
				while ((int64_t)1 << p < align)
					p++;
			else
				while (p < 2 && (int64_t)2 << p <= size)
					p++;
			align_to(p, 0, 0);
			define(s);
			for (int64_t i = 0; i < size; i++)
				emit8(0);
			cur = save;
			prev = psave;
		} else {
			s->common = true;
			s->global = true;
			s->common_size = size;
			s->common_align = align ? align : 1;
		}
	} else if (d == ".ident") {
		need(1);
		idents.push_back(unquote(a[0]));
		Section *c = section(".comment", "", 1, 0x30, 1);
		Section *save = cur;
		cur = c;
		if (c->empty())
			emit8(0);
		for (char ch : idents.back())
			emit8((uint8_t)ch);
		emit8(0);
		cur = save;
	} else if (d == ".file")
		file_directive(args);
	else if (d == ".loc")
		loc_directive(args);
	else if (d.compare(0, 5, ".cfi_") == 0)
		cfi_directive(d, args);
	else if (d == ".import" || d == ".export") {
		if (d == ".export") // .import only names a symbol
			binding([](Sym *s) { s->global = true; });
	} else if (d == ".literals")
		dump_literals(false);
	else
		fatal("unknown directive " + d);
}

// ---- statements ----

static std::string first_word(const std::string &s) {
	std::string t = trim(s);
	size_t i = 0;
	while (i < t.size() && t[i] != ' ' && t[i] != '\t')
		i++;
	return t.substr(0, i);
}

void Asm::expand(const Macro &m, const std::string &args) {
	// arguments are separated by commas, or by blanks when there is no comma
	std::vector<std::string> a = split_args(args);
	if (a.size() == 1 && m.params.size() > 1) {
		std::istringstream in(a[0]);
		a.clear();
		for (std::string w; in >> w;)
			a.push_back(w);
	}
	if (a.size() > m.params.size())
		fatal("too many macro arguments");
	std::map<std::string, std::string> values;
	for (size_t i = 0; i < m.params.size(); i++)
		values[m.params[i].first] = i < a.size() && !a[i].empty() ? a[i] : m.params[i].second;
	std::string at = std::to_string(expansions++);
	Lines lines;
	for (const std::string &b : m.body) {
		std::string out;
		for (size_t i = 0; i < b.size(); i++) {
			if (b[i] != '\\' || i + 1 >= b.size()) {
				out += b[i];
				continue;
			}
			if (b[i + 1] == '@') {
				out += at;
				i++;
				continue;
			}
			if (b.compare(i + 1, 2, "()") == 0) {
				i += 2;
				continue;
			}
			size_t j = i + 1;
			while (j < b.size() && (isalnum((unsigned char)b[j]) || b[j] == '_'))
				j++;
			auto v = values.find(b.substr(i + 1, j - i - 1));
			if (v == values.end())
				out += b[i];
			else {
				out += v->second;
				i = j - 1;
			}
		}
		lines.push_back({lineno, out});
	}
	if (++depth > 100)
		fatal("macros nested too deeply");
	run(lines);
	depth--;
}

bool Asm::run(const Lines &lines) {
	for (size_t i = 0; i < lines.size(); i++) {
		lineno = lines[i].first;
		std::string s = trim(lines[i].second), op = first_word(s);
		if (s == ".end")
			return false;
		if (op != ".macro" && op != ".rept") {
			auto m = macros.find(op);
			if (m != macros.end())
				expand(m->second, trim(s.substr(op.size())));
			else
				statement(s);
			continue;
		}
		std::string head = trim(s.substr(op.size()));
		Lines body;
		int nest = 1;
		for (i++; i < lines.size(); i++) {
			std::string w = first_word(lines[i].second);
			if (w == ".macro" || w == ".rept")
				nest++;
			else if ((w == ".endm" || w == ".endr") && !--nest)
				break;
			body.push_back(lines[i]);
		}
		if (i == lines.size())
			fatal(op + " without its end");
		if (op == ".rept") {
			int64_t n;
			if (!constant(parse_expr(*this, head), n))
				fatal(".rept: constant expected");
			while (n-- > 0)
				if (!run(body))
					return false;
			continue;
		}
		size_t e = head.find_first_of(" \t,");
		std::string name = head.substr(0, e);
		Macro m;
		std::istringstream in(e == std::string::npos ? "" : head.substr(e));
		std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		for (char &c : all)
			if (c == ',')
				c = ' ';
		std::istringstream words(all);
		for (std::string w; words >> w;) {
			size_t eq = w.find('=');
			std::string p = w.substr(0, eq);
			p = p.substr(0, p.find(':'));
			m.params.push_back({p, eq == std::string::npos ? "" : w.substr(eq + 1)});
		}
		for (auto &l : body)
			m.body.push_back(l.second);
		macros[name] = m;
	}
	return true;
}

void Asm::statement(const std::string &stmt) {
	std::string s = trim(stmt);
	// labels
	for (;;) {
		if (s.empty())
			return;
		size_t i = 0;
		std::string label;
		if (s[0] == '"') {
			Cursor c(s);
			label = parse_string(c);
			i = c.p - s.c_str();
		} else {
			while (i < s.size() && name_char(s[i]))
				i++;
			label = s.substr(0, i);
		}
		size_t j = i;
		while (j < s.size() && (s[j] == ' ' || s[j] == '\t'))
			j++;
		if (!i || j >= s.size() || s[j] != ':') {
			if (i && j < s.size() && s[j] == '=' && (j + 1 >= s.size() || s[j + 1] != '=')) {
				directive(".set", label + "," + s.substr(j + 1));
				return;
			}
			break;
		}
		if (isdigit((unsigned char)label[0])) {
			int n = atoi(label.c_str());
			label = local_name(n, ++local_counts[n]);
		}
		Sym *l = sym(label);
		if (l->sec || l->equ)
			fatal("symbol " + label + " is already defined");
		define(l);
		s = trim(s.substr(j + 1));
	}
	size_t i = 0;
	while (i < s.size() && s[i] != ' ' && s[i] != '\t')
		i++;
	std::string op = s.substr(0, i), args = trim(s.substr(i));
	for (char &c : op)
		c = (char)tolower((unsigned char)c);
	if (op[0] == '.')
		directive(op, args);
	else
		instruction(op, args);
}

// The source without comments, one statement per entry, with line numbers.
static Asm::Lines statements(const std::string &src) {
	Asm::Lines out;
	std::string cur;
	int line = 1, start = 1;
	for (size_t i = 0; i < src.size(); i++) {
		char c = src[i];
		if (c == '"') {
			cur += c;
			for (i++; i < src.size() && src[i] != '"' && src[i] != '\n'; i++) {
				if (src[i] == '\\' && i + 1 < src.size())
					cur += src[i++];
				cur += src[i];
			}
			if (i < src.size() && src[i] == '"')
				cur += '"';
			else
				i--;
		} else if (c == '#' || (c == '/' && i + 1 < src.size() && src[i + 1] == '/')) {
			while (i + 1 < src.size() && src[i + 1] != '\n')
				i++;
		} else if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
			for (i += 2; i < src.size() && !(src[i] == '*' && i + 1 < src.size() && src[i + 1] == '/'); i++)
				if (src[i] == '\n')
					line++;
			i++;
			cur += ' ';
		} else if (c == '\n' || c == ';') {
			out.push_back({start, cur});
			cur.clear();
			if (c == '\n')
				line++;
			start = line;
		} else
			cur += c;
	}
	out.push_back({start, cur});
	return out;
}

int main(int argc, char **argv) {
	std::string in, out = "a.out";
	Asm as;
	g_as = &as;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "-o" && i + 1 < argc)
			out = argv[++i];
		else if (a.compare(0, 6, "-mcpu=") == 0 || a.compare(0, 7, "-march=") == 0) {
			std::string cpu = a.substr(a.find('=') + 1);
			if (cpu != "ck803" && cpu != "ck803e" && cpu != "ck803f" && cpu != "ck803ef")
				fatal("only ck803, ck803e, ck803f and ck803ef are supported");
			as.dsp = cpu.find('e', 5) != std::string::npos;
			as.fpu = cpu.find('f', 5) != std::string::npos;
		} else if (a.compare(0, 12, "-mfloat-abi=") == 0) {
			std::string abi = a.substr(12);
			as.float_abi = abi == "soft" ? 1 : abi == "softfp" ? 2 : abi == "hard" ? 3 : 0;
			if (!as.float_abi)
				fatal("unknown float ABI " + abi);
		} else if (a == "-mhard-float")
			continue; // changes nothing for these CPUs
		 else if (a.compare(0, 9, "--gdwarf-") == 0)
			as.dwarf_version = atoi(a.c_str() + 9);
		else if (a == "-mlittle-endian" || a == "-EL")
			continue;
		else if (a.size() > 1 && a[0] == '-')
			fatal("unknown option " + a);
		else if (in.empty())
			in = a;
		else
			fatal("one input file");
	}
	std::string src;
	if (in.empty() || in == "-") {
		std::ostringstream ss;
		std::vector<char> buf(1 << 16);
		size_t n;
		while ((n = fread(buf.data(), 1, buf.size(), stdin)) > 0)
			ss.write(buf.data(), (std::streamsize)n);
		src = ss.str();
	} else {
		std::ifstream f(in, std::ios::binary);
		if (!f)
			fatal("cannot open " + in);
		std::ostringstream ss;
		ss << f.rdbuf();
		src = ss.str();
		as.file = in;
	}
	as.text = as.section(".text", "", 1, 6, 0);
	as.data = as.section(".data", "", 1, 3, 0);
	as.bss = as.section(".bss", "", 8, 3, 0);
	as.cur = as.text;
	as.run(statements(src));
	as.finish();
	as.relax();
	as.line_finish();
	as.resolve();
	as.write(out);
	return 0;
}
