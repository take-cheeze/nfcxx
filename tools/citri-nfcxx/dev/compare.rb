# What the quantization costs: the engine's logits against the float32 reference's (reference.py) at each token of a short chat.
# usage: ruby -I tools/citri-nfcxx/lib tools/citri-nfcxx/dev/compare.rb CHECKPOINT REFERENCE_DIR [BITS [HEAD_BITS]]
require 'citri/launcher'
engine = Citri::Launcher.load_engine('Qwen3/NFCXX')
abort 'usage: compare.rb CHECKPOINT REFERENCE_DIR [BITS [HEAD_BITS]]' if ARGV.size < 2
dir, reference, bits, head_bits = ARGV[0], ARGV[1], Integer(ARGV[2] || 4), Integer(ARGV[3] || 8)
ids = File.binread("#{reference}/ids.bin").unpack('l<*')
want = File.binread("#{reference}/logits.bin").unpack('e*')
native = engine::Native.new(engine::Checkpoint.new(dir), context: ids.size, batch: 32, bits: bits, head_bits: head_bits)
log_sum = ->(x) { m = x.max; m + Math.log(x.sum { |v| Math.exp(v - m) }) }
same = 0
divergence = 0.0
ids.each_with_index do |id, i|
  got = native.eval([id], i).unpack('e*')
  expected = want[i * native.vocab, native.vocab]
  same += 1 if got.index(got.max) == expected.index(expected.max)
  a, b = log_sum.(got), log_sum.(expected)
  divergence += expected.each_index.sum { |j| p = Math.exp(expected[j] - b); p > 1e-12 ? p * ((expected[j] - b) - (got[j] - a)) : 0 }
end
puts format('%d / %d bits: same most likely token at %d of %d, mean KL divergence %.4f', bits, head_bits, same, ids.size, divergence / ids.size)
native.close
