# frozen_string_literal: true
# What test_onnx_dsp_conv.rb and test_onnx_dsp_maps.rb share: a builder of graphs, the ONNX ops done plainly in double precision, and
# (CLANG) the captured program compiled for this machine with its HVX intrinsics and HMX instructions written in C.
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/onnx_dsp"

OM = UopGen::OnnxModel
OD = UopGen::OnnxDSP
CV = UopGen::OnnxDSPConv
C8 = UopGen::OnnxDSPConv8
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

  # a constant of integers and its DequantizeLinear; scales: one, or one an output
  def fixed(type, dims, vals, scales, axis: 0)
    name = "c#{@n += 1}"
    @inits[name] = OM::Tensor.new(name, type, dims, vals.pack(type == OM::INT8 ? "c*" : "l<*"), nil)
    s = scales.is_a?(Array) ? const([scales.size], scales) : const([], [scales])
    op("DequantizeLinear", [name, s], axis: axis)
  end

  # x through 8 bits and back
  def q(x, scale, zero, type = OM::UINT8)
    s = const([], [scale])
    z = "c#{@n += 1}"
    @inits[z] = OM::Tensor.new(z, type, [], [zero].pack("c"), nil)
    op("DequantizeLinear", [op("QuantizeLinear", [x, s, z]), s, z])
  end

  # conv() of 8-bit weights; sx: x's scale. An output channel's scale differs from the next one's
  def conv8(x, sx, c, n, k, s: 1, pads: nil, d: 1, group: 1, dead: false)
    kh, kw = Array(k) * (k.is_a?(Array) ? 1 : 2)
    per = c / group * kh * kw
    scales = Array.new(n) { |i| 2.0 / Math.sqrt(per) / 100 * (1 + i % 5 * 0.3) }
    w = Array.new(n * per) { |i| dead && i / per == 1 ? 0 : (RNG.rand(255) - 127) }
    b = Array.new(n) { |i| dead && i == 1 ? 0 : (noise(1)[0] / (sx * scales[i])).round }
    op("Conv", [x, fixed(OM::INT8, [n, c / group, kh, kw], w, scales), fixed(OM::INT32, [n], b, scales.map { |v| [v].pack("e").unpack1("e") * [sx].pack("e").unpack1("e") })],
       kernel_shape: [kh, kw], strides: [s, s], dilations: [d, d], group: group, pads: pads || [d * (kh / 2), d * (kw / 2)] * 2)
  end

  def ints(*vals, dims: [vals.size])
    name = "c#{@n += 1}"
    @inits[name] = OM::Tensor.new(name, OM::INT64, dims, vals.pack("q<*"), nil)
    name
  end

  def reshape(x, *dims) = op("Reshape", [x, ints(*dims)])
  def number(v) = const([], [v])

  # an op of several results
  def split(x, axis, *sizes)
    out = sizes.map { "v#{@n += 1}" }
    @nodes << OM::Node.new("Split", "", out[0], [x, ints(*sizes)], out, { "axis" => axis })
    out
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

# numpy's broadcasting of an elementwise op
def each_of(*vals)
  od = UopGen::OnnxDSPOps.broadcast(*vals.map(&:first))
  sts = vals.map { |d, _| UopGen::OnnxDSPOps.bstrides(d, od) }
  [od, indices(od).map { |ix| yield(*vals.each_with_index.map { |(_, v), j| v[ix.zip(sts[j]).sum { |a, b| a * b }] }) }]
end

def indices(dims) = dims.reduce([[]]) { |s, n| s.flat_map { |ix| (0...n).map { |i| ix + [i] } } }

# the elements of x at the given indices along each axis
def taken(dims, x, at)
  st = UopGen::OnnxDSPOps.strides(dims)
  [at.map(&:size), at.zip(st).reduce([0]) { |s, (a, k)| s.flat_map { |o| a.map { |i| o + i * k } } }.map { |o| x[o] }]
end

def product(a, b)
  od = UopGen::OnnxDSPOps.broadcast(a[0][0..-3], b[0][0..-3])
  m, k, n = *a[0].last(2), b[0].last
  sa, sb = [a, b].map { |d, _| UopGen::OnnxDSPOps.bstrides(d[0..-3], od) }
  v = indices(od).flat_map do |ix|
    p, q = [[sa, m * k], [sb, k * n]].map { |s, sz| ix.zip(s).sum { |i, t| i * t } * sz }
    (0...m).flat_map { |r| (0...n).map { |c| (0...k).sum { |i| a[1][p + r * k + i] * b[1][q + i * n + c] } } }
  end
  [od + [m, n], v]
end

UNARY = {
  "Sigmoid" => ->(_, e) { 1 / (1 + Math.exp(-e)) }, "Neg" => ->(_, e) { -e }, "Erf" => ->(_, e) { Math.erf(e) }, "Exp" => ->(_, e) { Math.exp(e) }, "Tanh" => ->(_, e) { Math.tanh(e) },
  "HardSigmoid" => ->(n, e) { (e * (n["alpha"] || 0.2) + (n["beta"] || 0.5)).clamp(0.0, 1.0) }, "HardSwish" => ->(_, e) { e * (e / 6 + 0.5).clamp(0.0, 1.0) },
  "LeakyRelu" => ->(n, e) { e.negative? ? e * n["alpha"] : e },
  "Gelu" => ->(n, e) { n["approximate"] == "tanh" ? e / 2 * (1 + Math.tanh(Math.sqrt(2 / Math::PI) * (e + 0.044715 * e**3))) : e / 2 * (1 + Math.erf(e / Math.sqrt(2))) }
}.freeze
BINARY = { "Add" => :+, "Sub" => :-, "Mul" => :*, "Div" => :/ }.freeze

def reference(model, x)
  v = { model.graph.inputs[0].name => [model.graph.inputs[0].dims, x] }
  get = ->(n) { v[n] || (t = model.graph.initializers[n]) && [t.dims, t.data.unpack({ OM::FLOAT => "e*", OM::INT8 => "c*", OM::UINT8 => "C*", OM::INT32 => "l<*", OM::INT64 => "q<*" }.fetch(t.dtype)), t.dtype] }
  model.graph.nodes.each do |nd|
    a, b, c = nd.inputs.map(&get)
    dims, x = a
    images = -> { x.each_slice(x.size / dims[0]) }
    px = dims.drop(2).reduce(1, :*)
    ax = ((nd["axis"] || -1) % dims.size)
    if nd.op_type == "Split"
      at = 0
      nd.outputs.zip(b[1]) { |o, n| v[o] = taken(dims, x, dims.each_with_index.map { |e, i| i == ax ? (at...at + n).to_a : (0...e).to_a }); at += n }
      next
    end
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
      when "QuantizeLinear" then [dims, x.map { |e| ((e / b[1][0]).round(half: :even) + c[1][0]).clamp(*(c[2] == OM::INT8 ? [-128, 127] : [0, 255])) }]
      when "DequantizeLinear"
        each = b[1].size == 1 ? x.size : dims[(nd["axis"] + 1)..].reduce(1, :*)
        [dims, x.each_with_index.map { |e, i| (e - (c ? c[1][0] : 0)) * b[1][i / each % b[1].size] }]
      when "MatMul" then product(a, b)
      when *UNARY.keys then [dims, x.map { |e| UNARY[nd.op_type].call(nd, e) }]
      when *BINARY.keys then each_of(a, b) { |p, q| p.to_f.send(BINARY[nd.op_type], q) }
      when "BatchNormalization"
        s, o, mean, var = nd.inputs.drop(1).map { |i| get.call(i)[1] }
        [dims, x.each_with_index.map { |e, i| c = i / px % dims[1]; (e - mean[c]) / Math.sqrt(var[c] + nd["epsilon"]) * s[c] + o[c] }]
      when "LayerNormalization"
        [dims, x.each_slice(dims.last).flat_map do |r|
          mean = r.sum / r.size
          sd = Math.sqrt(r.sum { |e| (e - mean)**2 } / r.size + nd["epsilon"])
          r.each_with_index.map { |e, i| (e - mean) / sd * b[1][i] + (c ? c[1][i] : 0) }
        end]
      when "Softmax" then [dims, x.each_slice(dims.last).flat_map { |r| top = r.max; r = r.map { |e| Math.exp(e - top) }; sum = r.sum; r.map { |e| e / sum } }]
      when "Reshape", "Squeeze" then [nd.op_type == "Reshape" ? b[1] : dims.each_with_index.reject { |_, i| b[1].include?(i) }.map(&:first), x]
      when "Transpose"
        od = nd["perm"].map { |i| dims[i] }
        st = UopGen::OnnxDSPOps.strides(dims)
        [od, indices(od).map { |ix| x[ix.each_with_index.sum { |i, k| i * st[nd["perm"][k]] }] }]
      when "Slice"
        at = dims.map { |n| (0...n).to_a }
        get.call(nd.inputs[3])[1].each_with_index { |k, i| at[k] = c[1][i] < -dims[k] ? at[k][0..b[1][i]].reverse.each_slice(-get.call(nd.inputs[4])[1][i]).map(&:first) : at[k][b[1][i]...c[1][i]].each_slice(nd.inputs[4] ? get.call(nd.inputs[4])[1][i] : 1).map(&:first) }
        taken(dims, x, at)
      when "Gather"
        d, e = taken(dims, x, dims.each_with_index.map { |n, i| i == ax ? b[1] : (0...n).to_a })
        [b[0].empty? ? d[0...ax] + d[ax + 1..] : d, e]
      when "Concat"
        all = nd.inputs.map(&get)
        inner = dims[ax + 1..].reduce(1, :*)
        rows = all.map { |d, e| e.each_slice(d[ax] * inner).to_a }
        [dims[0...ax] + [all.sum { |d, _| d[ax] }] + dims[ax + 1..], rows[0].each_index.flat_map { |i| rows.flat_map { |r| r[i] } }]
      when "ReduceMean" # (the axes between the first and the last, or the last two)
        d = nd["axes"]
        rest = dims.each_with_index.map { |n, i| d.include?(i) ? 1 : n }
        sums = Hash.new(0.0)
        indices(dims).each_with_index { |ix, i| sums[ix.each_with_index.map { |e, k| d.include?(k) ? 0 : e }] += x[i] }
        [nd["keepdims"] == 0 ? rest.each_with_index.reject { |_, i| d.include?(i) }.map(&:first) : rest, indices(rest).map { |ix| sums[ix] / (x.size / sums.size) }]
      when "GlobalAveragePool" then [[*dims[0, 2], 1, 1], x.each_slice(px).map { |s| s.sum / s.size }]
      when "Flatten" then [[dims[0], x.size / dims[0]], x]
      when "Relu" then [dims, x.map { |e| [e, 0.0].max }]
      when "Clip" then [dims, x.map { |e| e.clamp(b[1][0], c[1][0]) }]
      when "Gemm"
        b = [b[0].reverse, b[1].each_slice(b[0][1]).to_a.transpose.flatten] unless nd["transB"] == 1
        [[dims[0], b[0][0]], images.call.flat_map { |im| b[1].each_slice(im.size).with_index.map { |w, i| w.zip(im).sum { |p, q| p * q } + c[1][i] } }]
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
  typedef struct { int n, from; } HVX_VectorPred; /* bytes from .. n - 1 */
  typedef union { HVX_Vector v; float f[32]; _Float16 h[64]; short s[64]; unsigned short u[64]; unsigned char b[128]; signed char c[128]; int w[32]; } U_;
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
  S HVX_VectorPred Q6_Q_vsetq_R(int n) { return (HVX_VectorPred){n & 127, 0}; }
  S HVX_VectorPred Q6_Q_and_QQn(HVX_VectorPred a, HVX_VectorPred b) { return (HVX_VectorPred){a.n, b.n}; } /* (both from 0) */
  S void Q6_vmem_QRIV(HVX_VectorPred q, HVX_Vector* p, HVX_Vector v) { memcpy((char*)p + q.from, (char*)&v + q.from, q.n > q.from ? q.n - q.from : 0); }
  S void Q6_vmem_QnRIV(HVX_VectorPred q, HVX_Vector* p, HVX_Vector v) { memcpy((char*)p + q.n, (char*)&v + q.n, 128 - q.n); }
  S HVX_Vector Q6_V_vlalign_VVR(HVX_Vector a, HVX_Vector b, int n) { X2 n &= 127; EACH(128, r.b[i] = i < n ? y.b[128 - n + i] : x.b[i - n]); }
  S HVX_Vector Q6_V_vand_QR(HVX_VectorPred q, int a) { EACH(128, r.b[i] = i < q.n ? ((unsigned char*)&a)[i & 3] : 0); }
  S HVX_Vector Q6_V_vmux_QVV(HVX_VectorPred q, HVX_Vector a, HVX_Vector b) { X2 EACH(128, r.b[i] = i >= q.from && i < q.n ? x.b[i] : y.b[i]); }
  S HVX_Vector Q6_V_vror_VR(HVX_Vector a, int n) { U_ x = {a}; EACH(128, r.b[i] = x.b[(i + n) & 127]); }
  S HVX_Vector Q6_Vh_vshuff_Vh(HVX_Vector a) { U_ x = {a}; EACH(32, (r.s[2 * i] = x.s[i], r.s[2 * i + 1] = x.s[i + 32])); }
  S HVX_Vector Q6_Vh_vdeal_Vh(HVX_Vector a) { U_ x = {a}; EACH(32, (r.s[i] = x.s[2 * i], r.s[i + 32] = x.s[2 * i + 1])); }
  S HVX_Vector Q6_V_lo_W(HVX_VectorPair p) { return p.lo; }
  S HVX_Vector Q6_V_hi_W(HVX_VectorPair p) { return p.hi; }
  S HVX_VectorPair Q6_W_vcombine_VV(HVX_Vector a, HVX_Vector b) { return (HVX_VectorPair){b, a}; }
  /* elements of -n bytes (powers of two: the instruction's general form is a butterfly) */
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
  S HVX_Vector Q6_Vqf32_vsub_VsfVsf(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.f[i] = x.f[i] - y.f[i]); }
  #define Q6_Vqf32_vsub_Vqf32Vsf Q6_Vqf32_vsub_VsfVsf
  #define Q6_Vqf32_vsub_Vqf32Vqf32 Q6_Vqf32_vsub_VsfVsf
  S HVX_Vector Q6_Vw_vasl_VwR(HVX_Vector a, int n) { return (HVX_Vector)((unsigned __attribute__((ext_vector_type(32))))a << (n & 31)); }
  S HVX_Vector Q6_Vuw_vlsr_VuwR(HVX_Vector a, int n) { U_ x = {a}; EACH(32, r.w[i] = (int)((unsigned)x.w[i] >> (n & 31))); }
  S HVX_Vector Q6_V_vor_VV(HVX_Vector a, HVX_Vector b) { return a | b; }
  /* 32 bytes of a table of 128: those whose index's three highest bits are n; the table's bytes 0, 2, .. come before 1, 3, .. */
  S HVX_Vector Q6_Vb_vlut32_VbVbR(HVX_Vector a, HVX_Vector t, int n) { U_ x = {a}, y = {t}; EACH(128, r.b[i] = x.b[i] >> 5 == (n & 7) ? y.b[2 * (x.b[i] & 63) + (n >> 1 & 1)] : 0); }
  S HVX_Vector Q6_Vb_vlut32or_VbVbVbR(HVX_Vector o, HVX_Vector a, HVX_Vector t, int n) { return o | Q6_Vb_vlut32_VbVbR(a, t, n); }
  S HVX_Vector Q6_Vsf_equals_Vqf32(HVX_Vector a) { return a; }
  S HVX_VectorPair Q6_Wqf32_vmpy_VhfVhf(HVX_Vector a, HVX_Vector b) {
    X2 U_ p, q; for (int i = 0; i < 32; i++) { p.f[i] = (float)x.h[2 * i] * y.h[2 * i]; q.f[i] = (float)x.h[2 * i + 1] * y.h[2 * i + 1]; }
    return (HVX_VectorPair){p.v, q.v};
  }
  S HVX_Vector Q6_Vhf_equals_Wqf32(HVX_VectorPair p) { U_ x = {p.lo}, y = {p.hi}; EACH(32, (r.h[2 * i] = x.f[i], r.h[2 * i + 1] = y.f[i])); }
  S HVX_Vector Q6_Vqf16_vadd_VhfVhf(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.h[i] = x.h[i] + y.h[i]); }
  S HVX_Vector Q6_Vhf_equals_Vqf16(HVX_Vector a) { return a; }
  S HVX_Vector Q6_Vb_vsplat_R(int a) { EACH(128, r.b[i] = (unsigned char)a); }
  S HVX_Vector Q6_Vub_vmax_VubVub(HVX_Vector a, HVX_Vector b) { X2 EACH(128, r.b[i] = x.b[i] > y.b[i] ? x.b[i] : y.b[i]); }
  S HVX_Vector Q6_Vub_vmin_VubVub(HVX_Vector a, HVX_Vector b) { X2 EACH(128, r.b[i] = x.b[i] < y.b[i] ? x.b[i] : y.b[i]); }
  S HVX_Vector Q6_Vh_vadd_VhVh(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.s[i] = (short)(x.s[i] + y.s[i])); }
  S HVX_Vector Q6_Vw_vadd_VwVw(HVX_Vector a, HVX_Vector b) { return a + b; }
  S HVX_Vector Q6_Vw_vsub_VwVw(HVX_Vector a, HVX_Vector b) { return a - b; }
  S HVX_Vector Q6_Vw_vasl_VwVw(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.w[i] = (int)((unsigned)x.w[i] << (y.w[i] & 31))); }
  S HVX_Vector Q6_Vw_vasr_VwVw(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.w[i] = x.w[i] >> (y.w[i] & 31)); }
  S int sat_(long long v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : (int)v; }
  S HVX_Vector Q6_Vh_vpack_VwVw_sat(HVX_Vector a, HVX_Vector b) { X2 EACH(32, (r.s[i] = sat_(y.w[i], -32768, 32767), r.s[i + 32] = sat_(x.w[i], -32768, 32767))); }
  S HVX_Vector Q6_Vub_vpack_VhVh_sat(HVX_Vector a, HVX_Vector b) { X2 EACH(64, (r.b[i] = sat_(y.s[i], 0, 255), r.b[i + 64] = sat_(x.s[i], 0, 255))); }
  S HVX_Vector Q6_Vh_vsat_VwVw(HVX_Vector a, HVX_Vector b) { X2 EACH(32, (r.s[2 * i] = sat_(y.w[i], -32768, 32767), r.s[2 * i + 1] = sat_(x.w[i], -32768, 32767))); }
  S HVX_Vector Q6_Vh_vasr_VwVwR_sat(HVX_Vector a, HVX_Vector b, int n) { X2 EACH(32, (r.s[2 * i] = sat_(y.w[i] >> (n & 15), -32768, 32767), r.s[2 * i + 1] = sat_(x.w[i] >> (n & 15), -32768, 32767))); }
  S HVX_VectorPair Q6_Wuh_vunpack_Vub(HVX_Vector a) { U_ x = {a}, p, q; for (int i = 0; i < 64; i++) p.u[i] = x.b[i], q.u[i] = x.b[i + 64]; return (HVX_VectorPair){p.v, q.v}; }
  S HVX_VectorPair Q6_Ww_vmpy_VhVh(HVX_Vector a, HVX_Vector b) { X2 U_ p, q; for (int i = 0; i < 32; i++) p.w[i] = x.s[2 * i] * y.s[2 * i], q.w[i] = x.s[2 * i + 1] * y.s[2 * i + 1]; return (HVX_VectorPair){p.v, q.v}; }
  S HVX_VectorPair Q6_Ww_vmpyacc_WwVhVh(HVX_VectorPair s, HVX_Vector a, HVX_Vector b) { HVX_VectorPair p = Q6_Ww_vmpy_VhVh(a, b); return (HVX_VectorPair){s.lo + p.lo, s.hi + p.hi}; }
  S HVX_Vector Q6_Vw_vrmpyacc_VwVubVb(HVX_Vector s, HVX_Vector a, HVX_Vector b) { X2 U_ r = {s}; for (int i = 0; i < 128; i++) r.w[i / 4] += x.b[i] * y.c[i]; return r.v; }
  S HVX_Vector Q6_Vw_vmpye_VwVuh(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.w[i] = (int)((long long)x.w[i] * y.u[2 * i] >> 16)); }
  S HVX_Vector Q6_Vw_vmpyoacc_VwVwVh_s1_rnd_sat_shift(HVX_Vector s, HVX_Vector a, HVX_Vector b) {
    X2 U_ t = {s}; EACH(32, r.w[i] = sat_(((long long)x.w[i] * y.s[2 * i + 1] + t.w[i] + (1 << 14)) >> 15, -2147483647 - 1, 2147483647));
  }
  S HVX_Vector Q6_Vsf_vmin_VsfVsf(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.f[i] = x.f[i] < y.f[i] ? x.f[i] : y.f[i]); }
  S HVX_Vector Q6_Vsf_vmax_VsfVsf(HVX_Vector a, HVX_Vector b) { X2 EACH(32, r.f[i] = x.f[i] > y.f[i] ? x.f[i] : y.f[i]); }
  /* a V68 loses the last bit of a float in such a sum: two here, so that a kernel that relies on it shows */
  S HVX_Vector Q6_Vqf32_vadd_Vqf32Vsf(HVX_Vector a, HVX_Vector b) { X2 U_ r; for (int i = 0; i < 32; i++) r.f[i] = x.f[i] + y.f[i], r.w[i] &= ~3; return r.v; }
  S HVX_Vector Q6_Vsf_vdmpyacc_VsfVhfVhf(HVX_Vector s, HVX_Vector a, HVX_Vector b) { X2 U_ t = {s}; EACH(32, r.f[i] = t.f[i] + ((float)x.h[2 * i] * y.h[2 * i] + (float)x.h[2 * i + 1] * y.h[2 * i + 1])); }
  S HVX_Vector Q6_Vhf_vcvt_VsfVsf(HVX_Vector a, HVX_Vector b) { X2 EACH(32, (r.h[2 * i] = x.f[i], r.h[2 * i + 1] = y.f[i])); } /* (as the board does it) */
  S HVX_Vector Q6_Vhf_vmax_VhfVhf(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.h[i] = x.h[i] > y.h[i] ? x.h[i] : y.h[i]); }
  S HVX_Vector Q6_Vhf_vmin_VhfVhf(HVX_Vector a, HVX_Vector b) { X2 EACH(64, r.h[i] = x.h[i] < y.h[i] ? x.h[i] : y.h[i]); }
  extern int gather_ok;
  S int g_in_vtcm_(const void* p) { return gather_ok && !((uintptr_t)p & 127); }
  #define g_in_vtcm g_in_vtcm_
  extern unsigned char* __hmx_vtcm;
  S void* g_scratch_(int core, unsigned bytes) { return gather_ok && bytes <= SCRATCH ? __hmx_vtcm + core * SCRATCH : 0; }
  #define g_scratch g_scratch_
  S HVX_VectorPair Q6_Wuw_vzxt_Vuh(HVX_Vector a) { U_ x = {a}, p, q; for (int i = 0; i < 32; i++) p.w[i] = x.u[2 * i], q.w[i] = x.u[2 * i + 1]; return (HVX_VectorPair){p.v, q.v}; }
  S HVX_VectorPair Q6_Wuw_vmpy_VuhRuh(HVX_Vector a, int k) { U_ x = {a}, p, q; for (int i = 0; i < 32; i++) p.w[i] = x.u[2 * i] * (k & 0xFFFF), q.w[i] = x.u[2 * i + 1] * (int)((unsigned)k >> 16); return (HVX_VectorPair){p.v, q.v}; }
  #define Q6_vgather_ARMWw(to, from, last, at) gather_(to, table, last, at) /* (the address has 64 bits here) */
  S void gather_(HVX_Vector* to, const unsigned char* from, int last, HVX_VectorPair at) {
    U_ x = {at.lo}, y = {at.hi}, r;
    for (int i = 0; i < 32; i++) { r.s[2 * i] = x.w[i] <= last ? *(const short*)(from + x.w[i]) : 0; r.s[2 * i + 1] = y.w[i] <= last ? *(const short*)(from + y.w[i]) : 0; }
    *to = r.v;
  }
  void emu_mac8(const void*, const void*, int, int); void emu_store8(void*);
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
  static unsigned char* guarded_pool(size_t n) { /* n: a multiple of 4 KB. From a 256 KB page on, as VTCM is mapped */
    unsigned char* p = mmap(0, n + (1 << 18) + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) exit(2);
    p += -(uintptr_t)p & ((1 << 18) - 1);
    if (mprotect(p + n, 4096, PROT_NONE)) exit(2);
    memset(p, 0x7E, n);
    return p;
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
  /* 64 x 32 uint8 by 32 x 32 int8; the results scaled by fp16 / 512, cut to 1/16 and rounded */
  static int acc8[64][32];
  void emu_mac8(const void* a, const void* w, int l, int m) {
    const unsigned char* x = a; const signed char* y = w; const int n = (l + 1) / 2048;
    const size_t p = (const unsigned char*)a - __hmx_vtcm, q = (const unsigned char*)w - __hmx_vtcm;
    if (n < 1 || n > 32 || m + 1 != n * 1024 || p % 2048 || q % 1024 || p >> 18 != (p + l) >> 18 || q >> 18 != (q + m) >> 18) { fprintf(stderr, "a bad HMX read: %zu %zu, %d tiles\n", p, q, n); exit(3); }
    for (int k = 0; k < n; k++, x += 2048, y += 1024)
      for (int r = 0; r < 64; r++) for (int c = 0; c < 32; c++) for (int i = 0; i < 32; i++) acc8[r][c] += x[32 * r + i] * y[128 * (i / 4) + 4 * c + i % 4];
  }
  void emu_store8(void* o) {
    unsigned char* y = o;
    for (int c = 0; c < 32; c++) {
      unsigned short b = (unsigned short)table[c]; _Float16 f; memcpy(&f, &b, 2);
      if (table[c] && table[c] >> 16 != 0x40) { fprintf(stderr, "a bad scale word %x\n", table[c]); exit(3); }
      for (int r = 0; r < 64; r++) {
        const double v = __builtin_floor(__builtin_floor(((double)acc8[r][c] + (int)table[32 + c]) * (double)f / 512 * 16) / 16 + 0.5);
        y[32 * r + c] = v < 0 ? 0 : v > 255 ? 255 : (unsigned char)v; acc8[r][c] = 0;
      }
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
# gather: does the host grant VTCM, so that the tables are read by vgather
def emulate(cap, x, pool: 4, helpers_first: false, gather: true)
  Dir.mktmpdir do |dir|
    done = {}
    cap.calls.each do |c|
      next if done[c.name]

      src = DG.body(c.src).gsub(/^#include <.*>$/, "")
      src = src.sub(%r{/\* dma: \*/.*?/\* :dma \*/}m, "static void dma_start(unsigned char* to, const unsigned char* from, size_t n) { memcpy(to, from, n); }\nstatic void dma_wait(void) {}\n")
      src = src.gsub(/__asm__ volatile\("(l2fetch|barrier)[^;]*;/, ";")
               .gsub(/__asm__ volatile\("bias = mxmem\(%0\)" ::"r"\((.*?)\) : "memory"\);/, 'emu_bias(\1);')
               .gsub(/__asm__ volatile\("bias = mxmem2\(%0\)" ::"r"\((.*?)\) : "memory"\);/, 'emu_bias(\1);')
               .gsub(/__asm__ volatile\("mxmem\(%0,%1\):after:cm:sat\.ub = acc" ::"r"\((.*)\), "r"\(0\) : "memory"\);/, 'emu_store8(\1);')
               .gsub(/__asm__ volatile\("\{ activation\.ub.*?::"r"\((.*?)\), "r"\(l\), "r"\((.*?)\), "r"\((.*?)\) : "memory"\);/, 'emu_mac8(\1, \2, l, \3);')
               .gsub(/__asm__ volatile\("mxmem\(%0,%1\):after\.hf = acc" ::"r"\((.*)\), "r"\(0\) : "memory"\);/, 'emu_store(\1);')
               .gsub(/__asm__ volatile\("\{ activation.*?::"r"\((.*?)\), "r"\(l\), "r"\((.*?)\), "r"\(l\) : "memory"\);/, 'emu_mac(\1, \2, l);')
      abort "FAIL: #{c.name}: an instruction the emulation does not know: #{src[/__asm__.*/]}" if src.include?("__asm__")
      File.write(File.join(dir, "#{c.name}.c"), "#define SCRATCH #{Integer(cap.env["HMX_VTCM_KB"]) * 256}\n" + SHIM + src)
      done[c.name] = true
    end
    blob = cap.regions.map { |r| (d = r.data.respond_to?(:call) ? r.data.call : r.data) && d }
    File.binwrite(File.join(dir, "blob"), blob.compact.join + x.pack("e*"))
    out, off, n = cap.output
    main = MAIN + done.keys.map { |k| "void #{k}();\n" }.join + "int gather_ok = #{gather ? 1 : 0};\nint main(void) {\n  pool = #{pool}; helpers_first = #{helpers_first ? 1 : 0};\n" \
           "  FILE* f = fopen(\"#{dir}/blob\", \"rb\"); unsigned char* R[#{cap.regions.size}]; __hmx_vtcm = guarded_pool(#{Integer(cap.env["HMX_VTCM_KB"]) * 1024});\n"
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
def compare(net, out, step: nil, **how)
  x = noise(net.input.dims.reduce(:*))
  want = reference(net.model(out, []), x)
  dims, vals = want.fetch(out)
  cap, = OD.capture(net.model(out, dims))
  got = emulate(cap, x, **how)
  check(got.size == vals.size, "#{got.size} values, not #{vals.size}")
  if step # [largest error in steps, how many are the same but for fp16's rounding on the way out]
    err = got.zip(vals).map { |a, b| (a - b).abs / step }
    return [[err.max, err.count { |v| v < 0.3 }.to_f / err.size], cap.calls.map(&:name)]
  end
  rms = Math.sqrt(vals.sum { |v| v * v } / vals.size)
  [got.zip(vals).map { |a, b| (a - b).abs.then { |e| e.nan? ? Float::INFINITY : e } }.max / rms, cap.calls.map(&:name)]
end

# {name => case} -> {name => what the block returns}, in order, JOBS processes at a time
JOBS = Integer(ENV["JOBS"] || 6)
def in_parallel(cases, &block)
  names = cases.keys
  parts = Array.new([JOBS, names.size].min) do |j|
    r, w = IO.pipe(binmode: true)
    pid = fork do
      r.close
      $checks = 0
      w << Marshal.dump([names.each_index.select { |i| i % JOBS == j }.map { |i| [names[i], block.call(cases[names[i]])] }, $checks])
      w.close
      exit!(0)
    end
    w.close
    [r, pid]
  end
  done = parts.map do |r, pid|
    got = r.read
    Process.wait(pid)
    abort "FAIL: a case stopped" unless $?.success? && !got.empty?
    got, n = Marshal.load(got)
    $checks += n
    got
  end
  done.flatten(1).to_h.then { |h| names.to_h { |k| [k, h.fetch(k)] } }
end

def refused(net, out, dims)
  OD.capture(net.model(out, dims))
  nil
rescue OD::Error, CV::Error => e
  e.message
end
