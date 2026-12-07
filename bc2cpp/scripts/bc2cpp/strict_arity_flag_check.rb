#!/usr/bin/env ruby
# frozen_string_literal: true

# STRICT_ARITY_FLAG (strict_arity_flag, bc2cpp_block_strict_arity): a plain `|a, b|` direct entry leaves the strict
# (Kernel#lambda) count check out; its env's flag word carries 1 + the mandatory count, and the two callers that can
# pass strict = true (bc2cpp_block_thunk, bc2cpp_yield_argv) raise vm.c's ArgumentError from it. Every route a lambda
# over such a block is called by (Proc#call, a splat call, yield from compiled code, an interpreted iterator) still
# raises it, and a plain block still spreads and pads. BC2CPP_STRICT_ARITY_FLAG=0 keeps the check in the entry.
# The behaviour part needs BC2CPP_MRUBY_FULL, or rake and a C++ compiler.
ENV['BC2CPP_SIG_DIRS'] = ''

require 'tmpdir'
require_relative 'check_support'
require_relative 'fixture_runtime'

suite = FixtureCheck.new('strict_arity_flag_check')
suite.require_mrbc!

SOURCE = <<~RUBY
  class SafHost
    def lams
      [lambda { 0 }, lambda { |a| a }, lambda { |a, b| [a, b] }]
    end

    def give(x) = yield(x)
    def give2(x, y) = yield(x, y)

    def try
      yield
    rescue ArgumentError => e
      e.message
    end

    def strict_routes
      l0, l1, l2 = lams
      out = [l0.call, l1.call(5), l2.call(1, 2), l2[3, 4]]
      out << try { l0.call(1) } << try { l1.call } << try { l1.call(1, 2) } << try { l2.call([1, 2]) }
      out << try { l2.call(*[1]) } << try { l1.call(*[]) }
      out << try { give(1, &l2) } << try { give2(1, 2, &l1) } << give(7, &l1)
      out << try { [[1, 2]].map(&l2) } << try { [1].each(&l0) } << [[1, 2]].map { |p| l2.call(*p) }
      out
    end

    def plain_routes
      got = []
      give([1, 2]) { |a, b| got << [a, b] }
      give(3) { |a, b| got << [a, b] }
      give2(4, 5) { |a| got << a }
      [[6, 7], 8].each { |a, b| got << [a, b] }
      got
    end
  end
  class SafUser
    def run_strict(h) = h.strict_routes
    def run_plain(h) = h.plain_routes
  end
RUBY

OWNERS = %w[SafHost SafUser].freeze

def compiled?(code, name)
  code.match?(/^(?:static )?mrb_value #{name}\(mrb_state\* M/)
end

# The direct entries of SafHost's blocks, name => body.
def entries(code)
  code.scan(/^static mrb_value (SafHost_\w+_direct)\(mrb_state\* M, struct REnv\* bc2cpp_env, bool bc2cpp_strict.*?\n\}\n/m)
      .to_h { |(name)| [name, code[/^static mrb_value #{name}\(.*?\n\}\n/m]] }
end

CHECK_LINE = /if \(bc2cpp_strict && bc2cpp_argc != \d+\) mrb_argnum_error/

Dir.mktmpdir('bc2cpp-strict-arity-flag') do |dir|
  code, err = Bc2cppFixtureRuntime.generate(SOURCE, dir, core: true, only_owners: OWNERS)
  suite.check('methods holding the lambdas compile', %w[SafHost_lams_impl SafHost_strict_routes_impl].all? { |f| compiled?(code, f) })
  flagged = entries(code)
  suite.check('the lambda blocks have direct entries', flagged.keys.count { |k| k.start_with?('SafHost_lams_') } == 3)
  suite.check('no direct entry checks the strict count itself', !flagged.empty? && flagged.values.none? { |b| b.match?(CHECK_LINE) })
  words = flagged.keys.select { |k| k.start_with?('SafHost_lams_') }.map do |name|
    code[/&#{name}\)\)\), mrb_int_value\(M, (\d+)\)/, 1].to_i
  end
  suite.check('each env flag word carries 1 + the mandatory count', words.map { |w| (w >> 4) & 0xfff }.sort == [1, 2, 3])

  ENV['BC2CPP_STRICT_ARITY_FLAG'] = '0'
  off_dir = File.join(dir, 'off')
  FileUtils.mkdir_p(off_dir)
  off_code, = Bc2cppFixtureRuntime.generate(SOURCE, off_dir, core: true, only_owners: OWNERS)
  ENV.delete('BC2CPP_STRICT_ARITY_FLAG')
  off = entries(off_code)
  suite.check('BC2CPP_STRICT_ARITY_FLAG=0 keeps the check in each plain entry',
              off.keys.select { |k| k.start_with?('SafHost_lams_') }.all? { |k| off[k].match?(CHECK_LINE) } &&
                off_code.scan(/_direct\)\)\), mrb_int_value\(M, (\d+)\)/).none? { |(w)| w.to_i >= 16 })

  build = ENV['CC_GENERATED_ONLY'] == '1' ? nil : Bc2cppFixtureRuntime.full_or_build
  if build.nil?
    puts '  SKIP strict arity behaviour: needs a full-core libmruby (BC2CPP_MRUBY_FULL, or rake and g++)'
  else
    scenario = <<~CPP
      static int scenario(mrb_state* M) {
        mrb_value u = mrb_funcall_argv(M, mrb_obj_value(mrb_class_get(M, "SafUser")), mrb_intern_lit(M, "new"), 0, nullptr);
        mrb_value h = mrb_funcall_argv(M, mrb_obj_value(mrb_class_get(M, "SafHost")), mrb_intern_lit(M, "new"), 0, nullptr);
        call(M, "run_strict", u, "run_strict", 1, &h);
        call(M, "run_plain", u, "run_plain", 1, &h);
        return 0;
      }
    CPP
    built, output = Bc2cppFixtureRuntime.run(dir, err, OWNERS, scenario, build: build, full: true)
    suite.check('fixture builds and runs', built)
    sections = Bc2cppFixtureRuntime.sections(output)
    plain = ->(lines) { lines.to_a.reject { |l| l.start_with?('  dispatches=') } }
    interpreted = plain.call(sections['interpreted'])
    compiled = plain.call(sections['compiled'])
    suite.check('the interpreter raises for every wrong count',
                interpreted.any? { |l| l.start_with?('run_strict => ') && l.scan('wrong number of arguments').size == 10 })
    suite.check('compiled matches interpreted', !compiled.empty? && compiled == interpreted)
  end
end

suite.finish!
