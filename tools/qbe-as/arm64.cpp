// AArch64 instructions: general, FP, and the Advanced SIMD QBE writes. Encodings are the Arm ARM's (C4, C6, C7); which
// form a written instruction takes, where there are several, is GNU as's choice.
#include "qbe-as.h"
#include "arm64-encode.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace qbeas::arm64;

uint32_t arm64_reloc(uint8_t type) {
	static const uint16_t field[] = {283, 282, 280, 279, 274, 275, 277, 278, 284, 285, 286, 299, 311, 312, 549, 550, 551, 541, 542, 273};
	static_assert(sizeof field / sizeof *field == A_LAST - A_FIRST + 1, "one per A_*");
	if (type >= A_FIRST && type <= A_LAST)
		return field[type - A_FIRST];
	switch (type) {
	case R_64: return 257;
	case R_32: return 258;
	case R_16: return 259;
	case R_PC64: return 260;
	case R_PC32: return 261;
	case R_PC16: return 262;
	}
	refuse("relocation not supported");
}

bool arm64_field(uint8_t type, int64_t x, uint8_t *p) {
	uint32_t w = 0;
	if (!field(type, x, w))
		return false;
	for (int i = 0; i < 4; i++)
		p[i] |= (uint8_t)(w >> (8 * i));
	return true;
}

namespace {

int two_digits(std::string_view s) { // a register number
	if (s.empty() || s.size() > 2 || (s.size() == 2 && s[0] == '0'))
		return -1;
	int n = 0;
	for (char c : s) {
		if (c < '0' || c > '9')
			return -1;
		n = n * 10 + (c - '0');
	}
	return n;
}

bool parse_register(std::string_view n, Op &o) {
	static const struct {
		const char *n;
		Kind k;
		uint8_t r;
	} named[] = {{"sp", SP, 31}, {"wsp", WSP, 31}, {"xzr", XZR, 31}, {"wzr", WZR, 31}, {"lr", X, 30}, {"fp", X, 29}, {"ip0", X, 16}, {"ip1", X, 17}};
	for (auto &x : named)
		if (n == x.n) {
			o.k = x.k;
			o.r = x.r;
			return true;
		}
	if (n.size() < 2)
		return false;
	size_t dot = n.find('.');
	int r = two_digits(n.substr(1, dot == n.npos ? dot : dot - 1));
	if (r < 0 || r > 31)
		return false;
	o.r = (uint8_t)r;
	if (dot != n.npos) {
		static const char *arrangements[] = {"8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d"};
		std::string_view a = n.substr(dot + 1);
		if (n[0] != 'v')
			return false;
		for (int i = 0; i < 8; i++)
			if (a == arrangements[i]) {
				o.k = VEC;
				o.arr = (uint8_t)i;
				return true;
			}
		for (int i = 0; i < 4; i++)
			if (a.size() == 1 && a[0] == "bhsd"[i]) {
				o.k = LANE;
				o.arr = (uint8_t)(i << 1);
				return true;
			}
		return false;
	}
	switch (n[0]) {
	case 'w': o.k = W; return r < 31;
	case 'x': o.k = X; return r < 31;
	case 'b': o.k = B; return true;
	case 'h': o.k = H; return true;
	case 's': o.k = S; return true;
	case 'd': o.k = D; return true;
	case 'q': o.k = Q; return true;
	default: return false;
	}
}

struct TextEncoder : Encoder<Asm> {
	using Encoder::Encoder;

	void immediate(Op &x) {
		bool hash = as.eat('#');
		as.ws();
		if (*as.p == ':') {
			if (as.format == Format::MACHO)
				refuse("a relocation of ELF");
			as.p++;
			std::string_view m = as.name();
			if (*as.p != ':')
				refuse("relocation expected");
			as.p++;
			for (const Modifier &d : modifiers)
				if (m == d.n) {
					x.k = SYMBOL;
					x.mod = (uint8_t)(1 + (&d - modifiers));
					x.sym = as.expr();
					return;
				}
			refuse("relocation not supported: " + std::string(m));
		}
		const char *q = as.p + (*as.p == '-' || *as.p == '+');
		while (*q >= '0' && *q <= '9')
			q++;
		if (*q == '.' && q > as.p && q[-1] >= '0' && q[-1] <= '9') {
			char *end;
			x.k = FIMM;
			x.f = strtod(as.p, &end);
			as.p = end;
			return;
		}
		if (!hash && !(*as.p == '-' || *as.p == '+' || *as.p == '~' || *as.p == '(' || (*as.p >= '0' && *as.p <= '9')))
			refuse("operand not supported");
		x.k = IMM;
		x.v = as.constant();
	}

	bool mach_symbol(Op &x, const char *from) { // sym@pageoff, whose name was read from there
		if (as.format != Format::MACHO || *as.p != '@')
			return false;
		as.p = from;
		uint8_t rel = 0;
		x.sym = as.expr(&rel);
		const char *n = rel == A_ADD_LO12 ? "@pageoff" : rel == A_GOT_LO12 ? "@gotpageoff" : rel == R_TLVP_LO12 ? "@tlvppageoff" : nullptr;
		if (!n || !x.sym.add || x.sym.sub)
			bad();
		for (const Modifier &d : modifiers)
			if (!strcmp(d.n, n))
				x.mod = (uint8_t)(1 + (&d - modifiers));
		return true;
	}

	bool at_immediate() {
		as.ws();
		return *as.p && (strchr("#:-+~(", *as.p) || (*as.p >= '0' && *as.p <= '9'));
	}

	void shift_amount(Op &x) {
		as.ws();
		if (at_immediate()) {
			Op i;
			immediate(i);
			if (i.k != IMM)
				bad();
			x.amount = true;
			x.v = i.v;
		} else if (x.shift < 8)
			refuse("shift amount expected");
	}

	void memory(Op &x) {
		as.p++;
		x.k = MEM;
		Op b;
		if (!parse_register(as.name(), b) || (b.k != X && b.k != SP))
			refuse("base register expected");
		x.r = b.r;
		if (as.eat(',')) {
			if (at_immediate()) {
				Op i;
				immediate(i);
				x.has_imm = true;
				if (i.k == SYMBOL) {
					x.mod = i.mod;
					x.sym = i.sym;
				} else if (i.k == IMM)
					x.v = i.v;
				else
					bad();
			} else {
				Op i;
				as.ws();
				const char *from = as.p;
				std::string_view w = as.name();
				if (mach_symbol(x, from)) {
					x.has_imm = true;
					as.expect(']');
					if (*as.p == '!')
						bad();
					return;
				}
				if (!parse_register(w, i) || (i.k != X && i.k != W && i.k != XZR && i.k != WZR))
					refuse("index register expected");
				x.index = i.k == W || i.k == WZR ? W : X;
				x.ri = i.r;
				if (as.eat(',')) {
					as.ws();
					int s = parse_shift(as.name());
					if (s != 0 && s != 10 && s != 14 && s != 15)
						refuse("index extension expected");
					Op e;
					e.shift = (uint8_t)s;
					shift_amount(e);
					x.has_shift = true;
					x.shift = e.shift;
					x.amount = e.amount;
					x.v = e.v;
				}
			}
		}
		as.expect(']');
		if (*as.p == '!') {
			as.p++;
			x.pre = true;
		}
	}

	void list(Op &x) { // {v0.16b, v1.16b}, {v0.16b-v1.16b}, {v0.b}[1]
		as.p++;
		do {
			Op r;
			if (!parse_register(as.name(), r) || (r.k != VEC && r.k != LANE) || (x.many && (r.k != x.index || r.arr != x.arr)))
				bad();
			if (!x.many) {
				x.r = r.r;
				x.arr = r.arr;
				x.index = r.k;
			} else if (r.r != (x.r + x.many) % 32)
				bad();
			x.many++;
			if (as.eat('-')) {
				if (x.many != 1 || !parse_register(as.name(), r) || r.k != x.index || r.arr != x.arr)
					bad();
				x.many = (uint8_t)((r.r - x.r + 32) % 32 + 1);
				break;
			}
		} while (as.eat(','));
		as.expect('}');
		if (x.many > 4)
			bad();
		x.k = LIST;
		x.v = -1;
		if (x.index == LANE) {
			as.expect('[');
			x.v = as.constant();
			as.expect(']');
			if (x.v < 0 || x.v >= 16 >> (x.arr >> 1))
				refuse("lane out of range");
		}
	}

	void operands() {
		if (as.at_end())
			return;
		do {
			if (count == 5)
				bad();
			Op &x = o[count++];
			as.ws();
			if (*as.p == '[') {
				memory(x);
				continue;
			}
			if (*as.p == '{') {
				list(x);
				continue;
			}
			if (at_immediate()) {
				immediate(x);
				continue;
			}
			const char *from = as.p;
			std::string_view w = as.name();
			if (w.empty())
				refuse("operand not supported");
			if (mach_symbol(x, from)) {
				x.k = SYMBOL;
				continue;
			}
			if (parse_register(w, x)) {
				if (x.k == LANE) {
					if (*as.p != '[')
						bad();
					as.p++;
					x.v = as.constant();
					as.expect(']');
					if (x.v < 0 || x.v >= 16 >> (x.arr >> 1))
						refuse("lane out of range");
				}
				continue;
			}
			int s = parse_shift(w);
			if (s >= 0) {
				x.k = SHIFT;
				x.shift = (uint8_t)s;
				shift_amount(x);
				continue;
			}
			x.k = NAME;
			x.name = w;
		} while (as.eat(','));
	}

	void branch(uint32_t w, uint8_t type) {
		Value v = as.expr();
		if (!v.add || v.sub)
			refuse("symbol expected");
		word(w, v, type, true);
	}
	Op one() { // the operand before a comma and a branch's target
		Op x;
		as.ws();
		if (!parse_register(as.name(), x))
			refuse("register expected");
		as.expect(',');
		return x;
	}

	void literal(uint32_t w, int size);

	void run();
};

// ldr Rt, label and ldr Rt, =VALUE
void TextEncoder::literal(uint32_t w, int size) {
	as.ws();
	if (*as.p != '=')
		return branch(w | rd(), A_LIT19);
	if (as.format == Format::MACHO)
		refuse("literal not supported");
	as.p++;
	as.ws();
	const char *from = as.p;
	Value v = as.expr();
	if (v.constant()) { // (to gas, equal values are of one place in the pool if they are signed alike)
		const char *q = from + (*from == '-');
		while (q < as.p && in_name(*q))
			q++;
		if (q != as.p || !(from[*from == '-'] >= '0' && from[*from == '-'] <= '9'))
			refuse("literal not supported");
	} else if (v.sub || size == 4)
		refuse("literal not supported");
	if (size > 8)
		refuse("literal not supported");
	std::pair<Value, bool> x(v, v.constant() && *from == '-');
	Asm::LiteralPool *l = nullptr;
	for (auto &i : as.literal_pools)
		if (i.sec == as.cur && i.size == size)
			l = &i;
	if (!l) {
		as.literal_pools.push_back({as.cur, size, nullptr, {}});
		l = &as.literal_pools.back();
	}
	if (!l->sym) {
		as.syms.emplace_back();
		l->sym = &as.syms.back();
	}
	size_t i = 0;
	while (i < l->values.size() && !(l->values[i].first.c == v.c && l->values[i].first.add == v.add && l->values[i].second == x.second))
		i++;
	if (i == l->values.size())
		l->values.push_back(x);
	Value at;
	at.add = l->sym;
	at.c = (int64_t)i * size;
	word(w | rd(), at, A_LIT19, true);
}

void TextEncoder::run() {
	// the target of a branch or an adr is an expression, whatever its name
	int c;
	if (n == "b")
		return branch(0x14000000, A_JUMP26);
	if (n == "bl")
		return branch(0x94000000, A_CALL26);
	if (n[0] == 'b' && ((n.size() == 4 && n[1] == '.' && (c = condition(n.substr(2))) >= 0) || (n.size() == 3 && (c = condition(n.substr(1))) >= 0 && c < 14)))
		return branch(0x54000000 | (uint32_t)c, A_CONDBR19);
	if (n == "cbz" || n == "cbnz") {
		o[0] = one();
		if (!zr(o[0]))
			bad();
		return branch((n == "cbz" ? 0x34000000 : 0x35000000) | sf() | rd(), A_CONDBR19);
	}
	if (n == "tbz" || n == "tbnz") {
		o[0] = one();
		immediate(o[1]);
		if (!zr(o[0]))
			bad();
		uint32_t bit = (uint32_t)imm(o[1], 0, wide(o[0]) ? 63 : 31);
		as.expect(',');
		return branch((n == "tbz" ? 0x36000000 : 0x37000000) | (bit & 32) << 26 | (bit & 31) << 19 | rd(), A_TSTBR14);
	}
	if (n == "adr" || n == "adrp") {
		o[0] = one();
		if (!zr(o[0]) || !wide(o[0]))
			bad();
		uint8_t type = n == "adr" ? A_ADR21 : A_PAGE21;
		as.ws();
		if (*as.p == ':') {
			immediate(o[1]);
			std::string_view m = modifiers[o[1].mod - 1].n;
			type = n == "adr" ? 0 : m == "got" ? A_GOT_PAGE : m == "gottprel" ? A_GOTTPREL_PAGE : 0;
			if (!type || !o[1].sym.add || o[1].sym.sub)
				bad();
			return word(0x90000000 | rd(), o[1].sym, type, true);
		}
		if (as.format == Format::MACHO && n == "adrp") {
			uint8_t rel = 0;
			o[1].sym = as.expr(&rel);
			if ((rel != A_PAGE21 && rel != A_GOT_PAGE && rel != R_TLVP_PAGE) || !o[1].sym.add || o[1].sym.sub)
				bad();
			return word(0x90000000 | rd(), o[1].sym, rel, true);
		}
		return branch((n == "adr" ? 0x10000000 : 0x90000000) | rd(), type);
	}
	if (n == "ldr" || n == "ldrsw") {
		const char *from = as.p;
		o[0] = one();
		as.ws();
		if (*as.p != '[') {
			const Op &t = o[0];
			if (n == "ldrsw" ? !zr(t) || !wide(t) : !zr(t) && (t.k < S || t.k > Q))
				bad();
			int size = n == "ldrsw" ? 2 : zr(t) ? 2 + wide(t) : t.k - B;
			return literal(n == "ldrsw" ? 0x98000000 : (zr(t) ? 0x18000000 : 0x1c000000) | (uint32_t)(size - 2) << 30, 1 << size);
		}
		as.p = from;
	}
	operands();
	encode();
}

} // namespace

int arm64_dwarf_register(std::string_view n) {
	Op o;
	if (!parse_register(n, o))
		return -1;
	return o.k == X || o.k == SP || o.k == W || o.k == WSP ? o.r : o.k >= B && o.k <= Q ? 64 + o.r : -1;
}

void Asm::map(char state) {
	if (format == Format::MACHO)
		return;
	if (cur->mapping == state)
		return;
	if (!cur->mapping && state == 'x' && (cur->here() || !cur->frags.empty()))
		refuse("code after data in a section that is not code"); // (in code, data has a mapping symbol)
	cur->mapping = state;
	Sym *s = mark();
	s->name = state == 'x' ? "$x" : "$d";
	if (state == 'x' && arch == Arch::RISCV64 && !cur->said_arch) {
		cur->said_arch = true;
		names.push_back(std::string("$x") + riscv_arch(rvc, rvv));
		s->name = names.back();
	}
	s->mapping = true;
}

void Asm::drop_mappings() {
	std::unordered_map<const Section *, Sym *> last;
	for (Sym &s : syms) {
		if (!s.mapping)
			continue;
		Sym *&l = last[s.sec];
		if (l && addr(l) == addr(&s))
			l->mapping = false;
		l = &s;
	}
	for (auto &l : last)
		if (addr(l.second) == l.first->size())
			l.second->mapping = false;
	for (Sym &s : syms)
		if (!s.mapping && !s.name.empty() && s.name[0] == '$' && s.sec)
			s.name = {};
}

void Asm::risc_place() {
	if (cur->nobits())
		refuse("code in a section with no contents");
	if (format == Format::MACHO) {
		if (!cur->exec())
			refuse("code in a section that is not code");
		cur->macho |= 0x400;
	}
	if (arch == Arch::RISCV64 && !cur->exec())
		refuse("code in a section that is not code");
	line_insn();
	map('x');
	if ((cur->here() - cur->code_base) % (rvc ? 2 : 4))
		refuse("instruction at an address that is not aligned");
	if (cur->align < 4 && arch == Arch::ARM64 && format != Format::MACHO)
		cur->align = 4;
}

void Asm::risc_word(uint32_t v) {
	risc_place();
	emit(v, 4);
}

void Asm::risc_field(uint32_t w, const Value &v, uint8_t type, bool pcrel) {
	if (cur->nobits())
		refuse("code in a section with no contents");
	cur->fixups.push_back({cur->data.size(), (uint32_t)cur->frags.size(), line, v, 4, type, pcrel});
	risc_word(w);
}

void Asm::arm64_instruction(std::string_view name) {
	if (sve_instruction(name))
		return;
	TextEncoder(*this, name).run();
}

// .ltorg: the values that ldr x0, =5 has asked for in this section, here
void Asm::ltorg() {
	for (int size = 4; size <= 8; size *= 2)
		for (LiteralPool &l : literal_pools) {
			if (l.sec != cur || l.size != size || !l.sym)
				continue;
			if (cur->nobits())
				refuse("data in a section with no contents");
			map(cur->exec() ? 'x' : 'd');
			align_frag((uint64_t)size, 0, 0);
			map('d');
			cur->code_base = cur->here();
			l.sym->sec = cur;
			l.sym->off = cur->here();
			l.sym->frag = (uint32_t)cur->frags.size();
			for (auto &v : l.values)
				data_value(v.first, size);
			l.sym = nullptr;
			l.values.clear();
		}
	cur->after_data = true;
}

void Asm::architecture(bool extension) {
	ws();
	auto part = [&]() {
		const char *q = p;
		while (in_name(*q) || *q == '-')
			q++;
		std::string_view s(p, (size_t)(q - p));
		p = q;
		return s;
	};
	auto feature = [&](std::string_view s) {
		bool on = s.substr(0, 2) != "no";
		if (!on)
			s.remove_prefix(2);
		if (s == "lse")
			lse = on;
		else if (s == "crc")
			crc = on;
		else if (s == "sve")
			sve = on;
		else if (!on || (s != "fp" && s != "simd" && s != "crypto" && s != "fp16" && s != "dotprod"))
			refuse("architecture not supported");
	};
	std::string_view s = part();
	if (extension)
		return feature(s);
	if (s == "armv8-a")
		lse = crc = sve = false;
	else if (s.size() == 9 && s.substr(0, 6) == "armv8." && s.substr(7) == "-a" && s[6] >= '1' && s[6] <= '9')
		lse = crc = true, sve = false;
	else if (s == "armv9-a")
		lse = crc = sve = true;
	else
		refuse("architecture not supported");
	while (*p == '+') {
		p++;
		feature(part());
	}
}
