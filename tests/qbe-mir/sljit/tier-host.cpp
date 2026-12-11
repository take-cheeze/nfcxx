// Tiering from the sljit tier to MIR (tests/qbe-mir/tierup.sh; docs/notes/qbe-mir.md, "sljit tier", "Tiering"), with
// the count QBEMIR_TIERUP gives:
//   - the kernels of KERNELS.ssa in four threads at once, sljit's and MIR's code (tier-ups racing), against a context
//     of MIR's code alone;
//   - exceptions thrown by native code below frames of a tiered function, sljit's and MIR's (EH.ssa's $rec), in four
//     threads at once, caught by the host;
//   - with PADS.ssa, landing pads in a tiered function ($catchrec), the exception caught in either version and passing
//     through both, in four threads at once.
//   tier-host KERNELS.ssa EH.ssa [PADS.ssa]
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "qbemir.h"

extern "C" long thrower(long c)
{
	if (c > 100)
		throw (int)c;
	return c * 2;
}

static std::string slurp(const char *path)
{
	std::ifstream f(path);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static QbeMir *context(const std::string &il, bool sl)
{
	QbeMir *q = qbemir_new(2);
	if (!q || (sl && qbemir_sljit(q, 1)) || qbemir_add_il(q, "unit", il.data(), il.size()) || qbemir_link(q, 1)) {
		fprintf(stderr, "tier-host: %s\n", q ? qbemir_error(q) : "no context");
		exit(3);
	}
	return q;
}

typedef long (*K)(long);

int main(int argc, char **argv)
{
	if (argc < 3)
		return 2;
	std::string kil = slurp(argv[1]), eil = slurp(argv[2]);
	QbeMir *ref = context(kil, false), *q = context(kil, true);
	static const struct { const char *name; long arg; } ks[] = {{"kfib", 18}, {"kcollatz", 2}, {"kdot", 4}, {"kmatmul", 1}};
	K f[4];
	long want[4];
	for (int i = 0; i < 4; i++) {
		want[i] = ((K)qbemir_sym(ref, ks[i].name))(ks[i].arg);
		f[i] = (K)qbemir_sym(q, ks[i].name);
	}
	std::atomic<int> bad{0}, runs{0};
	std::vector<std::thread> th;
	for (int t = 0; t < 4; t++)
		th.emplace_back([&, t] {
			for (int r = 0; r < 12; r++)
				for (int k = 0; k < 4; k++) {
					int i = (k + t) % 4;
					if (f[i](ks[i].arg) != want[i])
						bad++;
					runs++;
				}
		});
	for (auto &x : th)
		x.join();
	size_t made, refused, tiered;
	double ms, tms;
	qbemir_sljit_stats(q, &made, &refused, &ms);
	qbemir_tier_stats(q, &tiered, &tms);
	printf("kernels: %d of %d runs as MIR's code alone; %zu sljit functions, %zu tiered to MIR\n", runs - bad, (int)runs,
	       made, tiered);

	QbeMir *e = context(eil, true);
	auto rec = (long (*)(long, long))qbemir_sym(e, "rec");
	int caught = 0, tries = 0, wrong = 0;
	try {   // the first call: rec's frames are sljit's until its count runs out, MIR's below
		tries++;
		rec(30, 75);
	} catch (int x) {
		caught += x == 105;
	}
	std::atomic<int> tcaught{0}, ttries{0}, twrong{0};
	th.clear();
	for (int t = 0; t < 4; t++)
		th.emplace_back([&, t] {
			for (int n = 0; n < 250; n++) {
				ttries++;
				try {
					rec(30 + t, 71 + n % 20);
				} catch (int x) {
					tcaught += x == 71 + n % 20 + 30 + t;
				}
				if (rec(30, n % 40) != 2 * (n % 40 + 30) + 30)
					twrong++;
			}
		});
	for (auto &x : th)
		x.join();
	caught += tcaught;
	tries += ttries;
	wrong += twrong;
	size_t etiered;
	qbemir_tier_stats(e, &etiered, &tms);
	printf("exceptions: caught %d of %d, %d wrong results; %zu tiered to MIR\n", caught, tries, wrong, etiered);
	if (!(bad == 0 && made == 5 && caught == tries && wrong == 0))
		return 1;
	if (argc < 4)
		return 0;

	// landing pads in the tiered function (PADS.ssa's $catchrec), caught at each level k in turn: the first call's
	// frames are sljit's above the tier-up, MIR's below; later calls MIR's
	QbeMir *pc = context(slurp(argv[3]), true);
	auto crec = (long (*)(long, long, long))qbemir_sym(pc, "catchrec");
	auto want3 = [](long n, long x, long k) { return x + n + 1000 * k + (n - k); };
	std::atomic<int> pok{0}, pruns{0};
	for (long k = 1; k <= 12; k++) {
		pruns++;
		pok += crec(12, 90, k) == want3(12, 90, k);
	}
	th.clear();
	for (int t = 0; t < 4; t++)
		th.emplace_back([&, t] {
			for (int n = 0; n < 100; n++) {
				long d = 8 + t, k = 1 + (n + t) % d;
				pruns++;
				pok += crec(d, 95, k) == want3(d, 95, k);
			}
		});
	for (auto &x : th)
		x.join();
	size_t pmade, ptiered;
	qbemir_sljit_stats(pc, &pmade, &refused, &ms);
	qbemir_tier_stats(pc, &ptiered, &tms);
	printf("landing pads: %d of %d caught where they should; %zu sljit, %zu tiered to MIR\n", (int)pok, (int)pruns,
	       pmade, ptiered);
	return !(pok == pruns && pmade == 1);
}
