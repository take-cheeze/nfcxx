# The speed of the engine alone: prefill, and decoding with the choice of each token.
# usage: [NFCXX_VK_PROFILE=1] ruby -I tools/citri-nfcxx/lib tools/citri-nfcxx/bench.rb CHECKPOINT [BITS [PROMPT [TOKENS]]]
require 'citri/launcher'
engine = Citri::Launcher.load_engine('Qwen3/NFCXX')
abort 'usage: bench.rb CHECKPOINT [BITS [PROMPT [TOKENS]]]' if ARGV.empty?
dir, bits, prompt, tokens = ARGV[0], *[4, 512, 64].each_with_index.map { |d, i| Integer(ARGV[i + 1] || d) }
now = -> { Process.clock_gettime(Process::CLOCK_MONOTONIC) }
rate = ->(what, n, s) { puts format('%-28s %8.1f tokens/s  (%.2f ms a token)', what, n / s, s * 1000 / n) }
start = now.()
[32, 128].each do |batch|
  native = engine::Native.new(engine::Checkpoint.new(dir), context: prompt + tokens, batch: batch, bits: bits, head_bits: 8)
  puts format('loaded in %.1f s', now.() - start) if batch == 32
  random = Random.new(1)
  ids = Array.new(prompt) { random.rand(native.vocab) }
  native.eval(ids.first(batch + 1), 0)   # makes the pipelines
  native.eval([1], 0)
  logits = nil
  start = now.()
  ids.each_slice(batch).with_index { |slice, i| logits = native.eval(slice, i * batch, logits: i * batch + slice.size == prompt) }
  rate.("prefill #{prompt}, batch #{batch}", prompt, now.() - start)
  next if batch > 32
  sampling = engine::Sampling.new
  start = now.()
  choice = 0.0
  tokens.times do |i|
    at = now.()
    id = sampling.sample(logits, random)
    choice += now.() - at
    logits = native.eval([id], prompt + i)
  end
  rate.("decode #{tokens}", tokens, now.() - start)
  puts format('  of which the choice of the token: %.2f ms', choice * 1000 / tokens)
ensure
  native&.close
end
