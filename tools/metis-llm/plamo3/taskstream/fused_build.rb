#!/usr/bin/env ruby
# frozen_string_literal: true
# The fused PLaMo 3 card model (../fused_build.py --band --host-io) without Python: our own task streams (metis_kernels.rb),
# the SDK's C compiler for the kernels (axkernelcc, a native program), the constants and the container.
#
#   ruby fused_build.rb PACKED_DIR OUT.axm --act ACT_SCALES.json [--rows 240] [--groups 3] [--gb 42] [--layers N]
#                       [--axkernelcc PATH] [--jobs 8]
#
# Which graph runs what is in ../fused_build.py's module comment.
require "json"
require "optparse"
require_relative "constants"
require_relative "metis_kernels"
require_relative "../../../../scripts/uopgen/targets/metis_kernel_c"
require_relative "../../../../scripts/uopgen/targets/stored_zip"

# A .npy file, little endian, row-major.
class Npy
  TYPES = { "|i1" => nil, "<f4" => "e*" }.freeze
  attr_reader :shape

  def initialize(path)
    @path = path
    File.open(path, "rb") do |f|
      raise "#{path}: not a .npy file" unless f.read(6) == "\x93NUMPY".b
      major = f.read(2).getbyte(0)
      head = f.read(major == 1 ? f.read(2).unpack1("v") : f.read(4).unpack1("V"))
      @type = head[/'descr': '([^']+)'/, 1]
      raise "#{path}: #{head}" unless TYPES.key?(@type) && head.include?("'fortran_order': False")
      @shape = head[/'shape': \(([^)]*)\)/, 1].scan(/\d+/).map(&:to_i)
      @at = f.pos
    end
  end

  def bytes = File.binread(@path, nil, @at)

  def values = bytes.unpack(TYPES.fetch(@type))
end

class FusedBuild
  CORES = 4
  BARRIER = %i[nqc mlp nqs qkv head].freeze
  O_SCALE = 0.02 # a typical att row scale: nq's sy for o is s_o / OUT_SCALE times this
  IO_POOL = "io_pool"

  def initialize(packed, act, rows:, groups:, gb:, layers: nil)
    @packed = packed
    @act = act
    @m, @groups, @gb = rows, groups, gb
    raise ArgumentError, "#{rows} rows on #{CORES} cores" unless rows % CORES == 0
    cfg = JSON.parse(File.read(File.join(packed, "config.json")))
    @layers = layers || cfg["num_hidden_layers"]
    @h = cfg["hidden_size"]
    @shapes = %w[qkv o gu down].to_h { |n| [n, npy("l0.#{n}.q").shape] }.merge("head" => npy("head.q").shape)
    @chunks = @shapes["gu"][1] / 2 / CORES / 128
    @y = layout
  end

  attr_reader :y

  def npy(name) = Npy.new(File.join(@packed, "#{name}.npy"))

  def kernels
    @kernels ||= begin
      k = MetisKernels
      mc = @m / CORES
      n = nq_chunks(mc)
      { o: k.gemm(@shapes["o"][0], @shapes["o"][1] / CORES, @m, n_out: @shapes["o"][1]),
        qkv: k.gemm(@shapes["qkv"][0], @shapes["qkv"][1] / CORES, @m, band: 2, sx_pad: @h / 128),
        head: k.gemm(@shapes["head"][0], @shapes["head"][1] / CORES, @m, band: 2),
        mlp: k.mlp(@shapes["gu"][0], @shapes["gu"][1] / 2 / CORES, @shapes["down"][1], @m, sx_pad: @h / 128, chunks: @chunks),
        nqc: k.nq(@m, @h / 64, 1, mc, n), nqs: k.nq(@m, @h / 64, CORES, mc, n),
        gmax: k.gmax(@m, @shapes["head"][1] / CORES / 64, @gb, gmax_rows) }
    end
  end

  # gmax's rows at a time: up to 16
  def gmax_rows = 16.downto(1).find { |n| @m % n == 0 }

  # nq's rows a chunk: 6 to 16, an even number of chunks
  def nq_chunks(rows)
    (2..rows / 6).step(2).find { |n| rows % n == 0 && rows / n <= 16 } or raise ArgumentError, "#{rows} rows a core: no even split"
  end

  # Byte offsets in the io pool: att and out a group (the host's), D_0..3, S1 = x q1 sx1, head_0..3, a group's O, h q2 sx2
  def layout
    row = 2 * @h
    rows = @m * row
    n = ->(k) { @m * (@shapes[k][1] / CORES) * 2 }
    y = { "att_size" => 2 * @m * @shapes["o"][0], "rows" => rows, "row" => row, "O_c" => @h / CORES * 2, "D_c" => rows,
          "qkv_c" => n.("qkv"), "gmax_c" => n.("head") / @gb, "head_c" => n.("head") }
    at = 0
    put = ->(k, size) { y[k] = at; at += size }
    @groups.times do |g|
      put.("att#{g}", y["att_size"])
      put.("out#{g}", CORES * [y["qkv_c"], y["gmax_c"]].max)
    end
    put.("D", CORES * rows)
    put.("S1", 3 * rows)
    put.("head", CORES * y["head_c"])
    @groups.times do |g|
      put.("O#{g}", rows)
      put.("B#{g}", 3 * rows)
    end
    raise ArgumentError, "offsets off 64 bytes: #{y}" unless y.values.all? { |v| v % 64 == 0 }
    y
  end

  # { graph => { inputs:, calls: a core's [[kernel, constants, input, output]] } }
  def graphs
    rs = @m / CORES * @y["row"] # a core's nq arguments: its rows' offset
    q1 = @y["S1"] + @y["rows"]
    @groups.times.with_object({}) do |g, all|
      b, att, out, o = %w[B att out O].map { |k| @y["#{k}#{g}"] }
      q2 = b + @y["rows"]
      first = ->(c, w, nq) { [[:o, w, att, o + c * @y["O_c"]], [:nqc, nq, o + c * rs, @y["S1"] + c * rs]] }
      qkv = ->(c, i, src) { [:qkv, "l#{i}_qkv_c#{c}", src, out + c * @y["qkv_c"]] }
      all["start_g#{g}"] = { inputs: [{ name: "h", pool: IO_POOL, offset: b, size: @y["rows"], shape: [@m, @h / 64, 64], dtype: "float16" }],
                             calls: Array.new(CORES) { |c| first.(c, "zero_o", "start_nq") << qkv.(c, 0, q1) } }
      @layers.times do |i|
        calls = Array.new(CORES) do |c|
          chain = first.(c, "l#{i}_o_c#{c}", "l#{i}_nq1")
          chain << [:mlp, "l#{i}_mlp_c#{c}", q1, @y["D"] + c * @y["D_c"]] << [:nqs, "l#{i}_nq2", @y["D"] + c * rs, b + c * rs]
          next chain << qkv.(c, i + 1, q2) if i + 1 < @layers
          head = @y["head"] + c * @y["head_c"]
          chain << [:head, "head_c#{c}", q2, head] << [:gmax, "head_g#{c}", head, out + c * @y["gmax_c"]]
        end
        all["l#{i}_g#{g}"] = { inputs: [], calls: }
      end
    end
  end

  # [name, bytes, group, -> { contents }]: every constant pool
  def constants
    size = kernels.transform_values { |k| k.sizes[:ddr_constant] }
    list = [["zero_o", size[:o], "zero", -> { "\0" * (size[:o] - 512) + Constants.lanes(1 / Constants::SPLIT, Constants::OUT_SCALE) }],
            ["start_nq", size[:nqc], "zero", -> { Constants.nq(@h, [1.0] * @h, [0.0] * @h, npy("l0.n_attn").values) }]]
    gemm = lambda do |kernel, pool, file, band|
      k, n = @shapes[kernel.to_s]
      cached = nil
      CORES.times do |c|
        list << ["#{pool}_c#{c}", size[kernel], pool, -> { Constants.gemm(cached ||= npy(file).bytes, k, n, c, CORES, band) }]
      end
    end
    @layers.times do |i|
      gemm.(:qkv, "l#{i}_qkv", "l#{i}.qkv.q", 2)
      gemm.(:o, "l#{i}_o", "l#{i}.o.q", 1)
      mlp = nil
      k, n2 = @shapes["gu"]
      CORES.times do |c|
        list << ["l#{i}_mlp_c#{c}", size[:mlp], "l#{i}_mlp", lambda do
          mlp ||= [npy("l#{i}.gu.q").bytes, npy("l#{i}.gu.s").values, npy("l#{i}.down.q").bytes]
          Constants.mlp(*mlp, k, n2 / 2, @shapes["down"][1], @act[i], c, CORES)
        end]
      end
      list << ["l#{i}_nq1", size[:nqc], "l#{i}_nq", -> { nq_after_o(i) }] << ["l#{i}_nq2", size[:nqs], "l#{i}_nq", -> { nq_after_down(i) }]
    end
    gemm.(:head, "head", "head.q", 2)
    share = @shapes["head"][1] / CORES
    CORES.times { |c| list << ["head_g#{c}", size[:gmax], "zero", -> { Constants.f32(npy("head.s").values[c * share, share]) }] }
    list
  end

  # After o: v = o (up to the row's scale), the post-attention norm, then the MLP's norm. Rounded to single where the scales are.
  def nq_after_o(i)
    f = Constants.single(O_SCALE)
    Constants.nq(@h, npy("l#{i}.o.s").values.map { |s| s / Constants::OUT_SCALE * f }, npy("l#{i}.n_post_attn").values, npy("l#{i}.n_mlp").values)
  end

  # After down: v = d, the post-MLP norm, then the next layer's attention norm (or the final norm).
  def nq_after_down(i)
    f = Constants.single(@act[i])
    sy = npy("l#{i}.down.s").values.map { |s| Constants.single(s * f) / Constants::OUT_SCALE }
    Constants.nq(@h, sy, npy("l#{i}.n_post_mlp").values, npy(i + 1 < @layers ? "l#{i + 1}.n_attn" : "norm").values)
  end

  def model(consts)
    size = consts.to_h { |name, bytes, *| [name, bytes] }
    io_end = 0
    ios = []
    graphs_ = graphs.map do |name, g|
      ios.concat(g[:inputs].map { |i| i.slice(:name, :size, :offset).merge(graph: name) })
      calls = g[:calls].map do |chain|
        chain.map do |kernel, const, input, output|
          s = kernels[kernel].sizes
          io_end = [io_end, input + s[:ddr_input], output + s[:ddr_output]].max
          { kernel:, arguments: [{ name: "ddr_constant", pool: const, offset: 0, size: size.fetch(const) },
                                 { name: "ddr_input", pool: IO_POOL, offset: input, size: s[:ddr_input] },
                                 { name: "ddr_output", pool: IO_POOL, offset: output, size: s[:ddr_output] }] }
        end
      end
      [name, { inputs: g[:inputs], outputs: [], call_graphs: calls }]
    end
    pool = { alignment: 64, memory: "ddr", depth: 1 }
    pools = consts.map { |name, bytes, *| { name:, size: bytes, **pool, blob_file: "bin/#{name}.bin" } }
    pools << { name: IO_POOL, size: io_end, **pool, buffers: ios }
    { type: "graph", version: "5.0", generation: "omega", name: "gemms", graphs: graphs_.to_h, memory_pools: pools,
      source_file: "model.c" }
  end

  # What the server reads beside the model (plamo3_serve.cpp, plamo3_ax.py).
  def meta
    { rows: @m, cores: CORES, fused: true, groups: @groups, layers: @layers, o_scale: O_SCALE, head_gmax: @gb, act: @act,
      chunks: @chunks, band: true, split: true, interleave: true, psum: true, shapes: @shapes, host_io: @y }
  end

  def source = KernelC.program(kernels, barrier: BARRIER.to_h { |n| [n, CORES] })

  def write(out, axkernelcc, jobs)
    c = source
    elf = KernelC.compile(c, axkernelcc)
    consts = self.constants
    json = JSON.pretty_generate(model(consts))
    zip = StoredZip.new
    { "model.json" => json, "model.c" => c, "model.elf" => elf }.each { |n, d| zip.add(n, d.bytesize, "model") { d } }
    consts.each { |name, size, group, make| zip.add("bin/#{name}.bin", size, group, &make) }
    zip.write("#{out}.tmp", jobs)
    File.rename("#{out}.tmp", out)
    File.write("#{out}.json", JSON.generate(meta))
  end
end

if __FILE__ == $PROGRAM_NAME
  opt = { rows: 240, groups: 3, gb: 42, axkernelcc: "axkernelcc", jobs: 8 }
  args = OptionParser.new do |o|
    o.banner = "usage: ruby fused_build.rb PACKED_DIR OUT.axm --act ACT_SCALES.json [options]"
    o.on("--act FILE", "the MLP act's per-layer scales") { |v| opt[:act] = JSON.parse(File.read(v)) }
    %i[rows groups gb layers jobs].each { |k| o.on("--#{k} N", Integer) { |v| opt[k] = v } }
    o.on("--axkernelcc PATH") { |v| opt[:axkernelcc] = v }
  end.parse(ARGV)
  abort "usage: ruby fused_build.rb PACKED_DIR OUT.axm --act ACT_SCALES.json [options]" unless args.size == 2 && opt[:act]
  t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  b = FusedBuild.new(args[0], opt[:act], **opt.slice(:rows, :groups, :gb, :layers))
  b.write(args[1], opt[:axkernelcc], opt[:jobs])
  puts format("%s: %.2f GB in %.1f s", args[1], File.size(args[1]) / 1e9, Process.clock_gettime(Process::CLOCK_MONOTONIC) - t)
end
