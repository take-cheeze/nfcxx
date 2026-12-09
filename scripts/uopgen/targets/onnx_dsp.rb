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
#   - com.microsoft::MatMulNBits, bits 4, block_size 128, no zero points (or all 8), K % 128 == 0, N % 32 == 0, at most 32
#     rows: the HMX int4 GEMM (hmx_q4.rb's kernel; its weights repacked by pack_matmul_nbits). Values between ops stay fp16 on
#     the device, as in the fork (GEMM_FP16), with an HVX conversion at the graph's inputs and outputs.
# The calls, their kernel sources and the regions are what the fork's examples/dsp_graph_onnx.py captures for the same graph
# with ONNX_Q4_HMX=1 GEMM_FP16=1 HMX=1 HMX_VTCM_KB=3072 (tests/uop/hexagon_graph/test_onnx_dsp.rb compares them).
require_relative "onnx_model"
require_relative "hmx_q4"
require_relative "dsp_graph"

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
      [name, "\n#{Q4.emit_hmx_q4_h}\n#{sig}#{call}", 0]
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

    # HMX halfword of byte j's low nibble (hmx_q4.h: 128 (j / 128) + (b odd ? 64 : 0) + b / 2, b = j % 128)
    def self.lo_h(j)
      b = j % 128
      128 * (j / 128) + (b.odd? ? 64 : 0) + b / 2
    end

    # ***** the graph *****

    # model (OnnxModel::Model) -> [DSPGraph::Capture, program lines]
    def self.capture(model, arch: "v68")
      g = model.graph
      regions = []
      calls = []
      vals = {} # name -> [region, dtype (:f32 / :f16), dims]
      add_region = ->(nbytes, data = nil) { regions << DG::Region.new(nbytes, data); regions.size - 1 }
      input_regions = {}
      g.inputs.each do |x|
        raise Error, "input #{x.name}: only float32 inputs (got data type #{x.dtype})" unless x.dtype == OM::FLOAT
        raise Error, "input #{x.name}: dynamic shape #{x.dims.inspect}" unless x.dims.all? { |d| d.is_a?(Integer) && d.positive? }
      end
      in_by_name = g.inputs.to_h { |x| [x.name, x] }
      # an fp16 copy of a value, made on first use (a graph input is converted on the device)
      f16 = lambda do |name|
        if (v = vals[name]) then next v if v[1] == :f16
        end
        x = in_by_name[name] or raise Error, "value #{name}: not a graph input or a supported op's output"
        n = x.dims.reduce(1, :*)
        out = add_region.call(n * 2)
        src = (input_regions[name] ||= add_region.call(n * 4))
        nm, code, t = convert_kernel(n, true)
        calls << DG::Call.new(nm, code + DG::BOILER_SPLIT, [[out, 0, n * 2], [src, 0, n * 4]], [0], t)
        vals[name] = [out, :f16, x.dims]
      end

      g.nodes.each do |node|
        case [node.domain, node.op_type]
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
          raise Error, "#{node.name}: A's last dimension #{a[2].last} is not K = #{k}" unless a[2].last == k

          m = a[2].reduce(1, :*) / k
          raise Error, "#{node.name}: #{m} rows; the HMX int4 GEMM takes at most 32" if m > 32

          w = g.initializers[node.inputs[1]] or raise Error, "#{node.name}: non-constant codes"
          s = g.initializers[node.inputs[2]] or raise Error, "#{node.name}: non-constant scales"
          raise Error, "#{node.name}: scales of data type #{s.dtype}" unless [OM::FLOAT, OM::FLOAT16].include?(s.dtype)

          codes, sc = pack_matmul_nbits(w.data, s.data, k, n, scale_f16: s.dtype == OM::FLOAT16)
          out = add_region.call(m * n * 2)
          cr = add_region.call(codes.bytesize, codes)
          sr = add_region.call(sc.bytesize, sc)
          nm, code, t = q4_kernel(m, k, n)
          calls << DG::Call.new(nm, code + DG::BOILER_SPLIT,
                                [[out, 0, m * n * 2], [a[0], 0, m * k * 2], [cr, 0, codes.bytesize], [sr, 0, sc.bytesize]], [0], t)
          vals[node.outputs[0]] = [out, :f16, a[2][0..-2] + [n]]
        else
          raise Error, "op #{node.domain.empty? ? "" : "#{node.domain}::"}#{node.op_type} (#{node.name}) is not supported yet"
        end
      end

      raise Error, "#{g.outputs.size} outputs: one supported so far" unless g.outputs.size == 1

      y = g.outputs[0]
      v = vals[y.name] or raise Error, "output #{y.name}: not computed"
      raise Error, "output #{y.name}: only float32 outputs" unless y.dtype == OM::FLOAT

      n = v[2].reduce(1, :*)
      out = add_region.call(n * 4)
      nm, code, t = convert_kernel(n, false)
      calls << DG::Call.new(nm, code + DG::BOILER_SPLIT, [[out, 0, n * 4], [v[0], 0, n * 2]], [0], t)

      env = { "DSP_GRAPH_REUSE" => "1", "DSP_GRAPH_VTCM_KB" => (8192 - HMX_VTCM_KB - 72).to_s, "HMX_VTCM_KB" => HMX_VTCM_KB.to_s }
      inputs = g.inputs.map { |x| input_regions.fetch(x.name) { raise Error, "input #{x.name} is not used" } }
      cap = DG::Capture.new(regions, calls, inputs, [out, 0, n * 4], [], env, (0...calls.size).to_a, arch)
      lines = ["ncalls #{calls.size}", "threads #{POOL}", "output_bytes #{n * 4}"]
      g.inputs.each_with_index { |x, i| lines << "input #{i} #{x.dtype} #{x.dims.reduce(1, :*) * 4} #{i}" }
      calls.each_with_index { |c, i| lines << "name #{i} #{c.name}" }
      dims = y.dims.map { |d| d.is_a?(Integer) && d.positive? ? d : 1 }
      lines << "output 1 #{dims.reduce(1, :*)} #{dims.join(" ")}"
      [cap, lines]
    end

    # model path -> the tghx artifact (emit, build with HEXAGON_SDK_ROOT / HEXAGON_TOOLCHAIN, pack); returns emit's info
    def self.compile(onnx_path, artifact_path, workdir, arch: "v68")
      cap, lines = capture(OM.load(onnx_path), arch: arch)
      info = DG.emit_capture(workdir, cap, cap.env)
      DG.build(workdir, skel_arch: arch, kernel_arch: arch, client: false)
      DG.pack(workdir, artifact_path, lines, arch)
      info
    end
  end
end
