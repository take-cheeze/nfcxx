// tools/qbe-as/riscv64-encode.h without text: every mnemonic with many operands. Writes the code to CODE and the same instructions
// as text to TEXT, which GNU as must assemble to the same bytes (run.sh): first without compressed instructions, then with them.
#include "../../tools/qbe-as/riscv64-encode.h"
#include <cstdio>
#include <random>
using namespace qbeas::riscv64;

static std::string text(const Op &o, bool distance) {
	switch (o.k) {
	case REG: return "x" + std::to_string(o.r);
	case FREG: return "f" + std::to_string(o.r);
	case VREG: return "v" + std::to_string(o.r);
	case IMM: return (distance ? ".+" : "") + std::to_string(o.v);
	case MEM: return std::to_string(o.v) + "(x" + std::to_string(o.r) + ")";
	default: return std::string(o.name);
	}
}

int main(int argc, char **argv) {
	if (argc != 3)
		return 2;
	std::mt19937 g(1);
	auto pick = [&](int n) { return (int)(g() % (unsigned)n); };
	auto number = [&]() -> int64_t {
		static const int64_t v[] = {0, 1, 2, 3, 4, 8, 12, 16, 31, 32, 63, 64, 124, 248, 252, 504, 512, 1020, 2047, 2048, 4095, 4096, 0xfffff, 0x12345678, INT32_MAX, INT32_MIN,
		                            -1, -2, -8, -16, -32, -33, -512, -2048, -2049, 0x123456789abcdef, INT64_MAX, INT64_MIN, (int64_t)1 << 32, 0xffffffff};
		return v[pick(40)];
	};
	auto word = [&]() {
		static const char *v[] = {"rne", "rtz", "rdn", "rup", "rmm", "dyn", "iorw", "rw", "w", "r", "io", "fcsr", "frm", "fflags", "cycle", "time"};
		return name(v[pick(16)]);
	};
	std::vector<uint8_t> code;
	std::string out = "\t.text\n", unused;
	int n = 0;
	std::vector<std::string_view> names;
	for (auto &e : table().t)
		if (e.second.form != F_LLA && e.second.form != F_LGA && e.second.form != F_LATLSIE && e.second.form != F_CALL && e.second.form != F_TAIL)
			names.push_back(e.first);
	for (int rvc = 0; rvc < 2; rvc++) {
		out += rvc ? "\t.option rvc\n" : "\t.option norvc\n";
		for (std::string_view m : names) {
			const Mnemonic mnemonic(m);
			const Form form = mnemonic.insn->form;
			const bool jump = form == F_J || form == F_JAL || form == F_BR || form == F_BRSWAP || form == F_BRZ || form == F_ZBR;
			if (jump && rvc)
				continue; // always of 4 bytes, where GNU as chooses
			int found = 0;
			const bool atomic = form == F_AMO || form == F_LR, control = form == F_CSR3 || form == F_CSRI;
			for (int k = 0; k < 4000 && found < 200; k++) {
				std::vector<Op> o((size_t)pick(k < 40 ? 2 : 6));
				const int same = pick(16), low = pick(3), fp = pick(3);
				for (size_t i = 0; i < o.size(); i++) {
					const int r = !pick(3) ? 8 + same % 8 : low ? 8 + pick(8) : pick(32);
					if (i && i + 1 == o.size() && pick(3))
						o[i] = pick(3) == 0 ? word() : pick(2) ? imm(number()) : mem(pick(2) ? 2 : r, pick(2) ? number() : 0);
					else
						o[i] = !pick(12) ? imm(pick(32)) : !pick(12) ? word() : (fp == 0 ? !pick(4) : pick(4)) ? f(r) : x(r);
				}
				if (atomic && pick(2)) {
					o.assign(form == F_LR ? 1 : 2, x(pick(32)));
					o.push_back(mem(pick(32)));
				}
				if (form == F_SH && pick(2))
					o = {x(low ? 8 + same % 8 : pick(32)), x(8 + same % 8), imm(pick(70))};
				if (control && pick(2))
					o = {x(pick(32)), pick(2) ? word() : imm(pick(4097)), form == F_CSRI ? imm(pick(33)) : x(pick(32))};
				if (form >= F_VSET) { // (GNU as warns of what it knows to be reserved, no more)
					static const char *types[][4] = {{"e32", "m1", "ta", "ma"}, {"e8", "mf8", "tu", "mu"}, {"e16", "mf4", "ta", "mu"}, {"e64", "m8", "tu", "ma"}, {"e32", "mf2", "ta", "ma"}, {"e8", "m4", "ta", "ma"}};
					const uint8_t size = mnemonic.insn->size;
					const int d = 1 + pick(15), last = 16 + pick(16);
					auto source = [&](int f) { return f == F_VV ? v(last) : f == F_VX ? x(pick(32)) : f == F_VF ? qbeas::riscv64::f(pick(32)) : imm(pick(50) - 17); };
					if (form == F_VSET || form == F_VSETI) {
						o = {x(pick(32)), form == F_VSET ? x(pick(32)) : imm(pick(33))};
						for (const char *t : types[pick(6)])
							o.push_back(name(t));
					} else if (form == F_VLOAD || form == F_VSTRIDE) {
						o = {v(d), mem(pick(32))};
						if (form == F_VSTRIDE)
							o.push_back(x(pick(32)));
					} else if (form == F_VUN)
						o = {v(d), v(last)};
					else if (form == F_VV0)
						o = {v(d)};
					else if (form == F_VMERGE)
						o = {v(d), v(16 + pick(16)), source(size), v(0)};
					else if (form == F_VMV)
						o = {v(d), source(size)};
					else if (form == F_VXS)
						o = {size ? f(pick(32)) : x(pick(32)), v(last)};
					else
						o = {v(d), v(16 + pick(16)), source(form)};
					if (form != F_VSET && form != F_VSETI && form != F_VMERGE && form != F_VMV && form != F_VXS && !(size && (form == F_VV || form == F_VUN)) && pick(2))
						o.push_back(name("v0.t"));
				}
				const size_t at = code.size();
				try {
					encode(code, mnemonic, o, rvc);
				} catch (const qbeas::Refusal &) {
					if (code.size() != at)
						return printf("a refusal left bytes\n"), 1;
					continue;
				}
				out += "\t" + std::string(m);
				for (size_t i = 0; i < o.size(); i++)
					out += (i ? ", " : " ") + text(o[i], jump && i + 1 == o.size());
				out += "\n";
				found++;
				n++;
			}
			if (!found)
				unused += " " + std::string(m);
		}
	}
	FILE *f = fopen(argv[1], "wb"), *h = fopen(argv[2], "w");
	if (!f || !h || fwrite(code.data(), 1, code.size(), f) != code.size() || fputs(out.c_str(), h) < 0 || fclose(f) || fclose(h))
		return 1;
	if (!unused.empty())
		return printf("never encoded:%s\n", unused.c_str()), 1;
	printf("%d instructions of %zu mnemonics\n", n, names.size());
	return 0;
}
