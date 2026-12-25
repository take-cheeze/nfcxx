# frozen_string_literal: true
# The card programs of taskstream/ without the SDK: the streams are the ones alto made of the AxScript kernels (digests of its
# words at 240 rows, Voyager SDK 1.9.0; nq's DPU program, which we schedule ourselves, by the expressions it computes), and a
# small model's container holds the weights where the IMC loads them from.
require "digest"
require "tmpdir"
require_relative "../taskstream/fused_build"

def check(what, ok) = ok ? puts("ok #{what}") : abort("FAILED #{what}")

K = MetisKernels
KERNELS = { gmax: K.gmax(240, 420, 42, 16), o: K.gemm(3072, 640, 240, n_out: 2560), qkv: K.gemm(2560, 1024, 240, band: 2, sx_pad: 20),
            head: K.gemm(2560, 26_880, 240, band: 2), mlp: K.mlp(2560, 2560, 2560, 240, sx_pad: 20, chunks: 20),
            nqc: K.nq(240, 40, 1, 60, 4), nqs: K.nq(240, 40, 4, 60, 4) }.freeze
ALTO = {
  gmax: "84b787ecb4da45c894fb6e2122af24f05548fa56a45ff4d19ae1773c652e70cf",
  o: "09627a5a0e4a7bcf203988b112df965d154b58b2fc5afad9637f36642572ce5a",
  qkv: "5dd5aee77e127a94406b09a979f8a59f51cb21dcb7c4f0f2f124b0879fc3001a",
  head: "e4bc67ed57abc1785bb3625401686ff24d8960208135b08da13809161227936c",
  mlp: "3bdf838be7321c6b55dafac28fc71373561e3d4eab3f0bee1ea6e0b2c5d35e09",
  nqc: %w[1f9e3c7924d1062f998f60928633c6c76fd1ce8fc5dbc864325e7feac93e1327
         3fe135f27cd42f03e3cdd9958d177512b6fcc77860504839c07d11af9968423f],
  nqs: %w[fb10326753f482053cd89f64137dea0a0ed52447bc51bdac9bdd9827b9f8f41a
         dda5217bf91efc643231811b2e3da08764d6248f487e86e49f4c333ea2cd7a1f]
}.freeze

def pools(k) = { ddr_input: nil, ddr_output: nil, l1: MetisTasks::L1_TOP - k.l1, ddr_constant: nil }

# What a DPU program's loop body writes to its outputs, as digests of expressions over its inputs' vectors.
def dpu_outputs(program)
  reg, pair, reads, outs = {}, {}, Hash.new(0), []
  read = ->(s) { s < 32 ? "in#{s}[#{reads[s >= 16] += 1}]" : reg.fetch(s) }
  program.each do |o|
    srcs = o.values_at(:src0, :src1, :src2).compact
    if o[:opcode] == 1 # a coefficient pair: two rows
      pair[o[:dst]] = "#{read.(srcs[0])}#{read.(18)}"
      next
    end
    v = o[:opcode] == 3 ? [read.(srcs[0]), pair.fetch(srcs[1])] : srcs.map(&read)
    v = v[0, 2].sort + v[2..] if [2, 4, 5, 8].include?(o[:opcode]) # fma, mul, add, max commute
    e = Digest::MD5.hexdigest("#{o[:opcode]}(#{v.join(",")})")
    o[:dst] < 32 ? outs << "#{o[:dst]}:#{e}" : reg[o[:dst]] = e
  end
  Digest::SHA256.hexdigest(outs.join("\n"))
end

def dpu_program(tasks) = tasks.find { |t| t[:type] == :instruction && t[:target] == :d_dpu }

KERNELS.each do |name, k|
  words, chunks = MetisTasks.pack(k.tasks, pools(k))
  back = MetisTasks.unpack(words, pools(k))
  check "#{name}: unpacked and packed again", MetisTasks.pack(back, pools(k)) == [words, chunks]
  check "#{name}: chunks", chunks.sum == words.size * 8 && chunks.max <= MetisTasks::CHUNK
  if name.start_with?("nq")
    program = dpu_program(k.tasks)
    rest = MetisTasks.pack(k.tasks - [program], pools(k))[0]
    check "#{name}: alto's stream but for the DPU program", Digest::SHA256.hexdigest(rest.pack("Q<*")) == ALTO[name][0]
    check "#{name}: alto's DPU outputs", dpu_outputs(program[:payload]) == ALTO[name][1]
  else
    check "#{name}: alto's stream", Digest::SHA256.hexdigest(words.pack("Q<*")) == ALTO[name]
  end
end

KERNELS.each do |name, k|
  dpu = k.tasks.select { |t| t[:type] == :instruction && %i[m_dpu d_dpu].include?(t[:target]) }.flat_map { |t| t[:payload] }
  check "#{name}: no register of 40..63", dpu.flat_map { |o| o.values_at(:dst, :src0, :src1, :src2).compact }.none? { |r| r.between?(40, 63) }
  check "#{name}: one register of 64..127 an instruction", dpu.all? { |o| DpuAsm.readable?(o) }
end
# A program that needs more registers than there are is refused.
a = DpuAsm.new
v = Array.new(65) { a.mov(:in0_f16) }
v.reverse_each { |x| a.push(:out_f16, x) }
check "65 live values do not fit", (a.finish && false rescue $!.message.include?("exhausted"))
check "MLP of an odd column count refused", (K.mlp(2560, 2560, 2560, 240, sx_pad: 20, chunks: 19) && false rescue $!.is_a?(ArgumentError))
check "rows with no even split refused", (FusedBuild.allocate.nq_chunks(17) && false rescue $!.is_a?(ArgumentError))

def npy(path, type, shape, data)
  head = "{'descr': '#{type}', 'fortran_order': False, 'shape': (#{shape.join(", ")},), }"
  head = "#{head.ljust(117)}\n"
  File.binwrite(path, "\x93NUMPY\x01\x00".b + [head.bytesize].pack("v") + head + data)
end

Dir.mktmpdir do |dir|
  h, layers, rows, gb = 1024, 2, 48, 6
  shapes = { "qkv" => [h, 2048], "o" => [h, h], "gu" => [h, 2 * 4096], "down" => [4096, h] }
  rng = Random.new(1)
  w = {}
  weights = ->(name, shape) { npy("#{dir}/#{name}.npy", "|i1", shape, w[name] = rng.bytes(shape[0] * shape[1])) }
  values = ->(name, n) { npy("#{dir}/#{name}.npy", "<f4", [n], (w[name] = Array.new(n) { |i| (i % 977 + 1) / 1024.0 }).pack("e*")) }
  layers.times do |i|
    shapes.each do |n, s|
      weights.("l#{i}.#{n}.q", s)
      values.("l#{i}.#{n}.s", s[1])
    end
    %w[n_attn n_post_attn n_mlp n_post_mlp].each { |n| values.("l#{i}.#{n}", h) }
  end
  weights.("head.q", [h, 4 * 768])
  values.("head.s", 4 * 768)
  values.("norm", h)
  File.write("#{dir}/config.json", JSON.generate(num_hidden_layers: layers, hidden_size: h))
  cc = "#{dir}/cc"
  File.write(cc, "#!/bin/sh\ngrep -c '^int ' \"$5\" > \"$2\"\n") # -o ELF -t TARGET C: the number of kernels
  File.chmod(0o755, cc)
  build = FusedBuild.new(dir, [0.5, 0.25], rows:, groups: 2, gb:)
  build.write("#{dir}/m.axm", cc, 3)
  read = ->(name) { IO.popen(["unzip", "-p", "#{dir}/m.axm", name], "rb", &:read) }
  check "container intact", system("unzip", "-tqq", "#{dir}/m.axm")
  check "seven kernels compiled", read.("model.elf") == "7\n"
  m = JSON.parse(read.("model.json"))
  check "graphs", m["graphs"].keys == %w[start_g0 l0_g0 l1_g0 start_g1 l0_g1 l1_g1]
  sizes = m["memory_pools"].to_h { |p| [p["name"], p["size"]] }
  args = m["graphs"].values.flat_map { |g| g["call_graphs"].flatten(1).flat_map { |c| c["arguments"] } }
  check "arguments inside their pools", args.all? { |x| x["offset"] % 64 == 0 && x["offset"] + x["size"] <= sizes.fetch(x["pool"]) }
  check "every constant pool used", (sizes.keys - ["io_pool"] - args.map { |x| x["pool"] }).empty?
  # column j of row k of core c's share: its band, then the row, then the lane
  at = ->(k, j, rows_, band) { j / band * rows_ * band + k * band + j % band }
  spots = [[0, 0], [5, 200], [1023, 255], [700, 130]]
  b = read.("bin/l1_qkv_c2.bin")
  check "qkv weights", spots.all? { |k, j| b.getbyte(at.(k, j, h, 128)) == w["l1.qkv.q"].getbyte(k * 2048 + 2 * 512 + j) }
  b = read.("bin/l0_o_c3.bin")
  check "o weights", spots.all? { |k, j| b.getbyte(at.(k, j, h, 64)) == w["l0.o.q"].getbyte(k * h + 3 * 256 + j) }
  b = read.("bin/l1_mlp_c1.bin")
  check "gate, up weights", spots.all? { |k, j|
    [0, 1].all? { |up| b.getbyte((2 * (j / 128) + up) * h * 128 + k * 128 + j % 128) == w["l1.gu.q"].getbyte(k * 8192 + up * 4096 + 1024 + j) }
  }
  check "down weights", spots.all? { |k, j| b.getbyte(2 * h * 1024 + at.(k, j, 1024, 128)) == w["l1.down.q"].getbyte((1024 + k) * h + j) }
  s = b.byteslice(2 * h * 1024 + 1024 * h + 7 * 256, 512).unpack("e*")
  check "gate, up scales", s == w["l1.gu.s"][1024, 64] + w["l1.gu.s"][4096 + 1024, 64].map { |v| [v / 0.25].pack("e").unpack1("e") }
  n = read.("bin/l1_nq2.bin")
  check "the last layer's second norm is the final one", n.byteslice(-4 * h, 4 * h).unpack("e*") == w["norm"]
end
