#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/bc2cpp/cold_list_from_ir.rb: COLD_COMPACT's cold list from an `nfcxx --profile-ir` run.
#
# Host half: a hand-written callgrind file (name compression, an inlined body, a call record whose inclusive cost is
# not self cost) over a hand-written generated source gives the list it should.
# Fixture half: a class whose methods run 1000 times, 3 times, once and never is generated with COLD_PROFILE's
# counters (BC2CPP_COLD_PROFILE=1, COLD_COMPACT off), built with `nfcxx --profile-ir` and run once with both kinds of
# counting on. The list from the --profile-ir file and the one cold_profile.rb makes from the counters must be the
# same at --max-calls 0 and 3; generated again with that list, the never-run methods outline their arithmetic, the
# others keep it inline, and the compiled run prints what the interpreted one does. The fixture half needs MRBC, nfcxx
# (its EDG front end and QBE, HostCxx.nfcxx_ready?) and a full-core libmruby (BC2CPP_MRUBY_FULL, or rake and a C++
# compiler to build one); without them it prints SKIP. NFCXX=path names another nfcxx driver (a worktree's own has no
# front end built).
#
#   ruby scripts/bc2cpp/cold_list_from_ir_check.rb

require 'fileutils'
require 'open3'
require 'set'
require 'tmpdir'
require_relative 'fixture_runtime'
require_relative 'host_cxx'

TOOL = File.expand_path('cold_list_from_ir.rb', __dir__)
PROFILE_TOOL = File.expand_path('cold_profile.rb', __dir__)
failures = []
check = lambda do |what, ok|
  puts "  #{ok ? 'ok  ' : 'FAIL'} #{what}"
  failures << what unless ok
end
listed = ->(path) { File.readlines(path, chomp: true).reject { |l| l.empty? || l.start_with?('#') }.to_set }
convert = lambda do |out, cg, sources, *flags|
  output, status = Open3.capture2e(RbConfig.ruby, TOOL, *flags, out, cg, *sources)
  [status.success?, output]
end

work = Dir.mktmpdir('bc2cpp-cold-ir')
at_exit { ENV['COLD_IR_KEEP'] ? puts("kept #{work}") : FileUtils.remove_entry(work) }

puts '-- host: a hand-written profile'
gen = File.join(work, 'gen', 'x_gen.cpp')
FileUtils.mkdir_p(File.dirname(gen))
File.write(gen, <<~CPP)
  // X#hot (compiled from irep 1, 3 insns)
  mrb_value X_hot_impl(mrb_state* M, mrb_value self) {
    return self;
  }
  mrb_value X_hot(mrb_state* M, mrb_value self) {
    return X_hot_impl(M, self);
  }
  // X#inlined (compiled from irep 2, 3 insns)
  mrb_value X_inlined_impl(mrb_state* M, mrb_value self) {
    return self;
  }
  // X#never (compiled from irep 3, 3 insns)
  mrb_value X_never_impl(mrb_state* M, mrb_value self) {
    return self;
  }
  mrb_value unrelated_helper(mrb_state* M, mrb_value v) {
    return v;
  }
  // X#few (compiled from irep 4, 3 insns)
  mrb_value X_few_impl(mrb_state* M, mrb_value self) {
    return self;
  }
  // X#deep (compiled from irep 5, 3 insns)
  mrb_value X_deep_impl(mrb_state* M, mrb_value self) {
    return self;
  }
CPP
cg = File.join(work, 'x.cg')
# unrelated_helper (line 17) is outside every method's region: its cost must not make X#never run, nor may the first
# cost line of another function (line 14: nfcxx gives a function's first instructions the line of the code before
# it). X#inlined runs only inlined into that function (line 10), so it has no call record. The calls carry inclusive
# costs on line 14, which are not self cost. A cost in X_hot_impl's lambda is X#hot's, and a call to that lambda is
# not a call to X_hot_impl. X#deep runs only inlined into X_hot_impl (line 25, not its first cost line).
File.write(cg, <<~CG)
  # callgrind format
  version: 1
  creator: nfcxx --profile-ir
  positions: line
  events: Ir

  ob=(1) /build/prog
  fl=(1) /elsewhere/build/gen/x_gen.cpp
  fn=(1) X_hot(mrb_state*, mrb_value)
  6 40
  cfn=(2) X_hot_impl(mrb_state*, mrb_value)
  calls=10 2
  6 30
  cfn=(3) X_few_impl(mrb_state*, mrb_value)
  calls=2 20
  +8 9
  cfn=(5) X_hot_impl(mrb_state*, mrb_value)::{lambda()#1}::operator()() const
  calls=7 3
  14 1

  ob=(1)
  fl=(1)
  fn=(2)
  3 30
  +22 6
  fn=(5)
  14 2

  fn=(6) _INTERNAL_8_main_cpp_1::caller_fn(mrb_state*, mrb_value)
  14 3
  +4 5
  -8 12
  fn=(4) unrelated_helper(mrb_state*, mrb_value)
  17 5
  fn=(3)
  21 4
CG
out = File.join(work, 'x.txt')
ok, log = convert.call(out, cg, [File.dirname(gen)])
check.call('the converter runs', ok)
puts log.gsub(/^/, '    ') unless ok
check.call('a method with no counted line is cold, and only that one', ok && listed.call(out) == Set['X#never'])
ok, = convert.call(out, cg, [gen], '--max-calls', '2')
check.call('--max-calls 2 adds the method called twice, not the one with no call record',
           ok && listed.call(out) == Set['X#never', 'X#few'])
ok, = convert.call(out, cg, [gen], '--max-calls', '10', '--max-ir', '12')
check.call('--max-ir 12 adds the inlined method that retired 12 instructions',
           ok && listed.call(out) == Set['X#never', 'X#few', 'X#hot', 'X#inlined', 'X#deep'])
ok, log = convert.call(out, cg, [File.join(work, 'x.cg')])
check.call('sources with no method header are refused', !ok && log.include?('no `// Owner#name'))

def skip(why, failures)
  puts "  SKIP fixture half: #{why}"
  finish(failures)
end

def finish(failures)
  abort "cold_list_from_ir_check: #{failures.size} failure(s)" unless failures.empty?
  puts 'cold_list_from_ir_check: PASS'
  exit 0
end

puts '-- fixture: nfcxx --profile-ir against COLD_PROFILE'
ENV['BC2CPP_SIG_DIRS'] = ''
mrbc = Bc2cppFixtureRuntime.mrbc
skip('no host mrbc (set MRBC)', failures) unless mrbc && system(mrbc, '--version', out: File::NULL, err: File::NULL)
nfcxx = ENV.fetch('NFCXX', nil).to_s
nfcxx = HostCxx.nfcxx_ready? ? HostCxx::NFCXX : '' if nfcxx.empty?
skip('nfcxx is not built (scripts/setup-edg.sh, scripts/setup-qbe.sh; or NFCXX=path)', failures) unless File.executable?(nfcxx)
build = Bc2cppFixtureRuntime.full_or_build
skip('needs a full-core libmruby (BC2CPP_MRUBY_FULL, or rake and a C++ compiler)', failures) unless build

SRC = <<~RUBY
  class ColdIr
    def initialize
      @n = 0
    end

    def hot(x)
      @n += x * 3 + 1
    end

    def warm(x)
      x * 2 - 1
    end

    def once(x)
      x + 5
    end

    def never(x)
      x * 7 + 3
    end

    def never_too(a, b)
      a < b ? a - b : b - a
    end

    def run(k)
      i = 0
      while i < k
        hot(i)
        i += 1
      end
      @n
    end
  end
RUBY
DRIVER = <<~RUBY
  o = ColdIr.new
  puts o.run(1000)
  puts o.warm(1) + o.warm(2) + o.warm(3)
  puts o.once(4)
  puts 'end'
RUBY
BODY = <<~CPP
  static int scenario(mrb_state* M) {
    std::fflush(stdout);
    mrb_load_string(M, R"RBC(#{DRIVER})RBC");
    std::fflush(stdout);
    if (M->exc) { mrb_print_error(M); M->exc = nullptr; return 1; }
    return 0;
  }
CPP
OWNERS = %w[ColdIr].freeze
METHODS = SRC.scan(/def (\w+)/).flatten.map { |m| "ColdIr##{m}" }.to_set

with_env = lambda do |env, &blk|
  saved = env.keys.to_h { |k| [k, ENV.fetch(k, nil)] }
  env.each { |k, v| ENV[k] = v }
  blk.call
ensure
  saved.each { |k, v| v.nil? ? ENV.delete(k) : ENV[k] = v }
end

prof_dir = File.join(work, 'profiled')
FileUtils.mkdir_p(prof_dir)
code, err = with_env.call('BC2CPP_COLD_PROFILE' => '1', 'BC2CPP_COLD_COMPACT' => '0') do
  Bc2cppFixtureRuntime.generate(SRC, prof_dir, only_owners: OWNERS)
end
check.call('the profiled code counts each method (COLD_PROFILE)',
           METHODS.all? { |k| code.include?("BC2CPP_COLD_PROFILE_HIT(\"#{k}\")") })
counts = File.join(work, 'counts')
FileUtils.mkdir_p(counts)
cg = File.join(work, 'fixture.cg')
built, results = with_env.call('CXX' => "#{nfcxx} --profile-ir", 'BC2CPP_SCCACHE' => '0') do
  Bc2cppFixtureRuntime.run(prof_dir, err, OWNERS, BODY, build: build, full: true, vms: [true],
                                                         envs: [{ 'NFCXX_PROFILE_IR' => cg, 'BC2CPP_COLD_PROFILE_DIR' => counts }])
end
check.call('the fixture builds with nfcxx --profile-ir', built)
output, ran_ok = built ? results.first : ['', false]
check.call('and runs', ran_ok && output.include?("end\n"))
puts output.lines.last(20).join.gsub(/^/, '    ') unless ran_ok
check.call('the run wrote a profile and COLD_PROFILE counts', File.file?(cg) && !Dir[File.join(counts, 'cold-*.tsv')].empty?)
finish(failures) unless File.file?(cg) && !Dir[File.join(counts, 'cold-*.tsv')].empty?

# cold_profile.rb reads a closed build's layout: closed/mrbgems/**/*_gen*.cpp.
closed = File.join(work, 'closed-layout', 'closed', 'mrbgems', 'fixture')
FileUtils.mkdir_p(closed)
FileUtils.cp(File.join(prof_dir, 'fixture_gen.cpp'), closed)
# ColdIr#hot's own body never runs: bc2cpp inlines it into ColdIr#run (CALL_INLINE), so neither its counter nor
# --profile-ir counts it. At 3 calls: #run is called once, by the VM through its cfunc wrapper, into which nfcxx inlines
# ColdIr_run_impl; the wrapper's call to its argument helper counts the entry.
NEVER = Set['ColdIr#hot', 'ColdIr#never', 'ColdIr#never_too'].freeze
FEW = (NEVER | Set['ColdIr#warm', 'ColdIr#once', 'ColdIr#initialize', 'ColdIr#run']).freeze
{ 0 => [NEVER, NEVER], 3 => [FEW, FEW] }
  .each do |max, (expected, expected_counter)|
    ir_list = File.join(work, "ir-#{max}.txt")
    counter_list = File.join(work, "counter-#{max}.txt")
    ok, log = convert.call(ir_list, cg, [File.join(prof_dir, 'fixture_gen.cpp')], '--max-calls', max.to_s)
    check.call("--max-calls #{max}: the converter runs", ok)
    puts log.gsub(/^/, '    ')
    cp_log, status = Open3.capture2e(RbConfig.ruby, PROFILE_TOOL, File.join(work, 'closed-layout'), counts, counter_list,
                                     max.to_s)
    check.call("--max-calls #{max}: cold_profile.rb runs", status.success?)
    puts cp_log.gsub(/^/, '    ') unless status.success?
    ir_cold = ok ? listed.call(ir_list) & METHODS : Set[]
    counter_cold = status.success? ? listed.call(counter_list) & METHODS : Set[]
    check.call("--max-calls #{max}: --profile-ir lists #{expected.to_a.sort.join(', ')} (got #{ir_cold.to_a.sort.join(', ')})",
               ir_cold == expected)
    check.call("--max-calls #{max}: COLD_PROFILE lists #{expected_counter.to_a.sort.join(', ')} (got #{counter_cold.to_a.sort.join(', ')})",
               counter_cold == expected_counter)
  end

puts '-- fixture: generated with the --profile-ir list'
cold_dir = File.join(work, 'cold')
FileUtils.mkdir_p(cold_dir)
cold_code, cold_err = with_env.call('BC2CPP_COLD_LIST' => File.join(work, 'ir-0.txt')) do
  Bc2cppFixtureRuntime.generate(SRC, cold_dir, only_owners: OWNERS)
end
body_of = ->(name) { cold_code[/^mrb_value ColdIr_#{name}_impl\(mrb_state\* M.*?^}/m].to_s }
check.call('the never-run methods call outlined helpers',
           %w[hot never never_too].all? { |m| body_of.call(m).match?(/= bc2cpp_compact_\h{16}\(M, /) })
check.call('a method that ran keeps the Fixnum tier of its arithmetic inline (#run, with #hot inlined into it)',
           %w[run warm].all? { |m| body_of.call(m).match?(/BC2CPP_FIXNUM_PAIR_P\(|mrb_fixnum_p\(/) } &&
             %w[never never_too].none? { |m| body_of.call(m).match?(/BC2CPP_FIXNUM_PAIR_P\(|mrb_fixnum_p\(/) })
built, output = Bc2cppFixtureRuntime.run(cold_dir, cold_err, OWNERS, BODY, build: build, full: true)
sections = built ? Bc2cppFixtureRuntime.sections(output) : {}
check.call('the build runs and prints what the interpreted run prints',
           built && sections['compiled']&.include?('end') && sections['compiled'] == sections['interpreted'])
puts output.lines.last(40).join.gsub(/^/, '    ') unless built && sections['compiled'] == sections['interpreted']
finish(failures)
