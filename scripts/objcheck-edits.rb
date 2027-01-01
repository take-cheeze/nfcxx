# frozen_string_literal: true

# Scripted random edits of a C++ program; after each one the cached or incremental build is compared with a clean build by
# scripts/objcheck.rb (docs/notes/cxx-driver.md). The caches stay warm across the edits, and some edits go back to an
# earlier program, so both misses and hits are compared.
#
#   ruby scripts/objcheck-edits.rb [--target=LIST] [--steps=N] [--seed=N] [--dir=DIR]
#
# Targets: cache (nfcxx --cache, Path B), cache-gcc (nfcxx --cache, gcc back end), fncache (pathb-function-cache.rb),
# objcache (pathb-object-cache.rb with the function cache, as the Rust route runs them), pch (-include of a precompiled
# header against the header as text). Exit 1 when a comparison differs; the sources of that step are kept under DIR.
require "fileutils"
require "open3"
require "optparse"
require "tmpdir"
require_relative "objcheck"

class Program
  TYPES = %w[int long float double char short].freeze

  attr_accessor :state

  def initialize(rng)
    @rng = rng
    @state = { funcs: [], globals: [], fields: [%w[int a], %w[int b]], header_k: 3, next: 0 }
    4.times { add_global }
    6.times { add_func }
    add_func(big: true)
    add_func(big: true)
    add_func(big: true, pure: true)
    add_func(big: true, pure: true)
  end

  def pick(list) = list[@rng.rand(list.size)]
  def fresh = (@state[:next] += 1)

  def add_global
    @state[:globals] << { id: fresh, type: pick(%w[int long]), linkage: pick(["", "static ", "static thread_local "]),
                          const: @rng.rand(4).zero?, value: @rng.rand(100) }
  end

  # PURE operations name nothing that the module defines, so the object cache can split their function into its own object
  PURE = %i[arith shift_only loop switch flt ret].freeze
  ANY = %i[mul shift loop str flt global call switch table local field byval ret throwing].freeze

  def op(pure: false) = { kind: pick(pure ? PURE : ANY), k: @rng.rand(1...50), ref: @rng.rand(1000) }

  def add_func(big: false, pure: false)
    @state[:funcs] << { id: fresh, linkage: pure ? "" : pick(["", "", "static ", "inline "]),
                        ops: Array.new(big ? 40 : @rng.rand(1...5)) { op(pure: pure) }, big: big, pure: pure }
  end

  MUTATIONS = %i[const const op_add op_del func_add func_del reorder linkage gtype gvalue gconst glink global_add
                 field_type field_add field_swap header_k big].freeze

  def mutate
    s = @state
    kind = pick(MUTATIONS)
    f = pick(s[:funcs])
    g = pick(s[:globals])
    case kind
    when :const then pick(f[:ops])[:k] += @rng.rand(1...9)
    when :op_add then f[:ops].insert(@rng.rand(f[:ops].size + 1), op(pure: f[:pure]))
    when :op_del then f[:ops].delete_at(@rng.rand(f[:ops].size)) if f[:ops].size > 1
    when :func_add then add_func(big: @rng.rand(4).zero?)
    when :func_del then s[:funcs].delete(f) if s[:funcs].size > 3
    when :reorder then s[:funcs].shuffle!(random: @rng)
    when :linkage then f[:linkage] = pick(["", "static ", "inline "]) unless f[:pure]
    when :gtype then g[:type] = g[:type] == "int" ? "long" : "int"
    when :gvalue then g[:value] += 1
    when :gconst then g[:const] = !g[:const]
    when :glink then g[:linkage] = pick(["", "static ", "static thread_local "])
    when :global_add then add_global
    when :field_type then pick(s[:fields])[0] = pick(TYPES)
    when :field_add then s[:fields] << [pick(TYPES), "m#{fresh}"]
    when :field_swap then s[:fields].shuffle!(random: @rng)
    when :header_k then s[:header_k] += 1
    when :big then f[:big] = true; 30.times { f[:ops] << op(pure: f[:pure]) }
    end
    kind
  end

  def header
    s = @state
    <<~CPP
      #pragma once
      #include <cstdio>
      #include <cstring>
      struct S { #{s[:fields].map { |t, n| "#{t} #{n};" }.join(' ')} };
      template <class T> T tmpl(T x) { T r = 0; for (int i = 0; i < 4; i++) r += x * i + #{s[:header_k]}; return r; }
      inline int hdr(int x) { static int n; return x * #{s[:header_k]} + ++n; }
      struct Base { virtual int v(int x) { return x + #{s[:header_k]}; } virtual ~Base() {} };
      __attribute__((noinline)) inline int byval(S s) { return (int)(s.a + s.b * 3 + sizeof(S)); }
      inline S mk(int x) { S s = S(); s.a = x; s.b = x + 1; return s; }
    CPP
  end

  def statement(o, f, i)
    s = @state
    k = o[:k]
    g = s[:globals][o[:ref] % s[:globals].size]
    earlier = s[:funcs].take_while { |x| !x.equal?(f) }
    case o[:kind]
    when :mul then "r += x * #{k} + tmpl<int>(x);"
    when :arith then "r = r * #{k | 1} + x * #{k}; r -= r / #{k + 1};"
    when :shift_only then "r ^= r << #{k % 13}; r += x >> #{k % 5};"
    when :shift then "r ^= r << #{k % 13}; r += tmpl<long>(x + #{k});"
    when :loop then "for (int i = 0; i < x % #{k + 3}; i++) r += i * i + #{k};"
    when :str then "r += strlen(x > #{k} ? \"long string #{k}\" : \"s#{k}\"); printf(\"%d#{i % 3}\\n\", r);"
    when :flt then "r += (int)(x * #{k}.5 + (float)r * 0.#{k}f);"
    when :global then "r += g#{g[:id]}; #{g[:const] ? '' : "g#{g[:id]} += #{k};"}"
    when :call then earlier.empty? ? "r += hdr(r);" : "r += f#{earlier[o[:ref] % earlier.size][:id]}(r % #{k});"
    when :switch then "switch (x % 8) { case 0: r += #{k}; break; case 1: r -= 3; break; case 2: r *= #{k}; break; " \
                      "case 3: r ^= 77; break; case 4: r += 11; break; case 5: r <<= 1; break; default: r++; }"
    when :table then "{ static const int t[] = {1, 2, #{k}, #{k * 7}, 5}; r += t[(unsigned)x % 5]; }"
    when :local then "{ static int n#{i}; r += ++n#{i} * #{k}; }"
    when :field then "{ S s = mk(r); s.#{s[:fields][o[:ref] % s[:fields].size][1]} += #{k}; r += (int)s.a + (int)sizeof s; }"
    when :byval then "r += byval(mk(r + #{k}));"
    when :ret then "if (r == #{k * 1000 + 1}) return r;"
    when :throwing then "try { if (x == #{k}) throw r; } catch (int e) { r += e + #{k}; }"
    end
  end

  def source
    s = @state
    out = +"#include \"p.h\"\n"
    s[:globals].each do |g|
      out << "#{g[:linkage]}#{'const ' if g[:const]}#{g[:type]} g#{g[:id]} = #{g[:value]};\n"
    end
    s[:funcs].each do |f|
      out << "#{f[:linkage]}int f#{f[:id]}(int x) {\n  int r = x;\n"
      f[:ops].each_with_index { |o, i| out << "  #{statement(o, f, i)}\n" }
      out << "  return r;\n}\n"
    end
    out << "int main() {\n  int r = 0; Base b;\n"
    s[:funcs].each { |f| out << "  r += f#{f[:id]}(r % 100 + 3);\n" }
    out << "  r += b.v(r);\n  printf(\"%d\\n\", r);\n  return 0;\n}\n"
  end
end

class Runner
  ROOT = File.expand_path("..", __dir__)
  NFCXX = File.join(ROOT, "nfcxx")
  Failed = Class.new(StandardError)

  attr_reader :counts

  def initialize(dir, targets)
    @dir = dir
    @targets = targets
    @counts = Hash.new(0)
    @times = Hash.new(0.0)
  end

  def timed(what)
    t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    yield
  ensure
    @times[what] += Process.clock_gettime(Process::CLOCK_MONOTONIC) - t
  end

  def profile = @times.sort_by { |_, v| -v }.map { |k, v| "#{k}=#{v.round(1)}s" }.join(" ")

  def run(dir, env, *cmd)
    clean = { "NFCXX_CACHE" => nil, "NFCXX_CACHE_LOG" => nil, "NFCXX_BACKEND" => nil, "NFCXX_NO_PCH" => nil }
    out, status = Open3.capture2e(clean.merge(env), *cmd, chdir: dir)
    raise Failed, "#{cmd.join(' ')}: #{status}\n#{out}" unless status.success?

    out
  end

  # PADDING: a difference that is only alignment NOPs inside functions (objcheck.rb --padding) is counted, not an error
  def same!(what, a, b, padding: false)
    diffs = timed(:compare) { ObjCheck.compare(a, b) }
    @counts[what] += 1
    return if diffs.empty?

    if padding && timed(:compare) { ObjCheck.compare(a, b, padding: true) }.empty?
      @counts["#{what}, differing in alignment padding only"] += 1
      return
    end

    raise Failed, "#{what}: #{a} differs from the clean #{b}:\n  #{diffs.first(20).join("\n  ")}"
  end

  # A step: the files written, then every target compared. The compile directory is the same across steps, as in a build
  # tree (the compile cache's key has the output path).
  def step(header, source)
    FileUtils.mkdir_p(@dir)
    File.write(File.join(@dir, "p.h"), header)
    File.write(File.join(@dir, "p.cpp"), source)
    @targets.each { |t| send("check_#{t.tr('-', '_')}") }
  end

  def compile(env, out, *flags) = run(@dir, env, NFCXX, *flags, "-c", "p.cpp", "-o", out)

  def nfcxx_cache(name, env)
    FileUtils.mkdir_p(File.join(@dir, name))
    cached = "#{name}/p.o"
    log = File.join(@dir, "#{name}.log")
    timed("#{name} clean") { compile(env, "#{name}/clean.o") }
    2.times do |i|
      FileUtils.rm_f(File.join(@dir, cached))
      timed("#{name} cached") { compile(env, cached, "--cache=#{@dir}/#{name}-store", "--cache-log=#{log}") }
      state = File.readlines(log, chomp: true).grep(/\A(hit|miss)\z/).last
      raise Failed, "#{name}: the second compile was a #{state}" if i == 1 && state != "hit"

      @counts["#{name} #{state}"] += 1
      same!("#{name} #{state}", File.join(@dir, cached), File.join(@dir, "#{name}/clean.o"))
    end
  end

  def check_cache = nfcxx_cache("cache", {})
  def check_cache_gcc = nfcxx_cache("cache-gcc", { "NFCXX_BACKEND" => "gcc" })

  # pathb-dump's IR in the layout the function cache reads (monomir-to-pathb's: a function's closing parenthesis on its own
  # line); a function in another layout is never cached
  def ir
    text = timed(:dump) do
      out, err, status = Open3.capture3("ruby", "#{ROOT}/scripts/pathb-dump.rb", "--ir", "p.cpp", chdir: @dir)
      raise Failed, "pathb-dump: #{err}" unless status.success?

      out
    end
    text.split(/^(?=\()/).map { |form| form.start_with?("(function ") ? "#{form.rstrip.delete_suffix(')')}\n)\n" : form }.join
  end

  def ssa_build(work, env, preloads)
    FileUtils.rm_rf(work)
    FileUtils.mkdir_p(work)
    File.write("#{work}/p.ir", ir)
    requires = preloads.map { |p| "-r#{ROOT}/scripts/#{p}.rb" }
    run(work, env, "ruby", *requires, "#{ROOT}/scripts/pathb-ssa-build", "-o", "p.s", "p.ir")
    run(work, {}, "as", "p.s", "-o", "main.o")
    parts = Dir.glob("#{work}/{parts/*.o,leaf-*.o}").sort
    return "#{work}/main.o" if parts.empty?

    @counts["objcache split parts"] += parts.size
    @split = true
    run(work, {}, "ld", "-r", "main.o", *parts, "-o", "combined.o")
    "#{work}/combined.o"
  end

  def incremental(name, preloads, env = {})
    log = "#{@dir}/#{name}.log"
    cache = { "NFCXX_CACHE" => "#{@dir}/#{name}-store", "NFCXX_CACHE_LOG" => log }.merge(env)
    clean = timed("#{name} clean") { ssa_build("#{@dir}/#{name}-clean", {}, []) }
    2.times do |i|
      File.write(log, "")
      @split = false
      got = timed("#{name} cached") { ssa_build("#{@dir}/#{name}-work", cache, preloads) }
      text = File.read(log)
      text.scan(/^(mrustc-\w+) hits=(\d+) misses=(\d+)/) do |kind, hits, misses|
        @counts["#{kind} hits"] += hits.to_i
        @counts["#{kind} misses"] += misses.to_i
      end
      # (a function split into its own object starts that object, so its loops are padded for another address)
      same!("#{name} #{i.zero? ? 'edit' : 'repeat'}", got, clean, padding: @split)
    end
  end

  # (a path: the object cache hashes the file, and falls back without a word when it cannot)
  def assembler = ENV["PATH"].split(":").map { |d| "#{d}/as" }.find { |p| File.executable?(p) }

  def check_fncache = incremental("fncache", %w[pathb-function-cache])
  def check_objcache = incremental("objcache", %w[pathb-function-cache pathb-object-cache], { "MRUSTC_AS" => assembler })

  def check_pch
    env = {}
    flags = ["-include", "p.h"]
    FileUtils.mkdir_p("#{@dir}/pch")
    gch = "#{@dir}/p.h.gch"
    FileUtils.rm_f(gch)
    timed("pch clean") { compile(env.merge("NFCXX_NO_PCH" => "1"), "pch/clean.o", *flags) }
    # a header edited after its .gch was made: the old .gch must not be used
    if File.file?("#{@dir}/pch/stale.gch")
      FileUtils.cp("#{@dir}/pch/stale.gch", gch)
      timed("pch stale") { compile(env, "pch/stale.o", *flags) }
      same!("pch stale", "#{@dir}/pch/stale.o", "#{@dir}/pch/clean.o")
      FileUtils.rm_f(gch)
    end
    timed("pch create") { run(@dir, env, NFCXX, "-x", "c++-header", "-c", "p.h", "-o", "p.h.gch") }
    raise Failed, "pch: no precompiled header was made" unless File.binread(gch, 18) == "EDG C/C++ version "

    FileUtils.cp(gch, "#{@dir}/pch/stale.gch")
    timed("pch use") { compile(env, "pch/use.o", *flags) }
    same!("pch use", "#{@dir}/pch/use.o", "#{@dir}/pch/clean.o")
    FileUtils.rm_f(gch)
  end
end

options = { targets: %w[cache cache-gcc fncache objcache pch], steps: 8, seed: 1, dir: nil }
OptionParser.new do |o|
  o.on("--target=LIST") { |v| options[:targets] = v.split(",") }
  o.on("--steps=N", Integer) { |v| options[:steps] = v }
  o.on("--seed=N", Integer) { |v| options[:seed] = v }
  o.on("--dir=DIR") { |v| options[:dir] = File.expand_path(v) }
end.parse!

dir = options[:dir] || Dir.mktmpdir("objcheck")
rng = Random.new(options[:seed])
program = Program.new(rng)
history = []
runner = Runner.new("#{dir}/build", options[:targets])
failed = false
(0..options[:steps]).each do |n|
  edit = "start"
  if n.positive?
    if history.size > 1 && rng.rand(5).zero?
      program.state = Marshal.load(history[rng.rand(history.size - 1)])
      edit = "revert"
    else
      edit = Array.new(rng.rand(1...3)) { program.mutate }.join("+")
    end
  end
  history << Marshal.dump(program.state)
  begin
    runner.step(program.header, program.source)
    puts "step #{n} (#{edit}): same"
  rescue Runner::Failed => e
    failed = true
    keep = "#{dir}/failed-#{n}"
    FileUtils.mkdir_p(keep)
    File.write("#{keep}/p.h", program.header)
    File.write("#{keep}/p.cpp", program.source)
    puts "step #{n} (#{edit}): #{e.message}\nsources: #{keep}"
    break
  end
  $stdout.flush
end
puts runner.counts.sort.map { |k, v| "#{k}: #{v}" }.join(", ")
puts "time: #{runner.profile}"
if !options[:dir] && !failed
  FileUtils.rm_rf(dir)
end
exit(failed ? 1 : 0)
