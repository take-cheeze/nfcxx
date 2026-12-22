// The layer of scripts/onnx-veryl.rb on the board (or its simulation) against onnxruntime's outputs.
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

int main(int argc, char **argv) {
    std::string dir = argv[1];
    auto w = file(dir + "/weights.bin"), xs = file(dir + "/inputs.bin"), ys = file(dir + "/expected.bin"),
         ts = file(dir + "/thresholds.bin");
    size_t trials = std::min<size_t>(std::atoi(argv[2]), xs.size() / (M * K));
    if (w.size() != K * N || ts.size() != 1024 || trials == 0 || ys.size() < trials * M * N) fail("file sizes");
    Board b(argc > 3 ? argv[3] : "");
    b.store(1, w.data(), K * N);
    b.store(2, (const int32_t *)ts.data(), 256);
    for (size_t t = 0; t < trials; t++) {
        uint8_t y[M * N];
        std::memset(y, 0x55, sizeof y);
        b.store(3, y, M * N);
        b.store(0, &xs[t * M * K], M * K);
        if (b.go() != 1) fail("no o_done");
        b.load(3, y, M * N);
        if (std::memcmp(y, &ys[t * M * N], M * N)) fail("onnx trial " + std::to_string(t));
    }
    std::printf("ok: onnx %dx%dx%d, %zu trials equal onnxruntime, %u cycles\n", M, K, N, trials, b.cycles);
}
