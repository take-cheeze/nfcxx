// .macro, .rept, .irp, .irpc and the conditionals: what GNU as's macro.c and cond.c do, without its alternate and MRI modes.
// Text goes through here as statements with the comments gone and each run of blanks one space.
#include "qbe-as.h"

#include <climits>
#include <cstring>

namespace {

bool blank(char c) { return c == ' ' || c == '\t'; }
bool separator(char c) { return blank(c) || c == ',' || c == '"' || c == ';' || c == ')' || c == '('; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c | 0x20) : c; }

size_t skip_blanks(std::string_view s, size_t i) {
	while (i < s.size() && blank(s[i]))
		i++;
	return i;
}

// The end of the argument before I and, after a comma or a blank, the start of the next.
size_t skip_comma(std::string_view s, size_t i) {
	size_t from = i;
	i = skip_blanks(s, i);
	if (i < s.size() && s[i] == ',')
		return skip_blanks(s, i + 1);
	// gas takes blanks next to an operator away before it looks for arguments
	if (i < s.size() && i > from && from && !(in_name(s[from - 1]) && in_name(s[i])) && s[from - 1] != '"' && s[i] != '"')
		refuse("blank next to an operator in a macro's arguments");
	return i;
}

std::string_view token(std::string_view s, size_t &i) {
	size_t from = i;
	if (i < s.size() && starts_name(s[i]))
		while (i < s.size() && in_name(s[i]))
			i++;
	return s.substr(from, i - from);
}

// An argument.
size_t any_string(std::string_view s, size_t i, std::string &out) {
	out.clear();
	i = skip_blanks(s, i);
	if (i >= s.size())
		return i;
	if (s[i] == '"') {
		while (i < s.size() && s[i] == '"') {
			bool escaped = false;
			for (i++; i < s.size(); i++) {
				escaped = s[i - 1] == '\\' && !escaped;
				if (s[i] == '"' && !escaped) {
					i++;
					if (i >= s.size() || s[i] != '"')
						break;
				}
				out += s[i];
			}
		}
		return i;
	}
	std::string open;
	while (i < s.size() && (!open.empty() || !blank(s[i])) && s[i] != ',') {
		char c = s[i];
		if (c == '"') {
			out += s[i++];
			while (i < s.size() && s[i] != '"')
				out += s[i++];
			if (i == s.size())
				return i;
		} else if (c == '(' || c == '[')
			open += c;
		else if ((c == ')' || c == ']') && !open.empty() && open.back() == (c == ')' ? '(' : '['))
			open.pop_back();
		out += c;
		i++;
	}
	return i;
}

// BODY with the arguments in the place of \NAME.
void substitute(std::string_view body, const std::vector<Macro::Formal> &formals, unsigned number, std::string &out) {
	bool quoted = false;
	size_t start = out.size();
	auto actual = [&](size_t i, char kind) {
		std::string_view t = token(body, i);
		bool closed = i < body.size() && body[i] == kind;
		i += closed;
		for (const Macro::Formal &f : formals)
			if (f.name == t) {
				const std::string &a = f.actual.empty() ? f.def : f.actual;
				if (quoted && f.kind == Macro::VARARG && a.find(' ') != a.npos)
					refuse("the blanks of a macro's arguments in a string");
				out += a;
				return i;
			}
		out += kind == '&' ? '&' : '\\';
		out += t;
		if (kind == '&' && closed)
			out += '&';
		return i;
	};
	for (size_t i = 0; i < body.size();) {
		char c = body[i];
		if (c == '&') {
			i = actual(i + 1, '&');
			continue;
		}
		if (c != '\\') {
			quoted ^= c == '"';
			out += c;
			i++;
			continue;
		}
		c = ++i < body.size() ? body[i] : 0;
		if (c == '(') {
			for (i++; i < body.size() && body[i] != ')'; i++)
				out += body[i];
			if (i++ >= body.size())
				refuse("missing ')'");
		} else if (c == '@') {
			i++;
			out += std::to_string(number);
		} else if (c == '&') {
			i++;
			out += "\\&";
		} else
			i = actual(i, '\'');
	}
	if (out.size() == start || out.back() != '\n')
		out += '\n';
}

} // namespace

// The rest of the statement; the cursor is then at what ends it.
std::string Asm::rest() {
	std::string s;
	bool gap = false;
	for (;;) {
		char c = *p;
		if (c == ' ' || c == '\t' || c == '\r' || (c == '/' && (p[1] == '*' || (p[1] == '/' && arch == Arch::ARM64)))) {
			ws();
			gap = true;
			continue;
		}
		if (!c || c == '\n' || c == ';' || (c == '#' && arch != Arch::ARM64))
			return s;
		if (gap && !s.empty())
			s += ' ';
		gap = false;
		if (c == '\'') // (gas makes a number of a character, or not, by what is around it)
			refuse("' not supported in a macro or a conditional");
		s += c;
		p++;
		if (c == '"')
			for (;;) {
				if (!*p || *p == '\n')
					refuse("unterminated string");
				s += *p++;
				if (p[-1] == '"')
					break;
				if (p[-1] == '\\' && *p && *p != '\n')
					s += *p++;
			}
	}
}

// The statements up to the END of what has begun.
std::string Asm::body(bool macro) {
	std::string out;
	rest(); // of the line that begins it
	for (int depth = 1;;) {
		if (!*p)
			refuse(macro ? "missing .endm" : "missing .endr");
		if (*p == '\n' && inputs.empty())
			line++;
		p++;
		while (*p == '#' && arch == Arch::ARM64) // a comment only here
			while (*p && *p != '\n')
				p++;
		std::string s = rest();
		size_t i = 0, from = 0;
		for (;;) { // labels
			size_t k = i;
			if (token(s, k).empty())
				break;
			k = skip_blanks(s, k);
			if (k >= s.size() || s[k] != ':') {
				i = from;
				break;
			}
			from = i = k + 1;
			i = skip_blanks(s, i);
		}
		i = skip_blanks(s, i);
		if (i < s.size() && s[i] == '.') {
			std::string d;
			for (size_t k = i; k < s.size() && in_name(s[k]); k++)
				d += lower(s[k]);
			if (macro ? d == ".macro" : d == ".rept" || d == ".rep" || d == ".irp" || d == ".irpc" || d == ".irep" || d == ".irepc")
				depth++;
			else if (d == (macro ? ".endm" : ".endr") && !--depth) {
				out.append(s, 0, from);
				return out;
			}
		}
		out += s;
		out += *p ? *p : '\n';
		if (out.size() > 1 << 24)
			refuse("macro too large");
	}
}

void Asm::enter(std::string text, bool macro) {
	if (inputs.size() >= 100)
		refuse("macros nested too deeply");
	if ((expanded += text.size()) > 1 << 28)
		refuse("macros expand to too much");
	names.push_back(std::move(text));
	inputs.push_back({p, conditionals.size(), macro});
	p = names.back().c_str();
}

void Asm::leave() {
	p = inputs.back().p;
	inputs.pop_back();
}

bool Asm::macro_call(std::string_view n) {
	std::string key(n);
	for (char &c : key)
		c = lower(c);
	auto it = macros.find(key);
	if (it == macros.end())
		return false;
	Macro &m = it->second;
	std::string s = rest(), text;
	for (Macro::Formal &f : m.formals)
		f.actual.clear();
	bool keyword = false;
	size_t next = 0;
	for (size_t i = skip_blanks(s, 0); i < s.size(); i = skip_comma(s, i)) {
		size_t scan = i;
		while (scan < s.size() && !separator(s[scan]) && s[scan] != '=')
			scan++;
		if (scan < s.size() && s[scan] == '=') {
			keyword = true;
			std::string_view t = token(s, i);
			if (i != scan)
				refuse("bad argument of macro " + m.name);
			Macro::Formal *f = nullptr;
			for (Macro::Formal &x : m.formals)
				if (x.name == t)
					f = &x;
			if (!f || !f->actual.empty())
				refuse("no parameter for an argument of macro " + m.name);
			i = any_string(s, i + 1, f->actual);
			continue;
		}
		if (keyword || next >= m.formals.size())
			refuse("wrong arguments of macro " + m.name);
		Macro::Formal &f = m.formals[next++];
		if (f.kind == Macro::VARARG) {
			f.actual = s.substr(i);
			break;
		}
		i = any_string(s, i, f.actual);
	}
	for (const Macro::Formal &f : m.formals)
		if (f.kind == Macro::REQUIRED && f.actual.empty())
			refuse("missing argument of macro " + m.name);
	substitute(m.body, m.formals, macro_number++, text);
	enter(std::move(text), true);
	return true;
}

namespace {

enum Dir { MACRO, PURGEM, EXITM, REPT, IRP, IRPC, IF, IFB, IFNB, IFC, IFNC, IFDEF, IFNDEF, ELSEIF, ELSE, ENDIF };
enum Test { NE, EQ, LT, LE, GE, GT };

const struct {
	const char *name;
	Dir d;
	Test t = NE;
} macro_dirs[] = {
	{".macro", MACRO}, {".purgem", PURGEM}, {".exitm", EXITM}, {".rept", REPT}, {".rep", REPT}, {".irp", IRP}, {".irpc", IRPC},
	{".if", IF}, {".ifne", IF}, {".ifeq", IF, EQ}, {".iflt", IF, LT}, {".ifle", IF, LE}, {".ifge", IF, GE}, {".ifgt", IF, GT},
	{".ifb", IFB}, {".ifnb", IFNB}, {".ifc", IFC}, {".ifnc", IFNC}, {".ifdef", IFDEF}, {".ifndef", IFNDEF}, {".ifnotdef", IFNDEF},
	{".elseif", ELSEIF}, {".else", ELSE}, {".endif", ENDIF},
};

} // namespace

// Skips a statement that a conditional leaves out. False: it is a conditional itself.
bool Asm::skip_statement(std::string_view n) {
	auto conditional = [](std::string_view d) {
		return d.substr(0, 3) == ".if" || d.substr(0, 4) == ".els" || d == ".endif" || d == ".endc";
	};
	if (conditional(n))
		return false;
	std::string s = rest();
	size_t colon = s.find(':');
	if (colon != s.npos && conditional(std::string_view(s).substr(skip_blanks(s, colon + 1), 6)))
		refuse("a label before a conditional");
	return true;
}

// False: no directive of these.
bool Asm::macro_directive(std::string_view d) {
	const auto *x = macro_dirs;
	for (; x != std::end(macro_dirs) && d != x->name;)
		x++;
	if (x == std::end(macro_dirs))
		return false;
	auto test = [&]() {
		int64_t v = constant();
		return x->t == NE ? v != 0 : x->t == EQ ? v == 0 : x->t == LT ? v < 0 : x->t == LE ? v <= 0 : x->t == GE ? v >= 0 : v > 0;
	};
	size_t outer = inputs.empty() ? 0 : inputs.back().conditionals;
	bool dead = skipping();
	switch (x->d) {
	case MACRO: {
		if (after_label)
			refuse(".macro after a label");
		const char *at = p;
		std::string s = rest();
		p = at;
		Macro m;
		size_t i = 0;
		m.name = token(s, i);
		for (char &c : m.name)
			c = lower(c);
		if (m.name.empty() || m.name[0] == '.' || (i < s.size() && !blank(s[i]) && s[i] != ','))
			refuse("macro name not supported");
		for (i = skip_comma(s, i); i < s.size();) {
			Macro::Formal f;
			f.name = token(s, i);
			if (f.name.empty())
				refuse("bad parameters of macro " + m.name);
			for (const Macro::Formal &o : m.formals)
				if (o.name == f.name)
					refuse("two parameters " + f.name);
			i = skip_blanks(s, i);
			if (i < s.size() && s[i] == ':') {
				i = skip_blanks(s, i + 1);
				std::string_view q = token(s, i);
				if (q != "req" && q != "vararg")
					refuse("bad parameters of macro " + m.name);
				f.kind = q == "req" ? Macro::REQUIRED : Macro::VARARG;
				i = skip_blanks(s, i);
			}
			if (i < s.size() && s[i] == '=') {
				if (f.kind == Macro::REQUIRED)
					refuse("a default for a required parameter");
				i = any_string(s, i + 1, f.def);
			}
			m.formals.push_back(f);
			if (f.kind == Macro::VARARG) {
				if (skip_blanks(s, i) < s.size())
					refuse("bad parameters of macro " + m.name);
				break;
			}
			i = skip_comma(s, i);
		}
		m.body = body(true);
		std::string key = m.name;
		if (!macros.emplace(key, std::move(m)).second)
			refuse("macro defined twice: " + key);
		break;
	}
	case PURGEM: {
		std::string n = rest();
		for (char &c : n)
			c = lower(c);
		if (!macros.erase(n))
			refuse("no macro " + n);
		break;
	}
	case EXITM:
		if (inputs.empty() || !inputs.back().macro)
			refuse(".exitm not directly in a macro");
		conditionals.resize(outer);
		leave();
		// what is left of the statement is the call's: nothing
		break;
	case REPT: {
		int64_t n = constant();
		if (n < 0 || !at_end())
			refuse(".rept form not supported");
		std::string b = body(false), text;
		if ((uint64_t)n * (b.size() + 1) > 1 << 28)
			refuse("macros expand to too much");
		for (; n; n--)
			text += b;
		enter(std::move(text), false);
		break;
	}
	case IRP:
	case IRPC: {
		const char *at = p;
		std::string s = rest(), text;
		p = at;
		size_t i = 0;
		std::vector<Macro::Formal> f(1);
		f[0].name = token(s, i);
		if (f[0].name.empty())
			refuse("parameter expected");
		std::string b = body(false);
		i = skip_comma(s, i);
		if (i >= s.size())
			substitute(b, f, macro_number, text);
		else if (x->d == IRP)
			while (i < s.size()) {
				i = any_string(s, i, f[0].actual);
				substitute(b, f, macro_number, text);
				i = skip_comma(s, i);
			}
		else
			for (; i < s.size(); i++) {
				if (!in_name(s[i]))
					refuse(".irpc of other than letters and digits");
				f[0].actual = s[i];
				substitute(b, f, macro_number, text);
			}
		enter(std::move(text), false);
		break;
	}
	case ELSEIF:
	case ELSE: {
		if (conditionals.size() <= outer || conditionals.back().other)
			refuse(std::string(d) + " without .if");
		Conditional &c = conditionals.back();
		c.dead |= !c.skip;
		c.skip = c.dead;
		if (x->d == ELSE)
			c.other = true;
		else if (c.skip)
			rest();
		else
			c.skip = !test();
		break;
	}
	case ENDIF:
		if (conditionals.size() <= outer)
			refuse(".endif without .if");
		conditionals.pop_back();
		break;
	default: {
		bool yes = false;
		if (dead)
			rest();
		else if (x->d == IF)
			yes = test();
		else if (x->d == IFDEF || x->d == IFNDEF) {
			std::string_view n = name();
			if (n.empty())
				refuse("symbol expected");
			auto it = symtab.find(n);
			yes = (it != symtab.end() && (it->second->sec || it->second->has_equ || it->second->common)) == (x->d == IFDEF);
		} else {
			std::string s = rest();
			if (x->d == IFB || x->d == IFNB)
				yes = s.empty() == (x->d == IFB);
			else {
				size_t comma = s.find(',');
				if (comma == s.npos)
					refuse("',' expected");
				std::string_view a(s.data(), comma), b(s.data() + skip_blanks(s, comma + 1));
				while (!a.empty() && blank(a.back()))
					a.remove_suffix(1);
				if (a.find(' ') != a.npos || b.find(' ') != b.npos)
					refuse("blanks in the strings of .ifc");
				yes = (a == b) == (x->d == IFC);
			}
		}
		conditionals.push_back({dead, !yes, false});
	}
	}
	return true;
}
