// The model of scripts/onnx-veryl.rb on the board (or its simulation) against onnxruntime's outputs.
//   onnx DIR TRIALS [TTY]     (DIR: what tests/veryl/onnx/make_model.py and onnx-veryl.rb wrote)
#include "link.h"
#include "dims.h"
#include <algorithm>
#include <fstream>
#include <iterator>

static std::vector<uint8_t> file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

using Row = std::conditional_t<LANES == 8, uint64_t, std::conditional_t<LANES == 4, uint32_t, std::conditional_t<LANES == 2, uint16_t, uint8_t>>>;

int main(int argc, char **argv) {
    std::string dir = argv[1];
    auto xs = file(dir + "/inputs.bin"), ys = file(dir + "/expected.bin");
    size_t trials = std::min<size_t>(std::atoi(argv[2]), xs.size() / (M * K));
    if (trials == 0 || ys.size() < trials * M * N) fail("file sizes");
    Board b(argc > 3 ? argv[3] : "");
    // The ports: x, the weights and thresholds of each layer, what goes from one layer to the next, y.
    const int out = 3 * LAYERS;
    const int weights[] = {
#define SIZE(i) W##i,
        FOR_LAYERS(SIZE)
    };
    for (int i = 0; i < LAYERS; i++) {
        auto w = file(dir + "/weights" + std::to_string(i) + ".bin"), t = file(dir + "/thresholds" + std::to_string(i) + ".bin");
        if (w.size() != (size_t)weights[i] || t.size() != 1024) fail("file sizes");
        b.store(1 + 2 * i, (const Row *)w.data(), weights[i] / LANES);
        b.store(2 + 2 * i, (const int32_t *)t.data(), 256);
    }
    // A classifier's directory has the right answers as well.
    auto labels = file(dir + "/labels.bin");
    size_t right = 0;
    for (size_t t = 0; t < trials; t++) {
        uint8_t y[M * N];
        std::memset(y, 0x55, sizeof y);
        b.store(out, y, M * N);
        b.store(0, (const Row *)&xs[t * M * K], M * K / LANES);
        if (b.go() != 1) fail("no o_done");
        b.load(out, y, M * N);
        if (std::memcmp(y, &ys[t * M * N], M * N)) fail("onnx trial " + std::to_string(t));
        auto *scores = (const int8_t *)y;
        if (t < labels.size()) right += std::max_element(scores, scores + N) - scores == labels[t];
    }
    if (!labels.empty()) std::printf("ok: %zu of %zu digits right\n", right, trials);
    std::printf("ok: onnx, %d layer(s), %dx%d to %dx%d, %d a cycle, %zu trials equal onnxruntime, %u cycles\n", LAYERS, M, K, M, N, LANES, trials, b.cycles);
}
