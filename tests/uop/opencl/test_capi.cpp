// The C API (lib/uop/nfcuop_capi.cpp) on the OpenCL device: an ONNX model with an initializer runs on the caller's device
// buffers, an accumulator updated in place (its input and output one buffer) across two runs, and a second model shares the
// context's scratch arena. A weight given in 16 bits (nfc_model_new2's half inputs) matches the Float32 one, and a half input
// that something other than a matmul reads is refused. Prints SKIP without an OpenCL GPU with DPAS.
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nfcuop_hir.hpp"
#include "nfcuop_opencl.hpp"
#include "nfcuop_ut.hpp"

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
int nfc_copy_rows(void* c, void* src, void* dst, size_t row_bytes, const int64_t* rows, size_t n, size_t dst_offset);
int nfc_copy_rect(void* c, void* src, void* dst, size_t rows, size_t row_bytes, size_t src_offset, size_t src_pitch, size_t dst_offset,
                  size_t dst_pitch);
void* nfc_model_new2(void*, const void*, size_t, const char*, const char*);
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

// Float32 to fp16 or bf16 bits, rounded to nearest even (the host side of a half input)
static uint16_t bits16(float f, bool bf) {
  if (bf) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    return static_cast<uint16_t>((x + 0x7fffu + ((x >> 16) & 1)) >> 16);
  }
  const _Float16 h = static_cast<_Float16>(f);
  uint16_t b;
  std::memcpy(&b, &h, 2);
  return b;
}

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
  {
    // a weight [N, K] given in 16 bits, read as x @ wt^T (the trainer's layers): the same as Float32 operands rounded by the DPAS
    // load, so fp16 and bf16 meet the tolerance of the Float32 model
    hir::Graph h;
    int hx = h.add_input("x", DType::Float32, {M, K}), hw = h.add_input("wt", DType::Float32, {N, K});
    int hy = h.add_node("MatMul", {hx, h.add_node("Transpose", {hw}, {hir::Attribute::Ints("perm", {1, 0})})}, {}, "y");
    const std::string honnx = h.to_onnx({hy});
    std::vector<double> href(M * N, 0.0);
    std::vector<float> wtf(N * K), xf(xv.begin(), xv.end());
    for (int64_t j = 0; j < N; j++)
      for (int64_t k = 0; k < K; k++) wtf[j * K + k] = static_cast<float>(wv[k * N + j]);
    for (int64_t i = 0; i < M; i++)
      for (int64_t j = 0; j < N; j++) {
        double a = 0;
        for (int64_t k = 0; k < K; k++) a += xv[i * K + k] * wtf[j * K + k];
        href[i * N + j] = a;
      }
    for (const char* prec : {"fp16", "bf16"}) {
      const bool bf = std::string(prec) == "bf16";
      void* m = nfc_model_new2(c, honnx.data(), honnx.size(), prec, "wt");
      CHECK(m);
      if (!m) continue;
      const std::string info = nfc_model_info(m);
      CHECK(info.find(bf ? "\"dtype\": \"bfloat16\"" : "\"dtype\": \"float16\"") != std::string::npos);
      std::vector<uint16_t> w16(wtf.size());
      for (size_t i = 0; i < wtf.size(); i++) w16[i] = bits16(wtf[i], bf);
      void* bx = nfc_alloc(c, xf.size() * 4);
      void* bw = nfc_alloc(c, w16.size() * 2);
      void* by = nfc_alloc(c, M * N * 4);
      CHECK(nfc_write(c, bx, xf.data(), xf.size() * 4, 0) && nfc_write(c, bw, w16.data(), w16.size() * 2, 0));
      void* ins[] = {bw, bx};   // wt, x
      void* outs[] = {by};
      CHECK(nfc_model_run(m, ins, outs, 1));
      std::vector<float> yg(M * N);
      CHECK(nfc_read(c, by, yg.data(), yg.size() * 4, 0));
      double num = 0, den = 0;
      for (size_t i = 0; i < yg.size(); i++) {
        num += (yg[i] - href[i]) * (yg[i] - href[i]);
        den += href[i] * href[i];
      }
      std::printf("test_capi %s half weight: y %.2e (relative L2)\n", prec, std::sqrt(num / den));
      CHECK(std::sqrt(num / den) < (bf ? 2e-2 : 4e-3));   // bf16: a 7-bit mantissa
      // the host-array run rounds a half input itself: the same result
      OpenCLOptions opt;
      opt.matmul = bf ? MatmulPrecision::BF16 : MatmulPrecision::FP16;
      opt.half_inputs = {"wt"};
      std::vector<int> outs_i;
      hir::Graph hg = hir::Graph::from_onnx(honnx, &outs_i);
      ut::Session ss;
      hir::Lowerer lw(hg, ss);
      const OpenCLProgram p = render_opencl({graph_rewrite(ss.graph(), symbolic(), lw.get(outs_i[0]).uop())}, opt);
      CHECK(p.inputs.size() == 2 && p.inputs[0].name == "wt" && p.inputs[0].half == (bf ? 'b' : 'h'));
      std::vector<double> wtd(wtf.begin(), wtf.end());
      const std::vector<Array> host = OpenCLModule::build(p)->run({{"x", f32({M, K}, xv)}, {"wt", f32({N, K}, wtd)}});
      double diff = 0;
      for (size_t i = 0; i < yg.size(); i++) diff = std::max(diff, std::fabs(host[0].data[i].f - yg[i]));
      CHECK(diff == 0);
      for (void* b : {bx, bw, by}) nfc_free(c, b);
      nfc_model_free(m);
    }
    // outputs stored in 16 bits: a Float32 input's copy (a weight's 16-bit copy) and a computed value, exactly rounded
    {
      hir::Graph q, q2, q3;
      int qw = q.add_input("w", DType::Float32, {N, K});
      const std::string copy_onnx = q.to_onnx({q.add_node("Identity", {qw}, {}, "w16")});   // a weight's 16-bit copy
      int qw2 = q2.add_input("w", DType::Float32, {N, K});
      const std::string sq_onnx = q2.to_onnx({q2.add_node("Mul", {qw2, qw2}, {}, "sq16")});
      for (const char* prec : {"fp16", "bf16"}) {
        const bool bf = std::string(prec) == "bf16";
        for (int which = 0; which < 2; which++) {
          const std::string& qonnx = which ? sq_onnx : copy_onnx;
          void* m = nfc_model_new2(c, qonnx.data(), qonnx.size(), prec, which ? "sq16" : "w16");
          CHECK(m);
          if (!m) continue;
          const std::string info = nfc_model_info(m);
          const std::string want = bf ? "\"dtype\": \"bfloat16\"" : "\"dtype\": \"float16\"";
          CHECK(info.find(want, info.find("\"outputs\"")) != std::string::npos);
          void* bw = nfc_alloc(c, wtf.size() * 4);
          void* b16 = nfc_alloc(c, wtf.size() * 2);
          CHECK(nfc_write(c, bw, wtf.data(), wtf.size() * 4, 0));
          void* ins[] = {bw};
          void* outs[] = {b16};
          CHECK(nfc_model_run(m, ins, outs, 1));
          std::vector<uint16_t> g16(wtf.size());
          CHECK(nfc_read(c, b16, g16.data(), g16.size() * 2, 0));
          int bad = 0;
          for (size_t i = 0; i < wtf.size(); i++) bad += g16[i] != bits16(which ? wtf[i] * wtf[i] : wtf[i], bf);
          CHECK(bad == 0);
          for (void* b : {bw, b16}) nfc_free(c, b);
          nfc_model_free(m);
        }
      }
      // refused: tf32, and an input's copy that another kernel reads (it would read the 16-bit copy)
      CHECK(!nfc_model_new2(c, copy_onnx.data(), copy_onnx.size(), "tf32", "w16") && std::strstr(nfc_last_error(), "half outputs need xmx"));
      int qw3 = q3.add_input("w", DType::Float32, {N, K});
      const std::string both = q3.to_onnx({q3.add_node("Identity", {qw3}, {}, "w16"), q3.add_node("Mul", {qw3, qw3}, {}, "sq")});
      CHECK(!nfc_model_new2(c, both.data(), both.size(), "fp16", "w16") && std::strstr(nfc_last_error(), "no other kernel reads"));
    }
    // other kernels may read a half input too, converting as they load: a reduction over it and a Gather of its rows (an
    // embedding table that is also the lm_head)
    {
      hir::Graph g;
      int gx = g.add_input("x", DType::Float32, {M, K}), gw = g.add_input("wt", DType::Float32, {N, K});
      int gi = g.add_input("ids", DType::Int64, {3});
      int gy = g.add_node("MatMul", {gx, g.add_node("Transpose", {gw}, {hir::Attribute::Ints("perm", {1, 0})})}, {}, "y");
      int gz = g.add_node("Add", {gy, g.add_node("ReduceSum", {gw}, {hir::Attribute::Int("keepdims", 0)})}, {}, "z");
      int gg = g.add_node("Gather", {gw, gi}, {hir::Attribute::Int("axis", 0)}, "rows");
      const std::string gonnx = g.to_onnx({gz, gg});
      // refused: a half input that is also an output
      const std::string conly = g.to_onnx({gz, g.add_node("Identity", {gw}, {}, "wcopy")});
      CHECK(!nfc_model_new2(c, conly.data(), conly.size(), "fp16", "wt") && std::strstr(nfc_last_error(), "is also an output"));
      void* m = nfc_model_new2(c, gonnx.data(), gonnx.size(), "fp16", "wt");
      CHECK(m);
      if (m) {
        std::vector<uint16_t> w16(wtf.size());
        double wsum = 0;
        for (size_t i = 0; i < wtf.size(); i++) {
          w16[i] = bits16(wtf[i], false);
          wsum += static_cast<double>(static_cast<float>(static_cast<_Float16>(wtf[i])));
        }
        const int64_t ids[3] = {N - 1, 0, 2};
        void* bx = nfc_alloc(c, xf.size() * 4);
        void* bw = nfc_alloc(c, w16.size() * 2);
        void* bi = nfc_alloc(c, sizeof(ids));
        void* bz = nfc_alloc(c, M * N * 4);
        void* br = nfc_alloc(c, 3 * K * 4);
        CHECK(nfc_write(c, bx, xf.data(), xf.size() * 4, 0) && nfc_write(c, bw, w16.data(), w16.size() * 2, 0) &&
              nfc_write(c, bi, ids, sizeof(ids), 0));
        std::vector<void*> ins(3);   // in the info's input order
        const std::string info = nfc_model_info(m);
        const size_t px = info.find("\"x\""), pw = info.find("\"wt\""), pi = info.find("\"ids\"");
        std::vector<std::pair<size_t, void*>> order = {{px, bx}, {pw, bw}, {pi, bi}};
        std::sort(order.begin(), order.end());
        for (size_t i = 0; i < 3; i++) ins[i] = order[i].second;
        void* outs[] = {bz, br};
        CHECK(nfc_model_run(m, ins.data(), outs, 1));
        std::vector<float> zg(M * N), rg(3 * K);
        CHECK(nfc_read(c, bz, zg.data(), zg.size() * 4, 0) && nfc_read(c, br, rg.data(), rg.size() * 4, 0));
        double num = 0, den = 0;
        for (size_t i = 0; i < zg.size(); i++) {
          const double want = href[i] + wsum;
          num += (zg[i] - want) * (zg[i] - want);
          den += want * want;
        }
        CHECK(std::sqrt(num / den) < 4e-3);
        int bad = 0;
        for (int r = 0; r < 3; r++)
          for (int64_t k = 0; k < K; k++) bad += rg[r * K + k] != static_cast<float>(static_cast<_Float16>(wtf[ids[r] * K + k]));
        CHECK(bad == 0);
        for (void* b : {bx, bw, bi, bz, br}) nfc_free(c, b);
        nfc_model_free(m);
      }
    }
    // nfc_copy_rect: rows of a [4, 3] block into columns 2..4 of a [4, 8] buffer (a decode step's keys into a KV cache)
    {
      std::vector<float> src(12), dst(32, -1.0f), got(32);
      for (int i = 0; i < 12; i++) src[i] = static_cast<float>(i);
      void* bs = nfc_alloc(c, 48);
      void* bd = nfc_alloc(c, 128);
      CHECK(nfc_write(c, bs, src.data(), 48, 0) && nfc_write(c, bd, dst.data(), 128, 0));
      CHECK(nfc_copy_rect(c, bs, bd, 4, 12, 0, 12, 8, 32));
      CHECK(nfc_read(c, bd, got.data(), 128, 0));
      int bad = 0;
      for (int r = 0; r < 4; r++)
        for (int j = 0; j < 8; j++) bad += got[r * 8 + j] != (j >= 2 && j < 5 ? src[r * 3 + j - 2] : -1.0f);
      CHECK(bad == 0);
      nfc_free(c, bs);
      nfc_free(c, bd);
    }
    // nfc_copy_rows: rows 2, 0, 3 of a [4, 3] table into rows 1.. of a [4, 3] buffer
    {
      std::vector<float> src(12), dst(12, -1.0f), got(12);
      for (int i = 0; i < 12; i++) src[i] = static_cast<float>(i);
      const int64_t pick[3] = {2, 0, 3};
      void* bs = nfc_alloc(c, 48);
      void* bd = nfc_alloc(c, 48);
      CHECK(nfc_write(c, bs, src.data(), 48, 0) && nfc_write(c, bd, dst.data(), 48, 0));
      CHECK(nfc_copy_rows(c, bs, bd, 12, pick, 3, 12));
      CHECK(nfc_read(c, bd, got.data(), 48, 0));
      int bad = 0;
      for (int r = 0; r < 4; r++)
        for (int j = 0; j < 3; j++) bad += got[r * 3 + j] != (r == 0 ? -1.0f : src[pick[r - 1] * 3 + j]);
      CHECK(bad == 0);
      nfc_free(c, bs);
      nfc_free(c, bd);
    }
    // refused: an unknown name, and tf32
    CHECK(!nfc_model_new2(c, honnx.data(), honnx.size(), "fp16", "nope") && std::strstr(nfc_last_error(), "no such input"));
    CHECK(!nfc_model_new2(c, honnx.data(), honnx.size(), "tf32", "wt") && std::strstr(nfc_last_error(), "needs xmx"));
  }
  nfc_ctx_close(c);
  std::printf("test_capi: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
