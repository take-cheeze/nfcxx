// tools/qbe-as/x86-encode.h without text: every mnemonic with many operands. Writes the code to CODE and the same instructions
// as text to TEXT, which GNU as must assemble to the same bytes (run.sh).
#include "../../tools/qbe-as/x86-encode.h"
#include <cstdio>
#include <random>
using namespace qbeas::x86;

static std::string text(const Op &o) {
	static const char *q[] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
	const std::string n = std::to_string(o.num);
	std::string s = o.star ? "*" : "";
	auto r64_name = [](int k) { return k < 8 ? std::string("%r") + q[k] : "%r" + std::to_string(k); };
	if (o.imm())
		return "$" + std::to_string(o.v.c);
	if (o.mem()) {
		s += std::to_string(o.v.c);
		if (o.base < 0 && o.index < 0)
			return s;
		s += "(" + (o.base < 0 ? "" : r64_name(o.base));
		if (o.index >= 0)
			s += "," + r64_name(o.index) + "," + std::to_string(1 << o.scale);
		return s + ")";
	}
	switch (o.cls) {
	case R64: return s + r64_name(o.num);
	case R32: return s + (o.num < 8 ? std::string("%e") + q[o.num] : "%r" + n + "d");
	case R16: return s + (o.num < 8 ? std::string("%") + q[o.num] : "%r" + n + "w");
	case R8: return s + (o.num < 4 ? std::string("%") + q[o.num][0] + "l" : o.num < 8 ? std::string("%") + q[o.num] + "l" : "%r" + n + "b");
	case XMM: return s + "%xmm" + n;
	case YMM: return s + "%ymm" + n;
	default: return s + "%st(" + n + ")";
	}
}

int main(int argc, char **argv) {
	if (argc != 3)
		return 2;
	std::mt19937 g(1);
	auto pick = [&](int n) { return (int)(g() % (unsigned)n); };
	auto operand = [&](Class cls) {
		static const int64_t disps[] = {0, 1, 8, -128, 127, 128, -129, 4096, INT32_MAX, INT32_MIN};
		static const int64_t imms[] = {0, 1, 3, 63, 127, -128, 128, 255, 256, 32767, 65535, INT32_MAX, INT32_MIN, (int64_t)1 << 32, INT64_MAX, INT64_MIN};
		switch (pick(4)) {
		case 0: return imm(imms[pick(16)]);
		case 1: {
			int index = pick(17) - 1;
			return mem(pick(16), disps[pick(10)], index == 4 ? -1 : index, index >= 0 && index != 4 ? pick(4) : 0);
		}
		default: return reg(cls, pick(cls == ST ? 8 : 16));
		}
	};
	std::vector<uint8_t> code;
	std::string out = "\t.text\n";
	int n = 0;
	std::vector<std::string_view> names;
	for (auto &e : table().t)
		if (e.second.form != X_PREFIX)
			names.push_back(e.first);
	for (std::string_view name : names) {
		const Mnemonic m(name);
		for (int k = 0; k < 400; k++) {
			std::vector<Op> o((size_t)pick(k < 20 ? 2 : 5));
			const Class c = (Class)(R8 + pick(7));
			for (Op &x : o)
				x = operand(pick(4) ? c : (Class)(R8 + pick(7)));
			if (o.size() == 1 && !o[0].imm() && pick(2))
				o[0] = indirect(o[0]);
			const size_t at = code.size();
			try {
				switch (o.size()) {
				case 0: encode(code, m); break;
				case 1: encode(code, m, {o[0]}); break;
				case 2: encode(code, m, {o[0], o[1]}); break;
				case 3: encode(code, m, {o[0], o[1], o[2]}); break;
				default: encode(code, m, {o[0], o[1], o[2], o[3]});
				}
			} catch (const qbeas::Refusal &) {
				code.resize(at);
				continue;
			}
			out += "\t" + std::string(name);
			for (size_t i = 0; i < o.size(); i++)
				out += (i ? ", " : " ") + text(o[i]);
			out += "\n";
			n++;
		}
	}
	FILE *f = fopen(argv[1], "wb"), *h = fopen(argv[2], "w");
	if (!f || !h || fwrite(code.data(), 1, code.size(), f) != code.size() || fputs(out.c_str(), h) < 0 || fclose(f) || fclose(h))
		return 1;
	printf("%d instructions of %d mnemonics\n", n, (int)names.size());
}
