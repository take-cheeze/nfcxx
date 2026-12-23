// Windows x64 objects (COFF), as MinGW's GNU as writes them: the directives of their own, the unwind data (.seh_*) and the writer.
#include "qbe-as.h"

#include <climits>
#include <cstring>

namespace {

enum : uint32_t { CODE = 0x20, DATA = 0x40, NOBITS = 0x80, COMDAT = 0x1000, DISCARDABLE = 0x02000000, EXEC = 0x20000000, READ = 0x40000000, WRITE = 0x80000000 };
enum : uint32_t { REL_ADDR64 = 1, REL_ADDR32 = 2, REL_ADDR32NB = 3, REL_REL32 = 4, REL_SECREL = 11, REL_ADDR32S = 17 };

bool starts(const std::string &s, const char *p) { return s.compare(0, strlen(p), p) == 0; }

const char *const int_registers[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};

} // namespace

// The section of a name; FLAGS (as in ELF: 1 write, 2 allocate, 4 execute) are of a new one.
Section *Asm::coff_section(const std::string &n, uint64_t flags, bool nobits) {
	auto old = by_name.find(n);
	if (old != by_name.end())
		return old->second;
	Section *s = section(n, "", nobits ? 8 : 1, flags | 2, 0);
	s->align = starts(n, ".text") || starts(n, ".data") || starts(n, ".rdata") || n == ".bss" ? 16 : 4;
	return s;
}

void Asm::coff_section_directive() {
	ws();
	std::string n(*p == '"' ? name() : word());
	if (n.empty() || n.find_first_of("\"'()@") != n.npos)
		refuse("section name not supported: " + n);
	if (starts(n, ".debug") || starts(n, ".zdebug") || starts(n, ".gnu.linkonce") || starts(n, ".xdata") || starts(n, ".pdata") || starts(n, ".stab"))
		refuse("section not supported: " + n);
	uint64_t flags = 1;
	bool nobits = false, given = false;
	uint64_t align = 0;
	if (eat(',')) {
		std::string f = string();
		bool code = false, readonly = false, writable = false;
		for (char c : f)
			switch (c) {
			case 'a': break;
			case 'b': nobits = true; break;
			case 'd': readonly = false; break;
			case 'w': readonly = false, writable = true; break;
			case 'x': code = true; readonly |= !writable; break;
			case 'r': writable = false, readonly = true; break;
			default:
				if (c < '0' || c > '9')
					refuse("section flag not supported");
				align = (uint64_t)1 << (c - '0');
			}
		given = f.find_first_of("bdwxr") != f.npos;
		if (nobits && (code || readonly || f.find('d') != f.npos))
			refuse("section flags not supported: " + f);
		flags = (readonly ? 0 : 1) | (code ? 4 : 0);
	}
	auto old = by_name.find(n);
	if (given && old != by_name.end() && (old->second->flags != (flags | 2) || old->second->nobits() != nobits))
		refuse("section attributes changed: " + n);
	Section *s = coff_section(n, flags, nobits);
	if (align)
		s->align = align;
	change(s);
}

Section *Asm::seh_section(const char *base) { // .text$f has .xdata$f
	const std::string &t = seh.sec->name;
	size_t at = starts(t, ".text") ? 5 : t.find_first_of(".$", 1);
	std::string n = base + (at == t.npos ? "" : t.substr(at));
	Section *s = coff_section(n, 0, false);
	s->comdat = seh.sec->comdat;
	return s;
}

bool Asm::seh_directive(std::string_view d) {
	if (d.substr(0, 5) != ".seh_")
		return false;
	d.remove_prefix(5);
	enum { PUSH, ALLOC_LARGE, ALLOC_SMALL, SET_FRAME, SAVE, SAVE_FAR, SAVE_XMM = 8, SAVE_XMM_FAR, PUSH_FRAME };
	if (d == "proc") {
		if (seh.sec)
			refuse(".seh_proc in a .seh_proc");
		if (name().empty())
			refuse("symbol expected");
		if (!cur->exec())
			refuse(".seh_proc in a section that is not code");
		seh = Seh();
		seh.sec = cur;
		seh.start = mark();
		seh_section(".xdata");
		return true;
	}
	if (!seh.sec)
		refuse(".seh_" + std::string(d) + " outside of a .seh_proc");
	if (d == "handlerdata") {
		if (!seh.data) {
			parts.emplace_back();
			seh.data = &parts.back();
			seh.data->name = ".xdata";
			seh.data->flags = 2;
		}
		cur = seh.data;
		return true;
	}
	if (d == "code") {
		cur = seh.sec;
		return true;
	}
	if (d == "handler") {
		std::string_view n = name();
		if (n.empty())
			refuse("symbol expected");
		seh.handler = sym(n);
		seh.flags = 0;
		while (eat(',')) {
			expect('@');
			std::string_view f = word();
			if (f != "unwind" && f != "except")
				refuse(".seh_handler flag not supported");
			seh.flags |= f == "unwind" ? 2 : 1;
		}
		return true;
	}
	if (cur != seh.sec)
		refuse(".seh_" + std::string(d) + " in another section");
	if (d == "endproc") {
		seh_end();
		return true;
	}
	if (d == "endprologue") {
		if (seh.prologue)
			refuse("second .seh_endprologue");
		seh.prologue = mark();
		return true;
	}
	auto offset = [&](int64_t max) {
		int64_t v = constant();
		if (v < 0 || v > max)
			refuse("offset out of range");
		return (uint32_t)v;
	};
	auto reg = [&]() {
		eat('%');
		std::string_view n = name();
		for (int i = 0; i < 16; i++)
			if (n == int_registers[i])
				return i;
		refuse("register expected");
	};
	auto element = [&](int code, int info, uint32_t v = 0, int slots = 0) { seh.codes.push_back({mark(), v, (uint8_t)(info << 4 | code), (uint8_t)slots}); };
	if (d == "pushreg")
		element(PUSH, reg());
	else if (d == "stackalloc") {
		uint32_t n = offset(INT32_MAX);
		if (!n)
			return true;
		if (n % 8)
			refuse(".seh_stackalloc of a size that is not a multiple of 8");
		if (n <= 128)
			element(ALLOC_SMALL, (int)(n - 8) / 8);
		else if (n <= 0xffff * 8)
			element(ALLOC_LARGE, 0, n / 8, 1);
		else
			element(ALLOC_LARGE, 1, n, 2);
	} else if (d == "setframe") {
		int r = reg();
		expect(',');
		uint32_t n = offset(240);
		if (n % 16 || seh.frame || !r)
			refuse(".seh_setframe not supported");
		seh.frame = (uint8_t)(n | (uint32_t)r);
		element(SET_FRAME, 0);
	} else if (d == "savereg" || d == "savexmm") {
		const bool xmm = d == "savexmm";
		int r;
		if (xmm) {
			eat('%');
			std::string_view n = name();
			r = -1;
			for (int i = 0; i < 16; i++)
				if (n == "xmm" + std::to_string(i))
					r = i;
			if (r < 0)
				refuse("register expected");
		} else
			r = reg();
		expect(',');
		uint32_t n = offset(INT32_MAX), unit = xmm ? 16 : 8;
		if (n % unit == 0 && n / unit <= 0xffff)
			element(xmm ? SAVE_XMM : SAVE, r, n / unit, 1);
		else
			element(xmm ? SAVE_XMM_FAR : SAVE_FAR, r, n, 2);
	} else if (d == "pushframe") {
		bool code = false;
		if (!at_end()) {
			eat('@');
			if (name() != "code")
				refuse(".seh_pushframe not supported");
			code = true;
		}
		element(PUSH_FRAME, code);
	} else
		refuse("directive not supported: .seh_" + std::string(d));
	return true;
}

void Asm::seh_end() {
	Section *const code = cur;
	Sym *const end = mark();
	auto offset = [&](Sym *s) {
		if (s)
			data_value(Value{s, seh.start, 0}, 1);
		else
			byte(0);
	};
	auto rva = [&](Sym *s) { fixup(Value{s, nullptr, 0}, 4, R_RVA); };
	Section *const x = seh_section(".xdata");
	parts.emplace_back(); // the unwind information, and behind it what .seh_handlerdata has
	cur = &parts.back();
	cur->name = x->name;
	cur->flags = x->flags;
	align_frag(4, 0, 0);
	Sym *const info = mark();
	int slots = 0;
	for (const Seh::Code &c : seh.codes)
		slots += 1 + c.slots;
	if (slots > 255)
		refuse("too much unwind data");
	byte(1 | seh.flags << 3);
	offset(seh.prologue);
	byte(slots);
	byte(seh.frame);
	for (size_t i = seh.codes.size(); i--;) {
		const Seh::Code &c = seh.codes[i];
		offset(c.at);
		byte(c.op);
		emit(c.v, 2 * c.slots);
	}
	if (slots % 2)
		emit(0, 2);
	if (seh.flags)
		rva(seh.handler);
	joins.push_back({x, cur});
	if (seh.data)
		joins.push_back({x, seh.data});
	cur = seh_section(".pdata");
	rva(seh.start);
	rva(end);
	rva(info);
	cur = code;
	seh = Seh();
}

// The parts of the .xdata sections, in their places.
void Asm::join_parts() {
	if (seh.sec)
		refuse("missing .seh_endproc");
	if (joins.empty())
		return;
	struct Place {
		Section *to;
		uint64_t off;
		uint32_t frag;
	};
	std::unordered_map<Section *, Place> places;
	for (auto &j : joins) {
		Section &to = *j.first, &from = *j.second;
		const uint64_t off = to.data.size();
		const uint32_t frag = (uint32_t)to.frags.size();
		places[&from] = {&to, off, frag};
		to.data.insert(to.data.end(), from.data.begin(), from.data.end());
		for (Frag &f : from.frags) {
			f.off += off;
			to.frags.push_back(f);
		}
		for (Fixup &f : from.fixups) {
			f.off += off;
			f.frag += frag;
			to.fixups.push_back(f);
		}
		to.align = std::max(to.align, from.align);
	}
	for (Sym &s : syms) {
		auto at = places.find(s.sec);
		if (at == places.end())
			continue;
		s.sec = at->second.to;
		s.off += at->second.off;
		s.frag += at->second.frag;
	}
}

// False: not one of its own, but one of all formats.
bool Asm::coff_directive(std::string_view d) {
	auto symbol = [&]() {
		std::string_view n = name();
		if (n.empty())
			refuse("symbol expected");
		return sym(n);
	};
	if (seh_directive(d))
		return true;
	if (defining && d != ".scl" && d != ".type" && d != ".endef")
		refuse("directive in a .def not supported: " + std::string(d));
	if (d == ".section")
		coff_section_directive();
	else if (d == ".def") {
		defining = symbol();
	} else if (d == ".scl" || d == ".type") {
		int64_t v = constant();
		if (!defining)
			refuse(std::string(d) + " outside of a .def");
		if (d == ".type") {
			if (v < 0 || v > 0xffff)
				refuse("value does not fit");
			defining->coff_type = (uint16_t)v;
		} else {
			if (v != 2 && v != 3)
				refuse("storage class not supported");
			defining->coff_class = (uint8_t)v;
		}
	} else if (d == ".endef") {
		if (!defining || !defining->coff_class)
			refuse(".endef without a .def and .scl");
		defining = nullptr;
	} else if (d == ".linkonce") {
		std::string_view k = word();
		cur->comdat = k.empty() || k == "discard" ? 2 : k == "one_only" ? 1 : k == "same_size" ? 3 : k == "same_contents" ? 4 : 0;
		if (!cur->comdat)
			refuse(".linkonce kind not supported");
	} else if (d == ".comm") {
		Sym *s = symbol();
		expect(',');
		int64_t n = constant(), a = 0;
		if (eat(','))
			a = constant();
		if (n <= 0 || n > INT32_MAX || a < 0 || a > 15)
			refuse("bad .comm");
		if (s->sec || s->has_equ || s->common)
			refuse("symbol defined twice: " + std::string(s->name));
		s->common = true;
		s->common_size = (uint64_t)n;
		if (a) {
			std::string t = " -aligncomm:\"" + std::string(s->name) + "\"," + std::to_string(a);
			Section *x = coff_section(".drectve", 1, false);
			x->data.insert(x->data.end(), t.begin(), t.end());
		}
	} else if (d == ".lcomm") {
		Sym *s = symbol();
		expect(',');
		int64_t n = constant(), a;
		a = eat(',') ? constant() : n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1;
		if (n <= 0 || n > INT32_MAX || a <= 0 || a > 8192 || (a & (a - 1)))
			refuse("bad .lcomm");
		if (s->sec || s->has_equ || s->common)
			refuse("symbol defined twice: " + std::string(s->name));
		s->sec = bss;
		s->off = 0;
		s->frag = UINT32_MAX - (uint32_t)local_commons.size();
		local_commons.push_back({s, nullptr, (uint64_t)n, (uint64_t)a});
	} else if (d == ".ident") {
		std::string t = string();
		Section *x = coff_section(".rdata$zzz", 0, false);
		x->data.insert(x->data.end(), t.begin(), t.end());
		x->data.push_back(0);
	} else if (d == ".file") {
		ws();
		if (*p != '"' || !file_syms.empty())
			refuse(".file form not supported");
		names.push_back(string());
		file_syms.push_back(names.back());
	} else if (d == ".secrel32" || d == ".rva") {
		do {
			Value v = expr();
			if (!v.add || v.sub)
				refuse("symbol expected");
			fixup(v, 4, d == ".rva" ? R_RVA : R_SECREL);
		} while (eat(','));
	} else {
		for (const char *n : {".size", ".weak", ".hidden", ".protected", ".internal", ".local", ".pushsection", ".popsection", ".previous", ".loc"})
			if (d == n)
				refuse("directive not supported: " + std::string(d));
		return false;
	}
	return true;
}

// The field of S at AT, whose value is not known here.
void Asm::coff_reloc(Section &s, uint64_t at, Value v, int size, uint8_t type) {
	Sym *t = v.add;
	uint32_t r;
	switch (type) {
	case R_64: r = REL_ADDR64; break;
	case R_32: r = REL_ADDR32; break;
	case R_32S: r = REL_ADDR32S; break;
	case R_RVA: r = REL_ADDR32NB; break;
	case R_SECREL: r = REL_SECREL; break;
	case R_PC32: case R_BRANCH: case R_CALL:
		r = REL_REL32;
		v.c += 4; // from the end of the field
		break;
	default: refuse("relocation not supported");
	}
	if (size == 4 && (v.c < INT32_MIN || v.c > INT32_MAX))
		refuse("value does not fit");
	if (t->sec && !t->section_sym && (t->sec == &s || !t->sec->comdat || t->temp())) {
		v.c += (int64_t)addr(t);
		t = t->sec->sym;
	}
	if (t->sec && !t->section_sym && addr(t))
		refuse("reference to the inside of a COMDAT section"); // (GNU as adds the offset twice)
	t->in_reloc = true;
	for (int i = 0; i < size; i++)
		s.out[at + (uint64_t)i] = (uint8_t)((uint64_t)v.c >> (8 * i));
	s.relocs.push_back({at, r, t, 0});
}

std::string Asm::write_coff() {
	line = 0;
	std::string out, strings(4, '\0');
	auto le = [](std::string &o, uint64_t v, int n) {
		for (int i = 0; i < n; i++)
			o += (char)(v >> (8 * i));
	};
	auto text = [&](std::string_view n) {
		uint32_t at = (uint32_t)strings.size();
		strings.append(n);
		strings += '\0';
		return at;
	};
	if (sections.size() > 0x7fff)
		refuse("too many sections");
	int count = 0;
	bool relocs = false;
	std::vector<std::vector<Sym *>> leader(sections.size() + 1);
	for (Section &s : sections) {
		s.index = ++count;
		relocs |= !s.relocs.empty();
		if (s.relocs.size() > 0xffff)
			refuse("too many relocations in " + s.name);
	}

	// the symbols: a COMDAT section's, and behind it the one it is of; the others that are defined; what is undefined
	std::string table;
	int n = 0;
	auto put = [&](std::string_view name, uint32_t value, int section, int type, int cls, int aux) {
		if (name.size() <= 8) {
			table.append(name);
			table.append(8 - name.size(), '\0');
		} else {
			le(table, 0, 4);
			le(table, text(name), 4);
		}
		le(table, value, 4);
		le(table, (uint64_t)(int64_t)section, 2);
		le(table, (uint64_t)type, 2);
		table += (char)cls;
		table += (char)aux;
		n += 1 + aux;
		return n - 1 - aux;
	};
	std::string_view file = file_syms.empty() ? std::string_view("fake") : file_syms[0];
	if (file.size() > 18)
		refuse("a .file name that long");
	put(".file", 0, -2, 0, 103, 1);
	table.append(file);
	table.append(18 - file.size(), '\0');

	auto place = [&](Sym &s) {
		const bool defined = s.sec || s.abs;
		if (s.index)
			return;
		if (s.common)
			s.index = put(s.name, (uint32_t)s.common_size, 0, s.coff_type, 2, 0);
		else if (!defined)
			s.index = put(s.name, 0, 0, s.coff_type, s.coff_class ? s.coff_class : 2, 0);
		else {
			const uint64_t v = s.abs ? (uint64_t)s.equ.c : addr(&s);
			if (v > UINT32_MAX)
				refuse("value does not fit");
			const int cls = s.global ? 2 : s.coff_class ? s.coff_class : s.sec == this->text ? 6 : 3;
			s.index = put(s.name, (uint32_t)v, s.abs ? -1 : s.sec->index, s.coff_type, cls, 0);
		}
	};
	for (Section &s : sections) {
		const uint64_t size = s.size();
		if (size > INT32_MAX)
			refuse("a section is too large");
		if (!size && &s != this->text && &s != data && &s != bss) {
			if (s.comdat)
				refuse("an empty COMDAT section: " + s.name);
			if (s.sym->in_reloc)
				s.sym->index = put(s.name, 0, s.index, 0, 3, 0);
			continue;
		}
		s.sym->index = put(s.name, 0, s.index, 0, 3, 1);
		le(table, size, 4);
		le(table, s.relocs.size(), 2);
		le(table, 0, 2);
		le(table, 0, 4);
		le(table, 0, 2);
		table += (char)s.comdat;
		table.append(3, '\0');
		size_t dollar = s.name.find('$');
		if (s.comdat && dollar != s.name.npos) {
			auto k = symtab.find(std::string_view(s.name).substr(dollar + 1));
			if (k != symtab.end() && k->second->sec == &s)
				place(*k->second);
		}
	}
	for (int undefined = 0; undefined < 2; undefined++)
		for (Sym &s : syms) {
			if (s.section_sym || s.name.empty())
				continue;
			const bool defined = s.sec || s.abs;
			if (defined == (undefined == 1) || (s.temp() && defined))
				continue;
			if (!defined && (s.has_equ || (s.temp() && !s.common)))
				refuse("symbol not defined: " + std::string(s.name));
			place(s);
		}

	const size_t headers = 20 + 40 * sections.size();
	std::string heads, body;
	for (Section &s : sections) {
		const uint64_t size = s.size(), full = (size + s.align - 1) & ~(s.align - 1);
		if (s.align > 8192)
			refuse("alignment too large");
		if (s.name.size() <= 8) {
			heads.append(s.name);
			heads.append(8 - s.name.size(), '\0');
		} else {
			std::string at = "/" + std::to_string(this->text ? text(s.name) : 0);
			if (at.size() > 8)
				refuse("too many names");
			heads.append(at);
			heads.append(8 - at.size(), '\0');
		}
		le(heads, 0, 8);
		le(heads, full, 4);
		if (s.nobits() || !full)
			le(heads, 0, 4);
		else {
			le(heads, headers + body.size(), 4);
			body.append((const char *)s.out.data(), s.out.size());
			body.append(full - size, s.exec() ? '\x90' : '\0');
		}
		le(heads, s.relocs.empty() ? 0 : headers + body.size(), 4);
		for (const Reloc &x : s.relocs) {
			le(body, x.off, 4);
			le(body, (uint64_t)x.sym->index, 4);
			le(body, x.type, 2);
		}
		le(heads, 0, 4);
		le(heads, s.relocs.size(), 2);
		le(heads, 0, 2);
		uint32_t f = s.exec() ? CODE | EXEC | READ : s.nobits() ? NOBITS | READ : DATA | READ;
		if (s.flags & 1)
			f |= WRITE;
		if (s.comdat)
			f |= COMDAT;
		le(heads, f | (uint32_t)(__builtin_ctzll(s.align) + 1) << 20, 4);
	}
	le(out, 0x8664, 2);
	le(out, sections.size(), 2);
	le(out, 0, 4);
	le(out, headers + body.size(), 4);
	le(out, (uint64_t)n, 4);
	le(out, 0, 2);
	le(out, relocs ? 4 : 5, 2);
	if (headers + body.size() + table.size() > INT32_MAX)
		refuse("the object is too large");
	out += heads;
	out += body;
	out += table;
	for (int i = 0; i < 4; i++)
		strings[(size_t)i] = (char)(strings.size() >> (8 * i));
	out += strings;
	return out;
}
