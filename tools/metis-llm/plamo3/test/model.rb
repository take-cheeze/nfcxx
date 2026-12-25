# The model of test/fake_card.cpp as plamo3_serve reads it: ruby model.rb DIR -> DIR/packed, DIR/m.axm.json, DIR/eval.jsonl
require "json"
require "fileutils"
dir = ARGV.fetch(0)
R, C, GROUPS, LAYERS, H, NH, NKV, HD, GB, V = 8, 2, 2, 3, 64, 2, 1, 32, 2, 512
NQ = (NH + 2 * NKV) * HD
def weight(k, n, salt) = (k * 31 + n * 17 + k * n * 7 + (k ^ n) * salt) % 251 - 125
FileUtils.mkdir_p("#{dir}/packed")
npy = lambda do |name, shape, descr, values|
  h = "{'descr': '#{descr}', 'fortran_order': False, 'shape': (#{shape.join(", ")}#{"," if shape.size == 1}), }"
  h = h.ljust((h.size + 11 + 63) / 64 * 64 - 11) + "\n"
  File.binwrite("#{dir}/packed/#{name}.npy",
                "\x93NUMPY\x01\x00".b + [h.size].pack("v") + h + values.pack(descr == "<f4" ? "e*" : "c*"))
end
rng = Random.new(1)
floats = ->(n, lo = 0.8, hi = 1.2) { Array.new(n) { rng.rand(lo..hi) } }
npy.("embed", [V, H], "<f4", floats.(V * H, -1.0, 1.0))
npy.("norm", [H], "<f4", [1.0] * H)
npy.("head.q", [H, V], "|i1", (0...H).flat_map { |k| (0...V).map { |n| weight(k, n, 5) } })
npy.("head.s", [V], "<f4", [0.1] * V)
LAYERS.times do |i|
  npy.("l#{i}.qkv.s", [NQ], "<f4", floats.(NQ, 0.9 / 4096, 1.1 / 4096))
  npy.("l#{i}.n_q", [HD], "<f4", floats.(HD))
  npy.("l#{i}.n_k", [HD], "<f4", floats.(HD))
end
File.write("#{dir}/packed/config.json", JSON.pretty_generate(
  hidden_size: H, num_attention_heads: NH, num_key_value_heads: NKV, head_dim: HD, vocab_size: V, num_hidden_layers: LAYERS,
  sliding_window_pattern: 2, window_size: 2048, rope_local_theta: 10_000, rope_theta: 1_000_000, rope_scaling_factor: 256.0,
  rope_parameters: { full_attention: { rope_type: "yarn", beta_fast: 32, beta_slow: 1.0,
                                       original_max_position_embeddings: 4096 } }))
at = (0...GROUPS).flat_map { |g| [["att#{g}", g * 16_384], ["out#{g}", g * 16_384 + 4096], ["B#{g}", g * 16_384 + 8192]] }.to_h
File.write("#{dir}/m.axm.json", JSON.generate(
  rows: R, cores: C, groups: GROUPS, layers: LAYERS, fused: true, head_gmax: GB, host_io: at.merge("rows" => R * H * 2),
  shapes: { qkv: [H, NQ], o: [NH * HD, H], head: [H, V] }))
# prompts with a common start, from shorter than a pass to several passes; limits to past the cache's end
start = Array.new(5) { rng.rand(20...V) }
File.write("#{dir}/eval.jsonl", Array.new(40) { |i|
  JSON.generate(ids: start + Array.new(1 + rng.rand(i % 7 == 0 ? 30 : 6)) { rng.rand(20...V) },
                ref: [0] * (i % 9 == 0 ? 100 : 1 + rng.rand(20))) + "\n"
}.join)
