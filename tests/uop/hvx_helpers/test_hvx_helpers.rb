#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/hvx_helpers.rb against the tinygrad fork's DSP renderer:
#   1. each emitter over a grid of inputs equals the fork's output for the same inputs (expected.json.gz, mk_expected.py), and the
#      fixed helpers have the fork's sha256
#   2. kernels the fork generated for PLaMo 3 on the Q8B (kernels.json.gz): the prelude this module assembles for the helpers each
#      kernel defines appears in it verbatim, in the renderer's order
#   3. the helpers compile for Hexagon with clang (qfloat HVX, v68), when it has the target
require "digest"
require "json"
require "open3"
require "set"
require "tmpdir"
require "zlib"
require_relative "../../../scripts/uopgen/targets/hvx_helpers"

HH = UopGen::HVXHelpers
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def gz_json(name) = JSON.parse(Zlib::GzipReader.open(File.join(__dir__, name), &:read))

vt2 = ->(n) { "float#{n}" }
gz_json("expected.json.gz").each do |c|
  got = case c["fn"]
        when "qf_helpers" then HH.qf_helpers(c["widths"], bar_vor: c["bar_vor"])
        when "qf_math_helpers" then HH.qf_math_helpers(c["uses"].transform_keys(&:to_sym), vtype: vt2, bar_vor: c["bar_vor"])
        when "hf_exp2_helpers" then HH.hf_exp2_helpers(c["widths"], qf16: c["qf16"])
        when "cmp_helpers" then HH.cmp_helpers(c["mask"], c["float"])
        when "hvx_chunked" then HH.hvx_chunked(c["n"], %w[a b]) { |a, b| "__f(#{a}, #{b})" }
        when "transpose_helper" then HH.transpose_helper(c["t"], c["n"])
        when "gather_helper" then HH.gather_helper(c["n"], c["rel"], c["name"], c["t"], c["span"])
        when "hmx_wmma_helper" then HH.hmx_wmma_helper(c["name"], c["vt"])
        when "hmx_i8_wmma_helper" then HH.hmx_i8_wmma_helper(c["name"], *c["vts"])
        when "pyfloat" then HH.pyfloat(c["x"])
        when "hmx_acc_helpers" then HH.hmx_acc_helpers(vtcm_kb: c["vtcm_kb"])
        when "fixed"
          c["sha256"].each { |k, sha| check(Digest::SHA256.hexdigest(HH.const_get(k)) == sha, "fixed helper #{k} differs from the fork's") }
          next
        else abort "FAIL: unknown case #{c["fn"]}"
        end
  check(got == c["out"], "#{c["fn"]} #{c.reject { |k, _| k == "out" }.to_json[0, 120]}:\n#{got.inspect[0, 300]}\nvs\n#{c["out"].inspect[0, 300]}")
end

# 2. real kernels: the features each one's helpers show, then the assembled prelude found verbatim in it
def features(src)
  f = {}
  f[:qf_mul] = src.scan(/static inline float\d+ __hvx_mul_f(\d+)\(/).map { |(n)| n.to_i }
  f[:qf_math] = {}
  src.scan(/#define __TG_(EXP2|RECIP|SQRT|LOG2)\(\.\.\.\) _Generic\(\(__VA_ARGS__\), ([^)]*)\)/).each do |op, assoc|
    f[:qf_math][op.downcase.to_sym] = assoc.split(", ").map { |a| a.start_with?("float:") ? 1 : a[/\Afloat(\d+):/, 1].to_i }
  end
  f[:hf_exp2] = src.scan(/static inline __fp16\d+ __tg_exp2_h(\d+)\(/).map { |(n)| n.to_i }
  f[:cmp_mask] = src.scan(/typedef int __hvx_m(\d+) /).map { |(n)| n.to_i }
  f[:cmp_float] = src.scan(/typedef float __hvx_fv(\d+) /).map { |(n)| n.to_i }
  f[:transposes] = src.scan(/static inline void __tr(\d+)_\w+\(([^*]+)\* o,/).map { |n, t| [t, n.to_i] }
  { h2f: :H2F, qacc: :QACC, sf_barrier: :SF_BARRIER, l2box: :L2BOX }.each { |k, c| f[k] = src.include?(HH.const_get(c)) }
  if (kb = [256, 1024, 3072].find { |v| src.include?(HH.hmx_acc_helpers(vtcm_kb: v)) }) # (the kernels were built with HMX_VTCM_KB=3072)
    f[:hmx_acc], f[:hmx_vtcm_kb] = true, kb
  end
  f[:custom] = HH::CUSTOM_HELPERS.keys.select { |pre| src.include?(pre) }
  %w[vtcm-gathered hmx-tile].each { |tag| (m = src.match(%r{/\* #{tag}: ([\d,]+) \*/})) && f[tag == "hmx-tile" ? :hmx_tile : :gathered] = m[1].split(",").map(&:to_i) }
  f
end

kernels = gz_json("kernels.json.gz")
seen = Set.new
kernels.each do |name, src|
  f = features(src)
  pre = HH.prelude(f).join("\n")
  check(!pre.empty? && src.include?(pre), "#{name}: the prelude for #{f.reject { |_, v| v == [] || v == {} || v == false }.keys} is in the kernel")
  seen |= f.select { |_, v| v.is_a?(Array) || v.is_a?(Hash) ? !v.empty? : v }.keys
end
check(%i[qf_mul qf_math hf_exp2 transposes h2f hmx_acc l2box custom].all? { |k| seen.include?(k) }, "the kernels cover #{seen.to_a}")
check(HH.prelude({ qf_mul: [64], qf_math: { exp2: [64] } }).count { |h| h.start_with?("static inline __hvx_f __hvx_mulsf") } == 1,
      "__hvx_mulsf once when both multiply and math helpers are used")
check(HH.prelude({ resident: [[2, 3], [0, -1]] }).last == "/* vtcm-resident: 0=-1,2=3 */", "resident comment")

# 3. compile for Hexagon (v68 qfloat HVX)
clang = ENV["CLANG"] || %w[clang-19 clang-18 clang].find { |c| system("command -v #{c} >/dev/null 2>&1") }
if clang && system(clang, "--target=hexagon-unknown-linux-musl", "-x", "c", "-c", "-o", File::NULL, "/dev/null", err: File::NULL)
  Dir.mktmpdir do |dir|
    types = [16, 64, 100, 128].map { |n| "typedef float float#{n} __attribute__((aligned(#{[n * 4, 128].min}),ext_vector_type(#{n})));" } +
            [64, 128].map { |n| "typedef __fp16 __fp16#{n} __attribute__((aligned(128),ext_vector_type(#{n})));" }
    pre = HH.prelude({ qf_mul: [16, 64, 100], qf_math: { exp2: [1, 16, 128], recip: [64], sqrt: [100], log2: [128] }, hf_exp2: [128],
                       cmp_mask: [32], cmp_float: [64], h2f: true, l2box: true, transposes: [["float32", 32]],
                       gathers: [[64, (0...64).map { |i| 3 * i }, "__tg_gather64_0", "float64", 192]] })
    use = "float128 f(float128 x, float64 y) { return __TG_EXP2(x) + __TG_LOG2(x) + (float128)__builtin_shufflevector(__TG_RECIP(y), y, " \
          "#{(0...128).to_a.join(",")}); }\n"
    src = File.join(dir, "h.c")
    File.write(src, "typedef float float32 __attribute__((aligned(128),ext_vector_type(32)));\n#{types.join("\n")}\n#{pre.join("\n")}\n#{use}")
    out, st = Open3.capture2e(clang, "--target=hexagon-unknown-linux-musl", "-mv68", "-mhvx", "-mhvx-length=128b", "-mhvx-qfloat",
                              "-O2", "-ffreestanding", "-fsyntax-only", src)
    check(st.success?, "the helpers compile for Hexagon v68 with #{clang}:\n#{out[0, 2000]}")
  end
else
  warn "skip: no clang with the Hexagon target"
end

puts "test_hvx_helpers: #{$checks} checks passed"
