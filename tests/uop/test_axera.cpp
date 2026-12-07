// Axera AX650 NPU lowering tests (lib/uop/nfcuop_axera.hpp): ScheduleIR planning, refusals,
// INT8 weight quantization (codes_of, llm_codes_of), DMA tile-table prediction, and TENG floats.
#include "nfcuop_axera.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#include "nfcuop.hpp"

using namespace nfcuop;

namespace {

int g_checks = 0;

void check_throws(const std::function<void()>& fn, const char* what) {
  bool threw = false;
  try {
    fn();
  } catch (const Error&) {
    threw = true;
  }
  if (!threw) {
    std::fprintf(stderr, "FAIL %s: expected Error\n", what);
    std::abort();
  }
  g_checks++;
}

void test_schedule_and_refusals() {
  // 1. Valid multi-op graph: Relu -> Add -> Permute -> ReduceSum
  {
    Graph g;
    auto x = g.var("x", DType::Float32, {1, 64, 56, 56});
    auto z = g.var("z", DType::Float32, {1, 64, 56, 56});
    auto r = g.max(x, g.fconst(DType::Float32, 0.0, {1, 64, 56, 56}));
    auto a = g.add(r, z);
    auto t = g.permute(a, {0, 2, 3, 1});
    auto s = g.reduce_sum(t, {1, 2});
    auto sched = plan_axera(std::vector<const UOp*>{s});
    assert(sched.inputs.size() == 2);
    assert(sched.outputs.size() == 1);
    assert(sched.kernels.size() == 4);
    assert(sched.kernels[0].chain == "Relu");
    assert(sched.kernels[1].chain == "Add");
    assert(sched.kernels[2].chain == "Transpose");
    assert(sched.kernels[3].chain == "ReduceSum");
    assert(sched.dependencies.size() == 3);
    assert(sched.memory_size > 0);
    std::string js = sched.to_json();
    assert(js.find("\"schema_version\": 1") != std::string::npos);
    assert(js.find("\"chain\": \"Relu\"") != std::string::npos);
    g_checks++;
  }

  // 2. Refusals: empty, scalar, constant/broadcast binary, unsupported op
  {
    Graph g;
    auto x = g.var("x", DType::Float32, {1, 64, 56, 56});
    auto c = g.fconst(DType::Float32, 1.0, {1, 64, 56, 56});
    auto b = g.var("b", DType::Float32, {1, 64, 1, 1});
    auto sc = g.var("sc", DType::Float32, {});

    check_throws([&] { plan_axera(std::vector<const UOp*>{}); }, "empty roots");
    check_throws([&] { plan_axera(std::vector<const UOp*>{sc}); }, "scalar shape");
    check_throws([&] { plan_axera(std::vector<const UOp*>{g.add(x, c)}); }, "binary const operand");
    check_throws([&] { plan_axera(std::vector<const UOp*>{g.add(x, g.expand(b, {1, 64, 56, 56}))}); }, "binary broadcast");
    check_throws([&] { plan_axera(std::vector<const UOp*>{g.exp2(x)}); }, "unsupported exp2");
  }
}

void test_quantizers() {
  // codes_of: 2 output channels, 4 elements each
  const float w[8] = {-1.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  auto q = axera_codes_of(w, 8, 2);
  // channel 0: peak=1.0, step=1/127.5 -> -128+128=0, 128, 64+128=192, 127? round(127.5)=128 -> clamp 127+128=255
  assert(q[0] == 0);
  assert(q[1] == 128);
  assert(q[2] == 192);
  assert(q[3] == 255);
  // channel 1: all zeros -> 128
  assert(q[4] == 128 && q[5] == 128 && q[6] == 128 && q[7] == 128);
  g_checks++;

  // llm_codes_of: extreme weight lands on 0, zero lands on 128
  const float lw[4] = {-2.0f, 0.0f, 1.0f, 2.0f};
  auto lq = axera_llm_codes_of(lw, 1, 4);
  assert(lq[0] == 0);
  assert(lq[1] == 128);
  g_checks++;
}

void test_tile_predictors() {
  // Untiled: [1, 32, 32, 32] -> 10 zeros
  auto u = axera_relu_tile_words({1, 32, 32, 32});
  assert(u.size() == 10);
  for (uint32_t v : u) assert(v == 0);
  g_checks++;

  // Tiled: [1, 64, 56, 56] -> exact CPython set order [0, 200704, 602112, 401408] x 10
  auto t1 = axera_relu_tile_words({1, 64, 56, 56});
  assert(t1.size() == 40);
  assert(t1[0] == 0 && t1[1] == 200704 && t1[2] == 602112 && t1[3] == 401408);
  assert(t1[4] == 0 && t1[5] == 200704);
  g_checks++;

  // Tiled: [4, 64, 56, 56] -> 80 words
  auto t4 = axera_relu_tile_words({4, 64, 56, 56});
  assert(t4.size() == 80);
  assert(t4[0] == 0 && t4[1] == 401408 && t4[2] == 1605632 && t4[3] == 1204224);
  assert(t4[4] == 802816 && t4[5] == 2007040 && t4[6] == 2408448 && t4[7] == 2809856);
  g_checks++;

  // Two-input elementwise: Sub (4B header + 240B), Add equal scales (2B header + 240B), Mul/Div (240B)
  auto sub_p = axera_elementwise_two_input_params("Sub", {1, 64, 56, 56}, 0.1f, 0.2f, 0.3f);
  assert(sub_p.size() == 244);
  assert(sub_p[0] == 171 && sub_p[1] == 42 && sub_p[2] == 85 && sub_p[3] == 85);
  auto add_eq = axera_elementwise_two_input_params("Add", {1, 64, 56, 56}, 0.1f, 0.1f, 0.3f);
  assert(add_eq.size() == 242);
  auto mul_p = axera_elementwise_two_input_params("Mul", {1, 64, 56, 56}, 0.1f, 0.2f, 0.3f);
  assert(mul_p.size() == 240);
  auto div_p = axera_elementwise_two_input_params("Div", {1, 64, 56, 56}, 0.1f, 0.2f, 0.3f);
  assert(div_p.size() == 240);
  g_checks++;

  // Refusals
  check_throws([&] { axera_relu_tile_words({16, 1, 64, 3136}); }, "C == 1");
  check_throws([&] { axera_relu_tile_words({3, 64, 56, 56}); }, "non-pow2 batch");
  check_throws([&] { axera_elementwise_two_input_params("Add", {16, 128, 28, 28}, 0.1f, 0.2f, 0.3f); }, "N*C >= 2048");

  // TENG floats
  auto rf = axera_elementwise_teng_floats("Relu", 0.5f, 0.5f);
  assert(rf.size() == 8);
  auto sf_eq = axera_elementwise_teng_floats("Sqrt", 0.5f, 0.5f);
  assert(sf_eq.size() == 8);
  auto sf_ne = axera_elementwise_teng_floats("Sqrt", 0.5f, 0.25f);
  assert(sf_ne.size() == 12);
  g_checks++;
}

}  // namespace

int main() {
  test_schedule_and_refusals();
  test_quantizers();
  test_tile_predictors();
  std::printf("%d checks passed\n", g_checks);
  return 0;
}
