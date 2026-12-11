#!/usr/bin/env ruby
# encoding: UTF-8
# frozen_string_literal: true

# BRANCH_PROFILE (tools/bc2cpp/branch_profile.rb, docs/notes/bc2cpp-branch-profile.md): profile-guided hints on the
# program's own branches.
#
#   generated code (needs a host mrbc)
#     - neither BC2CPP_BRANCH_MARKS nor BC2CPP_BRANCH_PROFILE: the program's branches are bare `if (C) goto L;`, and a
#       profile none of whose keys is in the program, or under the thresholds, leaves the output byte-identical;
#     - BC2CPP_BRANCH_MARKS=1 marks every program branch, and differs from the plain output only by the marks;
#     - a profile hints exactly the biased branches it names (mrb_likely / mrb_unlikely, a cold arm for an arm that
#       never ran), the hinted output differs from the plain one only by the hints, and BC2CPP_BRANCH_HINTS=0 drops them.
#   counting (needs nfcxx, NFCXX=path or the repository's own ./nfcxx, and a full-core libmruby)
#     - the marked fixture built with `nfcxx --profile-ir` and run gives, through branch_profile_from_cg.rb, the exact
#       taken / fall-through counts the driver implies. Without nfcxx the profile is written from those counts.
#   behaviour (needs a full-core libmruby, see Bc2cppFixtureRuntime.full_or_build)
#     - with the profile's hints, interpreted and compiled runs print the same.
#
# Usage: MRBC=path/to/mrbc [NFCXX=path/to/nfcxx] [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir]
#        ruby scripts/bc2cpp/branch_profile_check.rb

require 'tmpdir'
require_relative 'fixture_runtime'
require_relative 'branch_profile_from_cg'
require_relative '../../tools/bc2cpp/branch_profile'

ENV['BC2CPP_SIG_DIRS'] = ''

failures = []
check = lambda do |what, condition|
  puts "  #{condition ? 'ok  ' : 'FAIL'} #{what}"
  failures << what unless condition
end

unless Bc2cppFixtureRuntime.mrbc && system(Bc2cppFixtureRuntime.mrbc, '--version', out: File::NULL, err: File::NULL)
  puts '  SKIP: no host mrbc (set MRBC); the generated-code and behavioural checks need it'
  exit 0
end

SRC = <<~'RUBY'
  class BpRun
    def rare(x)
      if x > 1000
        :big
      else
        :small
      end
    end

    def spin(n)
      i = 0
      s = 0
      while i < n
        s += i
        i += 1
      end
      s
    end

    def either(a, b)
      a || b
    end

    def nilsafe(v)
      v&.size
    end

    def half(n)
      i = 0
      c = 0
      while i < n
        c += 1 if i.odd?
        i += 1
      end
      c
    end
  end
RUBY
OWNERS = %w[BpRun].freeze

# The driver, and the counts it implies: [taken, not_taken] of each method's branches in program order.
DRIVER = <<~'RUBY'
  r = BpRun.new
  a = 0
  3000.times { |i| a += 1 if r.rare(i % 7) == :small }
  a += 1 if r.rare(5000) == :big
  puts "rare #{a}"
  puts "spin #{r.spin(20_000)}"
  e = 0
  20_000.times { |i| e += r.either(i + 1, 2) }
  puts "either #{e}"
  n = 0
  12_000.times { n += r.nilsafe('ab') }
  puts "nilsafe #{n}"
  puts "half #{r.half(4000)}"
  puts 'end'
RUBY
EXPECTED = {
  'rare' => [[3000, 1]], # JMPNOT to the else arm: x > 1000 false but once
  'spin' => [[1, 20_000]], # JMPNOT out of the loop: once
  'either' => [[20_000, 0]], # JMPIF past `|| b`: a is always truthy
  'nilsafe' => [[0, 12_000]], # JMPNIL past `.size`: never nil
  'half' => [[1, 4000], [2000, 2000]] # the loop exit, and `if i.odd?`
}.freeze
# What the default thresholds make of them (MIN 1000, BIAS 0.1, COLD_MIN 10000).
HINTS = {
  'rare' => ['mrb_likely(!mrb_test('],
  'spin' => ['mrb_unlikely(!mrb_test('],
  'either' => ['mrb_likely(mrb_test(', :cold_else],
  'nilsafe' => ['mrb_unlikely(mrb_nil_p(', :cold_jump],
  'half' => ['mrb_unlikely(!mrb_test(']
}.freeze

def code_of(code, name)
  code.scan(/^(?:static )?mrb_value BpRun_#{name}_impl\w*\(mrb_state\* M.*?(?=^(?:static )?mrb_value \w+\(mrb_state\* M|\z)/m).join
end

def with_env(env)
  saved = env.keys.to_h { |k| [k, ENV.fetch(k, nil)] }
  env.each { |k, v| v.nil? ? ENV.delete(k) : ENV[k] = v }
  yield
ensure
  saved&.each { |k, v| v.nil? ? ENV.delete(k) : ENV[k] = v }
end

# One directory for every generation, so the fixture paths the output spells match.
DIR = Dir.mktmpdir('bc2cpp-branch-profile')
at_exit { FileUtils.remove_entry(DIR) }
CLEAR = { 'BC2CPP_BRANCH_MARKS' => nil, 'BC2CPP_BRANCH_PROFILE' => nil, 'BC2CPP_BRANCH_HINTS' => nil }.freeze

def generate(env = {})
  with_env(CLEAR.merge(env)) { Bc2cppFixtureRuntime.generate(SRC, DIR, core: true, only_owners: OWNERS) }
end

PROGRAM_BRANCH = /^ *if \((?:!?mrb_test|mrb_nil_p)\(r\d+\)\) goto \w+;$/
MARKED = BranchProfile::MARKED

def unmark(code)
  BranchProfile.plain(code.sub(BranchProfile::PROBES.chomp + "\n", ''))
end

def unhint(code)
  BranchProfile.plain(code)
end

# The first lines where `a` and `b` differ, for a failed comparison.
def show_diff(a, b)
  return if a == b

  la = a.lines
  lb = b.lines
  i = (0...[la.size, lb.size].max).find { |k| la[k] != lb[k] }
  puts "    first difference at line #{i + 1}:\n    - #{la[i].inspect}\n    + #{lb[i].inspect}"
end

def write_profile(path, rows)
  File.write(path, rows.map { |k, (t, n)| "#{k} #{t} #{n}\n" }.join)
  path
end

puts '-- generated code'
plain, err = generate
check.call('no #error in the generated code', !plain.include?('#error'))
branches = plain.scan(PROGRAM_BRANCH)
check.call("the program's branches are bare `if (C) goto L;` (#{branches.size})",
           branches.size >= 6 && !plain.match?(/bc2cpp-br|BRANCH_PROFILE|bc2cpp_br_/))

marked, = generate('BC2CPP_BRANCH_MARKS' => '1')
marks = marked.scan(MARKED)
check.call('BC2CPP_BRANCH_MARKS=1 defines the probes', marked.include?(BranchProfile::PROBES))
check.call("BC2CPP_BRANCH_MARKS=1 marks every program branch (#{marks.size})",
           marks.size == branches.size && !marked.match?(PROGRAM_BRANCH))
check.call('BC2CPP_BRANCH_MARKS=1 differs from the plain output only by the marks', unmark(marked) == plain)
show_diff(plain, unmark(marked))

# KEY of each method's marked branches, in program order.
keys = EXPECTED.keys.to_h { |m| [m, code_of(marked, m).scan(MARKED).map(&:last).uniq] }
check.call('each fixture method has its expected branches',
           EXPECTED.all? { |m, rows| keys[m].size == rows.size })

expected_rows = EXPECTED.flat_map { |m, rows| keys[m].zip(rows) }.to_h
profile_dir = Dir.mktmpdir('bc2cpp-branch-profile-data')
at_exit { FileUtils.remove_entry(profile_dir) }

# The counting build: the marked fixture under nfcxx --profile-ir.
nfcxx = ENV['NFCXX'] || File.expand_path('../nfcxx', BC2CPP_TREE_ROOT)
build = ENV['CC_GENERATED_ONLY'] == '1' ? nil : Bc2cppFixtureRuntime.full_or_build
body = <<~CPP
  static int scenario(mrb_state* M) {
    std::fflush(stdout);
    const char* src = R"BPC(#{DRIVER})BPC";
    mrb_load_string(M, src);
    std::fflush(stdout);
    if (M->exc) { mrb_print_error(M); M->exc = nullptr; return 1; }
    return 0;
  }
CPP
# --profile-ir needs nfcxx's Path B backend: a trivial program tells whether this one has it.
profile_ir = build && File.executable?(nfcxx) && begin
  probe = File.join(profile_dir, 'probe.cpp')
  File.write(probe, "int main() { return 0; }\n")
  system(nfcxx, '--profile-ir', probe, '-o', File.join(profile_dir, 'probe'), out: File::NULL, err: File::NULL)
end
profile = nil
if profile_ir
  puts "-- counting build: #{nfcxx} --profile-ir"
  count_dir = File.join(profile_dir, 'count')
  FileUtils.mkdir_p(count_dir)
  marked_again, marked_err = with_env(CLEAR.merge('BC2CPP_BRANCH_MARKS' => '1')) do
    # Without the compiled core: Path B takes minutes per thousand lines, and the fixture's own methods are enough.
    Bc2cppFixtureRuntime.generate(SRC, count_dir, core: false, only_owners: OWNERS)
  end
  cg = File.join(profile_dir, 'fixture.cg')
  # NFCXX_PROFILE_IR for the run only (envs:), not for the compile.
  built, = with_env('CXX' => "#{nfcxx} --profile-ir") do
    Bc2cppFixtureRuntime.run(count_dir, marked_err, OWNERS, body, build: build, full: true, vms: [true],
                             envs: [{ 'NFCXX_PROFILE_IR' => cg }])
  end
  check.call('the marked fixture builds with --profile-ir and runs', built && File.file?(cg))
  if built && File.file?(cg)
    counts, stats = BranchProfileFromCg.profile([File.read(cg)], BranchProfileFromCg.source_lines([count_dir]))
    check.call('every probe call record is on a marked line', stats[:unmatched].zero? && stats[:probe_records].positive?)
    check.call('the counting build names the fixture\'s branches with the same keys',
               EXPECTED.keys.all? { |m| code_of(marked_again, m).scan(MARKED).map(&:last).uniq == keys[m] })
    got = expected_rows.keys.to_h { |k| [k, counts[k]] }
    check.call('the .cg gives the exact taken / fall-through counts', got == expected_rows)
    got.reject { |k, v| v == expected_rows[k] }.each { |k, v| puts "    #{k}: #{v.inspect}, expected #{expected_rows[k].inspect}" }
    profile = write_profile(File.join(profile_dir, 'profile'), counts.sort)
  end
else
  puts "  SKIP counting build: needs a full-core libmruby and an nfcxx with --profile-ir (Path B) at #{nfcxx} (NFCXX=)"
end
profile ||= write_profile(File.join(profile_dir, 'profile'), expected_rows)

puts '-- hinted code'
foreign = write_profile(File.join(profile_dir, 'foreign'), [['0123456789abcdef:7', [5000, 0]]])
check.call('a profile of other branches leaves the output byte-identical',
           generate('BC2CPP_BRANCH_PROFILE' => foreign).first == plain)
weak = write_profile(File.join(profile_dir, 'weak'), expected_rows.map { |k, (t, n)| [k, [t + n, t + n]] })
check.call('a profile under the thresholds leaves the output byte-identical',
           generate('BC2CPP_BRANCH_PROFILE' => profile, 'BC2CPP_BRANCH_PROFILE_MIN' => '1000000').first == plain &&
             generate('BC2CPP_BRANCH_PROFILE' => weak).first == plain)
hinted, hinted_err = generate('BC2CPP_BRANCH_PROFILE' => profile)
HINTS.each do |m, (text, cold)|
  body_code = code_of(hinted, m)
  line = body_code.lines.grep(/BRANCH_PROFILE/).first.to_s
  shape = case cold
          when :cold_else then line.include?('; else { BC2CPP_COLD_ARM }')
          when :cold_jump then line.include?('{ BC2CPP_COLD_ARM goto ')
          else !line.include?('BC2CPP_COLD_ARM')
          end
  check.call("#{m}: #{text}...)#{cold ? " with a #{cold == :cold_else ? 'cold fall-through' : 'cold jump'}" : ''}",
             line.include?(text) && shape)
end
check.call('half: the 50/50 `if i.odd?` stays bare', code_of(hinted, 'half').scan(PROGRAM_BRANCH).size == 1)
check.call('the hinted output differs from the plain one only by the hints', unhint(hinted) == plain && hinted != plain)
show_diff(plain, unhint(hinted))
check.call('BC2CPP_BRANCH_HINTS=0 drops the profile hints too',
           generate('BC2CPP_BRANCH_PROFILE' => profile, 'BC2CPP_BRANCH_HINTS' => '0').first ==
             generate('BC2CPP_BRANCH_HINTS' => '0').first)

if build.nil?
  puts '  SKIP behavioural comparison: needs a full-core libmruby (BC2CPP_MRUBY_FULL, or rake, g++ and 3rd/mruby)'
else
  puts '-- fixtures on real mruby, interpreted and compiled, with the hints'
  with_env(CLEAR.merge('BC2CPP_BRANCH_PROFILE' => profile)) do
    Bc2cppFixtureRuntime.generate(SRC, DIR, core: true, only_owners: OWNERS)
  end
  built, output = Bc2cppFixtureRuntime.run(DIR, hinted_err, OWNERS, body, build: build, full: true)
  check.call('the hinted fixtures build and run', built)
  sections = Bc2cppFixtureRuntime.sections(output)
  interpreted = sections['interpreted']
  compiled = sections['compiled']
  check.call('interpreted and compiled runs print the same',
             interpreted&.last == 'end' && interpreted == compiled)
  puts output.lines.last(30).join unless built && interpreted == compiled
end

if failures.empty?
  puts 'bc2cpp branch profile check: PASS'
else
  warn "bc2cpp branch profile check: #{failures.size} failure(s)"
  exit 1
end
