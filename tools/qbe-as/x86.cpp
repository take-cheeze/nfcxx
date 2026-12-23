// x86-64 and i386 instructions in AT&T syntax (their encodings: x86-encode.h).
#include "qbe-as.h"
#include "x86-encode.h"

#include <climits>
#include <cstring>

using namespace qbeas::x86;

namespace {

struct TextEncoder : Encoder<Asm> {
	using Encoder::Encoder;

	Op reg_operand() {
		as.p++; // %
		const char *q = as.p;
		while ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9'))
			q++;
		std::string_view r(as.p, (size_t)(q - as.p));
		as.p = q;
		Op o;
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
			if ((r == "fs" || r == "gs") && *as.p == ':') {
				as.p++;
				o = mem_operand();
				o.seg = r == "fs" ? 0x64 : 0x65;
				return o;
			}
			refuse("register not supported: %" + std::string(r));
		}
		if (i386 && (o.cls == R64 || o.num > 7 || (o.cls == R8 && o.num > 3 && !o.high)))
			refuse("register not supported on i386: %" + std::string(r));
		return o;
	}

	static bool lookup(std::string_view r, Op &o) {
		size_t k = r.size();
		if (k < 2 || k > 5)
			return false;
		auto num = [](std::string_view s, uint8_t &v) {
			if (s.size() == 1 && s[0] >= '0' && s[0] <= '9')
				v = (uint8_t)(s[0] - '0');
			else if (s.size() == 2 && s[0] == '1' && s[1] >= '0' && s[1] <= '5')
				v = (uint8_t)(10 + s[1] - '0');
			else
				return false;
			return true;
		};
		if (r[0] == 'x' || r[0] == 'y') {
			o.cls = r[0] == 'x' ? XMM : YMM;
			return k >= 4 && r[1] == 'm' && r[2] == 'm' && num(r.substr(3), o.num);
		}
		if (r[0] == 'r' && r[1] >= '0' && r[1] <= '9') {
			char c = r[k - 1];
			o.cls = c == 'd' ? R32 : c == 'w' ? R16 : c == 'b' ? R8 : R64;
			return num(r.substr(1, k - 1 - (o.cls != R64)), o.num) && o.num >= 8;
		}
		static const char names[8][3] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
		if (k == 3 && (r[0] == 'r' || r[0] == 'e')) {
			o.cls = r[0] == 'r' ? R64 : R32;
			for (int i = 0; i < 8; i++)
				if (r[1] == names[i][0] && r[2] == names[i][1]) {
					o.num = (uint8_t)i;
					return true;
				}
			// fall through: no 3-letter byte register starts with r or e
			return false;
		}
		if (k == 2) {
			for (int i = 0; i < 8; i++)
				if (r[0] == names[i][0] && r[1] == names[i][1]) {
					o.cls = R16;
					o.num = (uint8_t)i;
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
			o.index = address_reg();
			if (o.rip || o.index == 4)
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
			if (n == 4)
				refuse("too many operands");
			as.ws();
			bool star = as.eat('*');
			as.ws();
			Op &o = ops[n];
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
			n++;
		} while (as.eat(','));
	}
};

} // namespace

// a jump or call to the symbol of V
void Asm::branch(uint8_t op, bool call, int cc, Value v, uint8_t rel) {
	if (!call && !rel) {
		Frag f;
		f.kind = cc >= 0 ? Frag::Jcc : Frag::Jmp;
		f.cc = (uint8_t)(cc >= 0 ? cc : 0);
		f.v = v;
		f.line = line;
		f.off = cur->here();
		cur->frags.push_back(f);
		return;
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
	line_insn();
	cur->after_data = false;
	TextEncoder e(*this, name);
	for (;;) {
		if (*p != ' ' && *p != '\t' && !at_end())
			refuse("instruction not supported: " + std::string(e.name) + *p);
		auto it = table().t.find(e.name);
		if (it == table().t.end())
			refuse("instruction not supported: " + std::string(e.name));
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
		e.run(i);
		return;
	}
}
