#!/usr/bin/env ruby
# frozen_string_literal: true
# Reproducible Discourse closed-world benchmark & static-resolution harness.
#
# Compares mrbbc builds (default pathb-cg, the same with the lowering's static paths off, as the Discourse world is built,
# or GCC-free nfcc Path B + nfld) against CRuby (plain, --yjit, --zjit when available)
# on three pinned Discourse workloads:
#   - discourse_app:        150k Wizard::Field + Choice + DiscourseEvent + ConfigurableUrls
#   - onpdiff:               30k 120-word Wu-Manber-Myers O(NP) post diffs (lib/onpdiff.rb)
#   - production_cache_key: 400k AnonymousCache#build_cache_key calls (overlay 0002)
#
# Usage:
#   bundle exec ruby scripts/discourse-bench.rb
#   bundle exec ruby scripts/discourse-bench.rb --only=discourse_app,onpdiff --modes=default,dynamic,world
#   bundle exec ruby scripts/discourse-bench.rb --modes=default,nfcc --ruby=build/ruby-4.1/bin/ruby --runs=3
#   bundle exec ruby scripts/discourse-bench.rb --stats-only

require 'fileutils'
require 'open3'
require 'optparse'
require 'rbconfig'
require 'tmpdir'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'

ROOT = File.expand_path('..', __dir__)
FIXTURES = File.join(ROOT, 'tests/mrbbc/discourse')
UPSTREAM = File.join(FIXTURES, 'upstream')

opts = {
  only: %w[discourse_app onpdiff production_cache_key],
  modes: %w[default],
  runs: 3,
  ruby: nil,
  stats: true,
  stats_only: false,
}

OptionParser.new do |o|
  o.banner = 'Usage: bundle exec ruby scripts/discourse-bench.rb [options]'
  o.on('--only=LIST', 'Comma-separated workloads: discourse_app,onpdiff,production_cache_key') { |v| opts[:only] = v.split(',') }
  o.on('--modes=LIST', 'Comma-separated mrbbc modes: default,dynamic,world,nfcc') { |v| opts[:modes] = v.split(',') }
  o.on('--runs=N', Integer, 'Timing repetitions per config (best-of-N, default 3)') { |v| opts[:runs] = v }
  o.on('--ruby=PATH', 'CRuby executable for reference comparison (auto-detects build/ruby-4.1/bin/ruby or current ruby)') { |v| opts[:ruby] = v }
  o.on('--no-stats', 'Skip static vs dynamic method resolution counts') { opts[:stats] = false }
  o.on('--stats-only', 'Only print static vs dynamic method resolution counts') { opts[:stats_only] = true }
end.parse!

# (not realtime: benchmark is no default gem from Ruby 4.0, and the Gemfile does not have it)
def realtime
  t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  yield
  Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0
end

def resolve_ruby(explicit)
  return explicit if explicit && File.executable?(explicit)
  r41 = File.join(ROOT, 'build/ruby-4.1/bin/ruby')
  return r41 if File.executable?(r41)
  RbConfig.ruby
end

def unbundled_capture(*cmd)
  env = { 'RUBYOPT' => nil, 'BUNDLE_GEMFILE' => nil, 'BUNDLE_BIN_PATH' => nil, 'BUNDLER_SETUP' => nil }
  out, err, st = Open3.capture3(env, *cmd)
  raise "#{cmd.join(' ')} failed (#{st.exitstatus}): #{err}" unless st.success?
  out
end

def ruby_supports_flag?(ruby_bin, flag)
  env = { 'RUBYOPT' => nil, 'BUNDLE_GEMFILE' => nil, 'BUNDLE_BIN_PATH' => nil, 'BUNDLER_SETUP' => nil }
  _out, _err, st = Open3.capture3(env, ruby_bin, '--disable-gems', flag, '-e', '1')
  st.success?
end

DYNAMIC_FLAGS = %w[--no-direct-static-sends --no-recv-guards --no-top-direct --no-type-flow --no-static-const
                   --no-closed-consts --no-inline-calls].freeze

WORLD_FLAGS = %w[--sym-names --compact --source-positions --no-static-mixins --no-const-final --no-static-const
                 --no-closed-consts].freeze
WORLD_ENV = { 'MRBBC_LOWER_UNKNOWN_SENDS' => '1', 'MRBBC_LOWER_LENIENT' => '1', 'MRBBC_CLOSED_REQUIRES' => '1' }.freeze

# A script that runs the lowerer with more flags (and environment): the build takes the lowerer's path, not its flags.
def lower_wrapper(mode, flags, env = {})
  path = File.join(Dir.tmpdir, "mrbbc-lower-#{mode}-#{Process.pid}.sh")
  File.write(path, "#!/bin/sh\n#{env.map { |k, v| "#{k}=#{v} " }.join}exec #{File.join(ROOT, 'build/mrbbc/mrbbc_lower')} \"$@\" #{flags.join(' ')}\n")
  File.chmod(0o755, path)
  at_exit { File.delete(path) if File.exist?(path) }
  path
end

def mode_env(mode)
  case mode
  when 'default'
    [{}, '']
  when 'nfcc'
    [
      {
        'NFCXX_BACKEND' => 'pathb',
        'NFCXX_PATHB_FALLBACK' => 'none',
        'CC' => File.join(ROOT, 'scripts/nfcc.rb'),
      },
      "-B#{File.join(ROOT, 'scripts/nfld-bin')}",
    ]
  when 'dynamic'
    # The default build with the lowering's static paths off: every send, constant and call through the runtime, as most
    # of them are in the pinned Discourse world, where few names have one definition and const_missing is defined.
    [{ 'BC2CPP_MRBBC_LOWER' => lower_wrapper(mode, DYNAMIC_FLAGS) }, '']
  when 'world'
    # The lowering and the runtime as the whole pinned Discourse world is built (compact code, source positions, no
    # static constants or mixins): what one of these workloads costs once it is a part of that world.
    [{ 'BC2CPP_MRBBC_LOWER' => lower_wrapper(mode, WORLD_FLAGS, WORLD_ENV) }, '-DMRBBC_SOURCE_POSITIONS=1 -DMRBBC_GC_CONSERVATIVE=1']
  else
    raise ArgumentError, "unknown mode: #{mode} (expected default, dynamic, world, or nfcc; the host route through a C compiler is gone)"
  end
end

def with_env(overrides)
  prev = {}
  overrides.each { |k, v| prev[k] = ENV[k]; ENV[k] = v }
  yield
ensure
  prev.each { |k, v| ENV[k] = v }
end

def app_sources
  [
    File.join(FIXTURES, 'active_support_prelude.rb'),
    File.join(FIXTURES, 'app_fixtures.rb'),
    File.join(UPSTREAM, 'wizard/field.rb'),
    File.join(UPSTREAM, 'navigation_destination.rb'),
    File.join(UPSTREAM, 'discourse_event.rb'),
    File.join(UPSTREAM, 'configurable_urls.rb'),
  ]
end

def build_production_sources(dir)
  pristine = File.join(ROOT, 'tests/mrbbc/overlay/fixtures/anonymous_cache.rb')
  patch = File.join(ROOT, 'worlds/discourse/overlay/0002-anonymous-cache-key-static.patch')
  patched = File.join(dir, 'anonymous_cache.rb')
  FileUtils.cp(pristine, patched)
  out, err, st = Open3.capture3('patch', '-s', patched, patch)
  raise "patch failed: #{out}#{err}" unless st.success?
  [File.join(FIXTURES, 'production/key_helper.rb'), patched]
end

def workloads(dir)
  bench_app = File.join(dir, 'bench_app.rb')
  File.write(bench_app, <<~RUBY)
    SiteSetting.set(:faq_url, "")
    class Host
      include ConfigurableUrls
    end
    host = Host.new
    events = 0
    DiscourseEvent.on(:test_ev) { |a, b| events += a + b }
    n = 0
    150_000.times do |i|
      f = Wizard::Field.new(id: "f", type: "text", required: true, value: "v", label: "L")
      f.add_choice("a", label: "A", data: { k: 1 })
      f.add_choice("b", label: "B")
      DiscourseEvent.trigger(:test_ev, i & 7, 1)
      n += f.choices.size + host.faq_path.bytesize
    end
    puts "\#{n}:\#{events}"
  RUBY

  bench_diff = File.join(dir, 'bench_diff.rb')
  File.write(bench_diff, <<~RUBY)
    a = (0...120).map { |i| "word_\#{i}" }
    b = a.dup
    b[10] = "changed_10"
    b[45] = "changed_45"
    b.delete_at(70)
    b.insert(95, "inserted_95")
    total = 0
    30_000.times { total += ONPDiff.new(a, b).diff.size }
    puts total
  RUBY

  prod_sources = build_production_sources(dir)
  bench_prod = File.join(dir, 'bench_prod.rb')
  File.write(bench_prod, <<~RUBY)
    h1 = ProductionKeyHelper.new([false, false, false, false, false, "1,2", "gzip", "en", false, "none", "0", "0"])
    h2 = ProductionKeyHelper.new([true, true, true, true, true, "1,2,3", "br", "fr", true, "dark", "4", "5"])
    total = 0
    200_000.times do
      total += Middleware::AnonymousCache.build_cache_key(h1).bytesize +
               Middleware::AnonymousCache.build_cache_key(h2).bytesize
    end
    puts total
  RUBY

  {
    'discourse_app' => { sources: app_sources, entry: bench_app, label: 'discourse_app (150k)' },
    'onpdiff' => { sources: [File.join(UPSTREAM, 'onpdiff.rb')], entry: bench_diff, label: 'onpdiff (30k)' },
    'production_cache_key' => { sources: prod_sources, entry: bench_prod, label: 'production_cache_key (400k)' },
  }
end

def print_static_stats(selected_workloads, dir)
  lower = ScriptWorldMrbbcBuild.ensure_lower
  mrbc = [RbConfig.ruby, File.join(ROOT, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb'), '--mruby41']
  puts '=== Static vs Dynamic Method Resolution ==='
  puts format('%-28s %7s %8s %7s  %s', 'Workload', 'Direct', 'Verified', 'Dynamic', 'Static Share')
  selected_workloads.each do |name, spec|
    src = File.join(dir, "stat_#{name}.rb")
    mrb = File.join(dir, "stat_#{name}.mrb")
    File.write(src, (spec[:sources] + [spec[:entry]]).map { |f| File.read(f) }.join("\n"))
    _o, e, st = Open3.capture3(*mrbc, '-o', mrb, src)
    raise "mrbc failed for #{name}: #{e}" unless st.success?
    ir, err, st = Open3.capture3(lower, mrb)
    raise "lower failed for #{name}: #{err}" unless st.success?
    direct = err[/direct_static_sends:\s*(\d+)/, 1].to_i
    verified = err[/verified_direct:\s*(\d+)/, 1].to_i
    find_ic = ir.scan(/&"mrbbc_find_ic(?:_i)?"/).size
    find_ic_self = ir.scan(/&"mrbbc_find_ic_self(?:_i)?"/).size
    find_init = ir.scan(/&"mrbbc_find_init"/).size
    other = ir.scan(/&"mrbbc_(?:find(?:_send|_any)?|send_ic)(?:_i)?"/).size
    dyn = find_ic + find_ic_self + find_init + other
    tot = direct + verified + dyn
    pct = tot > 0 ? (direct + verified) * 100.0 / tot : 100.0
    puts format('%-28s %7d %8d %7d  %5.1f%%  (ic=%d self=%d init=%d other=%d)',
                spec[:label], direct, verified, dyn, pct, find_ic, find_ic_self, find_init, other)
  end
  puts
end

Dir.mktmpdir('discourse-bench-') do |dir|
  all = workloads(dir)
  selected = opts[:only].each_with_object({}) do |k, h|
    raise ArgumentError, "unknown workload: #{k}" unless all.key?(k)
    h[k] = all[k]
  end

  print_static_stats(selected, dir) if opts[:stats] || opts[:stats_only]
  exit 0 if opts[:stats_only]

  ruby_bin = resolve_ruby(opts[:ruby])
  ruby_ver = unbundled_capture(ruby_bin, '--disable-gems', '-v').strip
  has_yjit = ruby_supports_flag?(ruby_bin, '--yjit')
  has_zjit = ruby_supports_flag?(ruby_bin, '--zjit')
  puts "Reference CRuby: #{ruby_ver} (yjit=#{has_yjit}, zjit=#{has_zjit})"
  puts "mrbbc modes:     #{opts[:modes].join(', ')} (best of #{opts[:runs]} runs)"
  puts

  selected.each do |name, spec|
    req_flags = spec[:sources].map { |s| "-r#{s}" }
    ref_out = nil
    t_cruby = (1..opts[:runs]).map do
      realtime { ref_out = unbundled_capture(ruby_bin, '--disable-gems', *req_flags, spec[:entry]).strip }
    end.min
    t_yjit = has_yjit ? (1..opts[:runs]).map { realtime { unbundled_capture(ruby_bin, '--disable-gems', '--yjit', *req_flags, spec[:entry]) } }.min : nil
    t_zjit = has_zjit ? (1..opts[:runs]).map { realtime { unbundled_capture(ruby_bin, '--disable-gems', '--zjit', *req_flags, spec[:entry]) } }.min : nil

    puts "=== #{spec[:label]} (out=#{ref_out}) ==="
    opts[:modes].each do |mode|
      env_map, rt_cf = mode_env(mode)
      exe = nil
      t_build = with_env(env_map) do
        realtime do
          exe = ScriptWorldMrbbcBuild.build(
            sources: spec[:sources] + [spec[:entry]],
            output: File.join(dir, "#{name}_#{mode.gsub(/\W+/, '_')}"),
            value: '8',
            rt_cflags: rt_cf,
          )
        end
      end
      got_out = nil
      t_run = (1..opts[:runs]).map do
        realtime do
          out, err, st = Open3.capture3(exe)
          raise "#{name} (#{mode}) exited #{st.exitstatus || "sig #{st.termsig}"}: #{err}" unless st.success?
          got_out = out.strip
        end
      end.min
      raise "#{name} (#{mode}) output mismatch: got #{got_out.inspect}, want #{ref_out.inspect}" unless got_out == ref_out

      ratios = [format('vs cruby=%.2fx', t_cruby / t_run)]
      ratios << format('vs yjit=%.2fx', t_yjit / t_run) if t_yjit
      ratios << format('vs zjit=%.2fx', t_zjit / t_run) if t_zjit
      puts format('  mrbbc [%-9s]: run=%6.3fs  build=%5.2fs  (%s)', mode, t_run, t_build, ratios.join(', '))
    end
    puts format('  CRuby plain      : run=%6.3fs', t_cruby)
    puts format('  CRuby + YJIT     : run=%6.3fs', t_yjit) if t_yjit
    puts format('  CRuby + ZJIT     : run=%6.3fs', t_zjit) if t_zjit
    puts
  end
end
