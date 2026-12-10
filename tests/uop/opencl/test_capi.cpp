// The C API (lib/uop/nfcuop_capi.cpp) on the OpenCL device: an ONNX model with an initializer runs on the caller's device
// buffers, an accumulator updated in place (its input and output one buffer) across two runs, and a second model shares the
// context's scratch arena. Prints SKIP without an OpenCL GPU with DPAS.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nfcuop_hir.hpp"
#include "nfcuop_opencl.hpp"

using namespace nfcuop;

extern "C" {
const char* nfc_last_error();
void* nfc_ctx_open();
void nfc_ctx_close(void*);
void* nfc_alloc(void*, size_t);
int nfc_free(void*, void*);
int nfc_write(void*, void*, const void*, size_t, size_t);
int nfc_read(void*, void*, void*, size_t, size_t);
int nfc_zero(void*, void*, size_t);
int nfc_finish(void*);
void* nfc_model_new(void*, const void*, size_t, const char*);
const char* nfc_model_info(void*);
int nfc_model_run(void*, void* const*, void* const*, int);
void nfc_model_free(void*);
}

static int checks = 0, failed = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    checks++;                                                            \
    if (!(c)) {                                                          \
      failed++;                                                          \
      std::printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #c, nfc_last_error()); \
    }                                                                    \
  } while (0)

static Array f32(const Shape& s, const std::vector<double>& v) { return Array::from_doubles(DType::Float32, s, v); }

int main() {
  std::string why;
  bool dpas = false;
  if (!opencl_available(&why, &dpas) || !dpas) {
    std::printf("SKIP test_capi: %s\n", why.empty() ? "no DPAS" : why.c_str());
    return 0;
  }
  const int64_t M = 64, K = 48, N = 32;
  std::vector<double> xv(M * K), wv(K * N), sv(N);
  for (size_t i = 0; i < xv.size(); i++) xv[i] = std::sin(0.1 * static_cast<double>(i));
  for (size_t i = 0; i < wv.size(); i++) wv[i] = std::cos(0.07 * static_cast<double>(i));
  for (size_t i = 0; i < sv.size(); i++) sv[i] = 0.5 + 0.01 * static_cast<double>(i);
  // y = (x @ w) * s (s an initializer); acc.next = acc + y (in place)
  hir::Graph g;
  int x = g.add_input("x", DType::Float32, {M, K}), w = g.add_input("w", DType::Float32, {K, N});
  int acc = g.add_input("acc", DType::Float32, {M, N});
  int s = g.add_initializer("s", f32({N}, sv));
  int y = g.add_node("Mul", {g.add_node("MatMul", {x, w}), s}, {}, "y");
  int nx = g.add_node("Add", {acc, y}, {}, "acc.next");
  const std::string onnx = g.to_onnx({y, nx});
  // the reference: Float64 on the host
  std::vector<double> ref(M * N, 0.0);
  for (int64_t i = 0; i < M; i++)
    for (int64_t j = 0; j < N; j++) {
      double a = 0;
      for (int64_t k = 0; k < K; k++) a += xv[i * K + k] * wv[k * N + j];
      ref[i * N + j] = a * sv[j];
    }
  void* c = nfc_ctx_open();
  CHECK(c);
  if (!c) return 1;
  for (const char* prec : {"fp16", "tf32"}) {
    void* m = nfc_model_new(c, onnx.data(), onnx.size(), prec);
    CHECK(m);
    if (!m) continue;
    const std::string info = nfc_model_info(m);   // inputs sorted by name, the initializer left out
    CHECK(info.find("\"name\": \"acc\"") < info.find("\"name\": \"w\"") && info.find("\"name\": \"s\"") == std::string::npos);
    std::vector<float> xf(xv.begin(), xv.end()), wf(wv.begin(), wv.end());
    void* bx = nfc_alloc(c, xf.size() * 4);
    void* bw = nfc_alloc(c, wf.size() * 4);
    void* ba = nfc_alloc(c, M * N * 4);
    void* by = nfc_alloc(c, M * N * 4);
    CHECK(nfc_write(c, bx, xf.data(), xf.size() * 4, 0) && nfc_write(c, bw, wf.data(), wf.size() * 4, 0) && nfc_zero(c, ba, M * N * 4));
    void* ins[] = {ba, bw, bx};   // the inputs sorted by name: acc, w, x
    void* outs[] = {by, ba};      // y, and acc.next in acc's buffer
    CHECK(nfc_model_run(m, ins, outs, 0));
    CHECK(nfc_model_run(m, ins, outs, 1));
    std::vector<float> got(M * N), yg(M * N);
    CHECK(nfc_read(c, ba, got.data(), got.size() * 4, 0) && nfc_read(c, by, yg.data(), yg.size() * 4, 0));
    double num = 0, den = 0, numy = 0;
    for (size_t i = 0; i < got.size(); i++) {
      num += (got[i] - 2 * ref[i]) * (got[i] - 2 * ref[i]);
      numy += (yg[i] - ref[i]) * (yg[i] - ref[i]);
      den += ref[i] * ref[i];
    }
    std::printf("test_capi %s: y %.2e, acc after two runs %.2e (relative L2)\n", prec, std::sqrt(numy / den), std::sqrt(num / (4 * den)));
    CHECK(std::sqrt(numy / den) < 4e-3 && std::sqrt(num / (4 * den)) < 4e-3);   // 10-bit operands, as test_opencl
    // a bad binding is an error, not a crash
    void* none[] = {nullptr, bw, bx};
    CHECK(!nfc_model_run(m, none, outs, 1) && std::strstr(nfc_last_error(), "no buffer"));
    for (void* b : {bx, bw, ba, by}) nfc_free(c, b);
    nfc_model_free(m);
  }
  CHECK(!nfc_model_new(c, "junk", 4, "fp16"));
  nfc_ctx_close(c);
  std::printf("test_capi: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
