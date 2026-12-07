#!/usr/bin/env ruby
# frozen_string_literal: true

# SHARED_WRITER, SHARED_IVARS_FREE (tools/bc2cpp/codegen_emit.rb): synthesized writers of the same body text and
# field offset are one function, and every embedded-ivar struct's dfree is one function.
#
#   generated code (needs a host mrbc)
#     - two classes whose written ivar sits behind the same leading field types share one `_eq_impl`: one defines it
#       (through the field's offset), the other's name is a macro for it, static_assert'ed at the same offset;
#     - a writer behind other leading fields keeps its own function;
#     - each struct's data type names bc2cpp_trivial_ivars_free;
#     - BC2CPP_SHARED_WRITER=0 and BC2CPP_SHARED_IVARS_FREE=0 give each its own again.
#   behaviour (needs a full-core libmruby, see Bc2cppFixtureRuntime.full_or_build)
#     - interpreted and compiled runs print the same, through direct calls and by-name sends of the writers.
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] ruby scripts/bc2cpp/shared_shapes_check.rb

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
  class SsA
    attr_accessor :x, :y
    def initialize; @x = nil; @y = 'a'; end
  end

  class SsB
    attr_accessor :p, :q
    def initialize; @p = []; @q = :b; end
  end

  class SsC
    attr_accessor :z
    def initialize; @n = 0; @m = 'm'; @z = nil; end
    def bump; @n += 1; @m = @n; end
  end

  def ss_drive(objs)
    a, b, c = objs
    a.x = [1]; a.y = 'y'; b.p = 'p'; b.q = 2; c.z = 3.5; c.bump
    [a.x, a.y, b.p, b.q, c.z]
  end
RUBY
OWNERS = %w[SsA SsB SsC Object].freeze

def generate(src)
  Dir.mktmpdir { |dir| Bc2cppFixtureRuntime.generate(src, dir, core: true, only_owners: OWNERS) }
end

def defined_impl?(code, name) = code.match?(/^mrb_value #{name}\(mrb_state\* M, mrb_value self, mrb_value arg\) \{/)

baseline_dir = Dir.mktmpdir('bc2cpp-shared-shapes')
at_exit { FileUtils.remove_entry(baseline_dir) }
puts '-- generated code'
code, baseline_err = Bc2cppFixtureRuntime.generate(SRC, baseline_dir, core: true, only_owners: OWNERS)
check.call('no #error in the generated code', !code.include?('#error'))
check.call('the first writer of the shape is defined', defined_impl?(code, 'SsA_x_eq_impl'))
check.call('... through the field offset', code.include?('offsetof(SsA_ivars, ivar_x)))'))
check.call('the same-offset writer of another class is a macro for it',
           code.include?('#define SsB_p_eq_impl(...) SsA_x_eq_impl(__VA_ARGS__)') && !defined_impl?(code, 'SsB_p_eq_impl'))
check.call('... static_assert\'ed at the same offset',
           code.include?('static_assert(offsetof(SsB_ivars, ivar_p) == offsetof(SsA_ivars, ivar_x)'))
check.call('the second field is shared too',
           code.include?('#define SsB_q_eq_impl(...) SsA_y_eq_impl(__VA_ARGS__)'))
check.call('a writer behind other leading fields keeps its own function', defined_impl?(code, 'SsC_z_eq_impl'))
check.call('each data type names the shared dfree',
           code.scan(/static const mrb_data_type \w+ = \{ "\w+", bc2cpp_trivial_ivars_free,/).size >= 3 &&
             !code.match?(/static void Ss\w+_ivars_free\(/))
ENV['BC2CPP_SHARED_WRITER'] = '0'
ENV['BC2CPP_SHARED_IVARS_FREE'] = '0'
off, = generate(SRC)
ENV.delete('BC2CPP_SHARED_WRITER')
ENV.delete('BC2CPP_SHARED_IVARS_FREE')
check.call('BC2CPP_SHARED_WRITER=0 defines every writer',
           %w[SsA_x SsA_y SsB_p SsB_q SsC_z].all? { |b| defined_impl?(off, "#{b}_eq_impl") } && !off.include?('#define SsB_p_eq_impl'))
check.call('BC2CPP_SHARED_IVARS_FREE=0 gives each struct its own dfree',
           off.include?('static void SsA_ivars_free(') && !off.include?('bc2cpp_trivial_ivars_free'))

DRIVER = <<~'RUBY'
  objs = [SsA.new, SsB.new, SsC.new]
  p ss_drive(objs)
  a, b, c = objs
  a.send(:x=, :sx); b.send(:p=, 'sp'); c.send(:z=, nil); b.send(:q=, a)
  p [a.x, a.y, b.p, b.q.class, c.z, a.instance_variables, b.instance_variable_get(:@p)]
  GC.start
  p [a.x, b.p, b.q.x]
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
        const char* src = R"SSZ(#{DRIVER})SSZ";
        mrb_load_string(M, src);
        std::fflush(stdout);
        if (M->exc) { mrb_print_error(M); M->exc = nullptr; return 1; }
        return 0;
      }
    CPP
    built, output = Bc2cppFixtureRuntime.run(baseline_dir, baseline_err, OWNERS, body, build: build, full: true)
    check.call('the fixtures build and run', built)
    sections = Bc2cppFixtureRuntime.sections(output)
    interpreted = sections['interpreted']
    compiled = sections['compiled']
    check.call("the driver prints #{interpreted&.size} lines in both runs",
               interpreted && interpreted.last == 'end' && compiled&.last == 'end')
    check.call('interpreted and compiled runs print the same', interpreted == compiled)
    if interpreted && compiled
      interpreted.zip(compiled).reject { |a, b| a == b }.first(10).each { |a, b| puts "    interpreted: #{a}\n    compiled:    #{b}" }
    end
    puts output.lines.last(30).join unless built && interpreted && compiled
  end
end

if failures.empty?
  puts 'bc2cpp shared shapes check: PASS'
else
  warn "bc2cpp shared shapes check: #{failures.size} failure(s)"
  exit 1
end
