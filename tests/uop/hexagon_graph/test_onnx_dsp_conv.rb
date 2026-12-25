#!/usr/bin/env ruby
# frozen_string_literal: true
# Convolutional graphs through scripts/uopgen/targets/onnx_dsp.rb and onnx_dsp_conv.rb without a board: which kernels they become, and
# (CLANG, e.g. clang-19) the whole program compiled for this machine, its HVX intrinsics and HMX instructions written in C, against the
# ONNX ops done plainly in double precision. The emulated HMX refuses a read across a 256 KB page of VTCM. Every region ends at an unmapped
# page. qf32 and qf16 are plain floats here; speed and their rounding need a board.
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/onnx_dsp"

OM = UopGen::OnnxModel
OD = UopGen::OnnxDSP
CV = UopGen::OnnxDSPConv
DG = UopGen::DSPGraph
CC = ENV["CLANG"]
$checks = 0
def check(ok, what)
  $checks += 1
  return if ok

  warn "FAIL: #{what}"
  exit 1
end

RNG = Random.new(3)
def noise(n, scale = 1.0) = Array.new(n) { (RNG.rand + RNG.rand + RNG.rand - 1.5) * scale }

# a graph as it is written below: x is the input, every op names its result
class Net
  attr_reader :nodes, :inits

  def initialize(*dims) = (@dims, @nodes, @inits, @n = dims, [], {}, 0)
  def input = OM::Value.new("x", OM::FLOAT, @dims)

  def const(dims, vals)
    name = "c#{@n += 1}"
    @inits[name] = OM::Tensor.new(name, OM::FLOAT, dims, vals.pack("e*"), nil)
    name
  end

  def op(type, inputs, **attrs)
    out = "v#{@n += 1}"
    @nodes << OM::Node.new(type, "", out, inputs, [out], attrs.transform_keys(&:to_s))
    out
  end

  def conv(x, c, n, k, s: 1, pads: nil, d: 1, bias: true, group: 1)
    kh, kw = Array(k) * (k.is_a?(Array) ? 1 : 2)
    w = const([n, c / group, kh, kw], noise(n * c / group * kh * kw, 2.0 / Math.sqrt(c / group * kh * kw)))
    op("Conv", [x, w, *(bias ? [const([n], noise(n))] : [])], kernel_shape: [kh, kw], strides: [s, s], dilations: [d, d], group: group,
                                                              pads: pads || [d * (kh / 2), d * (kw / 2)] * 2)
  end

  def relu(x) = op("Relu", [x])
  def relu6(x) = op("Clip", [x, const([], [0.0]), const([], [6.0])])

  def model(out, dims) = OM::Model.new(10, { "" => 18 }, OM::Graph.new("g", @nodes, @inits, [input], [OM::Value.new(out, OM::FLOAT, dims)], []))
end

# ***** the ops in Ruby: {name => [dims, values]} *****
def pooled(node, dims)
  kh, kw = node["kernel_shape"]
  sh, sw = node["strides"]
  dh, dw = node["dilations"] || [1, 1]
  pt, pl, pb, pr = node["pads"] || [0] * 4
  _, _, h, w = dims
  oh, ow = (h + pt + pb - dh * (kh - 1) - 1) / sh + 1, (w + pl + pr - dw * (kw - 1) - 1) / sw + 1
  oh, ow = oh + 1, ow + 1 if node["ceil_mode"] == 1 # (the cases that say so have a window left over)
  at = (0...oh).flat_map do |oy|
    (0...ow).map do |ox|
      (0...kh * kw).filter_map do |t|
        y, x = oy * sh + t / kw * dh - pt, ox * sw + t % kw * dw - pl
        [t, y * w + x] if y.between?(0, h - 1) && x.between?(0, w - 1)
      end
    end
  end
  [oh, ow, at]
end

def reference(model, x)
  v = { model.graph.inputs[0].name => [model.graph.inputs[0].dims, x] }
  get = ->(n) { v[n] || (t = model.graph.initializers[n]) && [t.dims, t.data.unpack("e*")] }
  model.graph.nodes.each do |nd|
    a, b, c = nd.inputs.map(&get)
    dims, x = a
    images = -> { x.each_slice(x.size / dims[0]) }
    px = dims[2..].reduce(1, :*)
    v[nd.outputs[0]] =
      case nd.op_type
      when "Conv"
        oh, ow, at = pooled(nd, dims)
        g = nd["group"]
        n, cg, kh, kw = b[0]
        out = images.call.flat_map do |im|
          (0...n).flat_map do |o|
            c0 = o / (n / g) * cg
            w = (0...cg).map { |i| b[1][(o * cg + i) * kh * kw, kh * kw] }
            at.map { |taps| (0...cg).sum { |i| taps.sum { |t, p| w[i][t] * im[(c0 + i) * px + p] } } + (c ? c[1][o] : 0) }
          end
        end
        [[dims[0], n, oh, ow], out]
      when "MaxPool", "AveragePool"
        oh, ow, at = pooled(nd, dims)
        all = nd["kernel_shape"].reduce(:*)
        pool = ->(e) { nd.op_type == "MaxPool" ? e.max : e.sum / (nd["count_include_pad"] == 1 ? all : e.size) }
        [[*dims[0, 2], oh, ow], images.call.flat_map { |im| (0...dims[1]).flat_map { |i| at.map { |taps| pool.call(taps.map { |_, p| im[i * px + p] }) } } }]
      when "GlobalAveragePool" then [[*dims[0, 2], 1, 1], x.each_slice(px).map { |s| s.sum / s.size }]
      when "Flatten" then [[dims[0], x.size / dims[0]], x]
      when "Relu" then [dims, x.map { |e| [e, 0.0].max }]
      when "Clip" then [dims, x.map { |e| e.clamp(b[1][0], c[1][0]) }]
      when "Add" then [dims, x.zip(b[1]).map(&:sum)]
      when "Gemm" then [[dims[0], b[0][0]], images.call.flat_map { |im| b[1].each_slice(im.size).with_index.map { |w, i| w.zip(im).sum { |p, q| p * q } + c[1][i] } }]
      end
  end
  v
end

# ***** the program, for this machine *****
SHIM = <<~'C'
  #include <stdint.h>
  #include <string.h>
  typedef int HVX_Vector __attribute__((ext_vector_type(32)));
  typedef struct { HVX_Vector lo, hi; } HVX_VectorPair;
  typedef struct { int n; } HVX_VectorPred;
  typedef union { HVX_Vector v; float f[32]; _Float16 h[64]; short s[64]; unsigned short u[64]; unsigned char b[128]; int w[32]; } U_;
  #define EACH(n, e) U_ r; for (int i = 0; i < n; i++) e; return r.v
  #define X2 U_ x = {a}, y = {b};
  #define S static inline
  S HVX_Vector Q6_V_vzero(void) { return (HVX_Vector)0; }
  S HVX_Vector Q6_V_vsplat_R(int a) { return (HVX_Vector)a; }
  S HVX_Vector Q6_Vh_vsplat_R(int a) { EACH(64, r.s[i] = (short)a); }
  S HVX_Vector Q6_Vh_vmax_VhVh(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.s[i] = x.s[i] > y.s[i] ? x.s[i] : y.s[i]); }
  S HVX_Vector Q6_Vh_vmin_VhVh(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.s[i] = x.s[i] < y.s[i] ? x.s[i] : y.s[i]); }
  S HVX_Vector Q6_Vh_vasr_VhR(HVX_Vector a, int n) { U_ x = {a}; EACH(64, r.s[i] = x.s[i] >> n); }
  S HVX_Vector Q6_Vuh_vlsr_VuhR(HVX_Vector a, int n) { U_ x = {a}; EACH(64, r.u[i] = x.u[i] >> n); }
  S HVX_Vector Q6_V_vxor_VV(HVX_Vector a, HVX_Vector b) { return a ^ b; }
  S HVX_Vector Q6_V_vand_VV(HVX_Vector a, HVX_Vector b) { return a & b; }
  S HVX_VectorPred Q6_Q_vsetq_R(int n) { return (HVX_VectorPred){n & 127}; }
  S HVX_Vector Q6_V_vand_QR(HVX_VectorPred q, int a) { EACH(128, r.b[i] = i < q.n ? ((unsigned char*)&a)[i & 3] : 0); }
  S HVX_Vector Q6_V_vmux_QVV(HVX_VectorPred q, HVX_Vector a, HVX_Vector b) { X2 EACH(128, r.b[i] = i < q.n ? x.b[i] : y.b[i]); }
  S HVX_Vector Q6_V_vror_VR(HVX_Vector a, int n) { U_ x = {a}; EACH(128, r.b[i] = x.b[(i + n) & 127]); }
  S HVX_Vector Q6_Vh_vshuff_Vh(HVX_Vector a) { U_ x = {a}; EACH(32, (r.s[2 * i] = x.s[i], r.s[2 * i + 1] = x.s[i + 32])); }
  S HVX_Vector Q6_Vh_vdeal_Vh(HVX_Vector a) { U_ x = {a}; EACH(32, (r.s[i] = x.s[2 * i], r.s[i + 32] = x.s[2 * i + 1])); }
  S HVX_Vector Q6_V_lo_W(HVX_VectorPair p) { return p.lo; }
  S HVX_Vector Q6_V_hi_W(HVX_VectorPair p) { return p.hi; }
  S HVX_VectorPair Q6_W_vcombine_VV(HVX_Vector a, HVX_Vector b) { return (HVX_VectorPair){b, a}; }
  /* elements of -n bytes (2 and 4 only: the instruction's general form is a butterfly) */
  S HVX_VectorPair Q6_W_vshuff_VVR(HVX_Vector a, HVX_Vector b, int n) {
    U_ x = {a}, y = {b}, r[2]; const int e = -n;
    for (int i = 0; i < 128 / e; i++) { memcpy((char*)r + 2 * i * e, y.b + i * e, e); memcpy((char*)r + (2 * i + 1) * e, x.b + i * e, e); }
    return (HVX_VectorPair){r[0].v, r[1].v};
  }
  S HVX_VectorPair Q6_W_vdeal_VVR(HVX_Vector a, HVX_Vector b, int n) {
    U_ in[2] = {{b}, {a}}, lo, hi; const int e = -n;
    for (int i = 0; i < 128 / e; i++) { memcpy(lo.b + i * e, (char*)in + 2 * i * e, e); memcpy(hi.b + i * e, (char*)in + (2 * i + 1) * e, e); }
    return (HVX_VectorPair){lo.v, hi.v};
  }
  S HVX_Vector Q6_Vqf32_vadd_VsfVsf(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.f[i] = x.f[i] + y.f[i]); }
  #define Q6_Vqf32_vadd_Vqf32Vqf32 Q6_Vqf32_vadd_VsfVsf
  S HVX_Vector Q6_Vqf32_vmpy_VsfVsf(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.f[i] = x.f[i] * y.f[i]); }
  S HVX_Vector Q6_Vsf_equals_Vqf32(HVX_Vector a) { return a; }
  S HVX_VectorPair Q6_Wqf32_vmpy_VhfVhf(HVX_Vector a, HVX_Vector b) {
    X2 U_ p, q; for (int i = 0; i < 32; i++) { p.f[i] = (float)x.h[2 * i] * y.h[2 * i]; q.f[i] = (float)x.h[2 * i + 1] * y.h[2 * i + 1]; }
    return (HVX_VectorPair){p.v, q.v};
  }
  S HVX_Vector Q6_Vhf_equals_Wqf32(HVX_VectorPair p) { U_ x = {p.lo}, y = {p.hi}; EACH(32, (r.h[2 * i] = x.f[i], r.h[2 * i + 1] = y.f[i])); }
  S HVX_Vector Q6_Vqf16_vadd_VhfVhf(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.h[i] = x.h[i] + y.h[i]); }
  S HVX_Vector Q6_Vhf_equals_Vqf16(HVX_Vector a) { return a; }
  void emu_bias(const void*); void emu_mac(const void*, const void*, int); void emu_store(void*);
C

MAIN = <<~'C'
  #include <stdio.h>
  #include <stdint.h>
  #include <stdlib.h>
  #include <string.h>
  #include <sys/mman.h>
  static unsigned char* guarded(size_t n) { /* 128-byte aligned, the page after it is unmapped */
    const size_t up = (n + 127) / 128 * 128, all = (up + 4095) / 4096 * 4096;
    unsigned char* p = mmap(0, all + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED || mprotect(p + all, 4096, PROT_NONE)) exit(2);
    memset(p, 0x7E, all); /* fp16 and fp32 NaN or huge: what is read before it is written shows */
    return p + all - up;
  }
  unsigned char* __hmx_vtcm;
  static float acc[32][32]; static unsigned table[64];
  void emu_bias(const void* t) { memcpy(table, t, 256); }
  void emu_mac(const void* a, const void* w, int l) {
    const _Float16 *x = a, *y = w; const int n = (l + 1) / 2048;
    const size_t p = (const unsigned char*)a - __hmx_vtcm, q = (const unsigned char*)w - __hmx_vtcm;
    if (n < 1 || n > 32 || p % 2048 || q % 2048 || p >> 18 != (p + l) >> 18 || q >> 18 != (q + l) >> 18) { fprintf(stderr, "a bad HMX read: %zu %zu, %d tiles\n", p, q, n); exit(3); }
    for (int k = 0; k < n; k++, x += 1024, y += 1024)
      for (int r = 0; r < 32; r++) for (int c = 0; c < 32; c++)
        for (int i = 0; i < 32; i++) acc[r][c] += (float)x[64 * (r / 2) + 2 * i + r % 2] * (float)y[64 * (i / 2) + 2 * c + i % 2];
  }
  void emu_store(void* o) {
    _Float16* y = o;
    for (int r = 0; r < 32; r++) for (int c = 0; c < 32; c++) {
      unsigned short b = (unsigned short)(table[c] >> 16); _Float16 f; memcpy(&f, &b, 2);
      y[64 * (r / 2) + 2 * c + r % 2] = (_Float16)(acc[r][c] + (float)f); acc[r][c] = 0;
    }
  }
  static int pool = 4, helpers_first;
  int g_pool_size(void) { return pool; }
  void g_pool_run(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**), unsigned char** hR) {
    if (!helpers_first) h(hR);
    for (int c = 0; c < n; c++) f(R, c);
    if (helpers_first) h(hR);
  }
C

# runs a capture's calls in order on input x (floats); the output floats
def emulate(cap, x, pool: 4, helpers_first: false)
  Dir.mktmpdir do |dir|
    done = {}
    cap.calls.each do |c|
      next if done[c.name]

      src = DG.body(c.src).gsub(/^#include <.*>$/, "")
      src = src.gsub(/__asm__ volatile\("(l2fetch|barrier)[^;]*;/, ";")
               .gsub(/__asm__ volatile\("bias = mxmem\(%0\)" ::"r"\((.*?)\) : "memory"\);/, 'emu_bias(\1);')
               .gsub(/__asm__ volatile\("mxmem\(%0,%1\):after\.hf = acc" ::"r"\((.*)\), "r"\(0\) : "memory"\);/, 'emu_store(\1);')
               .gsub(/__asm__ volatile\("\{ activation.*?::"r"\((.*?)\), "r"\(l\), "r"\((.*?)\), "r"\(l\) : "memory"\);/, 'emu_mac(\1, \2, l);')
      abort "FAIL: #{c.name}: an instruction the emulation does not know: #{src[/__asm__.*/]}" if src.include?("__asm__")
      File.write(File.join(dir, "#{c.name}.c"), SHIM + src)
      done[c.name] = true
    end
    blob = cap.regions.map { |r| (d = r.data.respond_to?(:call) ? r.data.call : r.data) && d }
    File.binwrite(File.join(dir, "blob"), blob.compact.join + x.pack("e*"))
    out, off, n = cap.output
    main = MAIN + done.keys.map { |k| "void #{k}();\n" }.join + "int main(void) {\n  pool = #{pool}; helpers_first = #{helpers_first ? 1 : 0};\n" \
           "  FILE* f = fopen(\"#{dir}/blob\", \"rb\"); unsigned char* R[#{cap.regions.size}]; __hmx_vtcm = guarded(#{Integer(cap.env["HMX_VTCM_KB"]) * 1024});\n"
    cap.regions.each_with_index { |r, i| main += "  R[#{i}] = guarded(#{r.nbytes});\n" }
    blob.each_with_index { |b, i| main += "  if (fread(R[#{i}], 1, #{b.bytesize}, f) != #{b.bytesize}) return 4;\n" if b }
    main += "  if (fread(R[#{cap.inputs[0]}], 1, #{x.size * 4}, f) != #{x.size * 4}) return 4;\n"
    cap.calls.each do |c|
      a = c.args.map { |(r, o, _)| "R[#{r}] + #{o}" }.join(", ")
      main += c.nthreads.positive? ? "  for (int c = #{c.nthreads} - 1; c >= 0; c--) #{c.name}(#{a}, c);\n" : "  #{c.name}(#{a});\n"
    end
    File.write(File.join(dir, "main.c"), "#{main}  fwrite(R[#{out}] + #{off}, 1, #{n}, stdout); return 0;\n}\n")
    flags = RUBY_PLATFORM.start_with?("x86_64") ? ["-mf16c"] : []
    srcs = Dir[File.join(dir, "*.c")]
    srcs.map { |s| Thread.new { system(CC, "-O2", *flags, "-ffp-contract=off", "-w", "-c", s, "-o", s.sub(/c\z/, "o"), exception: true) } }.each(&:join)
    system(CC, *srcs.map { |s| s.sub(/c\z/, "o") }, "-o", File.join(dir, "main"), "-lm", exception: true)
    res = IO.popen([File.join(dir, "main")], "rb", &:read)
    abort "FAIL: the program stopped (#{$?})" unless $?.success?
    res.unpack("e*")
  end
end

# [largest error over the reference's rms, the kernels' names]
def compare(net, out, **how)
  x = noise(net.input.dims.reduce(:*))
  want = reference(net.model(out, []), x)
  dims, vals = want.fetch(out)
  cap, = OD.capture(net.model(out, dims))
  got = emulate(cap, x, **how)
  check(got.size == vals.size, "#{got.size} values, not #{vals.size}")
  rms = Math.sqrt(vals.sum { |v| v * v } / vals.size)
  [got.zip(vals).map { |a, b| (a - b).abs.then { |e| e.nan? ? Float::INFINITY : e } }.max / rms, cap.calls.map(&:name)]
end

def refused(net, out, dims)
  OD.capture(net.model(out, dims))
  nil
rescue OD::Error, CV::Error => e
  e.message
end

# ***** a step's operands fit VTCM, for every shape of a ResNet or a MobileNet *****
[[392, 7, 2], [98, 18, 2], [25, 36, 4], [7, 72, 8], [2, 144, 16], [98, 1, 3], [1, 40, 32], [1, 64, 32], [392, 1, 3], [1568, 9, 2], [7, 32, 64]].each do |m, k, n|
  p = CV.plan(m, k, n)
  check(p.tiles <= CV::VTCM_KB / 2 - CV::TABLES && p.rows <= m && p.cols <= n && 2 * p.cols * 256 <= CV::TABLES * CV::TILE, "plan of #{[m, k, n]}: #{p}")
end
check(CV.f16([1.0, -2.5, 65_504.0, 1e-7, 6.0e-8, 0.1, 1.0009765625, 1.00048828125, 1.00146484375].pack("e*")) == [0x3C00, 0xC100, 0x7BFF, 2, 1, 0x2E66, 0x3C01, 0x3C00, 0x3C02], "fp16")
check((CV.f16([7e4].pack("e")) rescue "no") == "no", "a weight past fp16's range is refused")

# ***** what a graph becomes *****
def resnet(images = 1)
  n = Net.new(images, 3, 20, 22)
  a = n.op("MaxPool", [n.relu(n.conv("x", 3, 32, 7, s: 2))], kernel_shape: [3, 3], strides: [2, 2], pads: [1, 1, 1, 1])
  b = n.relu(n.op("Add", [n.conv(n.relu(n.conv(a, 32, 32, 3)), 32, 32, 3), a]))
  c = n.conv(n.relu(n.conv(b, 32, 64, 3, s: 2)), 64, 64, 3)
  d = n.relu(n.op("Add", [c, n.conv(b, 32, 64, 1, s: 2)]))
  e = n.op("Flatten", [n.op("GlobalAveragePool", [d])], axis: 1)
  [n, n.op("Gemm", [e, n.const([10, 64], noise(640, 0.2)), n.const([10], noise(10))], alpha: 1.0, beta: 1.0, transB: 1)]
end
net, out = resnet
names = OD.capture(net.model(out, [1, 10]))[0].calls.map { |c| c.name.sub(/_\d.*/, "") }
check(names == %w[nx_fold hmx_conv nx_px_max hmx_conv hmx_conv hmx_conv hmx_conv hmx_conv nx_px_mean hmx_conv nx_from_px], "a ResNet's Relus and Adds stay inside its convolutions: #{names}")

# the input blocks an output block of a grouped convolution reads: its own (ResNeXt's 32 groups), or all that its groups touch
check(CV.spans(128, 128, 32) == [[0, 1, 2, 3], 1], "32 groups of 4")
check(CV.spans(1024, 512, 32) == [(0..15).map { |b| 2 * b }, 2], "32 groups of 32 -> 16")
check(CV.spans(240, 240, 3) == [[0, 0, 0, 2, 2, 3, 3, 3], 5], "3 groups of 80: #{CV.spans(240, 240, 3)}")
check(CV.spans(96, 64, 1) == [[0, 0], 3], "one group reads everything")
n = Net.new(1, 32, 6, 6)
check(refused(n, n.op("AveragePool", ["x"], kernel_shape: [2, 2], strides: [2, 2], auto_pad: "SOME"), [1, 32, 3, 3])&.include?("auto_pad"), "an unknown auto_pad")
n = Net.new(1, 32, 6, 6)
check(refused(n, n.op("Clip", ["x", n.const([], [-1.0]), n.const([], [1.0])]), [1, 32, 6, 6])&.include?("Clip"), "a Clip from below 0")

n = Net.new(8, 256)
names = OD.capture(n.model(n.relu6("x"), [8, 256]))[0].calls.map(&:name)
check(names.size == 1 && names[0].start_with?("nx_ew"), "a Clip of a matrix is an elementwise kernel: #{names}")

unless CC
  puts "test_onnx_dsp_conv: #{$checks} checks passed (CLANG not set: no values)"
  exit
end

# ***** values *****
some = lambda do |*dims, &b|
  n = Net.new(*dims)
  [n, b.call(n)]
end
one = ->(*dims, &b) { some.(1, *dims, &b) }
cases = {
  "a ResNet" => resnet,
  "3x3, 40 -> 48 channels, 7x7 pixels" => one.(40, 7, 7) { |k| k.conv("x", 40, 48, 3) },
  "stride 2, an odd map, no bias" => one.(33, 9, 11) { |k| k.conv("x", 33, 20, 3, s: 2, bias: false) },
  "5x3, uneven padding" => one.(32, 8, 10) { |k| k.conv("x", 32, 32, [5, 3], pads: [0, 2, 3, 1]) },
  "dilation 2" => one.(16, 12, 9) { |k| k.conv("x", 16, 32, 3, d: 2) },
  "1x1, then Relu6" => one.(64, 6, 6) { |k| k.relu6(k.conv("x", 64, 32, 1)) },
  "the first layer, stride 1, dilated columns" => one.(3, 11, 37) { |k| k.conv("x", 3, 32, 3, d: 2) },
  "the first layer, 7x7 stride 2, 35 columns" => one.(3, 13, 35) { |k| k.conv("x", 3, 32, 7, s: 2) },
  "depthwise 3x3" => one.(40, 9, 12) { |k| k.relu6(k.conv("x", 40, 40, 3, group: 40)) },
  "depthwise 5x5 stride 2, an odd map" => one.(32, 13, 11) { |k| k.conv("x", 32, 32, 5, s: 2, group: 32) },
  "a depthwise residual" => one.(32, 6, 7) { |k| k.op("Add", [k.conv(y = k.conv("x", 32, 32, 1), 32, 32, 3, group: 32), y]) },
  "a max pool of negative values, no padding" => one.(35, 9, 9) { |k| k.op("MaxPool", ["x"], kernel_shape: [2, 3], strides: [2, 2]) },
  "an Add of two convolutions" => one.(32, 5, 5) { |k| k.relu(k.op("Add", [k.conv("x", 32, 32, 1), k.conv("x", 32, 32, 3)])) },
  "the mean of an odd map" => one.(40, 5, 7) { |k| k.op("GlobalAveragePool", ["x"]) },
  "32 groups of 4 (ResNeXt)" => one.(128, 7, 6) { |k| k.relu(k.conv("x", 128, 128, 3, group: 32)) },
  "3 groups across channel blocks, stride 2" => one.(120, 6, 7) { |k| k.conv("x", 120, 60, 3, s: 2, group: 3) },
  "2 groups of an odd width" => one.(70, 5, 5) { |k| k.conv("x", 70, 38, 1, group: 2) },
  "2 outputs a channel" => one.(40, 5, 6) { |k| k.conv("x", 40, 80, 3, group: 40) },
  "average pool 2x2 stride 2" => one.(40, 8, 10) { |k| k.op("AveragePool", ["x"], kernel_shape: [2, 2], strides: [2, 2]) },
  "average pool 3x3, padded, not counted" => one.(33, 7, 9) { |k| k.op("AveragePool", ["x"], kernel_shape: [3, 3], strides: [1, 1], pads: [1, 1, 1, 1]) },
  "average pool 3x3, padded, counted" => one.(33, 7, 9) { |k| k.op("AveragePool", ["x"], kernel_shape: [3, 3], strides: [2, 2], pads: [1, 1, 1, 1], count_include_pad: 1) },
  "average pool, ceil_mode" => one.(32, 7, 9) { |k| k.op("AveragePool", ["x"], kernel_shape: [2, 2], strides: [2, 2], ceil_mode: 1) },
  "max pool, ceil_mode" => one.(32, 8, 10) { |k| k.op("MaxPool", ["x"], kernel_shape: [3, 3], strides: [2, 2], ceil_mode: 1) },
  "a ResNet, 3 images" => resnet(3),
  "3 images: 3x3, stride 2, an odd map" => some.(3, 33, 9, 11) { |k| k.conv("x", 33, 20, 3, s: 2) },
  "5 images: depthwise 5x5, stride 2" => some.(5, 40, 7, 5) { |k| k.conv("x", 40, 40, 5, s: 2, group: 40) },
  "2 images: 8 groups" => some.(2, 64, 5, 7) { |k| k.conv("x", 64, 64, 3, group: 8) },
  "3 images: average and max pools" => some.(3, 35, 7, 9) do |k|
    k.op("AveragePool", [k.op("MaxPool", ["x"], kernel_shape: [3, 3], strides: [2, 2])], kernel_shape: [3, 3], strides: [1, 1], pads: [1, 1, 1, 1])
  end,
  "a matrix, 40 rows" => some.(40, 70) { |k| k.op("Gemm", ["x", k.const([50, 70], noise(3500, 0.2)), k.const([50], noise(50))], transB: 1) }
}
LIMIT = 6e-3 # fp16's rounding, over the rms
cases.each do |what, (n, o)|
  e, = compare(n, o)
  puts format("  %-45s largest error / rms %.1e", what, e)
  check(e < LIMIT, "#{what}: off by #{e} of the rms")
end
net, out = resnet
check(compare(net, out, helpers_first: true)[0] < LIMIT, "the helpers before the matrix thread")
check(compare(net, out, pool: 1)[0] < LIMIT, "one thread")

# steps of a small VTCM: blocks of rows and groups of columns, both more than two
small = CV.method(:plan)
steps = []
CV.define_singleton_method(:plan) { |m, k, t, **| small.call(m, k, t, tiles: k * 6 + 8).tap { |p| steps << [p.blocks, p.groups] } }
n = Net.new(1, 32, 16, 18)
e, = compare(n, n.relu(n.conv("x", 32, 160, 3)))
check(steps.all? { |a, b| a > 2 && b > 2 } && e < LIMIT, "blocks and groups #{steps}: off by #{e}")
# the check itself: results written out a step too early must not pass
real = CV::HMX.dup
CV.send(:remove_const, :HMX)
CV.const_set(:HMX, real.sub("unpack(s - 2, u - nprep_w)", "unpack(s - 1, u - nprep_w)"))
e, = compare(n, n.nodes.last.outputs[0], helpers_first: true)
check(e > 10 * LIMIT, "a broken pipeline passes (#{e})")
puts "test_onnx_dsp_conv: #{$checks} checks passed"
