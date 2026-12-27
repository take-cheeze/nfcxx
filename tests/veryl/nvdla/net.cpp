// A network of scripts/onnx-nvdla.rb on the host, in the module's integers (layers.h's plain):
//   net DIR INPUTS REFERENCE OUTPUTS
// DIR has weights.bin and operands.bin, INPUTS the int8 images. Writes the int8 outputs, [channel][row][column] for each image, and compares them
// with those in REFERENCE. Fails if one is more than OFF apart, or driver.h cannot run a layer. Built with -DNET="net.h".
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>
#ifndef LAYERS
#define LAYERS 0
#endif
#include "layers.h"
#include NET

static std::vector<char> file(const std::string &name) {
    std::ifstream f(name, std::ios::binary);
    if (!f) std::printf("FAIL: no %s\n", name.c_str()), std::exit(1);
    return {std::istreambuf_iterator<char>(f), {}};
}

int main(int, char **argv) {
    const std::string dir = argv[1];
    const std::vector<char> weights = file(dir + "/weights.bin"), operands = file(dir + "/operands.bin"), inputs = file(argv[2]), reference = file(argv[3]);
    const int count = inputs.size() / NET_IN;
    if (count == 0 || (int)reference.size() != count * NET_OUT) return std::puts("FAIL: the files' sizes"), 1;
    int i = 0;
    for (const auto &n : net) {
        if (!n.cpu.op && !plan(n.l).kernels) return std::printf("FAIL: layer %d does not fit into the module\n", i), 1;
        i++;
    }
    std::ofstream to(argv[4], std::ios::binary);
    long apart[256] = {};
    for (int image = 0; image < count; image++) {
        std::vector<int8_t> x(inputs.begin() + image * NET_IN, inputs.begin() + (image + 1) * NET_IN), y;
        std::vector<std::vector<int8_t>> all = {x}; // the input and each layer's output
        for (const auto &n : net) {
            y.assign(n.l.out_bytes(), 0);
            if (n.cpu.op) cpu_run(n.cpu, n.l.k, n.l.ow(), n.l.oh(), all[n.from].data(), all[n.with].data(), y.data());
            else {
                std::vector<int8_t> weight(n.l.kernels() * n.l.kernel_bytes());
                unpack(n.l, (const int8_t *)weights.data() + n.weight, weight.data());
                plain(n.l, all[n.from].data(), weight.data(), (const int16_t *)(operands.data() + n.operand), y.data(), all[n.with].data());
            }
            all.push_back(y);
        }
        const Layer &last = net[sizeof net / sizeof *net - 1].l;
        const int size = last.ow() * last.oh();
        for (int k = 0; k < last.k; k++)
            for (int j = 0; j < size; j++) {
                const int8_t v = y[(k / 8 * size + j) * 8 + k % 8];
                to.put(v), apart[std::abs(v - (int8_t)reference[image * NET_OUT + k * size + j])]++;
            }
    }
    int most = 255;
    while (most && !apart[most]) most--;
    std::printf("%s: %d images, %.2f %% of the outputs the same, %.2f %% off by 1, at most by %d\n", most > OFF ? "FAIL" : "ok", count,
                100.0 * apart[0] / count / NET_OUT, 100.0 * apart[1] / count / NET_OUT, most);
    return most > OFF;
}
