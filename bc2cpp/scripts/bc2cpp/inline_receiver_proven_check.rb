#!/usr/bin/env ruby
# encoding: UTF-8
# frozen_string_literal: true

# INLINE_RECEIVER_PROVEN (tools/bc2cpp/codegen_loop_regions.rb note_inline_receiver_proven): an inlined block loop
# whose receiver the flow proves is exactly the loop's class (the set holds that one bit, no nil) has no
# inline_receiver_guard tripwire; a receiver the flow leaves nil-or-Array (an ivar not yet assigned) keeps it.
#
#   generated code (needs a host mrbc)
#     - `[..].each`, `[..].map`, `[..].select` and `{..}.each` without the tripwire;
#     - `@h.each` over a maybe-nil ivar keeps the nil arm and the tripwire, and so does a receiver only
#       trace_new_target names (an `Array.new` local);
#     - BC2CPP_INLINE_RECEIVER_PROVEN=0 brings every tripwire back;
#   behaviour (needs a full-core libmruby, see Bc2cppFixtureRuntime.full_or_build)
#     - interpreted and compiled runs print the same, the nil ivar's NoMethodError included.
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] ruby scripts/bc2cpp/inline_receiver_proven_check.rb

require 'tmpdir'
require_relative 'fixture_runtime'

# The fixture is its own closed world: the repository signatures name classes it does not define.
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
  class IrpBox
    def initialize(fill)
      @h = [3, 4] if fill
    end
    def lit; r = 0; [1, 2, 3].each { |v| r += v }; r; end
    def made; a = Array.new(3, 5); s = 0; a.each { |v| s += v }; s; end
    def mapped; [4, 5].map { |v| v * 2 }; end
    def picked; [4, 5, 6].select { |v| v > 4 }; end
    def heach; r = 0; { a: 1, b: 2 }.each { |_k, v| r += v }; r; end
    def maybe; r = 0; @h.each { |v| r += v }; r; end
  end
  class IrpUse
    METHODS = %i[lit made mapped picked heach maybe].freeze
    def run(fill)
      b = IrpBox.new(fill)
      METHODS.map do |m|
        begin
          b.send(m).inspect
        rescue NoMethodError => e
          "#{e.class}: #{e.message}"
        end
      end
    end
  end
RUBY

OWNERS = %w[IrpBox IrpUse].freeze
PROVEN = %w[IrpBox_lit IrpBox_mapped IrpBox_picked IrpBox_heach].freeze
LOOPS = { 'IrpBox_lit' => 'bc2cpp_each_i_', 'IrpBox_made' => 'bc2cpp_each_i_', 'IrpBox_heach' => 'for (' }.freeze

def method_code(code, name)
  code[/^mrb_value #{name}_impl\(mrb_state\* M.*?(?=^(?:static )?mrb_value \w+\(mrb_state\* M|\z)/m].to_s
end

def tripwires(code, name) = method_code(code, name).lines.grep(/receiver for inlined/)

dir = Dir.mktmpdir('bc2cpp-inline-recv-proven')
off_dir = Dir.mktmpdir('bc2cpp-inline-recv-proven-off')
at_exit { [dir, off_dir].each { |d| FileUtils.remove_entry(d) } }
puts '-- generated code'
code, err = Bc2cppFixtureRuntime.generate(SRC, dir, core: true, only_owners: OWNERS)
ENV['BC2CPP_INLINE_RECEIVER_PROVEN'] = '0'
begin
  off_code, = Bc2cppFixtureRuntime.generate(SRC, off_dir, core: true, only_owners: OWNERS)
ensure
  ENV.delete('BC2CPP_INLINE_RECEIVER_PROVEN')
end
check.call('no #error in the generated code', !code.include?('#error') && !off_code.include?('#error'))
LOOPS.each do |fn, marker|
  check.call("#{fn}: the block is an inlined loop", method_code(code, fn).include?(marker))
end
PROVEN.each do |fn|
  check.call("#{fn}: a flow-proven receiver has no tripwire", tripwires(code, fn).empty?)
  check.call("BC2CPP_INLINE_RECEIVER_PROVEN=0 #{fn}: the tripwire is back", !tripwires(off_code, fn).empty?)
end
check.call('IrpBox_made: a receiver the flow does not settle keeps its tripwire', !tripwires(code, 'IrpBox_made').empty?)
check.call('IrpBox_maybe: a maybe-nil ivar keeps its nil arm and tripwire',
           tripwires(code, 'IrpBox_maybe').any? { |line| line.include?('mrb_nil_p(') })

DRIVER = <<~'RUBY'
  u = IrpUse.new
  [true, false].each { |fill| u.run(fill).each_with_index { |line, i| puts "#{fill} #{IrpUse::METHODS[i]}: #{line}" } }
  puts 'end'
RUBY

if ENV['CC_GENERATED_ONLY'] == '1'
  puts '  SKIP behavioural comparison: CC_GENERATED_ONLY'
else
  build = Bc2cppFixtureRuntime.full_or_build
  if build.nil?
    puts '  SKIP behavioural comparison: needs a full-core libmruby (BC2CPP_MRUBY_FULL, or rake, g++ and 3rd/mruby)'
  else
    puts '-- fixtures on real mruby, interpreted and compiled'
    body = <<~CPP
      static int scenario(mrb_state* M) {
        std::fflush(stdout);
        const char* src = R"IRP(#{DRIVER})IRP";
        mrb_load_string(M, src);
        std::fflush(stdout);
        if (M->exc) { mrb_print_error(M); M->exc = nullptr; return 1; }
        return 0;
      }
    CPP
    built, output = Bc2cppFixtureRuntime.run(dir, err, OWNERS, body, build: build, full: true)
    check.call('the fixtures build and run', built)
    sections = Bc2cppFixtureRuntime.sections(output)
    interpreted = sections['interpreted']
    compiled = sections['compiled']
    check.call('the nil ivar raises NoMethodError',
               interpreted.to_a.any? { |l| l.start_with?('false maybe: NoMethodError:') })
    check.call('interpreted and compiled runs print the same',
               interpreted && interpreted.last == 'end' && interpreted == compiled)
    if interpreted && compiled
      interpreted.zip(compiled).reject { |a, b| a == b }.first(10).each { |a, b| puts "    interpreted: #{a}\n    compiled:    #{b}" }
    end
    puts output.lines.last(30).join unless built && interpreted && compiled
  end
end

if failures.empty?
  puts 'bc2cpp inline receiver proven check: PASS'
else
  warn "bc2cpp inline receiver proven check: #{failures.size} failure(s)"
  exit 1
end
