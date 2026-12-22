// Runs the generated module on the inputs of make_model.py and compares each output byte with onnxruntime's.
#include "../hls/tb.h"
#include "Vhls_onnx_model.h"
#include "dims.h"
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

static std::vector<uint8_t> load(const std::string &path, size_t size) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(in), {});
    if (bytes.size() != size) {
        std::printf("FAIL: %s has %zu bytes, not %zu\n", path.c_str(), bytes.size(), size);
        std::exit(1);
    }
    return bytes;
}

using Row = std::remove_reference_t<decltype(Vhls_onnx_model::i_x_rdata)>; // LANES elements
static Row row(const uint8_t *from, int address) {
    Row r;
    static_assert(sizeof r == LANES);
    std::memcpy(&r, from + address * LANES, LANES);
    return r;
}

int main(int argc, char **argv) {
    std::string dir = argv[1];
    const size_t trials = std::atoi(argv[2]);
    auto xs = load(dir + "/inputs.bin", trials * M * K), ys = load(dir + "/expected.bin", trials * M * N);
#define DECLARE_LAYER(i)                                                                                       \
    auto w##i = load(dir + "/weights" #i ".bin", W##i);                                                        \
    int32_t t##i[256];                                                                                         \
    std::memcpy(t##i, load(dir + "/thresholds" #i ".bin", sizeof t##i).data(), sizeof t##i);                   \
    Row next_w##i = 0;                                                                                         \
    int32_t next_t##i = 0;
    FOR_LAYERS(DECLARE_LAYER)
    Vhls_onnx_model dut;
    reset(dut);
    long cycles = 0;
    std::set<int> seen;
    for (size_t trial = 0; trial < trials; trial++) {
        uint8_t y[M * N], next_y = 0;
        Row next_x = 0;
        std::memset(y, 0x55, sizeof y);
#define DECLARE_HIDDEN(i)                                                                                      \
    uint8_t h##i[H##i];                                                                                        \
    Row next_h##i = 0;                                                                                         \
    std::memset(h##i, 0x55, sizeof h##i);
        FOR_HIDDEN(DECLARE_HIDDEN)
        cycles = run(dut, [&] {
            next_x = row(&xs[trial * M * K], dut.o_x_addr);
            next_y = y[dut.o_y_addr];
            if (dut.o_y_we) y[dut.o_y_addr] = dut.o_y_wdata;
#define READ_LAYER(i)                                                                                          \
    next_w##i = row(w##i.data(), dut.o_w##i##_addr);                                                           \
    next_t##i = t##i[dut.o_t##i##_addr];
            FOR_LAYERS(READ_LAYER)
#define ACCESS_HIDDEN(i)                                                                                       \
    next_h##i = row(h##i, dut.o_h##i##_addr);                                                                  \
    for (int l = 0; l < LANES; l++)                                                                            \
        if (dut.o_h##i##_we >> l & 1) h##i[dut.o_h##i##_addr * LANES + l] = dut.o_h##i##_wdata >> 8 * l;
            FOR_HIDDEN(ACCESS_HIDDEN)
            return [&] {
                dut.i_x_rdata = next_x;
                dut.i_y_rdata = next_y;
#define DRIVE_LAYER(i)                                                                                         \
    dut.i_w##i##_rdata = next_w##i;                                                                            \
    dut.i_t##i##_rdata = next_t##i;
                FOR_LAYERS(DRIVE_LAYER)
#define DRIVE_HIDDEN(i) dut.i_h##i##_rdata = next_h##i;
                FOR_HIDDEN(DRIVE_HIDDEN)
            };
        });
        for (int i = 0; i < M * N; i++) {
            if (dut.o_error || y[i] != ys[trial * M * N + i]) {
                std::printf("FAIL: trial %zu element %d: got %d, want %d\n", trial, i, (int8_t)y[i],
                            (int8_t)ys[trial * M * N + i]);
                return 1;
            }
            seen.insert(y[i]);
        }
    }
    std::printf("ok: %zu trials of %d layer(s), %dx%d to %dx%d, %d a cycle, equal onnxruntime, %ld cycles each, %zu distinct outputs\n",
                trials, LAYERS, M, K, M, N, LANES, cycles, seen.size());
}
