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

void test_transpose_and_short_unit() {
  // Untiled Transpose
  auto tu = axera_transpose_tile_words(32, 32);
  assert(tu.size() == 10);
  for (uint32_t v : tu) assert(v == 0);
  g_checks++;

  // C-tiled Transpose (128, 256) and multi-chunk (512, 256)
  auto tc1 = axera_transpose_tile_words(128, 256);
  assert(tc1.size() == 40);
  assert(tc1[0] == 0 && tc1[1] == 256 && tc1[2] == 512 && tc1[3] == 768);
  assert(tc1[4] == 0 && tc1[5] == 32768 && tc1[6] == 98304 && tc1[7] == 65536);

  auto tc2 = axera_transpose_tile_words(512, 256);
  assert(tc2.size() == 40);
  assert(tc2[5] == 131072 && tc2[6] == 393216 && tc2[7] == 262144);
  g_checks++;

  // R-tiled Transpose (128, 130): 128*130*4 = 66560 > 65536
  auto tr = axera_transpose_tile_words(128, 130);
  assert(tr.size() == 40);
  check_throws([&] { axera_transpose_tile_words(128, 130, 8); }, "R-tiled wide elem");
  check_throws([&] { axera_transpose_tile_words(130, 130); }, "R and C unaligned");

  // Short-unit LZ77 codec round-trip and compressed size
  std::vector<uint8_t> raw(256);
  for (size_t i = 0; i < 256; i++) raw[i] = static_cast<uint8_t>(i & 31);
  auto enc = axera_short_unit_encode(raw);
  assert(enc.size() == 54);
  auto dec = axera_short_unit_decode(enc);
  assert(dec == raw);
  g_checks++;

  check_throws([&] { axera_short_unit_decode({10, 1, 2}); }, "truncated literal");
  check_throws([&] { axera_short_unit_decode({0x80, 1}); }, "invalid back-ref offset");
}

void test_mcode_manifest_and_builder() {
  // 1. AxeraMCodeProgram builder + validation
  AxeraMCodeProgram prog;
  prog.verb(0xA7, 0x00, 0x00, {0x01, 0x02, 0x03, 0x04})
      .short_unit(1, {0x10, 0x20}, 0x81, 0x04)
      .bare(0x82, 0x06)
      .raw(0x00);
  assert(prog.record_count() == 4);
  auto bytes = prog.encode();
  assert(bytes.size() == 8 + 5 + 2 + 1);
  check_throws([&] { AxeraMCodeProgram().verb(0xFF, 0, 0, {1, 2, 3, 4}); }, "bad verb");
  check_throws([&] { AxeraMCodeProgram().short_unit(2, {1, 2}, 0x81, 0); }, "bad short payload len");
  check_throws([&] { AxeraMCodeProgram().short_unit(0, {1}, 0x9F, 0); }, "0x9f missing extra");
  g_checks++;

  // 2. Synthetic FlatBuffers MCode blob:
  //    Header (16 bytes): u32 at offset 0 -> tail_vector (aligned 8)
  //    Segment 0 (uncompressed, 16 bytes = 2 words): starts with a7 00 00
  //    Segment 1 (compressed, 32 bytes = 4 words): short_unit_encode of 16 bytes starting with a7 00 00
  auto push_u16 = [](std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  };
  auto push_u32 = [](std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  };

  std::vector<uint8_t> raw_seg1(16, 0);
  raw_seg1[0] = 0xA7;
  auto comp_seg1 = axera_short_unit_encode(raw_seg1);
  assert(comp_seg1.size() <= 32);

  std::vector<uint8_t> blob(16, 0);  // header_bytes = 16
  // Segment 0 at 16..32 (2 words)
  blob.push_back(0xA7);
  blob.resize(32, 0);
  // Segment 1 at 32..64 (4 words, compressed)
  blob.insert(blob.end(), comp_seg1.begin(), comp_seg1.end());
  blob.resize(64, 0);

  // Tail vector at offset 64 (8-byte aligned, pad = 0):
  //   [0..4)  count = 2
  //   [4..8)  rel_off[0] -> table 0 (in reverse stream order: seg 1 is table 0, seg 0 is table 1)
  //   [8..12) rel_off[1] -> table 1
  const size_t vec = 64;
  // Write header pointer at offset 0 -> 64
  blob[0] = 64;
  push_u32(blob, 2);   // n = 2
  push_u32(blob, 12);  // at 68: 68 + 12 = 80 (table 0: seg 1)
  push_u32(blob, 32);  // at 72: 72 + 32 = 104 (table 1: seg 0)
  push_u32(blob, 0);   // padding to 80

  // Table 0 at 80 (vtable at 96 -> voff = -16, fields: 2=words(4), 5=compressed_len)
  push_u32(blob, static_cast<uint32_t>(-16));  // 80: vtable at 80 - (-16) = 96
  push_u32(blob, 4);                           // 84: field 2 = 4 words
  push_u32(blob, static_cast<uint32_t>(comp_seg1.size()));  // 88: field 5 = compressed_len
  push_u32(blob, 0);                           // 92: pad
  // vtable 0 at 96 (vsz=16, tsz=12, f0=0, f1=0, f2=4, f3=0, f4=0, f5=8)
  push_u16(blob, 16);
  push_u16(blob, 12);
  push_u16(blob, 0);
  push_u16(blob, 0);
  push_u16(blob, 4);
  push_u16(blob, 0);
  push_u16(blob, 0);
  push_u16(blob, 8);
  // Wait: vec + 4 + 4*1 = 72, 72 + 32 = 104, currently blob.size() = 112!
  // Let's fix table 1 offset to blob.size() - 72!
  const uint32_t t1_pos = static_cast<uint32_t>(blob.size());
  const uint32_t t1_rel = t1_pos - 72;
  blob[72] = static_cast<uint8_t>(t1_rel & 0xFF);
  blob[73] = static_cast<uint8_t>((t1_rel >> 8) & 0xFF);
  blob[74] = static_cast<uint8_t>((t1_rel >> 16) & 0xFF);
  blob[75] = static_cast<uint8_t>((t1_rel >> 24) & 0xFF);

  // Table 1 at t1_pos (vtable at t1_pos + 8 -> voff = -8, field 2 = 2 words)
  push_u32(blob, static_cast<uint32_t>(-8));
  push_u32(blob, 2);  // field 2 = 2 words
  push_u16(blob, 10);
  push_u16(blob, 8);
  push_u16(blob, 0);
  push_u16(blob, 0);
  push_u16(blob, 4);

  auto man = axera_mcode_parse_manifest(blob);
  assert(man.header_bytes == 16);
  assert(man.tail_vector == vec);
  assert(man.segments.size() == 2);
  assert(man.segments[0].offset == 16 && man.segments[0].length == 16 && !man.segments[0].compressed);
  assert(man.segments[1].offset == 32 && man.segments[1].length == 32 && man.segments[1].compressed);
  assert(man.segments[1].compressed_len == comp_seg1.size());
  assert(axera_mcode_check_manifest(blob).empty());
  g_checks++;

  // Corrupt segment 0 header -> check_manifest catches it
  auto bad = blob;
  bad[16] = 0x00;
  auto errs = axera_mcode_check_manifest(bad);
  assert(!errs.empty());
  g_checks++;
}

}  // namespace

int main() {
  test_schedule_and_refusals();
  test_quantizers();
  test_tile_predictors();
  test_transpose_and_short_unit();
  test_mcode_manifest_and_builder();
  std::printf("%d checks passed\n", g_checks);
  return 0;
}
