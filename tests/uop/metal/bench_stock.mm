// The Metal back end beside what Apple ships for the same work: MPSMatrixMultiplication, MPSGraph and Accelerate (bench_mlx.py has MLX).
//   bench_stock [name]     only the workloads whose name has `name` in it
// Each line: the median wall time of 40 runs after 10, from a command buffer to its end, with the inputs in the device's buffers, and the
// largest difference from the Metal back end's fp32 result, relative to the largest element. Compiling is not in the times.
#define ACCELERATE_NEW_LAPACK
#import <Accelerate/Accelerate.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <MetalPerformanceShadersGraph/MetalPerformanceShadersGraph.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "nfcuop_metal.hpp"
#include "nfcuop_ut.hpp"

using namespace nfcuop;
using Floats = std::vector<float>;
using T = MPSGraphTensor*;

static double median_ms(const std::function<void()>& f) {
  std::vector<double> ts;
  for (int k = 0; k < 50; k++) {
    @autoreleasepool {
      const auto t0 = std::chrono::steady_clock::now();
      f();
      if (k >= 10) ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
  }
  std::sort(ts.begin(), ts.end());
  return ts[ts.size() / 2];
}
static Floats random_floats(size_t n, unsigned seed, float scale = 1) {
  std::mt19937 r(seed);
  std::normal_distribution<float> d(0, scale);
  Floats v(n);
  for (float& x : v) x = d(r);
  return v;
}
static NSArray<NSNumber*>* shape_of(const Shape& s) {
  NSMutableArray* a = [NSMutableArray array];
  for (int64_t d : s) [a addObject:@(d)];
  return a;
}

struct Input { std::string name; Shape shape; Floats data; };
struct Work {
  std::string name;
  std::vector<Input> inputs;   // sorted by name
  Shape out;
  std::function<ut::Tensor(ut::Session&, std::map<std::string, ut::Tensor>&)> ours;
  std::function<T(MPSGraph*, std::map<std::string, T>&)> graph;
  bool product = false;   // of the inputs a and b, of two axes: for MPSMatrixMultiplication and Accelerate
};

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static Floats expected;

static double difference(const Floats& got) {
  double top = 0, most = 0;
  for (size_t k = 0; k < got.size(); k++) {
    top = std::max(top, std::fabs(static_cast<double>(expected[k])));
    const double d = std::fabs(static_cast<double>(got[k]) - expected[k]);
    if (!(d <= most)) most = d;
  }
  return most / top;
}
static void report(const Work& w, const char* who, double ms, const Floats& got) {
  std::printf("%-24s %-28s %8.3f ms   difference %.1e\n", w.name.c_str(), who, ms, difference(got));
  std::fflush(stdout);
}
static size_t count_of(const Shape& s) { return static_cast<size_t>(numel(s)); }
static std::vector<__fp16> halves(const Floats& f) { return std::vector<__fp16>(f.begin(), f.end()); }
static id<MTLBuffer> buffer(const Floats& f, bool half) {
  if (!half) return [device newBufferWithBytes:f.data() length:f.size() * 4 options:MTLResourceStorageModeShared];
  const auto h = halves(f);
  return [device newBufferWithBytes:h.data() length:h.size() * 2 options:MTLResourceStorageModeShared];
}
static Floats floats(id<MTLBuffer> b, size_t n, bool half) {
  if (half) return Floats(static_cast<__fp16*>(b.contents), static_cast<__fp16*>(b.contents) + n);
  return Floats(static_cast<float*>(b.contents), static_cast<float*>(b.contents) + n);
}

static void ours(const Work& w, bool half) try {
  ut::Session s;
  std::map<std::string, ut::Tensor> in;
  MetalOptions o;
  o.fp16 = half;
  for (const Input& i : w.inputs) {
    in.emplace(i.name, s.placeholder(i.name, i.shape));
    if (half) o.half_inputs.insert(i.name);
  }
  const auto m = MetalModule::build(render_metal({w.ours(s, in).uop()}, o));
  std::vector<std::vector<__fp16>> h;
  std::vector<const void*> from;
  for (const CInput& c : m->program().inputs)
    for (const Input& i : w.inputs)
      if (i.name == c.name) {
        if (c.half) h.push_back(halves(i.data));
        from.push_back(c.half ? static_cast<const void*>(h.back().data()) : i.data.data());
      }
  Floats out(count_of(w.out));
  m->run_raw(from, {out.data()});
  if (expected.empty()) expected = out;
  m->time_ms(10);
  report(w, half ? "nfcuop fp16" : "nfcuop fp32", m->time_ms(40), out);
} catch (const Error& e) {
  if (!half) throw;
  std::printf("%-24s %-28s none: only products have a Float16 form\n", w.name.c_str(), "nfcuop fp16");
}

static void graph(const Work& w, bool half) {
  const MPSDataType type = half ? MPSDataTypeFloat16 : MPSDataTypeFloat32;
  MPSGraph* g = [MPSGraph new];
  std::map<std::string, T> in;
  NSMutableDictionary* types = [NSMutableDictionary dictionary];
  std::map<std::string, MPSGraphTensorData*> data;
  for (const Input& i : w.inputs) {
    T t = [g placeholderWithShape:shape_of(i.shape) dataType:type name:nil];
    in[i.name] = t;
    types[t] = [[MPSGraphShapedType alloc] initWithShape:shape_of(i.shape) dataType:type];
    data[i.name] = [[MPSGraphTensorData alloc] initWithMTLBuffer:buffer(i.data, half) shape:shape_of(i.shape) dataType:type];
  }
  T y = w.graph(g, in);
  MPSGraphExecutable* e = [g compileWithDevice:[MPSGraphDevice deviceWithMTLDevice:device] feeds:types targetTensors:@[ y ] targetOperations:nil compilationDescriptor:nil];
  NSMutableArray* feeds = [NSMutableArray array];
  for (T t in e.feedTensors)
    for (auto& i : in)
      if (i.second == t) [feeds addObject:data[i.first]];
  const size_t n = count_of(w.out);
  id<MTLBuffer> out = [device newBufferWithLength:n * (half ? 2 : 4) options:MTLResourceStorageModeShared];
  NSArray* results = @[ [[MPSGraphTensorData alloc] initWithMTLBuffer:out shape:shape_of(w.out) dataType:type] ];
  const double ms = median_ms([&] {
    MPSGraphExecutableExecutionDescriptor* d = [MPSGraphExecutableExecutionDescriptor new];
    d.waitUntilCompleted = YES;
    [e runWithMTLCommandQueue:queue inputsArray:feeds resultsArray:results executionDescriptor:d];
  });
  report(w, half ? "MPSGraph fp16" : "MPSGraph fp32", ms, floats(out, n, half));
}

static void matrix(const Work& w, bool half) {
  const MPSDataType type = half ? MPSDataTypeFloat16 : MPSDataTypeFloat32;
  const NSUInteger size = half ? 2 : 4;
  auto of = [&](id<MTLBuffer> b, int64_t rows, int64_t cols) {
    MPSMatrixDescriptor* d = [MPSMatrixDescriptor matrixDescriptorWithRows:static_cast<NSUInteger>(rows) columns:static_cast<NSUInteger>(cols)
                                                                  rowBytes:static_cast<NSUInteger>(cols) * size dataType:type];
    return [[MPSMatrix alloc] initWithBuffer:b descriptor:d];
  };
  const Shape &a = w.inputs[0].shape, &b = w.inputs[1].shape;
  id<MTLBuffer> out = [device newBufferWithLength:count_of(w.out) * size options:MTLResourceStorageModeShared];
  MPSMatrix *A = of(buffer(w.inputs[0].data, half), a[0], a[1]), *B = of(buffer(w.inputs[1].data, half), b[0], b[1]), *C = of(out, a[0], b[1]);
  MPSMatrixMultiplication* k = [[MPSMatrixMultiplication alloc] initWithDevice:device resultRows:static_cast<NSUInteger>(a[0])
                                                                 resultColumns:static_cast<NSUInteger>(b[1]) interiorColumns:static_cast<NSUInteger>(a[1])];
  const double ms = median_ms([&] {
    id<MTLCommandBuffer> c = [queue commandBuffer];
    [k encodeToCommandBuffer:c leftMatrix:A rightMatrix:B resultMatrix:C];
    [c commit];
    [c waitUntilCompleted];
  });
  report(w, half ? "MPSMatrix fp16" : "MPSMatrix fp32", ms, floats(out, count_of(w.out), half));
}

static void accelerate(const Work& w) {
  const Shape &a = w.inputs[0].shape, &b = w.inputs[1].shape;
  Floats out(count_of(w.out));
  const double ms = median_ms([&] {
    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, static_cast<int>(a[0]), static_cast<int>(b[1]), static_cast<int>(a[1]), 1, w.inputs[0].data.data(),
                static_cast<int>(a[1]), w.inputs[1].data.data(), static_cast<int>(b[1]), 0, out.data(), static_cast<int>(b[1]));
  });
  report(w, "Accelerate fp32 (CPU)", ms, out);
}

// The inputs, for bench_mlx.py: random_floats is not numpy's
static void save(const Work& w, const std::string& dir) {
  auto put = [&](const std::string& name, const Floats& f) {
    FILE* o = std::fopen((dir + "/" + name + ".f32").c_str(), "wb");
    if (!o || std::fwrite(f.data(), 4, f.size(), o) != f.size()) throw Error("cannot write to " + dir);
    std::fclose(o);
  };
  std::string base = w.name;
  std::replace(base.begin(), base.end(), ' ', '_');
  for (const Input& i : w.inputs) put(base + "." + i.name, i.data);
  put(base + ".out", expected);
}

int main(int argc, char** argv) {
  @autoreleasepool {
    const std::string only = argc > 1 ? argv[1] : "", dir = argc > 2 ? argv[2] : "";
    std::string why;
    if (!metal_available(&why)) { std::printf("SKIP: %s\n", why.c_str()); return 0; }
    device = MTLCreateSystemDefaultDevice();
    queue = [device newCommandQueue];
    std::vector<Work> works;
    for (const auto& z : std::vector<Shape>{{512, 512, 512}, {1024, 1024, 1024}, {2048, 2048, 2048}, {4096, 4096, 4096}, {1, 4096, 4096}, {32, 2048, 4096}}) {
      Work w;
      w.name = "matmul " + std::to_string(z[0]) + "x" + std::to_string(z[1]) + "x" + std::to_string(z[2]);
      w.inputs = {{"a", {z[0], z[1]}, random_floats(static_cast<size_t>(z[0] * z[1]), 1)}, {"b", {z[1], z[2]}, random_floats(static_cast<size_t>(z[1] * z[2]), 2, 0.05f)}};
      w.out = {z[0], z[2]};
      w.product = true;
      w.ours = [](ut::Session&, std::map<std::string, ut::Tensor>& in) { return ut::matmul(in.at("a"), in.at("b")); };
      w.graph = [](MPSGraph* g, std::map<std::string, T>& in) { return [g matrixMultiplicationWithPrimaryTensor:in["a"] secondaryTensor:in["b"] name:nil]; };
      works.push_back(w);
    }
    {
      Work w;
      w.name = "matmul 256 of 64x64x64";
      w.inputs = {{"a", {256, 64, 64}, random_floats(256 * 64 * 64, 1)}, {"b", {256, 64, 64}, random_floats(256 * 64 * 64, 2, 0.05f)}};
      w.out = {256, 64, 64};
      w.ours = [](ut::Session&, std::map<std::string, ut::Tensor>& in) { return ut::matmul(in.at("a"), in.at("b")); };
      w.graph = [](MPSGraph* g, std::map<std::string, T>& in) { return [g matrixMultiplicationWithPrimaryTensor:in["a"] secondaryTensor:in["b"] name:nil]; };
      works.push_back(w);
    }
    {   // 12 heads of 64, 1024 tokens
      Work w;
      w.name = "attention 12x1024x64";
      const Shape s{12, 1024, 64};
      w.inputs = {{"k", s, random_floats(count_of(s), 1)}, {"q", s, random_floats(count_of(s), 2)}, {"v", s, random_floats(count_of(s), 3)}};
      w.out = s;
      w.ours = [](ut::Session&, std::map<std::string, ut::Tensor>& in) {
        const auto e = (ut::matmul(in.at("q"), in.at("k").swapaxes(1, 2)) * 0.125);
        const auto x = (e - e.max(2, true)).exp();
        return ut::matmul(x / x.sum(2, true), in.at("v"));
      };
      w.graph = [](MPSGraph* g, std::map<std::string, T>& in) {
        T e = [g matrixMultiplicationWithPrimaryTensor:in["q"] secondaryTensor:[g transposeTensor:in["k"] dimension:1 withDimension:2 name:nil] name:nil];
        e = [g multiplicationWithPrimaryTensor:e secondaryTensor:[g constantWithScalar:0.125 dataType:e.dataType] name:nil];
        return [g matrixMultiplicationWithPrimaryTensor:[g softMaxWithTensor:e axis:2 name:nil] secondaryTensor:in["v"] name:nil];
      };
      works.push_back(w);
    }
    {
      Work w;
      w.name = "softmax 4096x1024";
      w.inputs = {{"x", {4096, 1024}, random_floats(4096 * 1024, 1)}};
      w.out = {4096, 1024};
      w.ours = [](ut::Session&, std::map<std::string, ut::Tensor>& in) {
        const auto& e = in.at("x");
        const auto x = (e - e.max(1, true)).exp();
        return x / x.sum(1, true);
      };
      w.graph = [](MPSGraph* g, std::map<std::string, T>& in) { return [g softMaxWithTensor:in["x"] axis:1 name:nil]; };
      works.push_back(w);
    }
    {
      Work w;
      w.name = "elementwise 2048x2048";   // (x y + tanh x) / (1 + y y)
      w.inputs = {{"x", {2048, 2048}, random_floats(2048 * 2048, 1)}, {"y", {2048, 2048}, random_floats(2048 * 2048, 2)}};
      w.out = {2048, 2048};
      w.ours = [](ut::Session&, std::map<std::string, ut::Tensor>& in) {
        const auto &x = in.at("x"), &y = in.at("y");
        return (x * y + x.tanh()) / (y * y + 1.0);
      };
      w.graph = [](MPSGraph* g, std::map<std::string, T>& in) {
        T x = in["x"], y = in["y"];
        T n = [g additionWithPrimaryTensor:[g multiplicationWithPrimaryTensor:x secondaryTensor:y name:nil] secondaryTensor:[g tanhWithTensor:x name:nil] name:nil];
        T d = [g additionWithPrimaryTensor:[g multiplicationWithPrimaryTensor:y secondaryTensor:y name:nil] secondaryTensor:[g constantWithScalar:1 dataType:x.dataType] name:nil];
        return [g divisionWithPrimaryTensor:n secondaryTensor:d name:nil];
      };
      works.push_back(w);
    }
    {
      Work w;
      w.name = "sum of rows 4096x4096";
      w.inputs = {{"x", {4096, 4096}, random_floats(4096 * 4096, 1)}};
      w.out = {4096, 1};
      w.ours = [](ut::Session&, std::map<std::string, ut::Tensor>& in) { return in.at("x").sum(1, true); };
      w.graph = [](MPSGraph* g, std::map<std::string, T>& in) { return [g reductionSumWithTensor:in["x"] axis:1 name:nil]; };
      works.push_back(w);
    }
    std::printf("%s\n", device.name.UTF8String);
    for (const Work& w : works) {
      if (w.name.find(only) == std::string::npos) continue;
      expected.clear();
      for (const bool half : {false, true}) {
        ours(w, half);
        if (w.product) matrix(w, half);
        graph(w, half);
      }
      if (w.product) accelerate(w);
      if (!dir.empty()) save(w, dir);
    }
  }
  return 0;
}
