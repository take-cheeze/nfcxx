// x86-64 and i386 instructions in AT&T syntax (their encodings: x86-encode.h).
#include "qbe-as.h"
#include "x86-avx512.h"

#include <climits>
#include <cstring>

using namespace qbeas::x86;

namespace {

struct TextEncoder : Encoder<Asm> {
	using Encoder::Encoder;
	bool evex = false; // an operand is only of EVEX
	int rounding = -1;

	void decorations(Op &o) { // {%k1}{z}, {1to8}
		for (as.ws(); *as.p == '{'; as.ws()) {
			as.p++;
			as.ws();
			if (*as.p == '%') {
				Op k = reg_operand();
				if (k.cls != MASK || !k.num || o.mask)
					refuse("mask register expected");
				o.mask = k.num;
			} else {
				std::string_view w = as.word();
				if (!w.empty() && w.back() == '}') {
					w.remove_suffix(1);
					as.p--;
				}
				if (w == "z" && !o.zero)
					o.zero = true;
				else if ((w == "1to2" || w == "1to4" || w == "1to8" || w == "1to16") && o.mem() && !o.broadcast)
					o.broadcast = (uint8_t)(w.size() == 5 ? 16 : w[3] - '0');
				else
					refuse("operand not supported: {" + std::string(w));
			}
			as.expect('}');
			evex = true;
		}
		if (o.zero && !o.mask)
			refuse("{z} without a mask");
	}

	Op reg_operand() {
		as.p++; // %
		const char *q = as.p;
		while ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9'))
			q++;
		std::string_view r(as.p, (size_t)(q - as.p));
		as.p = q;
		Op o;
		if (r.size() == 2 && r[1] == 's' && *as.p == ':' && (r[0] == 'e' || r[0] == 'c' || r[0] == 'f' || r[0] == 'g')) {
			as.p++;
			o = mem_operand();
			if (o.seg)
				refuse("two segments");
			o.seg = r[0] == 'e' ? 0x26 : r[0] == 'c' ? 0x2e : r[0] == 'f' ? 0x64 : 0x65;
			return o;
		}
		if (!lookup(r, o)) {
			if (r == "st") {
				o.cls = ST;
				if (*as.p == '(') {
					if (as.p[1] < '0' || as.p[1] > '7' || as.p[2] != ')')
						refuse("bad register");
					o.num = (uint8_t)(as.p[1] - '0');
					as.p += 3;
				}
				return o;
			}
			refuse("register not supported: %" + std::string(r));
		}
		if (o.cls == ZMM || o.cls == MASK || (o.num > 15 && o.cls != ST))
			evex = true;
		if (i386 && (o.cls == R64 || o.num > 7 || (o.cls == R8 && o.num > 3 && !o.high)))
			refuse("register not supported on i386: %" + std::string(r));
		return o;
	}

	static int legacy(char a, char b) {
		switch (a << 8 | b) {
		case 'a' << 8 | 'x': return 0;
		case 'c' << 8 | 'x': return 1;
		case 'd' << 8 | 'x': return 2;
		case 'b' << 8 | 'x': return 3;
		case 's' << 8 | 'p': return 4;
		case 'b' << 8 | 'p': return 5;
		case 's' << 8 | 'i': return 6;
		case 'd' << 8 | 'i': return 7;
		}
		return -1;
	}

	static bool lookup(std::string_view r, Op &o) {
		size_t k = r.size();
		if (k < 2 || k > 5)
			return false;
		if (k == 3 && (r[0] == 'r' || r[0] == 'e') && r[1] > '9') {
			const int i = legacy(r[1], r[2]); // (no 3-letter byte register starts with r or e)
			o.cls = r[0] == 'r' ? R64 : R32;
			o.num = (uint8_t)i;
			return i >= 0;
		}
		auto num = [](std::string_view s, uint8_t &v) {
			if (s.size() == 1 && s[0] >= '0' && s[0] <= '9')
				v = (uint8_t)(s[0] - '0');
			else if (s.size() == 2 && s[0] == '1' && s[1] >= '0' && s[1] <= '5')
				v = (uint8_t)(10 + s[1] - '0');
			else
				return false;
			return true;
		};
		if (r[0] == 'x' || r[0] == 'y' || r[0] == 'z') {
			o.cls = r[0] == 'x' ? XMM : r[0] == 'y' ? YMM : ZMM;
			if (k < 4 || r[1] != 'm' || r[2] != 'm')
				return false;
			if (k == 5 && r[3] >= '1' && r[3] <= '3' && r[4] >= '0' && r[4] <= '9') {
				o.num = (uint8_t)((r[3] - '0') * 10 + r[4] - '0');
				return o.num < 32;
			}
			return k == 4 && num(r.substr(3), o.num);
		}
		if (r[0] == 'k' && k == 2 && r[1] >= '0' && r[1] <= '7') {
			o.cls = MASK;
			o.num = (uint8_t)(r[1] - '0');
			return true;
		}
		if (r[0] == 'r' && r[1] >= '0' && r[1] <= '9') {
			char c = r[k - 1];
			o.cls = c == 'd' ? R32 : c == 'w' ? R16 : c == 'b' ? R8 : R64;
			return num(r.substr(1, k - 1 - (o.cls != R64)), o.num) && o.num >= 8;
		}
		static const char names[8][3] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
		if (k == 2) {
			for (int i = 0; i < 8; i++)
				if (r[0] == names[i][0] && r[1] == names[i][1]) {
					o.cls = R16;
					o.num = (uint8_t)i;
					return true;
				}
			static const char segments[] = "ecsdfg";
			if (const char *s = r[1] == 's' ? strchr(segments, r[0]) : nullptr) {
				o.cls = SREG;
				o.num = (uint8_t)(s - segments);
				return true;
			}
			for (int i = 0; i < 4; i++)
				if (r[0] == names[i][0] && (r[1] == 'l' || r[1] == 'h')) {
					o.cls = R8;
					o.high = r[1] == 'h';
					o.num = (uint8_t)(i + (o.high ? 4 : 0));
					return true;
				}
			return false;
		}
		if (k == 3 && r[0] == 'c' && r[1] == 'r' && r[2] >= '0' && r[2] <= '8') {
			o.cls = CREG;
			o.num = (uint8_t)(r[2] - '0');
			return true;
		}
		if (k == 3 && r[2] == 'l')
			for (int i = 4; i < 8; i++)
				if (r[0] == names[i][0] && r[1] == names[i][1]) {
					o.cls = R8;
					o.num = (uint8_t)i;
					return true;
				}
		return false;
	}

	Op mem_operand() {
		Op o;
		o.kind = Op::Mem;
		as.ws();
		bool paren = false;
		if (*as.p == '(') { // a base or an index, or a parenthesized expression
			const char *q = as.p + 1;
			while (*q == ' ' || *q == '\t')
				q++;
			paren = *q == '%' || *q == ',';
		}
		if (!paren) {
			o.v = as.expr(&o.rel);
			o.disp = true;
			if (i386 && o.v.constant() && o.v.c > INT32_MAX && o.v.c <= (int64_t)UINT32_MAX)
				o.v.c = (int32_t)o.v.c;
		}
		if (!as.eat('('))
			return o;
		as.ws();
		auto address_reg = [&]() {
			as.ws();
			if (*as.p != '%')
				refuse("register expected");
			if (!i386 && !strncmp(as.p, "%rip", 4)) {
				as.p += 4;
				o.rip = true;
				return (int8_t)-1;
			}
			Op r = reg_operand();
			if (r.cls != address)
				refuse("address register not supported");
			return (int8_t)r.num;
		};
		if (*as.p != ',' && *as.p != ')')
			o.base = address_reg();
		if (as.eat(',')) {
			as.ws();
			if (*as.p == '%' && (as.p[1] == 'x' || as.p[1] == 'y') && as.p[2] == 'm') { // a vector of places: vpgatherdd (encode)
				const Op r = reg_operand();
				if (r.cls != XMM && r.cls != YMM)
					refuse("address register not supported");
				o.index = (int8_t)r.num;
				o.vindex = r.cls;
			} else
				o.index = address_reg();
			if (o.rip || (o.index == 4 && !o.vindex))
				refuse("bad index register");
			if (as.eat(',')) {
				int64_t s = as.constant();
				o.scale = s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : s == 8 ? 3 : 9;
				if (o.scale == 9)
					refuse("bad scale");
			}
		}
		if (!o.rip && o.base < 0 && o.index < 0)
			refuse("empty address");
		as.expect(')');
		return o;
	}

	void operands() {
		if (as.at_end())
			return;
		do {
			if (n == 5)
				refuse("too many operands");
			as.ws();
			bool star = as.eat('*');
			as.ws();
			Op &o = ops[n];
			if (*as.p == '{') {
				if (n > 1 || (n == 1 && !ops[0].imm()) || rounding >= 0 || star)
					refuse("operand not supported");
				as.p++;
				static const char *names[] = {"rn-sae}", "rd-sae}", "ru-sae}", "rz-sae}", "sae}"};
				for (int k = 0; k < 5; k++)
					if (!strncmp(as.p, names[k], strlen(names[k]))) {
						rounding = k;
						as.p += strlen(names[k]);
						break;
					}
				if (rounding < 0)
					refuse("operand not supported");
				evex = true;
				continue;
			}
			if (*as.p == '$') {
				as.p++;
				o = Op();
				o.kind = Op::Imm;
				o.v = as.expr(&o.rel);
			} else if (*as.p == '%')
				o = reg_operand();
			else
				o = mem_operand();
			o.star = star;
			if (o.kind != Op::Imm)
				decorations(o);
			n++;
		} while (as.eat(','));
		for (int k = 0; k < n; k++)
			if (ops[k].vindex && name != "vpgatherdd")
				refuse("address register not supported");
	}
};

} // namespace

// a jump or call to the symbol of V
void Asm::branch(uint8_t op, bool call, int cc, Value v, uint8_t rel) {
	branched.calls++;
	branched.at = cur->data.size();
	branched.op = op, branched.call = call, branched.cc = cc, branched.rel = rel, branched.v = v;
	branch_to(op, call, cc, v, rel);
	branched.end = cur->data.size();
}

void Asm::branch_to(uint8_t op, bool call, int cc, Value v, uint8_t rel) {
	if (!call && !rel) {
		Frag f;
		f.kind = cc >= 0 ? Frag::Jcc : Frag::Jmp;
		f.cc = (uint8_t)(cc >= 0 ? cc : 0);
		f.v = v;
		f.line = line;
		f.code16 = small;
		f.off = cur->here();
		cur->frags.push_back(f);
		return;
	}
	if (small) {
		if (!call || rel)
			refuse("@plt in 16-bit code");
		byte(0x66);
	}
	if (cc >= 0) {
		byte(0x0f);
		byte(0x80 + cc);
	} else
		byte(op);
	// gas chooses by what it knows of the symbol at this point
	const Sym *s = v.add;
	const Sym *d = s;
	for (int k = 0; d->has_equ && d->equ.add && k < 100; k++)
		d = d->equ.add;
	bool defined = d->sec || d->has_equ || d->common;
	if (format == Format::MACHO) {
		v.c -= 4;
		return fixup(v, 4, R_CALL, true);
	}
	if (elf32()) {
		if (rel && defined)
			refuse("@plt of a symbol defined here");
		v.c -= 4;
		return fixup(v, 4, rel ? R_PLT32 : R_PC32, true);
	}
	bool plt = rel || (!v.c && (s->weak || !defined || s->global || s->common));
	v.c -= 4;
	fixup(v, 4, plt ? R_CALL : R_PC32, true);
}

void Asm::instruction(std::string_view name) {
	if (cur->nobits())
		refuse("code in a section with no contents");
	if (format == Format::MACHO) {
		if (!cur->exec())
			refuse("code in a section that is not code");
		cur->macho |= 0x400;
	}
	line_insn();
	cur->after_data = false;
	if (*p == ' ' && starts_name(p[1]) && (p[1] < '0' || p[1] > '9') && name.size() <= 8 && !small && inputs.empty() && name.data() + name.size() == p) {
		const char *b = p + 1, *e = b;
		while (in_name(*e))
			e++;
		uint64_t key = 0;
		memcpy(&key, name.data(), name.size());
		Jump &j = jumps[(key * 0x9e3779b97f4a7c15ull) >> 58];
		if (*e == '\n' && !(e - b == 1 && *b == '.') && (j.key != key || j.known != 2)) {
			if (j.key == key) {
				p = e;
				Value v;
				v.add = sym({b, (size_t)(e - b)});
				return branch(j.op, j.call, j.cc, v, 0);
			}
			const size_t at = cur->data.size(), fixups = cur->fixups.size(), frags = cur->frags.size();
			branched.calls = 0;
			encode(name);
			const bool is = branched.calls == 1 && branched.at == at && branched.end == cur->data.size() && !branched.rel && !branched.v.sub && !branched.v.c &&
			                branched.v.add && branched.v.add->name == std::string_view(b, (size_t)(e - b)) && p == e &&
			                cur->fixups.size() + cur->frags.size() == fixups + frags + 1;
			j.key = key, j.known = is ? 1 : 2, j.op = branched.op, j.call = branched.call, j.cc = (int8_t)branched.cc;
			return;
		}
	}
	// The line as a key, when it is plain: the name and what follows it in the source, with no comment, string or second statement.
	const char *q = p;
	bool plain = inputs.empty() && name.data() + name.size() == p;
	uint64_t h = small ? 0x9e3779b97f4a7c15ull : 0xcbf29ce484222325ull;
	if (plain) {
		static const struct Other {
			bool is[256] = {};
			constexpr Other() { is[0] = is[(int)'\n'] = is[(int)';'] = is[(int)'#'] = is[(int)'"'] = is[(int)'/'] = is[(int)'\r'] = is[(int)'\\'] = true; }
		} other;
		while (!other.is[(unsigned char)*q])
			q++;
		plain = *q == '\n' || !*q;
	}
	if (!plain)
		return encode(name);
	const uint32_t length = (uint32_t)(q - name.data());
	{ // eight bytes at a time
		const char *b = name.data();
		size_t n = length;
		for (; n >= 8; b += 8, n -= 8) {
			uint64_t w;
			memcpy(&w, b, 8);
			h = (h ^ w) * 0x9fb21c651e98df25ull;
			h ^= h >> 32;
		}
		uint64_t w = 0;
		memcpy(&w, b, n);
		h = (h ^ w ^ n << 56) * 0x9fb21c651e98df25ull;
		h ^= h >> 29;
	}
	if (insns_at.empty())
		insns_at.assign(1024, 0);
	for (size_t k = h & (insns_at.size() - 1); insns_at[k]; k = (k + 1) & (insns_at.size() - 1)) {
		const KnownInsn &x = insns[insns_at[k] - 1];
		if (x.hash == h && x.length == length && !memcmp(&insns_text[x.text], name.data(), length)) {
			const uint8_t *b = (const uint8_t *)&insns_text[x.bytes];
			cur->data.insert(cur->data.end(), b, b + x.count);
			p = q;
			return;
		}
	}
	// What the bytes may depend on besides the text: symbols, the place, a prefix that waits for its instruction.
	Section *const sec = cur;
	const size_t at = cur->data.size(), fixups = cur->fixups.size(), frags = cur->frags.size(), relocs = cur->relocs.size(), nsyms = syms.size();
	const uint64_t looked = lookups;
	encode(name);
	while (*p == ' ' || *p == '\t')
		p++;
	if (p != q || cur != sec || cur->after_data || cur->fixups.size() != fixups || cur->frags.size() != frags || cur->relocs.size() != relocs || syms.size() != nsyms ||
	    lookups != looked || !inputs.empty() || cur->data.size() <= at || cur->data.size() - at > 64)
		return;
	const uint32_t count = (uint32_t)(cur->data.size() - at), text = (uint32_t)insns_text.size();
	insns_text.insert(insns_text.end(), name.data(), name.data() + length);
	insns_text.insert(insns_text.end(), (const char *)&cur->data[at], (const char *)&cur->data[at] + count);
	insns.push_back({h, text, length, text + length, count});
	// (the table may have changed meanwhile: a prefix's instruction is a line of its own)
	const bool grow = insns.size() * 2 > insns_at.size();
	if (grow)
		insns_at.assign(insns_at.size() * 4, 0);
	for (size_t i = grow ? 0 : insns.size() - 1; i < insns.size(); i++) {
		size_t j = insns[i].hash & (insns_at.size() - 1);
		while (insns_at[j])
			j = (j + 1) & (insns_at.size() - 1);
		insns_at[j] = (uint32_t)i + 1;
	}
}

void Asm::encode(std::string_view name) {
	TextEncoder e(*this, name);
	for (;;) {
		if (*p != ' ' && *p != '\t' && !at_end())
			refuse("instruction not supported: " + std::string(e.name) + *p);
		auto it = table().t.find(e.name);
		if (it == table().t.end()) {
			if (e.name == "rex.W" && format == Format::COFF) { // MinGW's tail calls, for the unwinder
				byte(0x48);
				const size_t at = cur->data.size();
				std::string_view n = this->name();
				if (n != "jmp" && n != "call")
					refuse("instruction not supported after rex.W: " + std::string(n));
				instruction(n);
				if (cur->data.size() == at || cur->data[at] != 0xff)
					refuse("operands not supported after rex.W");
				return;
			}
			if (e.name.substr(0, 3) == "cmp" && e.name.size() > 6) { // cmpltsd: cmpsd $1
				static const char *const predicates[] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};
				const std::string_view kind = e.name.substr(e.name.size() - 2), what = e.name.substr(3, e.name.size() - 5);
				for (int k = 0; k < 8; k++)
					if (what == predicates[k] && (kind == "ps" || kind == "pd" || kind == "ss" || kind == "sd")) {
						e.operands();
						if (e.n != 2)
							e.bad();
						e.ops[2] = e.ops[1];
						e.ops[1] = e.ops[0];
						e.ops[0] = imm(k);
						e.n = 3;
						names.push_back("cmp" + std::string(kind));
						return e.run(table().t.find(names.back())->second);
					}
			}
			if (e.name[0] != 'v' && e.name[0] != 'k')
				refuse("instruction not supported: " + std::string(e.name));
			e.operands();
			if (!vector_instruction(e, e.evex, e.rounding))
				refuse("instruction not supported: " + std::string(e.name));
			return;
		}
		const Insn &i = it->second;
		if (i.form == X_PREFIX) {
			if ((i.flags & ONLY64) && arch == Arch::I386)
				refuse("instruction not supported: " + std::string(e.name));
			if (at_end()) { // on its own
				if (e.lock || e.rep)
					refuse("two prefixes");
				byte(i.op);
				cur->after_data = true;
				return;
			}
			if (i.op == 0xf0 && !e.lock)
				e.lock = i.op;
			else if ((i.op == 0xf3 || i.op == 0xf2) && !e.rep)
				e.rep = i.op;
			else
				refuse("prefix not supported before an instruction: " + std::string(e.name));
			e.name = this->name();
			if (e.name.empty())
				refuse("instruction expected");
			continue;
		}
		e.operands();
		const bool half = i.form == X_VSSE && (i.flags & (UNARY | SCALAR)) == (UNARY | SCALAR); // the forms of ymm are in the other table
		if (e.n > 4 || e.evex || half || (e.n == 3 && i.form == X_VMOV) || (e.n == 2 && e.ops[0].gpr() && i.form == X_VBROADCAST) ||
		    (e.n == 2 && i.form == X_VMOVD && (e.ops[0].is(R64) || e.ops[1].is(R64)))) {
			if (!vector_instruction(e, e.evex || e.n > 4, e.rounding))
				e.bad();
			return;
		}
		e.run(i);
		return;
	}
}
