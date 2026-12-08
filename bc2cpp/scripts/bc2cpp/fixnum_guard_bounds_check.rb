#!/usr/bin/env ruby
# frozen_string_literal: true

# FIXNUM_GUARD_BOUNDS (tools/bc2cpp/codegen_fixnum_guard_bounds.rb): an ADDI/SUBI/ADDILV/SUBILV whose operand a compare
# bounds on every path drops the overflow arm of its Fixnum tier. FIXNUM_INTERVAL_FITS
# (tools/bc2cpp/codegen_fixnum_interval_fits.rb): so does a + - * whose operands have intervals that fit.
#
#   preprocessor (needs g++)
#     - bc2cpp_fixnum_add_fits/sub_fits/mul_fits give the exact result at the Fixnum edges, tagged and untagged, on a 64-bit word
#       and on a 32-bit word with MRB_INT32 (run with g++ -m32, else compiled only with clang++'s i386 target).
#   generated code (needs a host mrbc)
#     - loops bounded by a literal, a constant expression, a local or ivar Array's size, a flipped or negated compare,
#       and the core's own loops take the fits tier;
#     - a bound that is a parameter, `<=` a size, a literal too close to FIXNUM_MAX for the step, a write between the
#       compare and the add, and a path that skips the compare keep the overflow arm;
#     - BC2CPP_FIXNUM_GUARD_BOUNDS=0 keeps every overflow arm.
#     - constant and literal operands (one value or a join of several) whose interval fits take the fits tier; a
#       product past FIXNUM_MAX and a parameter operand keep the overflow arm; BC2CPP_FIXNUM_INTERVAL_FITS=0 keeps them.
#   behaviour (needs a full-core libmruby, see Bc2cppFixtureRuntime.full_or_build)
#     - interpreted and compiled runs print the same at the 31-bit Fixnum edges, on the 64-bit build and, with
#       BC2CPP_MRUBY_FULL32 + BC2CPP_MRBC32, on a 32-bit mrb_int one (31-bit Fixnums, the Wio/Emscripten width), and
#       with BC2CPP_MRUBY_NOBIGINT on a build without mruby-bigint.
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] [BC2CPP_MRUBY_FULL32=dir BC2CPP_MRBC32=mrbc]
#        [BC2CPP_MRUBY_NOBIGINT=dir] ruby scripts/bc2cpp/fixnum_guard_bounds_check.rb

require 'fileutils'
require 'open3'
require 'tmpdir'
require_relative 'fixture_runtime'
require_relative 'host_cxx'
require_relative '../../tools/bc2cpp/tagged_fixnum'

# The fixture is its own closed world: the repository signatures name classes it does not define.
ENV['BC2CPP_SIG_DIRS'] = ''

failures = []
check = lambda do |what, condition|
  puts "  #{condition ? 'ok  ' : 'FAIL'} #{what}"
  failures << what unless condition
end

ROOT = Bc2cppFixtureRuntime::ROOT

puts '-- preprocessor'
if Bc2cppFixtureRuntime.compiler?
  Dir.mktmpdir('bc2cpp-guard-pp') do |dir|
    src = File.join(dir, 'probe.cpp')
    File.write(src, <<~CPP)
      #include <stdio.h>
      #include <mruby.h>
      #include <mruby/numeric.h>
      #{TaggedFixnum::PRELUDE}
      static int bad = 0;
      static void eq(mrb_value v, mrb_int want) {
        if (!mrb_fixnum_p(v) || mrb_fixnum(v) != want) { ++bad; printf("got %ld want %ld\\n", (long)mrb_fixnum(v), (long)want); }
      }
      #ifdef BC2CPP_EXPECT_TAGGED
      static_assert(BC2CPP_TAGGED_FIXNUM == 1, "the 32-bit word with MRB_INT32 is tagged");
      #endif
      int main() {
        mrb_value one = mrb_fixnum_value(1), two = mrb_fixnum_value(2);
        eq(bc2cpp_fixnum_add_fits(mrb_fixnum_value(MRB_FIXNUM_MAX - 1), one), MRB_FIXNUM_MAX);
        eq(bc2cpp_fixnum_add_fits(mrb_fixnum_value(MRB_FIXNUM_MAX - 2), two), MRB_FIXNUM_MAX);
        eq(bc2cpp_fixnum_add_fits(mrb_fixnum_value(MRB_FIXNUM_MIN), one), MRB_FIXNUM_MIN + 1);
        eq(bc2cpp_fixnum_add_fits(mrb_fixnum_value(-1), one), 0);
        eq(bc2cpp_fixnum_sub_fits(mrb_fixnum_value(MRB_FIXNUM_MIN + 1), one), MRB_FIXNUM_MIN);
        eq(bc2cpp_fixnum_sub_fits(mrb_fixnum_value(MRB_FIXNUM_MAX), two), MRB_FIXNUM_MAX - 2);
        eq(bc2cpp_fixnum_sub_fits(mrb_fixnum_value(0), one), -1);
        eq(bc2cpp_fixnum_mul_fits(mrb_fixnum_value(MRB_FIXNUM_MAX), one), MRB_FIXNUM_MAX);
        eq(bc2cpp_fixnum_mul_fits(mrb_fixnum_value(MRB_FIXNUM_MIN), one), MRB_FIXNUM_MIN);
        eq(bc2cpp_fixnum_mul_fits(mrb_fixnum_value(MRB_FIXNUM_MIN / 2), two), MRB_FIXNUM_MIN);
        eq(bc2cpp_fixnum_mul_fits(mrb_fixnum_value(-1), mrb_fixnum_value(MRB_FIXNUM_MAX)), -MRB_FIXNUM_MAX);
        eq(bc2cpp_fixnum_mul_fits(mrb_fixnum_value(-3), mrb_fixnum_value(-5)), 15);
        eq(bc2cpp_fixnum_mul_fits(mrb_fixnum_value(0), mrb_fixnum_value(MRB_FIXNUM_MAX)), 0);
        printf("tagged=%d bad=%d\\n", BC2CPP_TAGGED_FIXNUM, bad);
        return bad;
      }
    CPP
    run = lambda do |name, compiler, flags, tagged|
      exe = File.join(dir, 'probe')
      out, status = Open3.capture2e(compiler, '-std=c++17', '-DMRB_PRESYM_SCANNING', *flags, "-I#{ROOT}/3rd/mruby/include",
                                    src, '-o', exe)
      out, status = Open3.capture2e(exe) if status.success?
      check.call("#{name}: the fits helpers are exact at the Fixnum edges (tagged=#{tagged})",
                 status.success? && out.include?("tagged=#{tagged} bad=0"))
      puts out.lines.first(10).join unless status.success?
    end
    run.call('word boxing, 64-bit mrb_int', HostCxx.pick('g++'), [], 1)
    run.call('forced off', HostCxx.pick('g++'), %w[-DBC2CPP_TAGGED_FIXNUM=0], 0)
    run.call('no boxing', HostCxx.pick('g++'), %w[-DMRB_NO_BOXING], 0)
    m32_cxx = HostCxx.nfcxx?(ENV.fetch('CXX', '')) || ENV.fetch('CXX', '').empty? ? 'g++' : ENV.fetch('CXX')
    if Open3.capture2e(m32_cxx, '-m32', '-x', 'c++', '-', '-o', File.join(dir, 'm32'),
                       stdin_data: "int main() { return 0; }\n").last.success?
      run.call("32-bit word, MRB_INT32 (#{m32_cxx} -m32)", m32_cxx, %w[-m32 -DMRB_INT32 -DBC2CPP_EXPECT_TAGGED], 1)
    else
      # clang's i386 target reads the host's glibc headers, which lack only the empty gnu/stubs-32.h; it cannot link,
      # so the 32-bit word is compiled (the tagged form and both helpers), not run.
      stubs = File.join(dir, 'stubs')
      FileUtils.mkdir_p(File.join(stubs, 'gnu'))
      File.write(File.join(stubs, 'gnu/stubs-32.h'), '')
      host_include = Dir['/usr/include/*-linux-gnu'].first
      out, status = begin
        Open3.capture2e('clang++', '--target=i386-linux-gnu', '-isystem', stubs, *(host_include ? ['-isystem', host_include] : []),
                        '-std=c++17', '-fsyntax-only', '-DMRB_PRESYM_SCANNING', '-DMRB_INT32',
                        '-DBC2CPP_EXPECT_TAGGED', "-I#{ROOT}/3rd/mruby/include", src)
      rescue SystemCallError
        ['', nil]
      end
      if status
        check.call('32-bit word, MRB_INT32 (clang++ i386, compile only): tagged, and the fits helpers compile', status.success?)
        puts out.lines.first(10).join unless status.success?
      else
        puts '  SKIP 32-bit word: neither g++ -m32 nor clang++ --target=i386-linux-gnu is here'
      end
    end
  end
else
  puts '  SKIP: no g++'
end

unless Bc2cppFixtureRuntime.mrbc && system(Bc2cppFixtureRuntime.mrbc, '--version', out: File::NULL, err: File::NULL)
  puts '  SKIP: no host mrbc (set MRBC); the generated-code and behavioural checks need it'
  exit(failures.empty? ? 0 : 1)
end

SRC = <<~'RUBY'
  class GbOps
    LIMIT = 100 * 2
    def initialize; @list = [1, 2, 3]; end
    # literal bound
    def lit(i); while i < 1073741823; i += 1; end; i; end
    # a step of 2 one below the narrowest FIXNUM_MAX
    def two(i); while i < 1073741822; i += 2; end; i; end
    # constant expression bound
    def cst(i); while i < LIMIT; i += 1; end; i; end
    # down to a literal
    def down(k); while k > -1073741824; k -= 1; end; k; end
    # flipped: the bound on the left
    def flip(i); while 1073741823 > i; i += 1; end; i; end
    # negated: until, the false edge
    def neg(i); until i >= 1073741823; i += 1; end; i; end
    # a local Array's size
    def arr(i)
      a = [4, 5, 6]
      n = a.size
      s = 0
      while i < n
        s += a[i]
        i += 1
      end
      [i, s]
    end
    # an ivar Array's size, and `i + 1` into a temporary
    def ivr(i)
      r = 0
      while i < @list.size
        r = @list[i + 1]
        i += 1
      end
      [i, r]
    end
    # -- the overflow arm stays below
    # a parameter bound
    def par(i, n); while i < n; i += 1; end; i; end
    # `<=` the size
    def lesz(i); a = [1]; while i <= a.size; i += 1; end; i; end
    # a step of 2 from below FIXNUM_MAX
    def big(i); while i < 1073741823; i += 2; end; i; end
    # a write between the compare and the add
    def wrt(i, k); while i < 10; i = k; i += 1; k = 10; end; i; end
    # a path that skips the compare
    def skip(i, c); if c; return i unless i < 10; end; i + 1; end
  end
  class GbIv
    W = 24
    H = W * 10
    # constant operands
    def cm; W * 3 + H - 7; end
    # a join of literals, as a register pair and as immediates
    def jn(c); x = c ? 5 : 7; [x * 1000, x - 9, x + 2]; end
    # -- the overflow arm stays below
    # a product past FIXNUM_MAX
    def mx(c); x = c ? 5 : 1073741823; x * 2; end
    # a parameter operand
    def pm(a); a * 3; end
  end
RUBY

FITS = %w[lit two cst down flip neg arr ivr].freeze
KEEPS = %w[par lesz big wrt skip].freeze
OWNERS = %w[GbOps GbIv].freeze
IV_FITS = %w[cm jn].freeze
IV_KEEPS = %w[mx pm].freeze

def code_of(code, name)
  code.scan(/^(?:static )?mrb_value #{name}_impl\w*\(mrb_state\* M.*?(?=^(?:static )?mrb_value \w+\(mrb_state\* M|\z)/m).join
end

dirs = { 'on' => Dir.mktmpdir('bc2cpp-gb'), 'off' => Dir.mktmpdir('bc2cpp-gb-off') }
at_exit { dirs.each_value { |dir| FileUtils.remove_entry(dir) } }
puts '-- generated code'
code, = Bc2cppFixtureRuntime.generate(SRC, dirs['on'], core: true, only_owners: OWNERS)
saved = ENV.fetch('BC2CPP_FIXNUM_GUARD_BOUNDS', nil)
ENV['BC2CPP_FIXNUM_GUARD_BOUNDS'] = '0'
off_code, = Bc2cppFixtureRuntime.generate(SRC, dirs['off'], core: true, only_owners: OWNERS)
saved ? ENV['BC2CPP_FIXNUM_GUARD_BOUNDS'] = saved : ENV.delete('BC2CPP_FIXNUM_GUARD_BOUNDS')
fits = /bc2cpp_fixnum_(?:add|sub)_fits\(/
# An immediate step's checked tier (arr's `s += a[i]` is a register pair and stays checked).
checked = /bc2cpp_fixnum_(?:add|sub)\(r\d+, mrb_fixnum_value\(/
FITS.each do |name|
  body = code_of(code, "GbOps_#{name}")
  check.call("#{name}: the guarded step takes the fits tier, with no overflow arm", body.match?(fits) && !body.match?(checked))
end
check.call('ivr: both `i + 1` and `i += 1` fit', code_of(code, 'GbOps_ivr').scan(fits).size == 2)
KEEPS.each do |name|
  body = code_of(code, "GbOps_#{name}")
  check.call("#{name}: the step keeps its overflow arm", body.match?(checked) && !body.match?(fits))
end
check.call('the core loops (Array#reverse_each) take the fits tier', code_of(code, 'Array_reverse_each').match?(fits))
# GbIv's constant operands take FIXNUM_INTERVAL_FITS's tier whatever this switch is.
check.call('BC2CPP_FIXNUM_GUARD_BOUNDS=0: no fits tier',
           (FITS + KEEPS).none? { |name| code_of(off_code, "GbOps_#{name}").match?(fits) } &&
             !code_of(off_code, 'Array_reverse_each').match?(fits))
any_fits = /bc2cpp_fixnum_(?:add|sub|mul)_fits\(/
any_checked = /bc2cpp_fixnum_(?:add|sub|mul)\(/
IV_FITS.each do |name|
  body = code_of(code, "GbIv_#{name}")
  check.call("#{name}: every + - * takes the fits tier, with no overflow arm",
             body.scan(any_fits).size == 3 && !body.match?(any_checked))
end
IV_KEEPS.each do |name|
  body = code_of(code, "GbIv_#{name}")
  check.call("#{name}: the product keeps its overflow arm", body.match?(/bc2cpp_fixnum_mul\(/) && !body.match?(any_fits))
end
saved = ENV.fetch('BC2CPP_FIXNUM_INTERVAL_FITS', nil)
ENV['BC2CPP_FIXNUM_INTERVAL_FITS'] = '0'
dirs['iv-off'] = Dir.mktmpdir('bc2cpp-gb-iv-off')
iv_off, = Bc2cppFixtureRuntime.generate(SRC, dirs['iv-off'], core: true, only_owners: OWNERS)
saved ? ENV['BC2CPP_FIXNUM_INTERVAL_FITS'] = saved : ENV.delete('BC2CPP_FIXNUM_INTERVAL_FITS')
check.call('BC2CPP_FIXNUM_INTERVAL_FITS=0: the constant operands keep their overflow arms',
           IV_FITS.all? { |name| !code_of(iv_off, "GbIv_#{name}").match?(any_fits) } &&
             !iv_off.sub(TaggedFixnum::PRELUDE, '').match?(/bc2cpp_fixnum_mul_fits\(/))
check.call('no #error in the generated code', !code.include?('#error') && !off_code.include?('#error'))

DRIVER = <<~'RUBY'
  show = lambda do |name, &blk|
    out = begin
      blk.call.inspect
    rescue Exception => e
      "#{e.class}"
    end
    puts "#{name}: #{out}"
  end
  t = GbOps.new
  fmax = 1073741823
  fmin = -1073741824
  show.call('lit') { [t.lit(fmax - 3), t.lit(fmax), t.lit(fmax + 5), t.lit(0.5 + fmax - 3)] }
  show.call('two') { [t.two(fmax - 5), t.two(fmax - 4), t.two(fmax)] }
  show.call('cst') { [t.cst(0), t.cst(199), t.cst(300)] }
  show.call('down') { [t.down(fmin + 3), t.down(fmin), t.down(fmin - 2)] }
  show.call('flip') { [t.flip(fmax - 2), t.flip(fmax)] }
  show.call('neg') { [t.neg(fmax - 2), t.neg(fmax)] }
  show.call('arr') { [t.arr(0), t.arr(2), t.arr(7)] }
  show.call('ivr') { [t.ivr(0), t.ivr(3)] }
  show.call('par') { [t.par(fmax - 2, fmax + 2), t.par(0, 3)] }
  show.call('lesz') { [t.lesz(0), t.lesz(fmax)] }
  show.call('big') { [t.big(fmax - 1), t.big(fmax - 4)] }
  show.call('wrt') { [t.wrt(0, fmax), t.wrt(0, 3)] }
  show.call('skip') { [t.skip(fmax, true), t.skip(fmax, false), t.skip(3, true)] }
  v = GbIv.new
  show.call('cm') { v.cm }
  show.call('jn') { [v.jn(true), v.jn(false)] }
  show.call('mx') { [v.mx(true), v.mx(false)] }
  show.call('pm') { [v.pm(3), v.pm(fmax), v.pm(fmin), v.pm(0.5)] }
  puts 'end'
RUBY

if ENV['CC_GENERATED_ONLY'] == '1'
  puts '  SKIP behavioural comparison: CC_GENERATED_ONLY'
else
  builds = []
  full = Bc2cppFixtureRuntime.full_or_build
  builds << ['mrb_int 64', full, Bc2cppFixtureRuntime.mrbc, ''] if full
  if ENV['BC2CPP_MRUBY_FULL32'] && ENV['BC2CPP_MRBC32']
    builds << ['mrb_int 32 (MRB_INT32, 31-bit Fixnums)', ENV['BC2CPP_MRUBY_FULL32'], ENV['BC2CPP_MRBC32'],
               '-DMRB_32BIT -DMRB_INT32 -no-pie']
  end
  builds << ['no mruby-bigint', ENV['BC2CPP_MRUBY_NOBIGINT'], Bc2cppFixtureRuntime.mrbc, ''] if ENV['BC2CPP_MRUBY_NOBIGINT']
  puts '  SKIP behavioural comparison: needs a full-core libmruby (BC2CPP_MRUBY_FULL, or rake, g++ and 3rd/mruby)' if builds.empty?
  builds.each do |label, build, mrbc, flags|
    saved = ENV.values_at('MRBC', 'BC2CPP_CXXFLAGS')
    ENV['MRBC'] = mrbc
    ENV['BC2CPP_CXXFLAGS'] = "#{saved[1]} #{flags}".strip
    begin
      Dir.mktmpdir('bc2cpp-gb-run') do |dir|
        _code, diag = Bc2cppFixtureRuntime.generate(SRC, dir, core: true, only_owners: OWNERS)
        body = <<~CPP
          static int scenario(mrb_state* M) {
            // The section header is printf'd; the driver's puts may bypass that buffer.
            std::fflush(stdout);
            const char* src = R"GB(#{DRIVER})GB";
            mrb_load_string(M, src);
            std::fflush(stdout);
            if (M->exc) { mrb_print_error(M); M->exc = nullptr; return 1; }
            return 0;
          }
        CPP
        puts "-- #{label} on real mruby, interpreted and compiled"
        built, output = Bc2cppFixtureRuntime.run(dir, diag, OWNERS, body, build: build, full: true)
        check.call("#{label}: the fixture builds and runs", built)
        sections = Bc2cppFixtureRuntime.sections(output)
        interpreted = sections['interpreted']
        compiled = sections['compiled']
        check.call("#{label}: the driver prints every line in both runs",
                   interpreted && interpreted.last == 'end' && compiled&.last == 'end')
        check.call("#{label}: interpreted and compiled runs print the same", interpreted == compiled)
        if interpreted && compiled
          interpreted.zip(compiled).reject { |a, b| a == b }.first(10).each { |a, b| puts "    interpreted: #{a}\n    compiled:    #{b}" }
        end
        puts output.lines.last(30).join unless built && interpreted && compiled
      end
    ensure
      ENV['MRBC'], ENV['BC2CPP_CXXFLAGS'] = saved
    end
  end
end

if failures.empty?
  puts 'bc2cpp fixnum guard bounds check: PASS'
else
  warn "bc2cpp fixnum guard bounds check: #{failures.size} failure(s)"
  exit 1
end
