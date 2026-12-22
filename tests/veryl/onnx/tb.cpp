// Runs the generated layer on the inputs of make_model.py and compares each output byte with onnxruntime's.
#include "../hls/tb.h"
#include "Vhls_onnx_layer.h"
#include "dims.h"
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static std::vector<uint8_t> load(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

int main(int, char **argv) {
    std::string dir = argv[1];
    auto w = load(dir + "/weights.bin"), xs = load(dir + "/inputs.bin"), ys = load(dir + "/expected.bin"),
         ts = load(dir + "/thresholds.bin");
    const size_t trials = xs.size() / (M * K);
    if (w.size() != K * N || ts.size() != 1024 || trials == 0 || ys.size() != trials * M * N) {
        std::puts("FAIL: the files do not have the expected sizes");
        return 1;
    }
    int32_t thresholds[256];
    std::memcpy(thresholds, ts.data(), sizeof thresholds);
    Vhls_onnx_layer dut;
    reset(dut);
    long cycles = 0, saturated = 0;
    for (size_t t = 0; t < trials; t++) {
        uint8_t y[M * N], next_x = 0, next_w = 0;
        int32_t next_t = 0;
        std::memset(y, 0x55, sizeof y);
        cycles = run(dut, [&] {
            next_x = xs[t * M * K + dut.o_x_addr];
            next_w = w[dut.o_w_addr];
            next_t = thresholds[dut.o_t_addr];
            if (dut.o_y_we) y[dut.o_y_addr] = dut.o_y_wdata;
            return [&] { dut.i_x_rdata = next_x; dut.i_w_rdata = next_w; dut.i_t_rdata = next_t; dut.i_y_rdata = 0; };
        });
        for (int i = 0; i < M * N; i++) {
            if (dut.o_error || y[i] != ys[t * M * N + i]) {
                std::printf("FAIL: trial %zu element %d: got %d, want %d\n", t, i, (int8_t)y[i], (int8_t)ys[t * M * N + i]);
                return 1;
            }
            saturated += y[i] == 127 || y[i] == 128;
        }
    }
    std::printf("ok: %zu trials of %dx%dx%d equal onnxruntime, %ld cycles each, %ld%% of the outputs saturated\n", trials,
                M, K, N, cycles, 100 * saturated / (long)(trials * M * N));
}
