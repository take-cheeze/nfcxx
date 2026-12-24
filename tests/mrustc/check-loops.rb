#!/usr/bin/env ruby
# Verify the rewrites against the pinned compiler's MIR, including bailouts.
require "tmpdir"
require "rbconfig"

Dir.chdir(File.expand_path("../..", __dir__))
compiler = ENV.fetch("MRUSTC", "build/mrustc/src/bin/mrustc")
std = ENV.fetch("MRUSTC_STD", "build/mrustc/src/output-1.90.0")
Dir.mktmpdir do |dir|
  out = "#{dir}/prog"
  compile = lambda do |name|
    system({"MRUSTC_TARGET_VER" => "1.90"}, compiler, "tests/mrustc/#{name}.rs", "-o", out,
           "-L", std, "--edition", "2021", "-C", "codegen-type=monomir", "-O", out: File::NULL, exception: true)
    File.read("#{out}.mir")
  end
  mir = compile.call("loop_ops")
  translate = lambda do |text, env = {}, *opts|
    File.write("#{out}.mir", text)
    system(env, RbConfig.ruby, *opts, "scripts/monomir-to-pathb.rb", "#{out}.mir", "#{out}.ir", exception: true)
    File.read("#{out}.ir")
  end
  ir = translate.call(mir)
  fn = ->(text, name) { text[/^\(function "ZRG1cD3bin#{name.length}#{name}0g".*?^\)/m] or abort "missing #{name}" }
  indirect = /\(call unsigned_long %/
  abort "local dispatch" if fn.call(ir, "dispatch").match?(indirect)
  abort "generic consumer was changed" unless fn.call(ir, "apply").match?(indirect)
  clones = ir.scan(/^\(function "ZRclosure_.*?^\)/m)
  abort "expected two private consumers" unless clones.size == 2 && clones.all? { |s| s.include?("(static)") && !s.match?(indirect) }
  abort "missing indexed loads" unless fn.call(ir, "fold").match?(/\(offset \$"var\d+" 7\)/)

  # Only change the MIR passed to the translator. No altered program runs.
  missing = mir.gsub(/@24\+8 = [\w$]+8call_mut0g,/, "")
  fallback = translate.call(missing)
  abort "missing relocation" unless fn.call(fallback, "dispatch").match?(indirect) && !fallback.include?("ZRclosure_")
  [mir.gsub(/(MAKEDST var\d+, )8 usize;/) { "#{$1}7 usize;" },
   mir.gsub(" = 1 usize;", " = 2 usize;")].each do |changed|
    abort "test did not edit MIR" if changed == mir
    original = fn.call(translate.call(changed), "fold")
    abort "unexpected unrolling" unless original.scan("(wmul unsigned_long").size == 1
  end

  slice = compile.call("slice_reduction")
  reduce = fn.call(translate.call(slice), "reduce")
  abort "missing slice guard" unless reduce.include?("(le.u unsigned_long (const unsigned_long 256)")
  abort "missing chunk or tail" unless reduce.scan("(wadd unsigned_long").size == 33
  changed = slice.gsub(" = 1 usize;", " = 2 usize;")
  fallback = fn.call(translate.call(changed), "reduce")
  abort "unrolled non-unit stride" unless fallback.scan("(wadd unsigned_long").size == 1

  ENV["MRUSTC_MONOMIR_VECTORIZE"] = "1"
  masked = compile.call("masked_sum")
  packed = translate.call(masked)
  guard = "(const int 256)"
  abort "missing masked chunk" unless fn.call(packed, "bounded").include?(guard)
  abort "subtotal could overflow" if fn.call(packed, "overflow").include?(guard)
  abort "unstable literal symbols" unless translate.call(masked) == packed
  ENV.delete("MRUSTC_MONOMIR_VECTORIZE")

  push = compile.call("range_push")
  guard = "(le.u unsigned_long (const unsigned_long 32)"
  fill = fn.call(translate.call(push), "fill")
  abort "missing capacity or range guard" unless fill.scan(guard).size == 2
  changed = push.sub(/("unchecked_add"<u64,>\(var\d+, )1 u64/) { "#{$1}2 u64" }
  abort "batched non-unit push" if fn.call(translate.call(changed), "fill").include?(guard)

  bytes = translate.call(compile.call("known_bytes"))
  # Six multiplications by -59 modulo 2^64, starting with the third byte.
  combined = "(const unsigned_long #{(-59).pow(6, 1 << 64)})"
  abort "missing reassociation" unless fn.call(bytes, "bounded").include?(combined)
  abort "unproven high bytes" if fn.call(bytes, "full").include?(combined)

  hash = compile.call("bench/hash")
  entry = hash[/^fn ZRG1cD3bin4main0g\(.*?^\}/m] or abort "missing hash main"
  %w[4find1g 7reserve1g].each do |method|
    abort "missing inlined lookup #{method}" unless entry.match?(/^\t\tCALL .*8RawTable.*#{method}/)
  end

  # Check the full translated module, including declarations from functions
  # that could introduce new arrays or literal data.
  speed = compile.call("speed")
  File.write("#{dir}/mir-context", "test")
  log = "#{dir}/hits"
  cached = lambda do |text, vectorize, reuse|
    env = {"NFCXX_CACHE" => dir, "NFCXX_CACHE_LOG" => log, "MRUSTC_MONOMIR_VECTORIZE" => vectorize}
    File.write(log, "")
    actual = translate.call(text, env, "-r./scripts/monomir-function-cache.rb")
    hits = File.read(log).match(/mrustc-lowered hits=(\d+) misses=(\d+)/) or abort "missing translation statistics"
    abort "unexpected translation reuse" unless hits[1].to_i.positive? == reuse && hits[2].to_i.positive?
    abort "cached translation differs" unless translate.call(text, env) == actual
    actual
  end
  original = cached.call(speed, "1", false)
  changed = speed.sub("<< +13 i32", "<< +12 i32")
  abort "unchanged shift" if cached.call(changed, "1", true) == original
  cached.call(speed, "0", false)
  # mrustc may repeat a layout later in the dump. Change every copy. The functions that cannot reach the type are kept.
  layout = speed[/^type [^\n]+ \{\n\tSIZE 8, ALIGN 8;/] or abort "missing layout"
  cached.call(speed.gsub(layout, layout.sub("SIZE 8", "SIZE 16")), "1", true)

  packet = fn.call(translate.call(compile.call("word_clear")), "packet")
  abort "word-sized enum tag used zero-fill" if packet.include?("(zero-fill 8 ")

  fmt = compile.call("bench/format")
  closure = "3fmtH15closureformat_00g3cE9core0_0_03ops8function6FnOnce1gT09call_once0g"
  main = fn.call(translate.call(fmt), "main")
  abort "missing direct format call" unless main.include?(closure)
  abort "lost literal path" unless main.include?("11map_or_else")
  changed = fmt.sub(/(CALL var2 = [^ ]+#{closure}.* goto 2 else )6/) { "#{$1}3" }
  abort "unexpected format specialization" if fn.call(translate.call(changed), "main").include?(closure)
end
puts "ok   closure dispatch, byte loops, slice sums, lookup inlining and formatting"
