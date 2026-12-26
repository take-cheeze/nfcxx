# frozen_string_literal: true
# ONNX (as onnxsim leaves it) -> a Hexagon cDSP graph program, in nfcxx instead of the tinygrad fork (docs/notes/uop-onnx-dsp.md).
#
# onnxsim rewrites the patterns the fork used to recognise in its ONNX importer into explicit ops (an int4 DequantizeLinear +
# MatMul becomes com.microsoft::MatMulNBits: onnxsim.fuse_dequantize_matmul_nbits); this module turns those ops into kernel
# calls over regions (a DSPGraph::Capture) and dsp_graph.rb emits, builds and packs the program the board's
# onnx-remote-hexagon-worker runs (tghx).
#
# Supported so far (the rest raises Error, naming the op):
#   - graph inputs and outputs float32 [M, K]-shaped (any rank; the last dimension is the row);
#   - com.microsoft::MatMulNBits, bits 4, block_size 128, no zero points (or all 8), K % 128 == 0, N % 32 == 0, at most 64
#     rows: the HMX int4 GEMM (hmx_q4.rb's kernel; its weights repacked by pack_matmul_nbits). Values between ops stay fp16 on
#     the device, as in the fork (GEMM_FP16), with an HVX conversion at the graph's inputs and outputs.
#   - Conv (any kernel, stride, padding, dilation and groups), Gemm, MaxPool, AveragePool, GlobalAveragePool, Relu and Clip from 0 on
#     a batch of images: onnx_dsp_conv.rb;
#   - the same models quantized to 8 bits, as QuantizeLinear / DequantizeLinear pairs around those ops: uint8 kernels (onnx_dsp_conv8.rb)
#     for Conv, Gemm, MatMul by a constant, Add and MaxPool, and fp16's between two conversions for the rest;
#   - the ops of a decoder layer: onnx_dsp_ops.rb;
#   - activations, BatchNormalization, LayerNormalization, products of computed matrices and Concat / Slice / Split / Transpose / Reshape
#     of feature maps (and of a transformer's [N, tokens, C]) without leaving that form: onnx_dsp_views.rb, onnx_dsp_maps.rb.
# The int4 GEMM's calls, their kernel sources and the regions are what the fork's examples/dsp_graph_onnx.py captures for the same graph
# with ONNX_Q4_HMX=1 GEMM_FP16=1 HMX=1 HMX_VTCM_KB=3072 (tests/uop/hexagon_graph/test_onnx_dsp.rb compares them).
require_relative "onnx_model"
require_relative "hmx_q4"
require_relative "dsp_graph"
require_relative "onnx_dsp_ops"
require_relative "onnx_dsp_conv"
require_relative "onnx_dsp_conv8"
require_relative "onnx_dsp_views"

module UopGen
  module OnnxDSP
    class Error < StandardError; end

    OM = OnnxModel
    DG = DSPGraph
    Q4 = HMXQ4

    HMX_VTCM_KB = 3072
    POOL = 4                   # DSP_THREADS: the program's thread pool
    THREAD_MIN_ELEMS = 16 << 10 # the fork's thread_min_elems for v68+ (an HVX conversion is one op per element)

    # ***** kernels *****

    F32_TO_F16_TYPES = <<~C
      typedef float float64 __attribute__((aligned(256),ext_vector_type(64)));
      typedef float float64_u __attribute__((aligned(4),ext_vector_type(64)));
      typedef float float128 __attribute__((aligned(512),ext_vector_type(128)));
      typedef float float128_u __attribute__((aligned(4),ext_vector_type(128)));
      typedef __fp16 __fp16128 __attribute__((aligned(256),ext_vector_type(128)));
      typedef __fp16 __fp16128_u __attribute__((aligned(2),ext_vector_type(128)));

    C
    F16_TO_F32_TYPES = <<~C
      typedef __fp16 __fp16128 __attribute__((aligned(256),ext_vector_type(128)));
      typedef __fp16 __fp16128_u __attribute__((aligned(2),ext_vector_type(128)));
      typedef float float128 __attribute__((aligned(512),ext_vector_type(128)));
      typedef float float128_u __attribute__((aligned(4),ext_vector_type(128)));

    C

    def self.fetch(ptr) = "__builtin_HEXAGON_Y2_dcfetch((char*)(#{ptr})+2048), __builtin_HEXAGON_Y2_dcfetch((char*)(#{ptr})+2176)"

    # threads for an elementwise kernel over rows of 128 elements: the most pool threads (4, 3, 2) that each get at least
    # THREAD_MIN_ELEMS and divide the rows (the fork's apply_threads); 0 = run on the graph thread
    def self.threads_for(n)
      rows = n / 128
      [4, 3, 2].find { |t| t <= POOL && n / THREAD_MIN_ELEMS >= t && (rows % t).zero? } || 0
    end

    # an HVX conversion of n elements (n % 128 == 0) between float32 and fp16, as the fork's renderer writes it ->
    # [name, source, nthreads]; the kernel's first parameter is the output
    def self.convert_kernel(n, to_f16)
      raise Error, "conversion of #{n} elements: not a multiple of 128" unless (n % 128).zero?

      t = threads_for(n)
      loops = n / 128 / [t, 1].max
      name = t.positive? ? "E_#{loops}_#{t}_128" : "E_#{loops}_128"
      alu = t.positive? ? "((data2_*#{loops * 128})+(Lidx0<<7))" : "(Lidx0<<7)"
      core = t.positive? ? ", const int data2_" : ""
      ot, it = to_f16 ? ["__fp16", "float"] : ["float", "__fp16"]
      sig = "__attribute__((noinline)) void #{name}(#{ot}* restrict __attribute__((align_value(128))) data0_#{n}, " \
            "#{it}* restrict __attribute__((align_value(128))) data1_#{n}#{core}) {\n"
      body = if to_f16
               lanes = (0...128).to_a.join(",")
               "    float64 val0 = (#{fetch("data1_#{n}+(alu0+64)")}, *((float64*)((data1_#{n}+(alu0+64)))));\n" \
                 "    float64 val1 = (#{fetch("data1_#{n}+alu0")}, *((float64*)((data1_#{n}+alu0))));\n" \
                 "    __fp16128 cast0 = __builtin_convertvector(((float128)__builtin_shufflevector(val1, val0, #{lanes})), __fp16128);\n" \
                 "    *((__fp16128*)((data0_#{n}+alu0))) = cast0;\n"
             else
               "    float128 cast0 = __builtin_convertvector((#{fetch("data1_#{n}+alu0")}, *((__fp16128*)((data1_#{n}+alu0)))), float128);\n" \
                 "    *((float128*)((data0_#{n}+alu0))) = cast0;\n"
             end
      src = (to_f16 ? F32_TO_F16_TYPES : F16_TO_F32_TYPES) + sig +
            "  for (int Lidx0 = 0; Lidx0 < #{loops}; Lidx0++) {\n    int alu0 = #{alu};\n#{body}  }\n}\n"
      [name, src, t]
    end

    # the int4 HMX GEMM call: C (m x n) fp16 = A (m x k) fp16 @ the packed weight, as nn/onnx.py _matmul_q4 writes it
    def self.q4_kernel(m, k, n)
      name = "hmx_q4_#{m}x#{k}x#{n}"
      cb, ab, wb, sb = m * n, m * k, (n / 32) * (k / 32) * 512, (n / 32) * (k / 128) * 64
      sig = "__attribute__((noinline)) void #{name}(__fp16* restrict __attribute__((align_value(128))) data0_#{cb}, " \
            "__fp16* restrict __attribute__((align_value(128))) data1_#{ab}, unsigned char* restrict " \
            "__attribute__((align_value(128))) data2_#{wb}, __fp16* restrict __attribute__((align_value(128))) data3_#{sb}) {\n"
      call = "  __hmx_q4_gemm((__fp16*)(data0_#{cb}+0), (const __fp16*)(data1_#{ab}+0), (const unsigned char*)(data2_#{wb}+0), " \
             "(const __fp16*)(data3_#{sb}+0), #{m}, #{k}, #{n});\n}\n"
      [name, "\n#{m > 32 ? Q4.emit_hmx_q4_rows2_h : Q4.emit_hmx_q4_h}\n#{sig}#{call}", 0]
    end

    # MatMulNBits' weight (codes uint8 [N, K / 128, 64]: column n's codes along K, even k in the low nibble; scales [N * K / 128]
    # float32 or fp16 bits) -> the kernel's operands as byte strings: codes (N / 32, K / 32, 512) tile-major and sc
    # (N / 32, K / 128, 64) fp16 lanes (hmx_q4.rb pack_int4_hmx's layout, which takes codes - 8 and fp16 scales; this works on
    # the bytes directly, a 32-column block at a time)
    def self.pack_matmul_nbits(codes, scales, k, n, scale_f16: false)
      Q4.check_shape(k, n)
      nt, kt, ng = n / 32, k / 32, k / 128
      raise Error, "MatMulNBits codes: #{codes.bytesize} bytes, not #{n * k / 2}" unless codes.bytesize == n * k / 2

      # byte j of a tile: the code of tile row r, column c in its low nibble (lo) and of the HMX halfword 512 further in its high
      # nibble (hi); halfword h holds (r, c) = (2 (h / 64) + h % 2, (h % 64) / 2) (tile_idx inverted)
      rc = ->(h) { [2 * (h / 64) + h % 2, (h % 64) / 2] }
      lo = Array.new(512) { |j| rc.call(lo_h(j)) }
      hi = Array.new(512) { |j| rc.call(lo_h(j) + 512) }
      out = String.new(capacity: nt * kt * 512, encoding: Encoding::BINARY)
      nt.times do |nb|
        cols = Array.new(32) do |c| # column 32 nb + c: its k codes
          b = codes.byteslice((nb * 32 + c) * (k / 2), k / 2).unpack("C*")
          col = Array.new(k)
          b.each_with_index { |v, i| col[2 * i] = v & 15; col[2 * i + 1] = v >> 4 }
          col
        end
        kt.times do |kb|
          r0 = kb * 32
          out << Array.new(512) { |j| l = lo[j]; h = hi[j]; cols[l[1]][r0 + l[0]] | (cols[h[1]][r0 + h[0]] << 4) }.pack("C*")
        end
      end
      s16 = if scale_f16 then scales.unpack("v*")
            else scales.unpack("e*").map { |v| Q4.f16_bits(v) }
            end
      raise Error, "MatMulNBits scales: #{s16.size}, not #{n * ng}" unless s16.size == n * ng

      sc = Array.new(nt * ng * 64) do |i|
        nb, g, h = i / (ng * 64), (i / 64) % ng, i % 64
        s16[(nb * 32 + h / 2) * ng + g]
      end
      [out, sc.pack("v*")]
    end

    # an expression's [:in, j] leaves shifted by base (spliced after base other leaves)
    def self.renumber(e, base)
      case e[0]
      when :in then [:in, e[1] + base]
      when :const, :acc then e
      else [e[0], *e[1..].map { |x| renumber(x, base) }]
      end
    end

    # binary16 bits -> Float
    def self.f16_value(b)
      e, m = (b >> 10) & 31, b & 1023
      v = if e.zero? then m * 2.0**-24
          elsif e == 31 then m.zero? ? Float::INFINITY : Float::NAN
          else (1 + m / 1024.0) * 2.0**(e - 15)
          end
      b[15] == 1 ? -v : v
    end

    # pack_matmul_nbits, cached on disk by the bytes' digest (NFCXX_Q4_PACK_CACHE, default ~/.cache/nfcxx/q4pack; "0" for none):
    # the repack is ~20 s for a 2560 x 20480 weight in Ruby, and a model's rebuilds repack the same weights
    def self.pack_cached(codes, scales, k, n, scale_f16)
      dir = ENV.fetch("NFCXX_Q4_PACK_CACHE", File.join(Dir.home, ".cache/nfcxx/q4pack"))
      return pack_matmul_nbits(codes, scales, k, n, scale_f16: scale_f16) if dir == "0"

      require "digest"
      key = Digest::SHA256.hexdigest([codes, scales, k, n, scale_f16, PACK_VERSION].join("\0"))
      path = File.join(dir, "#{key}.bin")
      if File.exist?(path)
        b = File.binread(path)
        nc = (n / 32) * (k / 32) * 512
        return [b.byteslice(0, nc), b.byteslice(nc..)] if b.bytesize == nc + (n / 32) * (k / 128) * 128
      end
      out = pack_matmul_nbits(codes, scales, k, n, scale_f16: scale_f16)
      FileUtils.mkdir_p(dir)
      tmp = "#{path}.#{Process.pid}.tmp"
      File.binwrite(tmp, out[0] + out[1])
      File.rename(tmp, path)
      out
    end
    PACK_VERSION = 1

    # HMX halfword of byte j's low nibble (hmx_q4.h: 128 (j / 128) + (b odd ? 64 : 0) + b / 2, b = j % 128)
    def self.lo_h(j)
      b = j % 128
      128 * (j / 128) + (b.odd? ? 64 : 0) + b / 2
    end

    # ***** the graph *****

    # an elementwise op as an expression of its operands t; number: a constant input's value
    def self.expression(node, t, number)
      x = t[0]
      c = ->(v) { [:const, v] }
      clip = ->(e, lo, hi) { e = [:max, e, c.(lo)] if lo; hi ? [:min, e, c.(hi)] : e }
      hard = ->(a, b) { clip.([:add, [:mul, x, c.(a)], c.(b)], 0.0, 1.0) }
      case (op = node.op_type)
      when "Neg" then [:neg, x]
      when "Sigmoid" then [:sigmoid, x]
      when "Where" then [:where, *t]
      when "Relu" then clip.(x, 0.0, nil)
      when "Clip"
        lo, hi = [1, 2].map { |i| node.inputs[i].to_s.empty? ? nil : (number.call(node.inputs[i]) or raise Error, "#{node.name}: a Clip's bound that is not a constant") }
        clip.(x, lo, hi)
      when "HardSigmoid" then hard.(node["alpha"] || 0.2, node["beta"] || 0.5)
      when "HardSwish" then [:mul, x, hard.(1.0 / 6, 0.5)]
      when "LeakyRelu"
        a = node["alpha"] || 0.01
        raise Error, "#{node.name}: LeakyRelu of slope #{a}" if a > 1

        [:max, x, [:mul, x, c.(a)]]
      when "Erf" then [:erf, x]
      when "Exp" then [:exp, x]
      when "Tanh" then [:sub, [:mul, [:sigmoid, [:mul, x, c.(2.0)]], c.(2.0)], c.(1.0)]
      when "Gelu"
        case (how = node["approximate"] || "none")
        when "none" then [:mul, [:mul, x, c.(0.5)], [:add, [:erf, [:mul, x, c.(Math.sqrt(0.5))]], c.(1.0)]]
        when "tanh" # (1 + tanh(y)) / 2 is sigmoid(2 y)
          [:mul, x, [:sigmoid, [:mul, [:mul, x, c.(2 * Math.sqrt(2 / Math::PI))], [:add, [:mul, [:mul, x, x], c.(0.044715)], c.(1.0)]]]]
        else raise Error, "#{node.name}: Gelu approximate #{how}"
        end
      else [EW.fetch(op), t[0], t[1]]
      end
    end

    # dtype :f32 / :f16 / :i64 / :px16 (a feature map, onnx_dsp_conv.rb) / :q8 (one in uint8, q: its scale and zero point); a view of a region
    Val = Struct.new(:reg, :off, :dtype, :dims, :q) do
      def n = dims.reduce(1, :*)
      def map? = %i[px16 q8].include?(dtype)
      def bytes = map? ? OnnxDSPConv.geom(dims, dtype == :q8).bytes : n * { f32: 4, f16: 2, i64: 8, k16: 2, v16: 2 }.fetch(dtype)
      def arg = [reg, off, bytes]
    end
    # an elementwise expression not yet computed (onnx_dsp_ops.rb c_expr's tree over leaves, the computed operands), maybe
    # over a MatMul's accumulator (mm: [a, b]): spliced into its one elementwise reader, or computed when anything else reads it
    Pend = Struct.new(:expr, :leaves, :mm, :dims, :ni)
    # a Softmax over a pending a @ b * scale + mask, to be computed with the MatMul reading it (OnnxDSPOps.attention)
    Attn = Struct.new(:qk, :scale, :mask, :src, :ni)
    # a Split's part of an fp16 value along its last axis, not copied while only elementwise ops read it: elements
    # start .. start + dims.last of each row of val (the value named base); computed (float32, its own region) when anything else needs it
    Slc = Struct.new(:name, :base, :val, :start, :dims, :ni)
    # int64 indices Expanded from val, which varies along axis only: ScatterElements along that axis reads val itself
    SlotIdx = Struct.new(:val, :axis, :dims)
    # kv16: the last two axes of val swapped, for the key cache's write, which reads val itself
    Swapped = Struct.new(:val, :dims)
    # a float32 value named src, quantized: not computed until something reads it in another form than a first convolution's
    Quant = Struct.new(:src, :q, :dims, :val)
    # a constant in 8 or 32 bits: integers, scales (one, or one for each index of axis), zero points, axis
    Fixed = Struct.new(:tensor, :scales, :zeros, :axis) do
      def ints = tensor.data.unpack({ OnnxModel::INT8 => "c*", OnnxModel::UINT8 => "C*", OnnxModel::INT32 => "l<*" }.fetch(tensor.dtype))

      def floats
        each = tensor.dims.drop(axis + 1).reduce(1, :*)
        n = scales.size
        v = ints
        v = n == 1 ? v.map { |x| (x - zeros[0]) * scales[0] } : v.each_with_index.map { |x, i| (x - zeros[i / each % n]) * scales[i / each % n] }
        OnnxModel::Tensor.new(tensor.name, OnnxModel::FLOAT, tensor.dims, v.pack("e*"), nil)
      end
    end
    OPS = OnnxDSPOps
    CV = OnnxDSPConv
    MP = OnnxDSPMaps
    C8 = OnnxDSPConv8
    EW = { "Add" => :add, "Sub" => :sub, "Mul" => :mul, "Div" => :div, "Max" => :max, "Min" => :min, "Equal" => :eq, "Less" => :lt,
           "LessOrEqual" => :le, "Greater" => :gt, "GreaterOrEqual" => :ge }.freeze
    VW = OnnxDSPViews
    MAP_EW = %w[Add Sub Mul Div Max Min Neg Sigmoid Relu Clip HardSwish HardSigmoid Erf Exp Gelu Tanh LeakyRelu].freeze # those done on feature maps
    VIEWS = %w[Identity Reshape Unsqueeze Squeeze Flatten].freeze

    # model (OnnxModel::Model) -> [DSPGraph::Capture, program lines]
    # keep_hmx: the program holds VTCM and the HMX context from its first run to close (it must be the only HMX program the
    # worker runs: one HMX context per PD)
    # kv16: the KV caches (states a ScatterElements updates at slots and the fused attention reads) hold fp16 in the layouts of
    # OnnxDSPOps.attention_kv16 instead of the model's: for a host that only ever sends them as zeros or leaves them on the device
    def self.capture(model, arch: "v68", keep_hmx: false, kv16: false)
      g = model.graph
      regions = []
      calls = []
      vals = {} # name -> Val (the f16 copy of an f32 value under "name@f16", the f32 copy of an f16 one under "name@f32")
      add_region = ->(nbytes, data = nil) { regions << DG::Region.new(nbytes, data); regions.size - 1 }
      input_regions = {}
      in_dtype = { OM::FLOAT => :f32, OM::INT64 => :i64 }
      g.inputs.each do |x|
        raise Error, "input #{x.name}: only float32 and int64 inputs (got data type #{x.dtype})" unless in_dtype.key?(x.dtype)
        raise Error, "input #{x.name}: dynamic shape #{x.dims.inspect}" unless x.dims.all? { |d| d.is_a?(Integer) && d.positive? }
      end
      in_by_name = g.inputs.to_h { |x| [x.name, x] }
      in_index = g.inputs.each_with_index.to_h { |x, i| [x.name, i] }
      fixed = {} # DequantizeLinear of a constant: its name -> Fixed
      inits = g.initializers.dup
      inits.default_proc = ->(h, k) { fixed[k] && h[k] = fixed[k].floats }
      call = ->(name, src, args, t = 0, outs = [0]) { calls << DG::Call.new(name, src + DG::BOILER_SPLIT, args, outs, t) }

      # readers of each value (node positions), for in-place state writes
      readers = Hash.new { |h, k| h[k] = [] }
      g.nodes.each_with_index { |nd, i| nd.inputs.each { |x| readers[x] << i unless x.empty? } }
      # a graph output reached through Identity nodes: the value that computes it -> the output's name
      out_names = g.outputs.map(&:name)
      alias_of = {}
      out_names.each do |o|
        v = o
        loop do
          prod = g.nodes.find { |nd| nd.outputs.include?(v) }
          break unless prod&.op_type == "Identity"

          v = prod.inputs[0]
        end
        alias_of[v] ||= o
      end
      state_in = {} # output name -> input name (next_X <- X)
      out_names.each { |o| state_in[o] = o.delete_prefix("next_") if o.start_with?("next_") && in_by_name.key?(o.delete_prefix("next_")) }

      # the output region: every graph output back to back, float32; made on first use (after the calls in a graph whose
      # outputs come last, as the fork orders its regions)
      out_off = {}
      out_esz = {}
      total = 0
      g.outputs.each do |y|
        raise Error, "output #{y.name}: only float32 and int64 outputs" unless [OM::FLOAT, OM::INT64].include?(y.dtype)
        raise Error, "output #{y.name}: dynamic shape" unless y.dims.all? { |d| d.is_a?(Integer) && d.positive? }

        out_off[y.name] = total
        out_esz[y.name] = OM::ELEM_BYTES.fetch(y.dtype)
        total += y.dims.reduce(1, :*) * out_esz[y.name]
      end
      out_reg = nil
      out_region = -> { out_reg ||= add_region.call(total) }
      inplace = {}
      # where a node's f32 output goes: its graph output's slice; for a state output, the state input's region when every
      # reader of the input comes before node i (the program then loops nothing back); else a new region
      # (self_ok: node i itself may read the state input, as ScatterElements, which writes its data in place, does)
      dest = lambda do |name, dims, i, dt = :f32, self_ok: false|
        nbytes = dims.reduce(1, :*) * (dt == :i64 ? 8 : 4)
        o = alias_of[name]
        if o && (sin = state_in[o]) && readers[sin].all? { |r| r < i || (self_ok && r == i) } &&
           in_by_name[sin].dims.reduce(1, :*) * OM::ELEM_BYTES.fetch(in_by_name[sin].dtype) == nbytes
          inplace[o] = true
          next Val.new(input_regions[sin] ||= add_region.call(nbytes), 0, dt, dims)
        end
        next Val.new(out_region.call, out_off[o], dt, dims) if o && !state_in[o] && out_esz[o] == (dt == :i64 ? 8 : 4)

        Val.new(add_region.call(nbytes), 0, dt, dims)
      end
      graph_input = lambda do |name|
        x = in_by_name[name] or return nil
        dt = in_dtype.fetch(x.dtype)
        n = x.dims.reduce(1, :*)
        Val.new(input_regions[name] ||= add_region.call(n * (dt == :i64 ? 8 : 4)), 0, dt, x.dims)
      end
      const_val = lambda do |name|
        t = inits[name] or return nil
        data = case t.dtype
               when OM::FLOAT then t.data
               when OM::DOUBLE then t.data.unpack("E*").pack("e*")
               when OM::FLOAT16 then t.data.unpack("v*").map { |b| f16_value(b) }.pack("e*")
               else raise Error, "initializer #{name}: data type #{t.dtype} as a kernel operand"
               end
        vals[name] = Val.new(add_region.call(data.bytesize, data), 0, :f32, t.dims.empty? ? [1] : t.dims)
      end
      ints = lambda do |name|
        t = inits[name] or raise Error, "#{name}: not a constant (shapes, axes and splits must be)"
        t.dtype == OM::INT64 ? t.data.unpack("q<*") : t.data.unpack("l<*")
      end
      scalar = lambda do |name|
        t = inits[name]
        next nil unless t && t.dims.reduce(1, :*) == 1

        case t.dtype
        when OM::FLOAT then t.data.unpack1("e")
        when OM::DOUBLE then t.data.unpack1("E")
        end
      end
      f32 = materialize = px = nil # (defined below; f16 and f32 compute a pending expression first)
      q8 = view_of = nil
      mp = VW::Maps.new(Val, add_region, call)
      lazy = ->(name) { [Pend, Slc, VW::View, VW::Expr].any? { |c| vals[name].is_a?(c) } }
      maps = ->(name) { (v = vals[name]).is_a?(Quant) || v.is_a?(VW::View) || v.is_a?(VW::Expr) || (v.is_a?(Val) && v.map?) }
      # a pending expression over fp16 slices alone that only int4 GEMMs read: computed from fp16 to fp16
      f16_expr = lambda do |name|
        p = vals[name]
        next nil unless p.is_a?(Pend) && p.mm.nil? && !p.leaves.empty? && !alias_of[name]
        next nil unless p.leaves.all? { |v| v.is_a?(Slc) && vals[v.name].equal?(v) && v.dims == p.dims } && (p.dims.last % 64).zero?
        next nil unless readers[name].all? { |r| g.nodes[r].op_type == "MatMulNBits" }

        rows, len = p.dims[0..-2].reduce(1, :*), p.dims.last
        out = add_region.call(rows * len * 2)
        nm, src, nt = OPS.elementwise_f16(rows, len, p.leaves.map { |v| v.val.dims.last }, p.leaves.map(&:start), p.expr)
        call.call(nm, src, [[out, 0, rows * len * 2], *p.leaves.map { |v| v.val.arg }], nt)
        vals[name] = Val.new(out, 0, :f16, p.dims)
      end
      # an f16 copy of a value, made on first use (a graph input or an f32 value converted on the device)
      f16 = lambda do |name|
        f16_expr.call(name)
        materialize.call(name) if lazy.call(name)
        v = vals[name]
        next v if v && v.dtype == :f16
        next vals["#{name}@f16"] if vals["#{name}@f16"]

        x = in_by_name[name]
        raise Error, "value #{name}: not a graph input or a supported op's output" unless v || x

        out = add_region.call((v ? v.n : x.dims.reduce(1, :*)) * 2) # (before a new input's region, as the fork numbers them)
        src = v || graph_input.call(name)
        raise Error, "value #{name}: #{src.dtype} where fp16 is needed" unless src.dtype == :f32

        n = src.n
        nm, code, t = convert_kernel(n, true)
        calls << DG::Call.new(nm, code + DG::BOILER_SPLIT, [[out, 0, n * 2], src.arg], [0], t)
        vals["#{name}@f16"] = Val.new(out, 0, :f16, src.dims)
      end
      # compute a pending expression (into its graph output's slice, or the state input it replaces, when it is one)
      materialize = lambda do |name|
        p = vals[name]
        if p.is_a?(Slc)
          x = f32.call(p.base)
          y = dest.call(name, p.dims, p.ni)
          nm, src, nt = OPS.copy(p.dims, OPS.strides(x.dims), p.start, x.n, "nx_split")
          call.call(nm, src, [y.arg, x.arg], nt)
          next vals[name] = y
        end
        view_of.call(name) if p.is_a?(VW::Expr)
        if (v = vals[name]).is_a?(VW::View)
          next vals[name] = v.natural ? mp.compute(v.dims, [[:map, v]], VW::IT, v.q) : mp.float(v) { |d| dest.call(name, d, -1) }
        end
        next p unless p.is_a?(Pend)

        p.leaves = p.leaves.map { |v| v.is_a?(Slc) ? f32.call(v.name) : v }
        y = dest.call(name, p.dims, p.ni)
        if p.mm
          a, b = p.mm
          raise Error, "#{name}: an fp16 cache read by a MatMul outside the fused attention" unless b.dtype == :f32
          al = { b: (b.off % 128).zero?, out: (y.off % 128).zero? }
          p.leaves.each_with_index { |v, j| al[j] = (v.off % 128).zero? }
          nm, src, nt, = OPS.matmul(a.dims, b.dims, epi: p.expr == [:acc] ? nil : p.expr, epi_ins: p.leaves.map(&:dims), aligned: al)
          call.call(nm, src, [y.arg, a.arg, b.arg, *p.leaves.map(&:arg)], nt)
        else
          nm, src, nt = OPS.elementwise(p.leaves.map(&:dims), p.dims, p.expr)
          call.call(nm, src, [y.arg, *p.leaves.map(&:arg)], nt)
        end
        vals[name] = y
      end
      # the value as float32 (an fp16 value converted on the device; an initializer as a weight region)
      f32 = lambda do |name|
        view_of.call(name) if vals[name].is_a?(VW::Expr)
        if vals[name].is_a?(VW::View) && !vals[name].natural # (the view stays, for those that read it as one)
          next vals["#{name}@f32"] ||= mp.float(vals[name]) { |d| dest.call("#{name}@f32", d, -1) }
        end
        materialize.call(name) if lazy.call(name)
        v = vals[name] || graph_input.call(name) || const_val.call(name)
        raise Error, "value #{name}: not computed" unless v
        v = px.call(name) if v.is_a?(Quant) || v.dtype == :q8
        next v if %i[f32 i64].include?(v.dtype)
        raise Error, "value #{name}: an fp16 cache that something other than the fused attention reads" if %i[k16 v16].include?(v.dtype)
        next vals["#{name}@f32"] if vals["#{name}@f32"]
        if v.dtype == :px16
          y = dest.call("#{name}@f32", v.dims, -1)
          nm, src, nt = CV.from_px(CV.geom(v.dims))
          call.call(nm, src, [y.arg, v.arg], nt)
          next vals["#{name}@f32"] = y
        end

        out = add_region.call(v.n * 4)
        nm, code, t = convert_kernel(v.n, false)
        calls << DG::Call.new(nm, code + DG::BOILER_SPLIT, [[out, 0, v.n * 4], v.arg], [0], t)
        vals["#{name}@f32"] = Val.new(out, 0, :f32, v.dims)
      end
      # Softmax(a @ b * scale + mask) read only by a MatMul: one attention kernel when the MatMul comes (its values are not
      # computed yet when the Softmax is). a [g, heads, rows, k], b [g, 1, k, n] (the keys of a query head group), mask [rows, n]
      attention = lambda do |node|
        src = node.inputs[0]
        p = vals[src]
        next nil unless p.is_a?(Pend) && p.mm && readers[src].size == 1 && !alias_of[src] && !alias_of[node.outputs[0]]
        next nil unless [-1, p.dims.size - 1].include?(node["axis"] || -1)

        a, b = p.mm
        next nil unless a.dims.size == 4 && b.dims == [a.dims[0], 1, a.dims[3], p.dims[3]] && a.dtype == :f32 && %i[f32 k16].include?(b.dtype)
        n = b.dims[3]
        next nil unless (n % 32).zero? && n <= 8192 && ((a.dims[1] * a.dims[2]) % 4).zero?

        e = p.expr
        e = [e[0], e[2], e[1]] if e[0] == :add && e[1] == [:in, 0]
        next nil unless e[0] == :add && e[2] == [:in, 0] && p.leaves.size == 1
        mu = e[1]
        mu = [mu[0], mu[2], mu[1]] if mu[0] == :mul && mu[1].is_a?(Array) && mu[1][0] == :const
        next nil unless mu[0] == :mul && mu[1] == [:acc] && mu[2].is_a?(Array) && mu[2][0] == :const
        mask = p.leaves[0]
        next nil unless mask.dtype == :f32 && mask.dims.size >= 2 && mask.dims[-2] == a.dims[2] &&
                        OPS.bstrides(mask.dims, p.dims).each_with_index.map { |x, i| i < 2 && p.dims[i] == 1 ? 0 : x } == [0, 0, n, 1]
        rd = readers[node.outputs[0]]
        next nil unless rd.size == 1 && g.nodes[rd[0]].op_type == "MatMul" && g.nodes[rd[0]].domain.empty? &&
                        g.nodes[rd[0]].inputs[0] == node.outputs[0] && g.nodes[rd[0]].inputs[1] != node.outputs[0]

        Attn.new(p, mu[2][1], mask, src, p.ni)
      end
      dims_of = ->(name) { (vals[name] || graph_input.call(name) || (inits[name] && Val.new(nil, 0, :f32, inits[name].dims))).dims }

      # kv16: the cache a ScatterElements node updates: :k16 (keys [g, k, slots], transposed), :v16 (values [g, slots, d]), or nil
      kv16_kind = lambda do |nd|
        next nil unless kv16 && nd.domain.empty? && nd.op_type == "ScatterElements" && in_by_name.key?(nd.inputs[0])
        next nil unless state_in[alias_of[nd.outputs[0]]] == nd.inputs[0] && readers[nd.inputs[0]].size == 1

        dims = in_by_name[nd.inputs[0]].dims
        ax = nd["axis"] || 0
        ax += dims.size if ax.negative?
        dims.size == 3 ? { 1 => :v16, 2 => :k16 }[ax] : nil
      end

      hmx_kb = HMX_VTCM_KB
      # a new feature map; quant: a q8 one's scale and zero point
      map = lambda do |dims, quant = nil|
        y = Val.new(nil, 0, quant ? :q8 : :px16, dims, quant)
        y.reg = add_region.call(y.bytes)
        y
      end
      # a value as a feature map (px16), converted on first use; or a quantized one as it is (q8), else nil
      q8 = lambda do |name|
        v = vals[name]
        next v if v.is_a?(Val) && v.dtype == :q8
        next materialize.call(name) if v.is_a?(VW::View) && v.q && v.natural
        next nil unless v.is_a?(Quant)

        v.val ||= begin
          x = f32.call(v.src)
          y = map.call(v.dims, v.q)
          nm, src, nt = C8.from_float(CV.geom(v.dims, true), v.q)
          call.call(nm, src, [y.arg, x.arg], nt)
          y
        end
      end
      px = lambda do |name|
        materialize.call(name) if lazy.call(name)
        v = vals[name]
        next v if v.is_a?(Val) && v.dtype == :px16
        next vals["#{name}@px"] if vals["#{name}@px"]

        v = q8.call(name) || f32.call(name)
        next vals["#{name}@px"] = mp.fp16(v) if v.dtype == :q8

        nm, src, nt = CV.to_px(CV.geom(v.dims))
        y = map.call(v.dims)
        call.call(nm, src, [y.arg, v.arg], nt)
        vals["#{name}@px"] = y
      end
      # where a feature map's elements are, whatever was done to its shape
      view_of = lambda do |name|
        if (e = vals[name]).is_a?(VW::Expr)
          vals[name] = mp.settle(VW::View.of(mp.compute(e.flat, e.leaves, e.expr)).reshape(e.dims))
        end
        v = vals[name].is_a?(Quant) ? q8.call(name) : vals[name]
        v.is_a?(VW::View) ? v : VW::View.of(v)
      end
      # any value's rows as a matrix in fp16
      rows_px = lambda do |name|
        if maps.call(name) && (v = mp.rows(view_of.call(name))) then next mp.compute(v.dims, [[:map, v]], VW::IT) end
        x = f32.call(name)
        x = Val.new(x.reg, x.off, x.dtype, [x.n / x.dims.last, x.dims.last])
        y = map.call(x.dims)
        nm, src, nt = CV.to_px(CV.geom(x.dims))
        call.call(nm, src, [y.arg, x.arg], nt)
        y
      end
      reshaped = ->(val, dims) { mp.settle(VW::View.of(val).reshape(dims)) }
      # an elementwise op on feature maps: an Expr (or a View with something left to do), true if it is one
      on_maps = lambda do |nd|
        names = nd.op_type == "Clip" ? nd.inputs.first(1) : nd.inputs
        next false unless nd.domain.empty? && MAP_EW.include?(nd.op_type) && names.any? { |x| maps.call(x) }

        od = OPS.broadcast(*names.map { |x| scalar.call(x) ? [] : dims_of.call(x) })
        pad = ->(d) { [1] * (od.size - d.size) + d }
        names.each { |x| view_of.call(x) if vals[x].is_a?(VW::Expr) && (readers[x].size > 1 || alias_of[x] || vals[x].dims != od) }
        # as a map of the shape od, or with the rows of the last axis as its pixels
        shape = found = nil
        [od, [od[0..-2].reduce(1, :*), od.last]].uniq.each do |sh|
          shape = sh
          ch = shape == od && od.size == 4 ? 1 : od.size - 1
          found = names.map do |x|
            v = vals[x]
            if (c = scalar.call(x)) then [:const, c]
            elsif v.is_a?(VW::Expr) then v.flat == shape ? [:expr, v] : nil
            elsif maps.call(x)
              w = view_of.call(x)
              d = pad.call(w.dims)
              if d == od then (w = w.reshape(shape))&.natural ? [:map, w] : nil
              elsif shape == od && od.size == 4 && d[1] == od[1] && d.drop(2) == [1, 1] && w.dims.size == 4 && w.natural then [:pixel, w]
              end
            elsif (t = inits[x]) && t.dtype == OM::FLOAT && pad.call(t.dims).each_with_index.all? { |n, i| n == (i == ch ? od[ch] : 1) } then [:channel, t.data.unpack("e*")]
            elsif pad.call(dims_of.call(x)) == od then [:float, x]
            end
          end
          break if found.all?

          found = nil
        end
        if found
          found[1] = [:channel, found[1][1].map { |v| 1.0 / v }] if nd.op_type == "Div" && found[1][0] == :channel
          next false if nd.op_type == "Div" && !%i[const channel].include?(found[1][0]) # (0 / 0 in the lanes past the last channel)

          leaves = []
          terms = found.map do |k, v|
            next [k, v] if k == :const

            at = leaves.size
            if k == :expr
              leaves.concat(v.leaves)
              next renumber(v.expr, at)
            end
            if k == :float
              x = shape == od ? px.call(v) : rows_px.call(v)
              k, v = :map, VW::View.of(x).reshape(shape)
            end
            leaves << [k, v]
            [:in, at]
          end
          e = nd.op_type == "Div" && found[1][0] == :channel ? [:mul, *terms] : expression(nd, terms, scalar)
          vals[nd.outputs[0]] = VW::Expr.new(e, leaves, shape, od)
          next true
        end
        one = names.reject { |x| scalar.call(x) }
        next false unless one.size == 1 && (w = view_of.call(one[0])).dims == od

        e = expression(nd, names.map { |x| (c = scalar.call(x)) ? [:const, c] : [:in, 0] }, scalar)
        vals[nd.outputs[0]] = w.then_do(VW.compose(e, w.expr))
        true
      end
      # Relu, or a Clip from 0 to a constant: the upper bound's fp16 bits, else nil
      clamp = lambda do |nd|
        next nil unless nd.domain.empty?
        next 0x7C00 if nd.op_type == "Relu"
        next nil unless nd.op_type == "Clip" && nd.inputs[1] && scalar.call(nd.inputs[1]) == 0.0

        hi = nd.inputs[2].to_s.empty? ? Float::INFINITY : scalar.call(nd.inputs[2])
        hi && hi.positive? ? (hi > 65_504 ? 0x7C00 : Q4.f16_bits(hi)) : nil
      end
      window = lambda do |nd, dims|
        k = nd["kernel_shape"]
        raise Error, "#{nd.name}: only 2-d windows, got #{k.inspect}" unless k&.size == 2 && dims.size == 4
        st, dl, pd = nd["strides"] || [1, 1], nd["dilations"] || [1, 1], nd["pads"] || [0] * 4
        reach = (0..1).map { |i| dl[i] * (k[i] - 1) + 1 }
        case (auto = nd["auto_pad"] || "NOTSET")
        when "NOTSET" then nil
        when "VALID" then pd = [0] * 4
        when "SAME_UPPER", "SAME_LOWER"
          all = (0..1).map { |i| [((dims[2 + i] - 1) / st[i]) * st[i] + reach[i] - dims[2 + i], 0].max }
          less, more = all.map { |a| a / 2 }, all.map { |a| (a + 1) / 2 }
          pd = auto == "SAME_UPPER" ? less + more : more + less
        else raise Error, "#{nd.name}: auto_pad #{auto}"
        end
        out = (0..1).map do |i|
          room = dims[2 + i] + pd[i] + pd[2 + i] - reach[i]
          n = room / st[i] + 1
          # ceil_mode: a last window that starts inside the map or the padding before it
          n += 1 if nd["ceil_mode"].to_i == 1 && room % st[i] != 0 && n * st[i] < dims[2 + i] + pd[i]
          n
        end
        [{ kh: k[0], kw: k[1], sh: st[0], sw: st[1], dh: dl[0], dw: dl[1], pt: pd[0], pl: pd[1], pb: pd[2], pr: pd[3] }, out]
      end
      fused = {} # nodes a convolution before them has computed
      # QuantizeLinear's or DequantizeLinear's scales and zero points (int8's as uint8's: + 128)
      qparams = lambda do |nd, signed_as_unsigned: true|
        s = inits[nd.inputs[1]] or raise Error, "#{nd.name}: a scale that is not a constant"
        z = nd.inputs[2].to_s.empty? ? nil : (inits[nd.inputs[2]] or raise Error, "#{nd.name}: a zero point that is not a constant")
        raise Error, "#{nd.name}: scales of data type #{s.dtype}" unless s.dtype == OM::FLOAT
        raise Error, "#{nd.name}: zero points of data type #{z.dtype}: only 8 bits" unless z.nil? || [OM::UINT8, OM::INT8, OM::INT32].include?(z.dtype)
        raise Error, "#{nd.name}: output_dtype #{nd["output_dtype"]}" unless [0, OM::UINT8].include?(nd["output_dtype"].to_i) || z
        raise Error, "#{nd.name}: blocks of #{nd["block_size"]}" if nd["block_size"].to_i != 0

        scales = s.data.unpack("e*")
        zeros = z ? Fixed.new(z).ints : [0]
        zeros = zeros.map { |v| v + 128 } if signed_as_unsigned && z&.dtype == OM::INT8
        [scales, zeros.size == scales.size ? zeros : zeros * scales.size]
      end
      # what alone reads a value: Relus and Clips from 0, then a QuantizeLinear: [its result's name, scale and zero point, the least and
      # largest result, the nodes], else nil
      requant = lambda do |name|
        nodes, least, most = [], false, Float::INFINITY
        loop do
          break nil unless !alias_of[name] && readers[name].size == 1

          nodes << readers[name][0]
          nd = g.nodes[nodes.last]
          name = nd.outputs[0]
          if clamp.call(nd)
            least = true
            most = [most, scalar.call(nd.inputs[2])].min if nd.op_type == "Clip" && !nd.inputs[2].to_s.empty?
          elsif nd.domain.empty? && nd.op_type == "QuantizeLinear"
            (s,), (z,) = qparams.call(nd)
            break [name, [s, z], least ? z : 0, most.finite? ? [(most / s).round + z, 255].min : 255, nodes]
          else break nil
          end
        end
      end
      # a convolution whose operands and result are 8 bits: true if it was done
      conv8 = lambda do |nd, xname, wname, bname, dims, at, group, swap: false|
        w = fixed[wname]
        next false unless w && w.tensor.dtype == OM::INT8 && w.zeros.all?(&:zero?) && (vals[xname].is_a?(Quant) || q8.call(xname))
        next false unless w.scales.size == 1 || w.axis % w.tensor.dims.size == (swap ? 1 : 0)

        name, qy, lo, hi, nodes = requant.call(nd.outputs[0])
        next false unless name

        sx, zx = vals[xname].q
        n, taps = dims.size == 4 ? dims[1] : dims.last, at[:kh] * at[:kw]
        sws = w.scales.size == 1 ? w.scales * n : w.scales
        bias = [0] * n
        if bname && (b = fixed[bname]) && b.zeros.all?(&:zero?) && b.scales.each_with_index.all? { |s, i| (s - sx * sws[i]).abs <= 1e-5 * s.abs }
          bias = b.ints
        elsif bname
          t = inits[bname] or raise Error, "#{nd.name}: a bias that is not a constant"
          bias = t.data.unpack("e*").each_with_index.map { |v, i| (v / (sx * sws[i])).round }
        end
        ms = sws.map { |s| sx * s / qy[0] }
        weights = w.ints
        cg = w.tensor.dims[swap ? 0 : 1]
        weights = Array.new(n * cg) { |i| weights[i % cg * n + i / cg] } if swap
        xdims = vals[xname].dims
        gx, gy = CV.geom(xdims, true), CV.geom(dims, true)
        if group > 1 && group == gx.c && group == n
          x = q8.call(xname)
          wb, kb = C8.pack_depthwise(weights, n, at[:kh], at[:kw], bias, ms, zx)
          nm, src, nt = C8.depthwise(gx, gy, at, zx, qy[1], lo, hi)
        else
          cols = C8.columns(weights, n, bias, ms, zx, qy[1]) or next false
          if group == 1 && CV.fold?(gx, at) && vals[xname].is_a?(Quant)
            x = f32.call(vals[xname].src)
            weights = CV.fold_weights(weights, *w.tensor.dims)
            (nm, src, nt), gx, at = CV.fold(gx, dims[3], at, vals[xname].q)
            y = map.call([gx.n, gx.c, gx.h, gx.w], vals[xname].q)
            call.call(nm, src, [y.arg, x.arg], nt)
            x = y
            cg, taps = gx.c, at[:kh]
          elsif group == 1 && dims.size == 4 && CV.patches?(gx, at) && vals[xname].is_a?(Quant)
            x = f32.call(vals[xname].src)
            (nm, src, nt), gx, at = CV.patches(gx, dims[2], dims[3], at, vals[xname].q)
            y = map.call([gx.n, gx.c, gx.h, gx.w], vals[xname].q)
            call.call(nm, src, [y.arg, x.arg], nt)
            x = y
            cg, taps = gx.c, 1
          else x = q8.call(xname)
          end
          slide = !CV.plan_of(gx, gy, at, group: group).slide.nil?
          wb = -> { C8.pack_weights(weights, n, cg, taps, group, cols, slide: slide) }
          kb = C8.pack_tables(cols)
          nm, src, nt = CV.conv(gx, gy, at, group: group, zx: zx, lo: lo, hi: hi)
          hmx_kb = [hmx_kb, CV::VTCM_KB].max
        end
        wr = add_region.call(wb.is_a?(String) ? wb.bytesize : gy.cb * taps * CV.spans(gx.c, n, group)[1] * 1024, wb)
        br = add_region.call(kb.bytesize, kb)
        y = map.call(dims, qy)
        call.call(nm, src, [y.arg, x.arg, [wr, 0, regions[wr].nbytes], [br, 0, regions[br].nbytes]], nt)
        nodes.each { |i| fused[i] = true }
        vals[name] = y
        true
      end
      conv = lambda do |nd, x, dims, at, w, wshape, b, group: 1, depthwise: false, from: nd.outputs[0]|
        # what alone reads the result, while it stays inside the kernel: an Add of a map that is there already, then a Relu
        name, add, top = from, nil, nil
        while top.nil? && !alias_of[name] && readers[name].size == 1
          r = g.nodes[readers[name][0]]
          if add.nil? && r.op_type == "Add" && r.domain.empty? && (o = vals[(r.inputs - [name])[0]]).is_a?(Val) && o.dtype == :px16 && o.dims == dims then add = o
          elsif (t = clamp.call(r)) then top = t
          else break
          end
          fused[readers[name][0]] = true
          name = r.outputs[0]
        end
        gx, gy = CV.geom(x.dims), CV.geom(dims)
        taps = at[:kh] * at[:kw]
        if depthwise
          nm, src, nt = CV.depthwise(gx, gy, at, add: !add.nil?, top: top)
          wr = add_region.call(gy.cb * ((at[:kh] + 1) / 2) * at[:kw] * 128, -> { CV.pack_depthwise(w.call, gy.c, at[:kh], at[:kw]) })
          b ||= "\0" * (gy.c * 4)
          br = add_region.call(gy.cb * 128, b + "\0" * (gy.cb * 128 - b.bytesize))
        else
          nm, src, nt = CV.conv(gx, gy, at, group: group, add: !add.nil?, top: top)
          slide = !CV.plan_of(gx, gy, at, group: group).slide.nil?
          wr = add_region.call(gy.cb * taps * CV.spans(gx.c, gy.c, group)[1] * CV::TILE, -> { CV.pack_weights(w.call, wshape[0], wshape[1], taps, group, slide: slide) })
          br = add_region.call(gy.cb * 256, CV.pack_biases(b, gy.c))
          hmx_kb = [hmx_kb, CV::VTCM_KB].max
        end
        y = map.call(dims)
        call.call(nm, src, [y.arg, x.arg, [wr, 0, regions[wr].nbytes], [br, 0, regions[br].nbytes], *(add && [add.arg])], nt)
        vals[name] = y
        name
      end
      floats = lambda do |nd, i|
        t = inits[nd.inputs[i]] or raise Error, "#{nd.name}: input #{i} must be a constant"
        raise Error, "#{nd.name}: input #{i} of data type #{t.dtype}" unless t.dtype == OM::FLOAT
        t
      end

      gemm_weights = {}
      g.nodes.each_with_index do |node, ni|
        next if fused[ni]

        op = node.op_type
        oname = node.outputs[0]
        case [node.domain, op]
        when ["", "Constant"]
          t = node["value"] or raise Error, "#{node.name}: a Constant without a tensor"
          inits[oname] = t
        when ["", "QuantizeLinear"]
          scales, zeros = qparams.call(node)
          v = vals[node.inputs[0]]
          dims = dims_of.call(node.inputs[0])
          raise Error, "#{node.name}: a scale for each channel of a value that is not a constant" if scales.size > 1

          q = [scales[0], zeros[0]]
          if v.is_a?(VW::Expr) && readers[node.inputs[0]].size == 1 && !alias_of[node.inputs[0]]
            next vals[oname] = reshaped.call(mp.compute(v.flat, v.leaves, v.expr, q), v.dims)
          end
          v = view_of.call(node.inputs[0]) if v.is_a?(VW::Expr)
          next vals[oname] = mp.quantize(v, q) if v.is_a?(VW::View) && v.q != q
          if v.respond_to?(:q) && v.q == q then vals[oname] = v
          elsif v.nil? || (v.is_a?(Val) && v.dtype == :f32) then vals[oname] = Quant.new(node.inputs[0], q, dims)
          else
            x = px.call(node.inputs[0])
            y = map.call(dims, q)
            nm, src, nt = C8.from_px(CV.geom(dims, true), q)
            call.call(nm, src, [y.arg, x.arg], nt)
            vals[oname] = y
          end
        when ["", "DequantizeLinear"]
          if readers[oname].any? && readers[oname].all? { |r| g.nodes[r].op_type == "Gather" } && !vals[node.inputs[0]]
            # an int8 table with a scale per row (axis 0), read only by Gather: dequantized row by row as they are gathered
            q, sc = inits[node.inputs[0]], inits[node.inputs[1]]
            raise Error, "#{node.name}: DequantizeLinear of a computed value" unless q && sc
            raise Error, "#{node.name}: DequantizeLinear of data type #{q.dtype}: only int8 (int4 matmul weights: MatMulNBits)" unless q.dtype == OM::INT8
            raise Error, "#{node.name}: zero points" if node.inputs[2] && !node.inputs[2].empty?
            raise Error, "#{node.name}: only a 2-d table with a scale per row" unless q.dims.size == 2 && (node["axis"] || 1).zero? && sc.dims == [q.dims[0]]
            vals[oname] = [:dq_rows, q, sc]
          elsif (v = vals[node.inputs[0]])
            raise Error, "#{node.name}: only 8-bit values" unless v.respond_to?(:q) && v.q

            (s,), (z,) = qparams.call(node)
            raise Error, "#{node.name}: another scale than its QuantizeLinear's" unless v.q == [s, z]
            vals[oname] = v
          else
            t = g.initializers[node.inputs[0]] or raise Error, "#{node.name}: neither a constant nor a QuantizeLinear's result"
            raise Error, "#{node.name}: a constant of data type #{t.dtype}" unless [OM::INT8, OM::UINT8, OM::INT32].include?(t.dtype)

            ax = node["axis"] || 1
            fixed[oname] = Fixed.new(t, *qparams.call(node, signed_as_unsigned: false), ax.negative? ? ax + t.dims.size : ax)
          end
        when ["", "Conv"]
          at, hw = window.call(node, dims_of.call(node.inputs[0]))
          dims = dims_of.call(node.inputs[0])
          group = node["group"] || 1
          bname = node.inputs[2].to_s.empty? ? nil : node.inputs[2]
          next if conv8.call(node, node.inputs[0], node.inputs[1], bname, [dims[0], (fixed[node.inputs[1]]&.tensor || inits[node.inputs[1]])&.dims&.first, *hw], at, group)

          w = floats.call(node, 1)
          raise Error, "#{node.name}: #{dims[1]} channels, a kernel for #{group} x #{w.dims[1]}" unless dims[1] == group * w.dims[1] && (w.dims[0] % group).zero?

          wd, ws = -> { w.data }, w.dims
          if group == 1 && CV.fold?(CV.geom(dims), at) && !(vals[node.inputs[0]].is_a?(Val) && vals[node.inputs[0]].map?)
            x = f32.call(node.inputs[0])
            (nm, src, nt), gy, at = CV.fold(CV.geom(dims), hw[1], at)
            y = map.call([gy.n, gy.c, gy.h, gy.w])
            call.call(nm, src, [y.arg, x.arg], nt)
            x = y
            wd = -> { CV.fold_weights(w.data.unpack("V*"), *w.dims).pack("V*") }
            ws = [w.dims[0], gy.c]
          elsif group == 1 && CV.patches?(CV.geom(dims), at) && !(vals[node.inputs[0]].is_a?(Val) && vals[node.inputs[0]].map?)
            x = f32.call(node.inputs[0])
            (nm, src, nt), gy, at = CV.patches(CV.geom(dims), *hw, at)
            y = map.call([gy.n, gy.c, gy.h, gy.w])
            call.call(nm, src, [y.arg, x.arg], nt)
            x = y
            ws = [w.dims[0], gy.c]
          else x = px.call(node.inputs[0])
          end
          conv.call(node, x, [dims[0], w.dims[0], *hw], at, wd, ws, node.inputs[2].to_s.empty? ? nil : floats.call(node, 2).data,
                    group: group, depthwise: group > 1 && group == dims[1] && group == w.dims[0])
        when ["", "Gemm"]
          one = { kh: 1, kw: 1, sh: 1, sw: 1, dh: 1, dw: 1, pt: 0, pl: 0 }
          raise Error, "#{node.name}: only x @ W + b" unless [node["alpha"] || 1.0, node["beta"] || 1.0, node["transA"] || 0] == [1.0, 1.0, 0]

          swap = node["transB"].to_i.zero?
          if (q = fixed[node.inputs[1]]) && dims_of.call(node.inputs[0]) == [dims_of.call(node.inputs[0])[0], q.tensor.dims[swap ? 0 : 1]] &&
             conv8.call(node, node.inputs[0], node.inputs[1], node.inputs[2].to_s.empty? ? nil : node.inputs[2], [dims_of.call(node.inputs[0])[0], q.tensor.dims[swap ? 1 : 0]], one, 1, swap: swap)
            next
          end
          w = floats.call(node, 1)
          w = OM::Tensor.new(w.name, w.dtype, w.dims.reverse, w.data.unpack("V*").each_slice(w.dims[1]).to_a.transpose.flatten.pack("V*"), nil) if swap
          x = px.call(node.inputs[0])
          raise Error, "#{node.name}: #{x.dims.inspect} @ #{w.dims.inspect}^T" unless x.dims.size == 2 && x.dims[1] == w.dims[1]

          b = node.inputs[2].to_s.empty? ? nil : floats.call(node, 2)
          raise Error, "#{node.name}: a bias of shape #{b.dims.inspect}" unless b.nil? || b.dims == [w.dims[0]]

          conv.call(node, x, [x.dims[0], w.dims[0]], one, -> { w.data }, w.dims, b&.data)
        when ["", "MaxPool"], ["", "AveragePool"]
          at, hw = window.call(node, dims_of.call(node.inputs[0]))
          raise Error, "#{node.name}: MaxPool's indices" if node.outputs.size > 1

          if op == "MaxPool" && (x = q8.call(node.inputs[0]))
            y = map.call([*x.dims.first(2), *hw], x.q)
            nm, src, nt = C8.max_pool(CV.geom(x.dims, true), CV.geom(y.dims, true), at)
            call.call(nm, src, [y.arg, x.arg], nt)
            next vals[oname] = y
          end
          x = px.call(node.inputs[0])
          y = map.call([*x.dims.first(2), *hw])
          gx, gy = CV.geom(x.dims), CV.geom(y.dims)
          nm, src, nt = op == "MaxPool" ? CV.max_pool(gx, gy, at) : CV.depthwise(gx, gy, at, mean: node["count_include_pad"].to_i == 1 ? :padded : :inside)
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "GlobalAveragePool"]
          x = px.call(node.inputs[0])
          y = map.call([*x.dims.first(2), 1, 1])
          nm, src, nt = CV.mean(CV.geom(x.dims))
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "BatchNormalization"]
          raise Error, "#{node.name}: BatchNormalization in training" if node["training_mode"].to_i != 0

          scale, bias, mean, var = (1..4).map { |i| floats.call(node, i).data.unpack("e*") }
          ks = scale.zip(var).map { |k, v| k / Math.sqrt(v + (node["epsilon"] || 1e-5)) }
          x = maps.call(node.inputs[0]) ? view_of.call(node.inputs[0]) : VW::View.of(px.call(node.inputs[0]))
          x = VW::View.of(px.call(node.inputs[0])) unless x.natural
          leaves = [[:map, x], [:channel, ks], [:channel, bias.each_with_index.map { |b, i| b - mean[i] * ks[i] }]]
          d = dims_of.call(node.inputs[0])
          raise Error, "#{node.name}: BatchNormalization of #{d.inspect}" unless [2, 4].include?(d.size)
          vals[oname] = VW::Expr.new([:add, [:mul, [:in, 0], [:in, 1]], [:in, 2]], leaves, d, d)
        when ["", "LayerNormalization"]
          d = dims_of.call(node.inputs[0])
          raise Error, "#{node.name}: LayerNormalization over axis #{node["axis"]}: only the last" unless [-1, d.size - 1].include?(node["axis"] || -1)
          raise Error, "#{node.name}: LayerNormalization's mean" if node.outputs.drop(1).any? { |o| !readers[o].empty? }

          scale = floats.call(node, 1).data.unpack("e*")
          bias = node.inputs[2].to_s.empty? ? [0.0] * d.last : floats.call(node, 2).data.unpack("e*")
          raise Error, "#{node.name}: a scale of #{scale.size}, a bias of #{bias.size}" unless [scale.size, bias.size] == [d.last] * 2
          x = rows_px.call(node.inputs[0])
          y = map.call(x.dims)
          ks = [scale, bias].map { |v| [add_region.call(MP.pack_channels(v).bytesize, MP.pack_channels(v)), 0, MP.pack_channels(v).bytesize] }
          mp.run(MP.layer_norm(CV.geom(x.dims), node["epsilon"] || 1e-5), y, x, *ks)
          vals[oname] = reshaped.call(y, d)
        when ["com.microsoft", "MatMulNBits"]
          k, n = node["K"], node["N"]
          raise Error, "#{node.name}: MatMulNBits bits #{node["bits"]}, block_size #{node["block_size"]}: only 4 and 128" \
            unless node["bits"] == 4 && node["block_size"] == 128
          raise Error, "#{node.name}: MatMulNBits K #{k}, N #{n}: K % 128 and N % 32 must be 0" unless (k % 128).zero? && (n % 32).zero?
          if node.inputs.size > 3 && !node.inputs[3].empty?
            zp = g.initializers[node.inputs[3]] or raise Error, "#{node.name}: non-constant zero points"
            raise Error, "#{node.name}: zero points other than 8" unless zp.data.each_byte.all? { |b| b == 0x88 || b == 0x08 }
          end
          raise Error, "#{node.name}: MatMulNBits bias / g_idx inputs" if node.inputs[4..]&.any? { |s| !s.empty? }

          a = f16.call(node.inputs[0])
          raise Error, "#{node.name}: A's last dimension #{a.dims.last} is not K = #{k}" unless a.dims.last == k

          m = a.n / k
          raise Error, "#{node.name}: #{m} rows; the HMX int4 GEMM takes at most 64" if m > 64

          hmx_kb = Q4::ROWS2_VTCM_KB if m > 32

          w = g.initializers[node.inputs[1]] or raise Error, "#{node.name}: non-constant codes"
          s = g.initializers[node.inputs[2]] or raise Error, "#{node.name}: non-constant scales"
          raise Error, "#{node.name}: scales of data type #{s.dtype}" unless [OM::FLOAT, OM::FLOAT16].include?(s.dtype)

          Q4.check_shape(k, n)
          raise Error, "#{node.name}: codes of #{w.nbytes} bytes, not #{n * k / 2}" unless w.nbytes == n * k / 2

          # packed when the weights blob is written (DSPGraph.emit), so the model's packed weights are not all held at once
          cb, sb = (n / 32) * (k / 32) * 512, (n / 32) * (k / 128) * 128
          packed = nil
          part = lambda do |i|
            packed ||= pack_cached(w.data, s.data, k, n, s.dtype == OM::FLOAT16)
            r = packed[i]
            packed[i] = nil
            packed = nil if packed.none?
            r
          end
          out = add_region.call(m * n * 2)
          # (weights that several GEMMs name are packed and stored once)
          cr, sr = gemm_weights[[node.inputs[1], node.inputs[2], k, n]] ||=
            [add_region.call(cb, -> { part.call(0) }), add_region.call(sb, -> { part.call(1) })]
          nm, code, t = q4_kernel(m, k, n)
          calls << DG::Call.new(nm, code + DG::BOILER_SPLIT,
                                [[out, 0, m * n * 2], [a.reg, a.off, m * k * 2], [cr, 0, cb], [sr, 0, sb]], [0], t)
          vals[oname] = Val.new(out, 0, :f16, a.dims[0..-2] + [n])
        when ["", "Identity"], ["", "Reshape"], ["", "Unsqueeze"], ["", "Squeeze"], ["", "Flatten"]
          x = view_of.call(node.inputs[0]) if maps.call(node.inputs[0]) && op != "Identity"
          materialize.call(node.inputs[0]) if x.nil? && lazy.call(node.inputs[0])
          x ||= q8.call(node.inputs[0]) || vals[node.inputs[0]] || graph_input.call(node.inputs[0]) || f32.call(node.inputs[0])
          d = x.dims
          nd = case op
               when "Identity" then d
               when "Reshape"
                 sh = ints.call(node.inputs[1])
                 sh = sh.each_with_index.map { |v, i| v.zero? ? d[i] : v }
                 if (j = sh.index(-1))
                   sh[j] = d.reduce(1, :*) / sh.each_with_index.reject { |_, i| i == j }.map(&:first).reduce(1, :*)
                 end
                 sh
               when "Unsqueeze"
                 axes = node.inputs[1] ? ints.call(node.inputs[1]) : node["axes"]
                 r = d.size + axes.size
                 axes = axes.map { |a| a.negative? ? a + r : a }.sort
                 out = d.dup
                 axes.each { |a| out.insert(a, 1) }
                 out
               when "Squeeze"
                 axes = node.inputs[1] ? ints.call(node.inputs[1]) : node["axes"]
                 axes = (axes || d.each_index.select { |i| d[i] == 1 }).map { |a| a.negative? ? a + d.size : a }
                 d.each_index.reject { |i| axes.include?(i) }.map { |i| d[i] }
               when "Flatten"
                 ax = node["axis"] || 1
                 ax += d.size if ax.negative?
                 [d[0...ax].reduce(1, :*), d[ax..].reduce(1, :*)]
               end
          raise Error, "#{node.name}: #{op} #{d.inspect} -> #{nd.inspect}" unless nd.reduce(1, :*) == d.reduce(1, :*)

          if x.is_a?(VW::View)
            if (y = x.reshape(nd)) then next vals[oname] = mp.settle(y) end
            x = f32.call(node.inputs[0]) # (an axis of channels and pixels)
          end
          vals[oname] = Val.new(x.reg, x.off, x.dtype, nd, x.q)
        when ["", "Add"], ["", "Sub"], ["", "Mul"], ["", "Div"], ["", "Neg"], ["", "Sigmoid"], ["", "Max"], ["", "Min"], ["", "Equal"],
             ["", "Less"], ["", "LessOrEqual"], ["", "Greater"], ["", "GreaterOrEqual"], ["", "Where"], ["", "Relu"], ["", "Clip"],
             ["", "HardSwish"], ["", "HardSigmoid"], ["", "Erf"], ["", "Exp"], ["", "Gelu"], ["", "Tanh"], ["", "LeakyRelu"]
          if (x = vals[node.inputs[0]]).is_a?(Val) && x.dtype == :px16 && (top = clamp.call(node))
            y = map.call(x.dims)
            nm, src, nt = CV.elementwise(CV.geom(x.dims), top: top)
            call.call(nm, src, [y.arg, x.arg], nt)
            next vals[oname] = y
          end
          ab = node.inputs.map { |i| vals[i] }
          if op == "Add" && ab.all? { |v| v.is_a?(Quant) || (v.is_a?(Val) && v.map?) } && ab[0].dims == ab[1].dims && ab.any? { |v| v.respond_to?(:q) && v.q }
            if ab.all?(&:q) && (name, qy, lo, hi, nodes = requant.call(oname))
              a, b = node.inputs.map { |i| q8.call(i) }
              y = map.call(a.dims, qy)
              nm, src, nt = C8.add(CV.geom(a.dims, true), a.q, b.q, qy, lo, hi)
              call.call(nm, src, [y.arg, a.arg, b.arg], nt)
              nodes.each { |i| fused[i] = true }
              next vals[name] = y
            end
            ab = node.inputs.map { |i| px.call(i) }
          end
          if op == "Add" && ab.all? { |v| v.is_a?(Val) && v.dtype == :px16 } && ab[0].dims == ab[1].dims
            top = nil
            name = oname
            if !alias_of[oname] && readers[oname].size == 1 && (top = clamp.call(g.nodes[readers[oname][0]]))
              fused[readers[oname][0]] = true
              name = g.nodes[readers[oname][0]].outputs[0]
            end
            y = map.call(ab[0].dims)
            nm, src, nt = CV.elementwise(CV.geom(y.dims), add: true, top: top)
            call.call(nm, src, [y.arg, ab[0].arg, ab[1].arg], nt)
            next vals[name] = y
          end
          next if on_maps.call(node)

          operands = op == "Clip" ? node.inputs.first(1) : node.inputs
          leaves = []
          mm = nil
          shapes = operands.map { |x| scalar.call(x) ? [] : dims_of.call(x) }
          od = OPS.broadcast(*shapes)
          terms = operands.map do |x|
            if (c = scalar.call(x)) then next [:const, c]
            end

            p = vals[x]
            if p.is_a?(Pend) && readers[x].size == 1 && !alias_of[x] && (p.mm.nil? || (mm.nil? && p.dims == od))
              mm ||= p.mm
              base = leaves.size
              leaves.concat(p.leaves)
              next renumber(p.expr, base)
            end
            leaves << (vals[x].is_a?(Slc) ? vals[x] : f32.call(x))
            [:in, leaves.size - 1]
          end
          expr = expression(node, terms, scalar)
          raise Error, "#{node.name}: no tensor operand" if leaves.empty? && mm.nil?

          vals[oname] = Pend.new(expr, leaves, mm, od, ni)
        when ["", "RMSNormalization"]
          x = f32.call(node.inputs[0])
          ax = node["axis"] || -1
          raise Error, "#{node.name}: RMSNormalization over axis #{ax}: only the last" unless [-1, x.dims.size - 1].include?(ax)

          len = x.dims.last
          sc = f32.call(node.inputs[1])
          raise Error, "#{node.name}: scale of #{sc.n} elements, not #{len}" unless sc.n == len

          y = dest.call(oname, x.dims, ni)
          nm, src, nt = OPS.rms_norm(x.n / len, len, node["epsilon"] || 1e-5)
          call.call(nm, src, [y.arg, x.arg, sc.arg], nt)
          vals[oname] = y
        when ["", "RotaryEmbedding"]
          x = f32.call(node.inputs[0])
          raise Error, "#{node.name}: RotaryEmbedding of a #{x.dims.size}-d input: only [B, H, S, D]" unless x.dims.size == 4
          raise Error, "#{node.name}: interleaved RotaryEmbedding" if node["interleaved"].to_i != 0
          raise Error, "#{node.name}: partial rotary_embedding_dim" if node["rotary_embedding_dim"].to_i.positive? && node["rotary_embedding_dim"] != x.dims[3]

          cs, sn = f32.call(node.inputs[1]), f32.call(node.inputs[2])
          pos = vals[node.inputs[3]] || graph_input.call(node.inputs[3]) or raise Error, "#{node.name}: position_ids needed"
          raise Error, "#{node.name}: position_ids #{pos.dtype}, not int64" unless pos.dtype == :i64

          b, h, sq, d = x.dims
          raise Error, "#{node.name}: position_ids #{pos.dims.inspect}, not [#{b}, #{sq}]" unless pos.n == b * sq
          raise Error, "#{node.name}: cos cache #{cs.dims.inspect}" unless cs.dims.last == d / 2 && cs.n == sn.n

          y = dest.call(oname, x.dims, ni)
          nm, src, nt = OPS.rotary(b, h, sq, d, cs.n / (d / 2))
          call.call(nm, src, [y.arg, x.arg, cs.arg, sn.arg, pos.arg], nt)
          vals[oname] = y
        when ["", "Softmax"]
          if (at = attention.call(node))
            vals[oname] = at # computed with the MatMul that reads it (onnx_dsp_ops.rb attention)
            next
          end
          ax = node["axis"] || -1
          if maps.call(node.inputs[0]) && [-1, dims_of.call(node.inputs[0]).size - 1].include?(ax) &&
             (y = mp.each_matrix(view_of.call(node.inputs[0])) { |v| map.call(v.dims).tap { |o| mp.run(MP.softmax(CV.geom(v.dims)), o, v, mp.function([:exp, VW::IT])) } })
            next vals[oname] = y
          end
          x = f32.call(node.inputs[0])
          raise Error, "#{node.name}: Softmax over axis #{ax}: only the last" unless [-1, x.dims.size - 1].include?(ax)

          y = dest.call(oname, x.dims, ni)
          nm, src, nt = OPS.softmax(x.n / x.dims.last, x.dims.last)
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "MatMul"]
          if (q = fixed[node.inputs[1]]) && q.tensor.dims.size == 2 && vals[node.inputs[0]].respond_to?(:q) && vals[node.inputs[0]].q &&
             vals[node.inputs[0]].dims.size != 4 && vals[node.inputs[0]].dims.last == q.tensor.dims[0] &&
             conv8.call(node, node.inputs[0], node.inputs[1], nil, vals[node.inputs[0]].dims[0..-2] + [q.tensor.dims[1]],
                        { kh: 1, kw: 1, sh: 1, sw: 1, dh: 1, dw: 1, pt: 0, pl: 0 }, 1, swap: true)
            next
          end
          if maps.call(node.inputs[0]) && fixed[node.inputs[1]].nil? && (t = inits[node.inputs[1]]) && t.dtype == OM::FLOAT && t.dims.size == 2 &&
             dims_of.call(node.inputs[0]).last == t.dims[0]
            # by a constant: the matrix unit; with the Add of a bias that alone reads it
            x = rows_px.call(node.inputs[0])
            d = dims_of.call(node.inputs[0])[0..-2] + [t.dims[1]]
            from, bias = oname, nil
            if !alias_of[oname] && readers[oname].size == 1 && (r = g.nodes[readers[oname][0]]).op_type == "Add" && r.domain.empty? &&
               (b = inits[(r.inputs - [oname])[0]]) && b.dtype == OM::FLOAT && b.dims.last == t.dims[1] && b.dims.reduce(1, :*) == t.dims[1] && b.dims.size <= d.size
              fused[readers[oname][0]] = true
              from, bias = r.outputs[0], b.data
            end
            turned = -> { t.data.unpack("V*").each_slice(t.dims[1]).to_a.transpose.flatten.pack("V*") }
            out = conv.call(node, x, [x.dims[0], t.dims[1]], { kh: 1, kw: 1, sh: 1, sw: 1, dh: 1, dw: 1, pt: 0, pl: 0 }, turned, t.dims.reverse, bias, from: from)
            vals[out] = reshaped.call(vals[out], d)
            next
          end
          if node.inputs.any? { |x| maps.call(x) } && node.inputs.all? { |x| maps.call(x) || dims_of.call(x).size.between?(2, 3) }
            a, b = node.inputs.map { |x| maps.call(x) ? view_of.call(x) : VW::View.of(px.call(x)) }
            raise Error, "#{node.name}: MatMul #{a.dims.inspect} @ #{b.dims.inspect}" unless a.dims.last == b.dims[-2]
            if (y = mp.product(a, b))
              hmx_kb = [hmx_kb, CV::VTCM_KB].max
              next vals[oname] = y
            end
          end
          if (at = vals[node.inputs[0]]).is_a?(Attn)
            a, b = at.qk.mm
            v = b.dtype == :k16 && vals[node.inputs[1]].is_a?(Val) ? vals[node.inputs[1]] : f32.call(node.inputs[1])
            raise Error, "#{node.name}: keys in an fp16 cache, values not" unless (b.dtype == :k16) == (v.dtype == :v16)
            gq, n, d = a.dims[0], b.dims[3], v.dims[-1]
            if v.dims == [gq, 1, n, d] && (d % 32).zero?
              od = a.dims[0..2] + [d]
              y = dest.call(oname, od, ni)
              al = { b: (b.off % 128).zero? && (n % 32).zero?, v: (v.off % 128).zero? && (d % 32).zero?,
                     mask: (at.mask.off % 128).zero?, out: (y.off % 128).zero? }
              nm, src, nt = if b.dtype == :k16 then OPS.attention_kv16(gq, a.dims[1] * a.dims[2], at.mask.dims[-2], a.dims[3], n, d, at.scale)
                            else OPS.attention(gq, a.dims[1] * a.dims[2], at.mask.dims[-2], a.dims[3], n, d, at.scale, aligned: al)
                            end
              sb = OPS.attention_scratch(gq, a.dims[1] * a.dims[2], at.mask.dims[-2], n) * 4
              call.call(nm, src, [y.arg, a.arg, b.arg, at.mask.arg, v.arg, [add_region.call(sb), 0, sb]], nt, [0, 5])
              vals[oname] = y
              next
            end
            # not attention-shaped values after all: the scores and the softmax as their own kernels
            x = f32.call(at.src)
            sy = dest.call(node.inputs[0], x.dims, at.ni)
            nm, src, nt = OPS.softmax(x.n / x.dims.last, x.dims.last)
            call.call(nm, src, [sy.arg, x.arg], nt)
            vals[node.inputs[0]] = sy
          end
          b = vals[node.inputs[1]]
          a, b = f32.call(node.inputs[0]), b.is_a?(Val) && b.dtype == :k16 ? b : f32.call(node.inputs[1])
          raise Error, "#{node.name}: MatMul of a 1-d operand" if a.dims.size < 2 || b.dims.size < 2

          od = OPS.broadcast(a.dims[0..-3], b.dims[0..-3]) + [a.dims[-2], b.dims[-1]]
          vals[oname] = Pend.new([:acc], [], [a, b], od, ni)
        when ["", "Transpose"]
          if maps.call(node.inputs[0])
            v = view_of.call(node.inputs[0])
            next vals[oname] = mp.settle(v.transpose(node["perm"] || (0...v.axes.size).to_a.reverse))
          end
          x = f32.call(node.inputs[0])
          perm = node["perm"] || (0...x.dims.size).to_a.reverse
          if kv16 && x.dims.size == 3 && perm == [0, 2, 1] && !alias_of[oname] && readers[oname].size == 1 &&
             kv16_kind.call(g.nodes[readers[oname][0]]) == :k16 && g.nodes[readers[oname][0]].inputs[2] == oname
            vals[oname] = Swapped.new(x, perm.map { |p| x.dims[p] })
            next
          end
          st = OPS.strides(x.dims)
          od = perm.map { |p| x.dims[p] }
          y = dest.call(oname, od, ni)
          nm, src, nt = OPS.copy(od, perm.map { |p| st[p] }, 0, x.n, "nx_transpose")
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "Split"]
          x = maps.call(node.inputs[0]) ? view_of.call(node.inputs[0]) : vals[node.inputs[0]]
          ax = node["axis"] || 0
          # an fp16 product split along its rows into parts only elementwise ops read: slices of it, no copy
          slices = x.is_a?(Val) && x.dtype == :f16 && [-1, x.dims.size - 1].include?(ax) && node.outputs.all? do |o|
            !alias_of[o] && !readers[o].empty? && readers[o].all? { |r| g.nodes[r].domain.empty? && (EW.key?(g.nodes[r].op_type) || g.nodes[r].op_type == "Sigmoid") }
          end
          x = f32.call(node.inputs[0]) unless slices || x.is_a?(VW::View)
          ax += x.dims.size if ax.negative?
          sizes = if node.inputs[1] && !node.inputs[1].empty? then ints.call(node.inputs[1])
                  elsif node["split"] then node["split"]
                  else
                    k = node["num_outputs"] || node.outputs.size
                    Array.new(k) { |i| (x.dims[ax] + k - 1) / k - (i == k - 1 ? (x.dims[ax] + k - 1) / k * k - x.dims[ax] : 0) }
                  end
          if x.is_a?(VW::View)
            sizes.each_with_index { |n, i| vals[node.outputs[i]] = mp.settle(x.pick(ax, (sizes[0...i].sum...sizes[0..i].sum).to_a)) }
            next
          end
          st = OPS.strides(x.dims)
          start = 0
          node.outputs.each_with_index do |o, i|
            od = x.dims.dup
            od[ax] = sizes[i]
            if slices
              vals[o] = Slc.new(o, node.inputs[0], x, start, od, ni)
              start += sizes[i]
              next
            end
            y = dest.call(o, od, ni)
            nm, src, nt = OPS.copy(od, st, start * st[ax], x.n, "nx_split")
            call.call(nm, src, [y.arg, x.arg], nt)
            vals[o] = y
            start += sizes[i]
          end
        when ["", "Slice"]
          x = maps.call(node.inputs[0]) ? view_of.call(node.inputs[0]) : f32.call(node.inputs[0])
          raise Error, "#{node.name}: Slice of #{x.dtype}" unless x.is_a?(VW::View) || x.dtype == :f32

          starts, ends, axes, steps = (1..4).map { |i| node.inputs[i].to_s.empty? ? nil : ints.call(node.inputs[i]) }
          axes ||= (0...starts.size).to_a
          at = x.dims.map { |n| (0...n).to_a }
          axes.each_with_index do |a, i|
            n, by = x.dims[a], steps ? steps[i] : 1
            lo, hi = [starts[i], ends[i]].map { |v| v.negative? ? v + n : v }
            lo, hi = by.positive? ? [lo.clamp(0, n), hi.clamp(0, n)] : [lo.clamp(0, n - 1), ends[i] < -n ? -1 : hi.clamp(-1, n - 1)]
            at[a] = by.positive? ? (lo...hi).step(by).to_a : lo.step(hi + 1, by).to_a
          end
          raise Error, "#{node.name}: an empty Slice" if at.any?(&:empty?)
          if x.is_a?(VW::View)
            next vals[oname] = mp.settle(at.each_with_index.reduce(x) { |v, (a, i)| a.size == x.dims[i] && a[0].zero? ? v : v.pick(i, a) })
          end
          st = OPS.strides(x.dims)
          y = dest.call(oname, at.map(&:size), ni)
          nm, src, nt = OPS.copy(y.dims, at.each_with_index.map { |a, i| a.size > 1 ? (a[1] - a[0]) * st[i] : st[i] }, at.each_with_index.sum { |a, i| a[0] * st[i] }, x.n, "nx_slice")
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "ArgMax"]
          materialize.call(node.inputs[0]) if lazy.call(node.inputs[0])
          x = vals[node.inputs[0]]
          # an fp16 GEMM's product (the LM head's logits): the top 1 of it as it is, no float32 copy
          top = x.is_a?(Val) && x.dtype == :f16 && (x.dims.last % 256).zero?
          x = f32.call(node.inputs[0]) unless top
          ax = node["axis"] || 0
          raise Error, "#{node.name}: ArgMax over axis #{ax}: only the last" unless [-1, x.dims.size - 1].include?(ax)
          raise Error, "#{node.name}: select_last_index" if node["select_last_index"].to_i != 0

          od = node["keepdims"].to_i.zero? && !node["keepdims"].nil? ? x.dims[0..-2] : x.dims[0..-2] + [1]
          rows = x.n / x.dims.last
          out = add_region.call(rows * 8)
          nm, src, nt = top ? OPS.topk(rows, x.dims.last, 1, f16: true) : OPS.argmax(rows, x.dims.last)
          call.call(nm, src, [[out, 0, rows * 8], x.arg], nt)
          vals[oname] = Val.new(out, 0, :i64, od)
        when ["", "TopK"]
          raise Error, "#{node.name}: TopK's values output is not supported (only the indices)" unless readers[oname].empty? && !alias_of[oname]
          raise Error, "#{node.name}: TopK largest 0" if node["largest"] == 0

          k = ints.call(node.inputs[1])[0]
          materialize.call(node.inputs[0]) if lazy.call(node.inputs[0])
          x = vals[node.inputs[0]] # an fp16 GEMM product is read as it is
          x = f32.call(node.inputs[0]) unless x.is_a?(Val) && x.dtype == :f16
          ax = node["axis"] || -1
          raise Error, "#{node.name}: TopK over axis #{ax}: only the last" unless [-1, x.dims.size - 1].include?(ax)

          rows = x.n / x.dims.last
          y = dest.call(node.outputs[1], x.dims[0..-2] + [k], ni, :i64)
          nm, src, nt = OPS.topk(rows, x.dims.last, k, f16: x.dtype == :f16)
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[node.outputs[1]] = y
        when ["", "Concat"]
          d = dims_of.call(node.inputs[0])
          ax = node["axis"] % d.size
          if node.inputs.any? { |x| maps.call(x) } && ax == (d.size == 4 ? 1 : d.size - 1)
            # along the channels: every part's, numbered through
            xs = node.inputs.map do |x|
              v = maps.call(x) ? view_of.call(x) : VW::View.of(px.call(x))
              v.natural && v.expr == VW::IT && v.natural[1] == (0...CV.geom(v.parts[0].dims).pixels).to_a ? v : VW::View.of(px.call(x))
            end
            raise Error, "#{node.name}: Concat of #{xs.map(&:dims).inspect}" unless xs.map { |v| v.dims.each_with_index.reject { |_, i| i == ax } }.uniq.size == 1

            parts, at = [], []
            xs.each do |v|
              first = parts.sum { |p| CV.geom(p.dims).c }
              at.concat(v.natural[0].map { |c| first + c })
              parts.concat(v.parts)
            end
            all = VW::View.new(parts, [], 0, 0, VW::IT)
            next vals[oname] = all.with(VW::View.of(Val.new(0, 0, :px16, xs[0].dims.each_with_index.map { |n, i| i == ax ? 1 : n })).axes.each_with_index.map { |a, i| i == ax ? VW::Axis.new(:c, at) : a })
          end
          xs = node.inputs.map { |x| f32.call(x) }
          ax = node["axis"]
          ax += xs[0].dims.size if ax.negative?
          raise Error, "#{node.name}: Concat of int64 values" unless xs.all? { |x| x.dtype == :f32 }
          raise Error, "#{node.name}: Concat over axis #{ax}: only the leading one (the parts lie back to back)" unless xs[0].dims[0...ax].all?(1)

          y = dest.call(oname, xs[0].dims[0...ax] + [xs.sum { |x| x.dims[ax] }] + xs[0].dims[ax + 1..], ni)
          off = y.off
          xs.each do |x|
            nm, src, nt = OPS.copy(x.dims, OPS.strides(x.dims), 0, x.n, "nx_concat")
            call.call(nm, src, [[y.reg, off, x.bytes], x.arg], nt)
            off += x.bytes
          end
          vals[oname] = y
        when ["", "Cast"]
          xin = node.inputs[0]
          raise Error, "#{node.name}: Cast to #{node["to"]}: only to float or int64" unless [OM::FLOAT, OM::INT64].include?(node["to"])

          if node["to"] == OM::FLOAT && vals[xin].is_a?(Pend)
            vals[oname] = vals[xin] # a comparison's 0 / 1 (booleans are float 0 / 1 here), or a float already
            readers[oname].size == 1 && readers[xin].size == 1 ? nil : materialize.call(xin)
            vals[oname] = vals[xin]
            next
          end
          materialize.call(xin) if lazy.call(xin)
          x = vals[xin] || graph_input.call(xin) || f32.call(xin)
          if node["to"] == OM::FLOAT && x.dtype == :i64
            y = dest.call(oname, x.dims, ni)
            nm, src, nt = OPS.cast_i64_f32(x.n)
            call.call(nm, src, [y.arg, x.arg], nt)
            vals[oname] = y
          elsif node["to"] == OM::INT64 && x.dtype != :i64
            x = f32.call(xin)
            y = dest.call(oname, x.dims, ni, :i64)
            nm, src, nt = OPS.cast_f32_i64(x.n)
            call.call(nm, src, [y.arg, x.arg], nt)
            vals[oname] = y
          else
            vals[oname] = x.dtype == :f16 ? f32.call(xin) : x
          end
        when ["", "ReduceMax"], ["", "ReduceSum"], ["", "ReduceMean"]
          axes = node.inputs[1] && !node.inputs[1].empty? ? ints.call(node.inputs[1]) : node["axes"]
          d = dims_of.call(node.inputs[0])
          axes = axes.map { |a| a.negative? ? a + d.size : a }
          if op == "ReduceMean" && ((d.size == 4 && axes == [2, 3]) || (maps.call(node.inputs[0]) && axes == (1..d.size - 2).to_a)) # each image's pixels
            x = d.size == 4 && axes == [2, 3] ? px.call(node.inputs[0]) : rows_px.call(node.inputs[0])
            c, n = d.size == 4 && axes == [2, 3] ? d[1] : d.last, d[0]
            y = map.call([n, c])
            nm, src, nt = CV.mean(CV::Geom.new(c, d.reduce(1, :*) / c / n, 1, n))
            call.call(nm, src, [y.arg, x.arg], nt)
            next vals[oname] = reshaped.call(y, node["keepdims"] == 0 ? [n, c] : d.each_with_index.map { |v, i| axes.include?(i) ? 1 : v })
          end
          x = f32.call(node.inputs[0])
          raise Error, "#{node.name}: #{op} over axes #{axes.inspect}: only the last" unless axes == [x.dims.size - 1]

          od = node["keepdims"] == 0 ? x.dims[0..-2] : x.dims[0..-2] + [1]
          y = dest.call(oname, od, ni)
          nm, src, nt = OPS.reduce_last(x.n / x.dims.last, x.dims.last, { "ReduceMax" => :max, "ReduceSum" => :sum, "ReduceMean" => :mean }[op])
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "Gather"]
          tab = vals[node.inputs[0]]
          if (t = inits[node.inputs[1]]) && t.dtype == OM::INT64 && !tab.is_a?(Array) && !inits[node.inputs[0]] && t.dims.size < 2
            # constant indices along an axis; a number: the axis goes
            x = maps.call(node.inputs[0]) ? view_of.call(node.inputs[0]) : f32.call(node.inputs[0])
            ax = (node["axis"] || 0) % x.dims.size
            at = ints.call(node.inputs[1]).map { |v| v % x.dims[ax] }
            d = x.dims[0...ax] + (t.dims.empty? ? [] : [at.size]) + x.dims[ax + 1..]
            if x.is_a?(VW::View) && !d.empty? then next vals[oname] = mp.settle(x.pick(ax, at).reshape(d)) end
            by = at.size > 1 ? at[1] - at[0] : 1
            raise Error, "#{node.name}: Gather of indices #{at.inspect}" unless x.dtype == :f32 && !d.empty? && at.each_with_index.all? { |v, i| v == at[0] + i * by }

            st = OPS.strides(x.dims)
            y = dest.call(oname, d, ni)
            nm, src, nt = OPS.copy(d, st[0...ax] + (t.dims.empty? ? [] : [st[ax] * by]) + st[ax + 1..], at[0] * st[ax], x.n, "nx_gather")
            call.call(nm, src, [y.arg, x.arg], nt)
            next vals[oname] = y
          end
          idx = vals[node.inputs[1]] || graph_input.call(node.inputs[1])
          raise Error, "#{node.name}: Gather indices #{idx&.dtype}: int64 needed" unless idx && idx.dtype == :i64
          raise Error, "#{node.name}: Gather over axis #{node["axis"]}: only 0" unless (node["axis"] || 0).zero?
          if (t1 = inits[node.inputs[0]]) && t1.dtype == OM::FLOAT && t1.dims.size == 1 # a list of numbers (token ids) looked up
            tab = f32.call(node.inputs[0])
            y = dest.call(oname, idx.dims, ni)
            nm, src, nt = OPS.gather_floats(idx.n, tab.n)
            call.call(nm, src, [y.arg, tab.arg, idx.arg], nt)
            vals[oname] = y
            next
          end
          raise Error, "#{node.name}: Gather of a table not from an int8 DequantizeLinear" unless tab.is_a?(Array) && tab[0] == :dq_rows

          _, q, sc = tab
          nrow, rowlen = q.dims
          y = dest.call(oname, idx.dims + [rowlen], ni)
          qr = add_region.call(q.nbytes, -> { q.data })
          sr = add_region.call(sc.nbytes, -> { sc.data })
          nm, src, nt = OPS.gather_rows_i8(idx.n, nrow, rowlen)
          call.call(nm, src, [y.arg, [qr, 0, q.data.bytesize], [sr, 0, sc.data.bytesize], idx.arg], nt)
          vals[oname] = y
        when ["", "Expand"]
          materialize.call(node.inputs[0]) if lazy.call(node.inputs[0])
          x = vals[node.inputs[0]] || graph_input.call(node.inputs[0]) || f32.call(node.inputs[0])
          x = f32.call(node.inputs[0]) if x.dtype == :f16
          od = OPS.broadcast(x.dims, ints.call(node.inputs[1]))
          # indices of ScatterElements that vary along one axis only: expanded there if at all
          if x.dtype == :i64 && x.dims.size == od.size && od.each_index.count { |d| x.dims[d] != 1 } == 1 && !alias_of[oname] &&
             readers[oname].all? { |r| g.nodes[r].op_type == "ScatterElements" && g.nodes[r].inputs[1] == oname }
            vals[oname] = SlotIdx.new(x, od.each_index.find { |d| x.dims[d] != 1 }, od)
            next
          end
          y = dest.call(oname, od, ni, x.dtype)
          nm, src, nt = OPS.expand(x.dims, od, x.dtype == :i64 ? "long long" : "float")
          call.call(nm, src, [y.arg, x.arg], nt)
          vals[oname] = y
        when ["", "ScatterElements"]
          # data with updates written at indices along axis. A state's next value is written into the state input's region
          # (only the updated elements: a KV cache's new rows); otherwise data is copied first
          raise Error, "#{node.name}: ScatterElements reduction #{node["reduction"]}: only none" unless [nil, "none"].include?(node["reduction"])

          if (kind = kv16_kind.call(node))
            idx, upd = vals[node.inputs[1]], vals[node.inputs[2]]
            x = graph_input.call(node.inputs[0])
            y = dest.call(oname, x.dims, ni, self_ok: true)
            ok = idx.is_a?(SlotIdx) && idx.axis == (kind == :k16 ? 2 : 1) && y.reg == x.reg && y.off == x.off
            raise Error, "#{node.name}: an fp16 cache needs a write in place at slots" unless ok && (kind == :v16 || upd.is_a?(Swapped))

            upd = kind == :k16 ? upd.val : f32.call(node.inputs[2])
            y = Val.new(y.reg, y.off, kind, x.dims)
            gq, ns = x.dims[0], idx.val.n
            nm, src, nt = kind == :k16 ? OPS.kv16_put_keys(gq, x.dims[1], x.dims[2], ns) : OPS.kv16_put_values(gq, x.dims[1], x.dims[2], ns)
            call.call(nm, src, [y.arg, idx.val.arg, upd.arg], nt)
            vals[oname] = y
            next
          end

          x = f32.call(node.inputs[0])
          idx = vals[node.inputs[1]] || graph_input.call(node.inputs[1])
          raise Error, "#{node.name}: ScatterElements indices: int64 needed" unless idx && (idx.is_a?(SlotIdx) || idx.dtype == :i64)

          upd = f32.call(node.inputs[2])
          raise Error, "#{node.name}: indices #{idx.dims.inspect} and updates #{upd.dims.inspect} differ" unless idx.dims == upd.dims
          raise Error, "#{node.name}: updates #{upd.dims.inspect} of rank other than data's #{x.dims.inspect}" unless upd.dims.size == x.dims.size

          ax = node["axis"] || 0
          ax += x.dims.size if ax.negative?
          y = dest.call(oname, x.dims, ni, self_ok: true)
          unless y.reg == x.reg && y.off == x.off
            nm, src, nt = OPS.copy(x.dims, OPS.strides(x.dims), 0, x.n, "nx_copy")
            call.call(nm, src, [y.arg, x.arg], nt)
          end
          if idx.is_a?(SlotIdx) && idx.axis == ax && x.dims.each_index.all? { |d| d == ax || x.dims[d] == upd.dims[d] }
            nm, src, nt = OPS.scatter_slots(x.dims, upd.dims, ax)
            idx = idx.val
          else
            if idx.is_a?(SlotIdx)
              e = Val.new(add_region.call(idx.dims.reduce(1, :*) * 8), 0, :i64, idx.dims)
              nm, src, nt = OPS.expand(idx.val.dims, idx.dims, "long long")
              call.call(nm, src, [e.arg, idx.val.arg], nt)
              idx = e
            end
            nm, src, nt = OPS.scatter_elements(x.dims, upd.dims, ax)
          end
          call.call(nm, src, [y.arg, idx.arg, upd.arg], nt)
          vals[oname] = y
        else
          raise Error, "op #{node.domain.empty? ? "" : "#{node.domain}::"}#{op} (#{node.name}) is not supported yet"
        end
      end

      # each output in its slice: copied there (or converted from fp16) unless its kernel wrote it in place
      state = []
      vals.keys.each { |k| materialize.call(k) if lazy.call(k) && alias_of[k] }
      g.outputs.each_with_index do |y, oi|
        n = y.dims.reduce(1, :*)
        nb = n * out_esz[y.name]
        if inplace[y.name]
          state << [in_index[state_in[y.name]], out_off[y.name], nb, 1]
          next
        end
        v = vals[y.name] or raise Error, "output #{y.name}: not computed"
        state << [in_index[state_in[y.name]], out_off[y.name], nb, 0] if state_in[y.name]
        next if v.is_a?(Val) && v.reg == out_reg && !out_reg.nil? && v.off == out_off[y.name]

        v = px.call(y.name) if v.is_a?(Quant) || v.dtype == :q8
        o = out_region.call
        if v.dtype == :px16
          nm, src, nt = CV.from_px(CV.geom(v.dims))
          call.call(nm, src, [[o, out_off[y.name], nb], v.arg], nt)
        elsif v.dtype == :f16
          nm, code, t = convert_kernel(n, false)
          calls << DG::Call.new(nm, code + DG::BOILER_SPLIT, [[o, out_off[y.name], n * 4], v.arg], [0], t)
        else
          raise Error, "output #{y.name}: #{v.dtype} for #{out_esz[y.name]}-byte elements" unless v.bytes == nb

          w = nb / 4 # (a byte copy: int64 as twice the floats)
          nm, src, nt = OPS.copy([w], [1], 0, w, "nx_out")
          call.call(nm, src, [[o, out_off[y.name], nb], v.arg], nt)
        end
        _ = oi
      end
      state.sort_by! { |s| s[1] }

      calls = in_place(calls, regions, input_regions.values + [out_region.call])
      env = { "DSP_GRAPH_REUSE" => "1", "DSP_GRAPH_VTCM_KB" => (8192 - hmx_kb - 72).to_s, "HMX_VTCM_KB" => hmx_kb.to_s }
      env["DSP_GRAPH_KEEP_HMX"] = "1" if keep_hmx
      inputs = g.inputs.map { |x| input_regions.fetch(x.name) { raise Error, "input #{x.name} is not used" } }
      cap = DG::Capture.new(regions, calls, inputs, [out_region.call, 0, total], state, env, (0...calls.size).to_a, arch)
      lines = ["ncalls #{calls.size}", "threads #{POOL}", "output_bytes #{total}"]
      g.inputs.each_with_index do |x, i|
        lines << "input #{i} #{x.dtype} #{x.dims.reduce(1, :*) * OM::ELEM_BYTES.fetch(x.dtype)} #{i}"
      end
      calls.each_with_index { |c, i| lines << "name #{i} #{c.name}" }
      g.outputs.each do |y|
        dims = y.dims.map { |d| d.is_a?(Integer) && d.positive? ? d : 1 }
        lines << "output #{y.dtype} #{dims.reduce(1, :*)} #{dims.join(" ")}"
      end
      state.each { |s| lines << "state #{out_names.index { |o| out_off[o] == s[1] }} #{s[0]}" }
      [cap, lines]
    end

    # A kernel that says so (/* in-place: j, .. */) writes its result over operand j when nothing reads that again: less memory, so
    # more of it is VTCM, and the lines written are there already
    def self.in_place(calls, regions, pinned)
      last = {}
      calls.each_with_index { |c, i| c.args.each { |r, *| last[r] = i } }
      first = {}
      calls.each_with_index { |c, i| c.args.each { |r, *| first[r] ||= i } }
      written = Set.new
      to = {}
      calls.each_with_index.map do |c, i|
        args = c.args.map { |r, off, n| [to[r] || r, off, n] }
        y, = c.args[0]
        whole = ->(a) { a[1].zero? && a[2] == regions[a[0]].nbytes }
        j = DG.listed(c.src, "in-place").find do |k|
          x, = args[k]
          last[x] == i && written.include?(x) && !pinned.include?(x) && whole.call(args[k]) && whole.call(c.args[0]) && args.each_with_index.count { |a, l| l.positive? && a[0] == x } == 1 &&
            regions[x].nbytes == regions[y].nbytes
        end
        if j && first[y] == i && !pinned.include?(y) && c.outs == [0]
          x = args[j][0]
          to[y] = x
          last[x] = last[y]
          args[0] = [x, 0, args[0][2]]
        end
        c.outs.each { |o| written << args[o][0] }
        DG::Call.new(c.name, c.src, args, c.outs, c.nthreads)
      end
    end

    # model path -> the tghx artifact (emit, build with HEXAGON_SDK_ROOT / HEXAGON_TOOLCHAIN, pack); returns emit's info
    def self.compile(onnx_path, artifact_path, workdir, arch: "v68", keep_hmx: false, kv16: false)
      cap, lines = capture(OM.load(onnx_path), arch: arch, keep_hmx: keep_hmx, kv16: kv16)
      info = DG.emit_capture(workdir, cap, cap.env)
      # the profile names calls in the order the program runs them (emit_capture's schedule), as the fork's program lines do
      order = DG.schedule(cap.calls, cap.env)
      lines = lines.reject { |l| l.start_with?("name ") }.insert(lines.index { |l| l.start_with?("name ") } || lines.size,
                                                                  *order.each_with_index.map { |c, i| "name #{i} #{c.name}" })
      DG.build(workdir, skel_arch: arch, kernel_arch: arch, client: false)
      DG.pack(workdir, artifact_path, lines, arch)
      info
    end
  end
end
