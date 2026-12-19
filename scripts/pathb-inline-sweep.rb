#!/usr/bin/env ruby
# frozen_string_literal: true
# Headroom of the Path B inliner's caps (docs/notes/pathb-inline-headroom.md): each IR file of a corpus goes through
# scripts/pathb-ir-opt.rb with a set of inlining settings, then the SSA route (scripts/pathb-ssa-build, QBE) and the assembler;
# the size of the code (the .text of the object), the functions the SSA route could not emit, and the time of each stage are recorded.
#
#   ruby scripts/pathb-inline-sweep.rb [--min-bytes=N] [--jobs=N] [--out=FILE.json] [--configs=NAME,NAME] [FILE.ir ...]
#
# With no files: tests/pathb-ir/*.ir over --min-bytes (default 8000). Needs build/qbe/qbe (scripts/setup-qbe.sh) and cc. The summary
# compares every setting with the default (the flags pathb-cc passes) on the code size of the units that emit the same functions.
require "json"
require "open3"
require "optparse"
require "tmpdir"
require "fileutils"

ROOT = File.expand_path("..", __dir__)
BASE = %w[--prune-unused --strip-leaf-eh --scope-facts --max-caller=30000 --shrink-eh-frames].freeze
# name => the inlining flags (the defaults of pathb-ir-opt.rb are --max-callee=150 --max-growth=2.0 --tiers=16,40 --max-tiny=16 --max-depth=4)
CONFIGS = {
  "none" => nil,
  "default" => [],
  "policy_never" => %w[--inline-policy=never], "policy_always" => %w[--inline-policy=always],   # the per-call hook (--inline-policy)
  "callee20" => %w[--max-callee=20], "callee40" => %w[--max-callee=40], "callee80" => %w[--max-callee=80],
  "callee300" => %w[--max-callee=300], "callee600" => %w[--max-callee=600], "callee1500" => %w[--max-callee=1500],
  "growth1.2" => %w[--max-growth=1.2], "growth1.5" => %w[--max-growth=1.5], "growth3" => %w[--max-growth=3],
  "growth5" => %w[--max-growth=5], "growth_off" => %w[--max-growth=0],
  "tiny0" => %w[--max-tiny=0], "tiny8" => %w[--max-tiny=8], "tiny32" => %w[--max-tiny=32], "tiny64" => %w[--max-tiny=64],
  "tiers_none" => %w[--tiers=], "tiers8_24" => %w[--tiers=8,24], "tiers32_80" => %w[--tiers=32,80],
  "depth1" => %w[--max-depth=1], "depth2" => %w[--max-depth=2], "depth3" => %w[--max-depth=3], "depth6" => %w[--max-depth=6],
  "nodes_cost" => %w[--cost=nodes],
  "callee80_growth1.5" => %w[--max-callee=80 --max-growth=1.5], "callee300_growth4" => %w[--max-callee=300 --max-growth=4],
  "callee40_growth1.2" => %w[--max-callee=40 --max-growth=1.2], "callee300_growth_off" => %w[--max-callee=300 --max-growth=0],
  "tiny32_growth1.5" => %w[--max-tiny=32 --max-growth=1.5], "tiny64_growth1.2" => %w[--max-tiny=64 --max-growth=1.2]
}.freeze

def timed
  t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  r = yield
  [r, Process.clock_gettime(Process::CLOCK_MONOTONIC) - t]
end

# .text bytes of an assembled object, via `size`
def text_bytes(obj)
  out, = Open3.capture2("size", "-A", obj)
  out[/^\.text\s+(\d+)/, 1].to_i
end

def run_one(file, name, flags, dir)
  tag = "#{File.basename(file, ".ir")}.#{name}"
  opt = File.join(dir, "#{tag}.ir")
  args = flags ? BASE + ["--inline", "--report"] + flags : []   # "none": the raw IR, which pathb-cc falls back to when the SSA route refuses a unit
  r = { file: File.basename(file), config: name }
  if flags.nil?   # the raw IR: no pass runs
    FileUtils.cp(file, opt)
    r.merge!(opt_ok: true, ir_bytes: File.size(file), t_opt: 0.0)
  else
    _, t_opt = timed do
      out, err, st = Open3.capture3("ruby", File.join(ROOT, "scripts/pathb-ir-opt.rb"), *args, file)
      File.binwrite(opt, out)
      r[:opt_ok] = st.success?
      r[:inlined] = err[/inlined (\d+)/, 1]&.to_i
      r[:refused_growth] = err[/refused (\d+) call\(s\): module over --max-growth/, 1].to_i
      r[:ir_bytes] = out.bytesize
    end
    r[:t_opt] = t_opt
  end
  return r.merge(emitted: nil) unless r[:opt_ok]
  s = File.join(dir, "#{tag}.s")
  (_, err, st), t_ssa = timed { Open3.capture3(File.join(ROOT, "scripts/pathb-ssa-build"), "--qbe=#{ROOT}/build/qbe/qbe", "-o", s, opt) }
  r[:t_ssa] = t_ssa
  r[:ssa_ok] = st.success?   # status 3: some functions not emitted, which pathb-cc takes as a refusal (it emits the raw IR instead)
  r[:not_emitted] = err.lines.count { |l| l.include?("not emitted:") }
  return r unless [0, 3].include?(st.exitstatus) && File.exist?(s)
  obj = File.join(dir, "#{tag}.o")
  _, e, st = Open3.capture3(ENV.fetch("CC", "cc"), "-c", "-x", "assembler", s, "-o", obj)
  r[:as_ok] = st.success?
  r[:functions] = File.read(s).scan(/\.type\s+\S+,\s*@function/).size
  r[:text] = text_bytes(obj) if st.success?
  File.delete(obj) rescue nil
  r
ensure
  [opt, s].compact.each { |f| File.delete(f) rescue nil }
end

o = { min: 8000, jobs: 4, out: nil, configs: nil, report: nil }
OptionParser.new do |p|
  p.on("--min-bytes=N", Integer) { |v| o[:min] = v }
  p.on("--jobs=N", Integer) { |v| o[:jobs] = v }
  p.on("--out=FILE") { |v| o[:out] = v }
  p.on("--configs=A,B", Array) { |v| o[:configs] = v }
  p.on("--report=FILE.json", "summarize a sweep instead of running one") { |v| o[:report] = v }
end.parse!(ARGV)
if o[:report]
  rows = JSON.parse(File.read(o[:report]), symbolize_names: true)
  by = rows.group_by { |r| r[:file] }
  eff = lambda do |r|   # what pathb-cc would emit: the setting's code when the SSA route accepts it, else the raw IR's
    raw = by[r[:file]].find { |x| x[:config] == "none" }
    r[:ssa_ok] && r[:text] ? r[:text] : raw[:text]
  end
  units = by.keys.sort
  names = rows.map { |r| r[:config] }.uniq
  puts "units: #{units.size}; settings: #{names.size}"
  fell = units.count { |u| (r = by[u].find { |x| x[:config] == "default" }) && !r[:ssa_ok] }
  puts "units on which the default inlining is refused by the SSA route (pathb-cc then emits the raw IR): #{fell} of #{units.size}"
  raw_total = units.sum { |u| by[u].find { |x| x[:config] == "none" }[:text] }
  def_total = units.sum { |u| eff.(by[u].find { |x| x[:config] == "default" }) }
  printf("raw IR text: %d bytes; default settings (effective): %d bytes (%.1f%% of raw)\n\n", raw_total, def_total, 100.0 * def_total / raw_total)
  printf("%-24s %10s %8s %8s %9s %9s %s\n", "setting", "text", "vs def", "refused", "t_opt s", "t_ssa s", "units better/worse than default")
  names.each do |n|
    rs = units.map { |u| by[u].find { |x| x[:config] == n } }
    tot = rs.sum { |r| eff.(r) }
    dflt = units.map { |u| eff.(by[u].find { |x| x[:config] == "default" }) }
    better = rs.each_with_index.count { |r, i| eff.(r) < dflt[i] }
    worse = rs.each_with_index.count { |r, i| eff.(r) > dflt[i] }
    printf("%-24s %10d %7.2f%% %8d %9.1f %9.1f %d / %d\n", n, tot, 100.0 * tot / def_total, rs.count { |r| !r[:ssa_ok] }, rs.sum { |r| r[:t_opt] || 0 }, rs.sum { |r| r[:t_ssa] || 0 }, better, worse)
  end
  best = units.sum { |u| names.map { |n| eff.(by[u].find { |x| x[:config] == n }) }.min }
  printf("\nper-unit best setting (an oracle over these settings): %d bytes = %.2f%% of the default\n", best, 100.0 * best / def_total)
  exit 0
end
files = ARGV.empty? ? Dir[File.join(ROOT, "tests/pathb-ir/*.ir")].select { |f| File.size(f) >= o[:min] }.sort : ARGV
configs = o[:configs] ? CONFIGS.select { |k, _| o[:configs].include?(k) } : CONFIGS
abort "pathb-inline-sweep: no build/qbe/qbe (scripts/setup-qbe.sh)" unless File.executable?(File.join(ROOT, "build/qbe/qbe"))
work = files.product(configs.keys)
results = []
mutex = Mutex.new
Dir.mktmpdir("inlsweep") do |dir|
  queue = work.sort_by { |f, _| -File.size(f) }
  threads = Array.new(o[:jobs]) do
    Thread.new do
      loop do
        f, c = mutex.synchronize { queue.shift }
        break unless f
        r = run_one(f, c, configs[c], dir)
        mutex.synchronize { results << r; warn "#{results.size}/#{work.size} #{r[:file]} #{c}: text=#{r[:text].inspect}" if (results.size % 25).zero? }
      end
    end
  end
  threads.each(&:join)
end
File.write(o[:out], JSON.pretty_generate(results)) if o[:out]
puts JSON.generate(results) unless o[:out]
