#!/usr/bin/env ruby
# frozen_string_literal: true
# The Metis generator's task streams (targets/metis_stream.rb): run by an interpreter (metis_sim.rb) and compared with the lowered
# IR's own values. What ran on the card is in docs/notes/uop-metis-gen.md.
require_relative "metis_sim"

M = UopGen::MetisGen
$checks = 0

def check(cond, msg)
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

RNG = Random.new(3)

def nd8(shape, r = 20) = M::ND.new("int8", shape, Array.new(shape.reduce(:*)) { RNG.rand(-r..r) })

def f32(vals) = M::ND.new("float32", [vals.size], vals.map { |v| M.f32(v) })

def conv(name, src, co, ci, k, s, p, shape, relu, m, b, dtype, **extra)
  M::GNode.new("conv", name, [src], shape, dtype,
               { "w" => nd8([co, ci, k, k]), "m" => f32(Array.new(co) { |i| m * (1 + i % 3 / 4.0) }), "b" => f32(Array.new(co) { |i| b + i % 5 }),
                 "stride" => s, "padding" => p, "groups" => 1, "relu" => relu, "clip_hi" => nil, "lut" => nil, "out" => "int8" }
                 .merge(extra.transform_keys(&:to_s)))
end

# The program for ir on bb random images, and its outputs against the IR's.
def run(ir, what, bb, half = 1)
  em = M::StreamEmitter.new(ir, bb, { "b28" => half })
  kernel = em.build(bb, half)
  pools = KernelC::POOLS.to_h { |p| [p, p == :l1 ? MetisTasks::L1_TOP - kernel.l1 : nil] }
  packed, = MetisTasks.pack(kernel.tasks, pools)
  check(MetisTasks.unpack(packed, pools).size == kernel.tasks.size, "#{what}: the packed stream")
  h, w, cb = em.xs
  images = Array.new(bb) { Array.new(h * w * cb * 64) { RNG.rand(-100..100) } }
  out = MetisSim.new(kernel, images.flatten.pack("c*"), em.consts).run
  model = em.model(kernel)
  stem = ir.ops[0].a["layout"] == "stem"
  images.each_with_index do |data, n|
    px = stem ? 4 : cb * 64
    ref = MetisReference.new(ir, data.each_slice(px).each_slice(stem ? w * 16 : w).to_a)
    ir.outputs.zip(model[:outputs]) do |name, o|
      size = o[:size] / bb
      raw = out.byteslice(o[:offset] + n * size, size)
      got = case o[:dtype]
            when "int8" then raw.unpack("c*")
            when "float16" then raw.unpack("S<*").map(&MetisSim::F16)
            else raw.unpack("e*")
            end
      want = ref[name].flatten
      bad = got.zip(want).index { |a, b| a != b }
      check(got.size == want.size && bad.nil?, "#{what}: #{name} of image #{n} at #{bad}: #{got[bad || 0]}, not #{want[bad || 0]}")
      check(want.uniq.size > 8, "#{what}: #{name} is almost constant")
    end
  end
  em
end

# 1. a stem, maxpool, a bias word, a fused residual, a pooled head; batches gathered from smaller ones
nodes = [
  M::GNode.new("input", "x", [], [3, 32, 32], "int8", {}),
  conv("stem", "x", 64, 3, 7, 2, 3, [64, 16, 16], true, 0.002, 3.0, "uint8"),
  M::GNode.new("maxpool", "mp", ["stem"], [64, 8, 8], "uint8", { "k" => 3, "s" => 2, "p" => 1 }),
  conv("a", "mp", 64, 64, 1, 1, 0, [64, 8, 8], true, 0.003, -2.0, "uint8"),
  conv("b", "a", 64, 64, 3, 1, 1, [64, 8, 8], true, 0.001, 1.0, "uint8"),
  conv("c", "b", 64, 64, 1, 1, 0, [64, 8, 8], false, 0.25, 0.5, "int8", m: f32([0.25] * 64)),
  M::GNode.new("add", "o", %w[c mp], [64, 8, 8], "uint8", { "relu" => true }),
  conv("fc", "o", 10, 64, 1, 1, 0, [10, 8, 8], false, 0.004, 0.25, "int8"),
  M::GNode.new("gap", "pool", ["fc"], [10, 1, 1], "float32", { "out" => "float32", "scale" => nil })
]
ir = M::Lower.lower(M::Graph.new(nodes, %w[pool]), { "fuse_min_hw" => 64 })
check(ir.ops.map(&:kind).include?("convres"), "a fused residual")
em = run(ir, "bottleneck", 2)
check(em.segs.map(&:last) == [1, 2], "segments #{em.segs.map(&:last)}")

# 2. basic blocks: 3x3 convolutions on offset inputs, an unfused add
ir = M::Lower.lower(M::Graph.new([
                                   M::GNode.new("input", "x", [], [64, 6, 6], "int8", {}),
                                   conv("a", "x", 128, 64, 3, 1, 1, [128, 6, 6], true, 0.003, 1.0, "uint8"),
                                   conv("b", "a", 128, 128, 3, 2, 1, [128, 3, 3], false, 0.002, 0.5, "int8"),
                                   conv("i", "a", 128, 128, 1, 2, 0, [128, 3, 3], true, 0.004, 0.0, "uint8"),
                                   M::GNode.new("add", "o", %w[b i], [128, 3, 3], "uint8", { "relu" => true }),
                                   conv("d", "o", 64, 128, 1, 2, 0, [64, 2, 2], false, 0.01, 0.0, "int8")
                                 ], %w[d]))
check(ir.producer("d").a["rows"], "a stride 2 convolution of 3 rows with a bias word")
run(ir, "basic block", 2)

# 3. an elementwise product, a lookup and a multiplier after it
lut = M::LUT.new(M::ND.new("float32", [64], (0...16).map { |i| i * 8 - 64.0 } + Array.new(16) { |i| i / 16.0 } + Array.new(16, 1.0) + Array.new(16, 0.0)))
c3 = conv("c3", "x", 64, 64, 1, 1, 0, [64, 5, 7], false, 0.01, 0.0, "int8", lut:, post: f32(Array.new(64) { |i| 0.5 + i / 64.0 }))
ir = M::Lower.lower(M::Graph.new([
                                   M::GNode.new("input", "x", [], [64, 5, 7], "int8", {}),
                                   conv("c1", "x", 64, 64, 1, 1, 0, [64, 5, 7], true, 0.01, 1.0, "uint8"),
                                   conv("c2", "x", 64, 64, 1, 1, 0, [64, 5, 7], false, 0.01, 0.0, "int8", clip_hi: 40.0),
                                   M::GNode.new("mul", "q", %w[c1 c2], [64, 5, 7], "int8", { "scale" => 0.125 }),
                                   c3,
                                   M::GNode.new("add", "o", %w[q c3], [64, 5, 7], "int8", { "relu" => false })
                                 ], %w[o]))
run(ir, "product and lookup", 2)

# 4. the rest, as lowered operations
info = ->(c, h, w) { M::TInfo.new(c, c, h, w, "int8", false, false, (0...c).to_a) }
cv = lambda do |name, src, w, co, **a|
  M::MOp.new("conv", name, [src], { "w" => w, "groups" => 1, "post" => nil, "stride" => 1, "pad" => 0, "pad_val" => 0,
                                    "m" => f32(Array.new(co) { |i| 0.01 + i / 9000.0 }), "b" => f32(Array.new(co) { |i| i / 7.0 }), "rows" => nil,
                                    "relu" => false, "clip_hi" => nil, "lut" => nil, "out" => "int8", "stem" => nil }.merge(a.transform_keys(&:to_s)))
end
wt = cv.("up", "dw", nd8([64, 128, 2, 2]), 64, stride: 2, b: f32(Array.new(256) { |i| i / 9.0 }))
wt.kind = "convT"
phases, m = M::Lower.resize_phase_weights("up", 2)
ops = [
  M::MOp.new("input", "x", [], { "layout" => "plain" }),
  cv.("dw", "x", nd8([128, 1, 3, 3], 90), 128, groups: 128, stride: 1, pad: 1, pad_val: -128, clip_hi: 30.0, relu: true),
  wt,
  M::MOp.new("upsample", "near", ["up"], { "scale" => 2 }),
  M::MOp.new("dilate", "holes", ["dw"], { "s" => 2, "lo" => 1, "hi" => 1, "fill" => -128 }),
  M::MOp.new("edgepad", "edge", ["up"], {}),
  M::MOp.new("rsup", "smooth", ["edge"], { "s" => 2, "w" => phases, "m" => m }),
  M::MOp.new("concat", "cat", %w[near smooth], { "offs" => [0, 1] })
]
t = { "x" => info.(128, 3, 4), "dw" => info.(128, 3, 4), "up" => info.(64, 6, 8), "near" => info.(64, 12, 16), "holes" => info.(128, 7, 9),
      "edge" => info.(64, 8, 10), "smooth" => info.(64, 12, 16), "cat" => info.(128, 12, 16) }
run(M::MIR.new(ops, t, %w[holes edge cat]), "upscales", 2, 2)

# 5. a sum too long for one program
ir = M::MIR.new([M::MOp.new("input", "x", [], { "layout" => "plain" }), M::MOp.new("gap", "g", ["x"], { "area" => 99, "out" => "float32" })],
                { "x" => info.(64, 9, 11), "g" => info.(64, 1, 1).tap { |i| i.dtype = "float32" } }, %w[g])
run(ir, "a sum in a loop", 2, 2)

# 6. what there is no stream for, and what does not fit
begin
  M::StreamEmitter.new(M::MIR.new([ops[0], M::MOp.new("resize", "r", ["x"], {})], { "x" => info.(64, 4, 4), "r" => info.(64, 5, 5) }, %w[r]), 1).build(1, 1)
  check(false, "a resize was accepted")
rescue M::Error => e
  check(e.message.include?("no task stream for a resize"), e.message)
end
big = M::MIR.new([M::MOp.new("input", "x", [], { "layout" => "plain" }), M::MOp.new("maxpool", "p", ["x"], { "k" => 2, "s" => 2, "p" => 0 })],
                 { "x" => info.(256, 200, 200), "p" => info.(256, 100, 100) }, %w[p])
begin
  M::StreamEmitter.new(big, 1).build(1, 1)
  check(false, "10 MB of L1")
rescue M::StreamEmitter::Overflow
  check(true, "")
end

puts "test_metis_stream: #{$checks} checks passed"
