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
#     - BC2CPP_SHARED_WRITER=0 and BC2CPP_SHARED_IVARS_FREE=0 give each its own again;
#     - GUARDED_WRITER_SHARE: a writer whose DECLARED_IVAR_GUARD is its only difference is a macro for an unguarded
#       one, or one of the same guard condition, under BC2CPP_TRUST_DECLARED alone, and for its own
#       checked definition otherwise; BC2CPP_GUARDED_WRITER_SHARE=0 gives it its own in both.
#   behaviour (needs a full-core libmruby, see Bc2cppFixtureRuntime.full_or_build)
#     - interpreted and compiled runs print the same, through direct calls and by-name sends of the writers;
#     - the guarded writers too, with and without BC2CPP_TRUST_DECLARED; without it a wrong store still raises the
#       violation naming the ivar.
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

GUARDED_SRC = <<~'RUBY'
  class SgA
    attr_accessor :n, :m
    def initialize; @n = 0; @m = 0; end
  end
  class SgB
    attr_accessor :k, :j
    def initialize; @k = 0; @j = 0; end
  end
  class SgC
    attr_accessor :u
    def initialize; @u = 'u'; end
  end
  class SgD
    attr_accessor :s
    def initialize; @s = :s; end
  end
  class SgE
    attr_accessor :t
    def initialize; @t = :e; end
  end
  class SgF
    attr_accessor :w
    def initialize; @w = :f; end
  end
  def sg_drive(objs)
    a, b, c, d, e, f = objs
    a.n = 1; b.k = 2; c.u = 'x'; d.s = :t; e.t = :u; f.w = :v; a.m = 3; b.j = 4
    [a.n, b.k, c.u, d.s, e.t, f.w, a.m, b.j]
  end
RUBY
GUARDED_SIGS = <<~RBS
  class SgA
    @n: Integer
    @m: Integer
  end
  class SgB
    @k: Integer
    @j: Integer
  end
  class SgE
    @t: Symbol
  end
  class SgF
    @w: Symbol
  end
RBS
GUARDED_OWNERS = %w[SgA SgB SgC SgD SgE SgF Object].freeze

def generate_guarded(dir)
  sig = File.join(dir, 'sig')
  FileUtils.mkdir_p(sig)
  File.write(File.join(sig, 'sg.rbs'), GUARDED_SIGS)
  ENV['BC2CPP_SIG_DIRS'] = sig
  Bc2cppFixtureRuntime.generate(GUARDED_SRC, dir, core: true, only_owners: GUARDED_OWNERS)
ensure
  ENV['BC2CPP_SIG_DIRS'] = ''
end

def trusted_alias(member, rep) = "#ifdef BC2CPP_TRUST_DECLARED\n#define #{member}_eq_impl(...) #{rep}_eq_impl(__VA_ARGS__)\n#else\n"

guarded_dir = Dir.mktmpdir('bc2cpp-guarded-writers')
at_exit { FileUtils.remove_entry(guarded_dir) }
guarded, guarded_err = generate_guarded(guarded_dir)
check.call('guarded: no #error in the generated code', !guarded.include?('#error'))
check.call('guarded: the writers are checked', %w[SgA#@n SgA#@m SgB#@k SgB#@j SgE#@t SgF#@w].all? { |iv| guarded.include?("DECLARED_IVAR_GUARD #{iv} */") })
check.call('guarded: an Integer-declared writer is a macro for the unguarded one under TRUST_DECLARED alone',
           guarded.include?(trusted_alias('SgA_m', 'SgC_u')) && guarded.include?(trusted_alias('SgB_j', 'SgC_u')))
check.call('... and names its checked definition otherwise',
           guarded.include?("#else\n#define SgA_m_eq_impl(...) SgA_m_eq_guarded_impl(__VA_ARGS__)\n#endif") &&
             defined_impl?(guarded, 'SgA_m_eq_guarded_impl') && defined_impl?(guarded, 'SgC_u_eq_impl'))
check.call('guarded writers of another condition share it too',
           guarded.include?(trusted_alias('SgE_t', 'SgC_u')) && guarded.include?(trusted_alias('SgF_w', 'SgC_u')))
check.call('with no unguarded writer of the shape, a guarded one of the same condition is the representative',
           guarded.include?(trusted_alias('SgB_k', 'SgA_n')) && defined_impl?(guarded, 'SgA_n_eq_impl'))
check.call('an unguarded writer of the shape stays a plain macro',
           guarded.include?("#define SgD_s_eq_impl(...) SgC_u_eq_impl(__VA_ARGS__)\n") &&
             !guarded.include?(trusted_alias('SgD_s', 'SgC_u')))
ENV['BC2CPP_GUARDED_WRITER_SHARE'] = '0'
guarded_off, = Dir.mktmpdir { |dir| generate_guarded(dir) }
ENV.delete('BC2CPP_GUARDED_WRITER_SHARE')
check.call('BC2CPP_GUARDED_WRITER_SHARE=0 gives each guarded writer its own definition',
           %w[SgA_n SgA_m SgB_k SgB_j SgE_t SgF_w].all? { |b| defined_impl?(guarded_off, "#{b}_eq_impl") } &&
             !guarded_off.include?('#ifdef BC2CPP_TRUST_DECLARED\n#define'))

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

GUARDED_DRIVER = <<~'RUBY'
  objs = [SgA.new, SgB.new, SgC.new, SgD.new, SgE.new, SgF.new]
  p sg_drive(objs)
  a, b, c, d, e, f = objs
  a.send(:n=, 7); b.send(:k=, 8); c.send(:u=, :y); d.send(:s=, 'z'); e.send(:t=, :w); f.send(:w=, :q); b.send(:j=, 9)
  p [a.n, b.k, c.u, d.s, e.t, f.w, a.m, b.j]
  GC.start
  puts 'end'
  [-> { a.n = 'bad' }, -> { b.k = :bad }].each do |bad|
    bad.call
  rescue Exception => ex
    puts "#{ex.class}: #{ex.message}"
  end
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

    guarded_body = <<~CPP
      static int scenario(mrb_state* M) {
        std::fflush(stdout);
        mrb_load_string(M, R"SSZ(#{GUARDED_DRIVER})SSZ");
        std::fflush(stdout);
        if (M->exc) { mrb_print_error(M); M->exc = nullptr; return 1; }
        return 0;
      }
    CPP
    cxxflags = ENV.fetch('BC2CPP_CXXFLAGS', '')
    [false, true].each do |trust|
      what = trust ? 'with BC2CPP_TRUST_DECLARED' : 'checked'
      puts "-- guarded writers, #{what}"
      ENV['BC2CPP_CXXFLAGS'] = trust ? "#{cxxflags} -DBC2CPP_TRUST_DECLARED" : cxxflags
      built, output = Bc2cppFixtureRuntime.run(guarded_dir, guarded_err, GUARDED_OWNERS, guarded_body, build: build, full: true)
      sections = Bc2cppFixtureRuntime.sections(output)
      upto_end = ->(lines) { lines && (i = lines.index('end')) ? lines[0..i] : lines }
      interpreted = upto_end.call(sections['interpreted'])
      compiled_all = sections['compiled']
      check.call("guarded (#{what}): it builds, and the compiled run prints what the interpreted one does",
                 built && interpreted&.last == 'end' && interpreted == upto_end.call(compiled_all))
      unless trust
        check.call('guarded (checked): a wrong store raises the violation naming the ivar',
                   %w[SgA#@n SgB#@k].all? do |iv|
                     compiled_all.to_a.drop_while { |l| l != 'end' }.any? { |l| l.include?(iv) && l.include?('Integer') }
                   end)
      end
      puts output.lines.last(30).join unless built && interpreted
    end
    cxxflags.empty? ? ENV.delete('BC2CPP_CXXFLAGS') : ENV['BC2CPP_CXXFLAGS'] = cxxflags
  end
end

if failures.empty?
  puts 'bc2cpp shared shapes check: PASS'
else
  warn "bc2cpp shared shapes check: #{failures.size} failure(s)"
  exit 1
end
