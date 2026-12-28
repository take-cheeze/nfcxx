// The runs of a network for cnn.cpp, on the host: runs DIR writes DIR/runs.bin and DIR/runs.h.
// A run is its writes, that of `start` and one of the address -1 with how many writes the next run has with these two, or 0: the copier reads that from the
// SDRAM, a run when the one before has begun (`list_base` in scripts/veryl_litex.py). Here an address is a register's number, 0 for `start` and then as in
// CONV_REGISTERS, and a place in the SDRAM is one in the 256 MB of what it belongs to (PLACES): cnn.cpp puts the real ones in.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include REGISTERS
#define LAYERS 0
#include "../nvdla/layers.h"
#include NET

enum Places : uint32_t { IMAGES_AT = 1u << 28, WEIGHTS_AT = 2u << 28, OPERANDS_AT = 3u << 28, CUBES_AT = 4u << 28 };
static const int DEPTH = sizeof net / sizeof *net;
static const bool KEPT = WEIGHT_BYTES <= WEIGHTS && !NET_SMALL; // all the weights fit into the module at once
static int8_t *cube(int i) { return (int8_t *)(uintptr_t)(i == 0 ? IMAGES_AT : CUBES_AT + net[i - 1].at); } // the output of layer i - 1; the image for 0

int main(int, char **argv) {
    std::vector<Plan> plans(DEPTH);
    for (int i = 0; i < DEPTH; i++) {
        if (net[i].cpu.op) continue;
        plans[i] = plan(net[i].l);
        if (!plans[i].kernels) return std::printf("FAIL: layer %d does not fit into the module\n", i), 1;
        if (net[i].l.sum && (net[i].from == 0) != (net[i].with == 0)) return std::printf("FAIL: layer %d adds the network's input\n", i), 1; // elsewhere than the rest
    }
    // Two layers in turns or line by line, if that is quicker, nothing else needs what is between them and the second does not write over the first one's input
    // too early. plan()'s estimates are up to 5 % too low, those of pairs 1 to 3 (MobileNetV2's middle layers).
    // second[i]: layer i is computed with the one before.
    std::vector<int> second(DEPTH + 1), first(DEPTH + 1), pairs(DEPTH);
    int pairs_made = 0;
#if KERNELS == 4
    for (int i = 0; PAIRS && !KEPT && i + 1 < DEPTH; i++) {
        const Pair p = pair(net[i].l, net[i + 1].l);
        const Stream s = stream(net[i].l, net[i + 1].l);
        const long cost = p.lines ? p.cost : s.cost;
        if (second[i] || net[i].cpu.op || net[i + 1].cpu.op || !(p.lines || s.line) || (PAIRS == 1 && cost >= (plans[i].cost + plans[i + 1].cost) * 21 / 20) || net[i].from == 0 || net[i + 1].from != i + 1) continue;
        bool alone = true;
        for (int j = i + 2; j < DEPTH; j++) alone &= net[j].from != i + 1 && !(net[j].l.sum && net[j].with == i + 1);
        const int8_t *const in = cube(net[i].from), *const to = cube(i + 2);
        if (alone && (s.line && to == in || p.lines >= net[i + 1].l.oh() || to + net[i + 1].l.out_bytes() <= in || in + net[i].l.in_bytes() <= to)) second[i + 1] = 1, pairs_made++;
    }
#endif
    std::vector<Write> runs;
    Run before;
    Chain chain;
    int next = -1, count = 0; // next: where the run before has the next one's writes
    bool loaded = false; // the weights that stay in the module
    for (int i = 0; i < DEPTH; i++) {
        // A CPU layer ends the list of runs: cnn.cpp begins another behind it.
        if (net[i].cpu.op) {
            next = -1, chain = Chain(), first[i + 1] = runs.size();
            continue;
        }
        if (TIMES) next = -1;
        const auto add = [&](const Run &r) {
            Write writes[sizeof(Run) / 4 + 2];
            const int n = record(count ? &before : nullptr, r, writes, net[i].from == 0 ? CSR_CONV_DMA_FEATURE_BASE_ADDR : 0);
            writes[n] = {CSR_CONV_START_ADDR, 1}, writes[n + 1] = {~0u, 0};
            (next < 0 ? (uint32_t &)pairs[i] : runs[next].value) = n + 2;
            runs.insert(runs.end(), writes, writes + n + 2);
            next = runs.size() - 1, before = r, count++;
        };
        const auto weights_of = [&](int i) { return (const int8_t *)(uintptr_t)(WEIGHTS_AT + net[i].weight); };
        const auto operands_of = [&](int i) { return (const int16_t *)(uintptr_t)(OPERANDS_AT + net[i].operand); };
#if KERNELS == 4
        if (second[i]) prepare_both(net[i - 1].l, net[i].l, cube(net[i - 1].from), weights_of(i - 1), operands_of(i - 1),
                                    weights_of(i), operands_of(i), cube(i + 1), add, &chain);
#endif
        if (!second[i] && !second[i + 1])
            prepare(net[i].l, plans[i], cube(net[i].from), KEPT ? (const int8_t *)(uintptr_t)WEIGHTS_AT : weights_of(i), operands_of(i), cube(i + 1), add, KEPT, net[i].weight / ROW,
                    loaded ? 0 : WEIGHT_BYTES, cube(net[i].with), &chain), loaded = true;
        first[i + 1] = runs.size();
    }
    const std::string dir = argv[1];
    FILE *const bin = std::fopen((dir + "/runs.bin").c_str(), "wb"), *const h = std::fopen((dir + "/runs.h").c_str(), "w");
    if (!bin || !h || std::fwrite(runs.data(), sizeof(Write), runs.size(), bin) != runs.size()) return std::puts("FAIL: cannot write the runs"), 1;
    std::fprintf(h, "// By runs.cpp. Of each layer: where its writes begin, how many its first run has if none before it says so, whether it is computed with the one before.\n");
    const auto list = [&](const char *name, const std::vector<int> &of) {
        std::fprintf(h, "static const int %s[] = {", name);
        for (int v : of) std::fprintf(h, "%d, ", v);
        std::fprintf(h, "};\n");
    };
    list("first", first), list("pairs", pairs), list("second", second);
    std::fprintf(h, "#define RUNS %d\n#define WRITES %d\n#define PAIRS_MADE %d\n", count, (int)runs.size(), pairs_made);
    return std::fclose(bin) || std::fclose(h);
}
