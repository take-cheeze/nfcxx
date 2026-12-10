// Runs an ONNX model with render_opencl, with and without XMX: render and build times, the run time, the slowest kernels, and the
// outputs against reference data.
//   bench_onnx model.onnx [dir]
// dir/in/<input>.bin are the inputs (raw row-major, the input's dtype; random normal * 0.1 for a missing one) and dir/ref/<output>.bin
// the reference outputs (compared by relative L2 error). The device is the one of NFCUOP_OPENCL_* (nfcuop_opencl.hpp).
// BENCH_C=1 also runs the C back end on the same inputs, BENCH_DUMP=<prefix> writes the sources (<prefix>.cl, <prefix>.xmx.cl),
// BENCH_TOP=<n> lists n kernels instead of 10, BENCH_MATMUL=bf16|fp16 sets OpenCLOptions::matmul.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "nfcuop_hir.hpp"
#include "nfcuop_opencl.hpp"
#include "nfcuop_ut.hpp"

using namespace nfcuop;

static bool read_file(const std::string& path, std::string* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  *out = ss.str();
  return true;
}

static int64_t bytes_of(DType d) { return d == DType::Float64 || d == DType::Int64 ? 8 : d == DType::Bool || d == DType::Int8 ? 1 : 4; }

static double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: bench_onnx model.onnx [dir]\n"); return 2; }
  const std::string dir = argc > 2 ? argv[2] : "";
  std::string model;
  if (!read_file(argv[1], &model)) { std::fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
  std::vector<int> outs;
  double t = now_s();
  hir::Graph g = hir::Graph::from_onnx(model, &outs);
  ut::Session s;
  hir::Lowerer lw(g, s);
  std::vector<const UOp*> roots;
  for (int o : outs) roots.push_back(graph_rewrite(s.graph(), symbolic(), lw.get(o).uop()));
  std::printf("import + lower + symbolic: %.2f s, %zu outputs\n", now_s() - t, roots.size());
  std::vector<std::vector<float>> first_out;
  if (std::getenv("BENCH_C") && !dir.empty()) {   // the C backend (the interpreter's bits) on the same inputs
    const CProgram cp = render_c(roots);
    auto cm = CModule::compile(cp);
    std::map<std::string, Array> feeds;
    for (const CInput& ci : cp.inputs) {
      std::string raw;
      if (s.buffers().count(ci.name)) { feeds[ci.name] = s.buffers().at(ci.name); continue; }
      if (!read_file(dir + "/in/" + ci.name + ".bin", &raw)) { std::fprintf(stderr, "no %s\n", ci.name.c_str()); return 2; }
      std::vector<double> v(static_cast<size_t>(numel(ci.shape)));
      for (size_t i = 0; i < v.size(); i++) v[i] = reinterpret_cast<const float*>(raw.data())[i];
      feeds[ci.name] = Array::from_doubles(ci.dtype, ci.shape, v);
    }
    const std::vector<Array> co = cm->run(feeds);
    for (size_t k = 0; k < co.size(); k++) {
      std::string raw;
      const std::string nm = g.value(outs[k]).name;
      if (!read_file(dir + "/ref/" + nm + ".bin", &raw)) continue;
      const float* ref = reinterpret_cast<const float*>(raw.data());
      double num = 0, den = 0;
      for (size_t i = 0; i < co[k].data.size(); i++) { const double d = co[k].data[i].f - ref[i]; num += d * d; den += double(ref[i]) * ref[i]; }
      std::printf("  C backend: output %-22s vs ref %.2e\n", nm.c_str(), std::sqrt(num / std::max(den, 1e-300)));
    }
  }
  for (bool xmx : {false, true}) {
    OpenCLOptions opt;
    opt.xmx = xmx;
    if (const char* mp = std::getenv("BENCH_MATMUL")) {   // tf32 (default), bf16 or fp16
      const std::string v = mp;
      opt.matmul = v == "bf16" ? MatmulPrecision::BF16 : v == "fp16" ? MatmulPrecision::FP16 : MatmulPrecision::TF32;
    }
    t = now_s();
    OpenCLProgram p = render_opencl(roots, opt);
    const double render = now_s() - t;
    if (std::getenv("BENCH_DUMP")) {
      std::ofstream(std::string(std::getenv("BENCH_DUMP")) + (xmx ? ".xmx.cl" : ".cl")) << p.source << p.source256;
      for (const CInput& ci : p.inputs) std::printf("  input %s %s\n", ci.name.c_str(), to_string(ci.shape).c_str());
      std::printf("  arena %lld bytes, %zu kernels\n", static_cast<long long>(p.arena_bytes), p.kernels.size());
    }
    t = now_s();
    auto m = OpenCLModule::build(p);
    const double build = now_s() - t;
    std::printf("\n== xmx=%d: %zu kernels (%d on XMX), %d intermediates, arena %.1f MB; render %.2f s, build %.2f s on %s\n", xmx,
                p.kernels.size(), p.xmx_kernels, p.temporaries, static_cast<double>(p.arena_bytes) / 1e6, render, build, m->device_name().c_str());
    std::vector<std::vector<unsigned char>> in(p.inputs.size());
    std::vector<const void*> inp;
    std::mt19937 rng(0);
    std::normal_distribution<float> nd(0.0f, 0.1f);
    for (size_t k = 0; k < p.inputs.size(); k++) {
      const CInput& ci = p.inputs[k];
      in[k].resize(static_cast<size_t>(numel(ci.shape) * bytes_of(ci.dtype)));
      std::string raw;
      auto buf = s.buffers().find(ci.name);
      if (buf != s.buffers().end()) {   // a constant of the graph (an ONNX initializer)
        const Array& a = buf->second;
        for (size_t i = 0; i < a.data.size(); i++) {
          unsigned char* p = in[k].data() + i * static_cast<size_t>(bytes_of(a.dtype));
          switch (a.dtype) {
            case DType::Float32: { float v = static_cast<float>(a.data[i].f); std::memcpy(p, &v, 4); break; }
            case DType::Float64: { double v = a.data[i].f; std::memcpy(p, &v, 8); break; }
            case DType::Int32: { int32_t v = static_cast<int32_t>(a.data[i].i); std::memcpy(p, &v, 4); break; }
            case DType::Int64: { int64_t v = a.data[i].i; std::memcpy(p, &v, 8); break; }
            case DType::Bool: case DType::Int8: { int8_t v = static_cast<int8_t>(a.data[i].i); std::memcpy(p, &v, 1); break; }
          }
        }
      } else if (!dir.empty() && read_file(dir + "/in/" + ci.name + ".bin", &raw)) {
        if (raw.size() != in[k].size()) { std::fprintf(stderr, "%s: %zu bytes, expected %zu\n", ci.name.c_str(), raw.size(), in[k].size()); return 2; }
        std::memcpy(in[k].data(), raw.data(), raw.size());
      } else if (ci.dtype == DType::Float32) {
        float* f = reinterpret_cast<float*>(in[k].data());
        for (int64_t i = 0; i < numel(ci.shape); i++) f[i] = nd(rng);
      }
      inp.push_back(in[k].data());
    }
    std::vector<std::vector<float>> out(p.outputs.size());
    std::vector<void*> outp;
    for (size_t k = 0; k < p.outputs.size(); k++) {
      out[k].resize(static_cast<size_t>(numel(p.outputs[k].shape)));   // Float32 outputs (the layer graphs')
      outp.push_back(out[k].data());
    }
    m->run_raw(inp, outp);
    std::vector<double> kus = m->kernel_us();
    m->run_raw(inp, outp);
    kus = m->kernel_us();
    const double ms = m->time_ms(7);
    double total = 0, xmx_us = 0, xmx_flops = 0;
    for (size_t k = 0; k < kus.size(); k++) {
      total += kus[k];
      if (p.kernels[k].xmx) { xmx_us += kus[k]; xmx_flops += p.kernels[k].flops; }
    }
    std::printf("run: %.2f ms wall (median of 7), %.2f ms in kernels; XMX kernels %.2f ms at %.1f TFLOPS\n", ms, total / 1e3, xmx_us / 1e3,
                xmx_us > 0 ? xmx_flops / (xmx_us * 1e-6) / 1e12 : 0.0);
    std::vector<size_t> idx(kus.size());
    for (size_t k = 0; k < idx.size(); k++) idx[k] = k;
    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return kus[a] > kus[b]; });
    for (size_t r = 0; r < std::min<size_t>(std::getenv("BENCH_TOP") ? std::atoi(std::getenv("BENCH_TOP")) : 10, idx.size()); r++) {
      const OpenCLKernel& k = p.kernels[idx[r]];
      std::printf("  %8.3f ms  %-5s %s", kus[idx[r]] / 1e3, k.name.c_str(), k.label.c_str());
      if (k.flops > 0) std::printf("  %.1f TFLOPS", k.flops / (kus[idx[r]] * 1e-6) / 1e12);
      std::printf("\n");
    }
    for (size_t k = 0; k < out.size(); k++) {
      const std::string nm = g.value(outs[k]).name;
      std::string raw;
      auto rel = [&](const float* ref) {
        double num = 0, den = 0;
        for (size_t i = 0; i < out[k].size(); i++) { num += (out[k][i] - ref[i]) * double(out[k][i] - ref[i]); den += double(ref[i]) * ref[i]; }
        return std::sqrt(num / std::max(den, 1e-300));
      };
      std::printf("  output %-22s", nm.c_str());
      if (!dir.empty() && read_file(dir + "/ref/" + nm + ".bin", &raw) && raw.size() == out[k].size() * 4)
        std::printf(" vs ref %.2e", rel(reinterpret_cast<const float*>(raw.data())));
      if (xmx && k < first_out.size()) std::printf("  vs fp32 %.2e", rel(first_out[k].data()));
      std::printf("\n");
    }
    if (!xmx) first_out = out;
  }
  return 0;
}
