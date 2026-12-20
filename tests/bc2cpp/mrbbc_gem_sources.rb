#!/usr/bin/env ruby
# scripts/mrbbc-gem-sources.rb on a tiny fake gem directory: the list holds the gem's files in load order (a file after the
# files it requires) and the entry last; set.rb, monitor.rb, securerandom.rb, random/formatter.rb, native extensions and
# rubygems internals are left out (the runtime has Set, Monitor and SecureRandom); singleton.rb stays (the runtime has no
# Singleton); the closed world prelude is first (--no-prelude leaves it out); a `$0`/`__FILE__` guard and a `require_relative` in the entry do not matter; a failing entry is an error.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'

tool = File.expand_path('../../scripts/mrbbc-gem-sources.rb', __dir__)
checks = 0
check = lambda do |ok, what|
  raise "mrbbc-gem-sources: #{what}" unless ok
  checks += 1
end

Dir.mktmpdir('mrbbc-gem-sources') do |dir|
  home = File.join(dir, 'gems')
  lib = File.join(home, 'gems', 'tinygem-1.0', 'lib')
  FileUtils.mkdir_p([lib + '/tinygem', File.join(home, 'specifications')])
  File.write(File.join(home, 'specifications', 'tinygem-1.0.gemspec'), <<~RUBY)
    Gem::Specification.new do |s|
      s.name = 'tinygem'
      s.version = '1.0'
      s.summary = 'fake'
      s.authors = ['x']
      s.require_paths = ['lib']
      s.files = []
    end
  RUBY
  File.write(File.join(lib, 'tinygem.rb'), <<~RUBY)
    require 'set'
    require 'monitor'
    require 'securerandom'
    require 'singleton'
    require 'tinygem/a'
    require_relative 'tinygem/b'
    module Tinygem
      LOADED = Set.new([A, B]).size + SecureRandom.hex(1).size
    end
  RUBY
  File.write(File.join(lib, 'tinygem', 'a.rb'), "module Tinygem; A = 1; end\n")
  File.write(File.join(lib, 'tinygem', 'b.rb'), "require 'tinygem/a'\nmodule Tinygem; B = A + 1; end\n")
  entry = File.join(dir, 'boot.rb')
  File.write(entry, <<~RUBY)
    require 'tinygem'
    def run = puts(Tinygem::LOADED)
    run if __FILE__ == $0
  RUBY
  out = File.join(dir, 'sources.txt')
  stdout, stderr, status = Open3.capture3(RbConfig.ruby, tool, entry, '--gem-home', home, '-o', out, '--report')
  check.call(status.success?, "the tool failed: #{stderr}")
  check.call(stdout.empty?, 'with -o the list is not on stdout')
  list = File.readlines(out, chomp: true)
  rel = list.map { |p| p.start_with?(dir) ? p.delete_prefix(dir + '/') : File.basename(p) }
  # the gem's files come before the requirer, the entry is last
  gem_files = rel.grep(%r{\Agems/gems/tinygem-1\.0/lib/})
  check.call(gem_files == %w[gems/gems/tinygem-1.0/lib/tinygem/a.rb gems/gems/tinygem-1.0/lib/tinygem/b.rb
                              gems/gems/tinygem-1.0/lib/tinygem.rb], "gem files in load order: #{gem_files.inspect}")
  check.call(rel.last == 'boot.rb', "the entry is last: #{rel.last}")
  prelude = File.expand_path('../mrbbc/runtime/closed_world_prelude.rb', __dir__)
  check.call(File.file?(prelude), 'the closed world prelude exists')
  check.call(list.first == prelude, "the closed world prelude is first: #{list.first}")
  check.call(list.count(prelude) == 1, 'the prelude is once in the list')
  check.call(File.read(prelude).include?('def autoload('), 'the prelude answers autoload')
  check.call(list.all? { |p| p.start_with?('/') && p.end_with?('.rb') }, 'absolute .rb paths only')
  check.call(list.any? { |p| p.end_with?('/singleton.rb') }, 'singleton.rb stays: the runtime has no Singleton')
  %w[set.rb monitor.rb securerandom.rb random/formatter.rb].each do |name|
    check.call(list.none? { |p| p.end_with?("/#{name}") }, "#{name} is left out")
    # (CRuby's rubygems loads monitor at start-up, before the hook: it is not in the delta, so --report cannot name it)
    next if name == 'monitor.rb'
    # (Ruby 3.5+ has Set in core: `require 'set'` loads no file, so there is no set.rb to name)
    next if name == 'set.rb' && Gem::Version.new(RUBY_VERSION) >= Gem::Version.new('3.5')
    check.call(stderr.match?(%r{left out \S*#{Regexp.escape(name)}: }), "--report names #{name}")
  end
  check.call(list.none? { |p| p =~ %r{/(?:rubygems|bundler)(?:\.rb|/)} && !p.end_with?('/rubygems/version.rb', '/rubygems/deprecate.rb') },
             'rubygems and bundler are left out (but Gem::Version and the deprecate.rb it requires)')
  check.call(list.any? { |p| p.end_with?('/rubygems/version.rb') }, 'rubygems/version.rb is in the list')
  check.call(list.uniq == list, 'no file twice')

  # without -o: the list on stdout, and the same
  stdout2, _e, status2 = Open3.capture3(RbConfig.ruby, tool, entry, '--gem-home', home)
  check.call(status2.success? && stdout2 == File.read(out), 'the list on stdout is the -o list')

  # --no-prelude: the same list without the first line
  out_np = File.join(dir, 'sources-np.txt')
  _o, e_np, st_np = Open3.capture3(RbConfig.ruby, tool, entry, '--gem-home', home, '-o', out_np, '--no-prelude')
  check.call(st_np.success?, "--no-prelude failed: #{e_np}")
  # (the prelude brings rubygems/version.rb and deprecate.rb after it: Gem::Version needs the prelude's `module Gem`)
  check.call(File.readlines(out_np, chomp: true) == list.drop(1).reject { |p| p.end_with?('/rubygems/version.rb', '/rubygems/deprecate.rb') },
             '--no-prelude leaves the prelude out and nothing else')

  # a failing entry is an error, not a short list
  bad = File.join(dir, 'bad.rb')
  File.write(bad, "require 'tinygem'\nraise 'boot failed'\n")
  _o, e3, status3 = Open3.capture3(RbConfig.ruby, tool, bad, '--gem-home', home)
  check.call(!status3.success? && e3.include?('boot failed'), 'a failing entry is reported')

  # a file whose LAST statements are requires (ActiveRecord's errors.rb ends with `require "active_record/associations/errors"`,
  # which reopens what errors.rb defines): the required file comes after it, not before ($LOADED_FEATURES' order)
  tail_lib = File.join(dir, 'taillib')
  FileUtils.mkdir_p(tail_lib)
  File.write(File.join(tail_lib, 'main.rb'), "module Main; BASE = 1; end\n\nrequire_relative 'tail'\n# the end\n")
  File.write(File.join(tail_lib, 'tail.rb'), "module Main; EXT = BASE + 1; end\n")
  tail_entry = File.join(dir, 'tail_boot.rb')
  File.write(tail_entry, "require_relative 'taillib/main'\nputs Main::EXT\n")
  tail_out, tail_err, tail_st = Open3.capture3(RbConfig.ruby, tool, tail_entry, '--no-prelude')
  check.call(tail_st.success?, "a tail require: the tool failed: #{tail_err}")
  tail_list = tail_out.lines(chomp: true).map { |p| File.basename(p) }
  check.call(tail_list == %w[main.rb tail.rb tail_boot.rb], "a trailing require is listed after its requirer: #{tail_list.inspect}")

  # files loaded through a Dir[] glob are in the list, in $LOADED_FEATURES order, and --report names the order hazard of a
  # circular require_relative (the file required from inside the other one finishes first, so it is listed before it; circ_b has nothing of its own before
  # the require, so there is no point to split it at)
  glob_lib = File.join(dir, 'globlib')
  FileUtils.mkdir_p(File.join(glob_lib, 'parts'))
  File.write(File.join(glob_lib, 'main.rb'), "module Main; end\nDir[File.expand_path('parts/*.rb', __dir__)].sort.each { |f| require f }\n")
  File.write(File.join(glob_lib, 'parts', 'one.rb'), "module Main; ONE = 1; end\n")
  File.write(File.join(glob_lib, 'parts', 'two.rb'), "module Main; TWO = ONE + 1; end\n")
  File.write(File.join(glob_lib, 'circ_a.rb'), "require_relative 'circ_b'\nmodule Circ; A = 1; end\n")
  File.write(File.join(glob_lib, 'circ_b.rb'), "require_relative 'circ_a'\nmodule Circ; B = 2; end\n")
  File.write(File.join(glob_lib, 'late.rb'), "def late = 1\nrequire_relative 'circ_b' if false\nclass K; def m = (require_relative 'circ_a'); end\n")
  glob_entry = File.join(dir, 'glob_boot.rb')
  File.write(glob_entry, "require_relative 'globlib/main'\nrequire_relative 'globlib/circ_b'\nrequire_relative 'globlib/late'\n")
  g_out, g_err, g_st = Open3.capture3(RbConfig.ruby, tool, glob_entry, '--report', '--no-prelude')
  check.call(g_st.success?, "the glob boot failed: #{g_err}")
  g_list = g_out.lines(chomp: true).map { |p| p.delete_prefix(dir + '/') }
  check.call(g_list == %w[globlib/parts/one.rb globlib/parts/two.rb globlib/main.rb globlib/circ_a.rb globlib/circ_b.rb
                          globlib/late.rb glob_boot.rb], "the glob-loaded files are listed in load order: #{g_list.inspect}")
  hazards = g_err.lines.grep(/order hazard/)
  check.call(hazards.size == 1 && hazards.first.include?('circ_a.rb require_relatives') && hazards.first.include?('circ_b.rb'),
             "--report names the circular require_relative: #{g_err}")
  _o2, g_err2, = Open3.capture3(RbConfig.ruby, tool, glob_entry, '--no-prelude')
  check.call(g_err2.lines.grep(/order hazard/).empty?, 'the hazard is a --report line only')

  # a NESTED load: a file that an autoload reference (or a require in the middle of a file) triggers loads right there, while its
  # requirer is still running, so it can read what the requirer defined before the trigger. $LOADED_FEATURES lists it before the
  # requirer; the tool splits the requirer at the statement holding the trigger: part 1, the nested file, part 2 (module / class
  # openers repeated, lines kept, the magic comment repeated, a bare `private` kept in effect), and a built program prints
  # what CRuby prints.
  nest_lib = File.join(dir, 'nestlib')
  FileUtils.mkdir_p(File.join(nest_lib, 'fg'))
  File.write(File.join(nest_lib, 'fg.rb'), <<~RUBY)
    # frozen_string_literal: true

    module Fg
      autoload :Merger, 'fg/merger'
      class Rel < Array
        VALUES = %i[a b c].freeze
        scratch = 1
        private
        def hidden = scratch_free
        NORM = Merger::NORMAL
        public
        def reveal = hidden
        private
        def scratch_free = :hidden_ok
      end
      AFTER = Rel::NORM.size
      LITERAL_FROZEN = 'lit'.frozen?
    end
  RUBY
  File.write(File.join(nest_lib, 'fg', 'merger.rb'), <<~RUBY)
    module Fg
      class Rel
        class Merger
          NORMAL = Rel::VALUES - [:a]
        end
      end
    end
  RUBY
  nest_entry = File.join(dir, 'nest_boot.rb')
  File.write(nest_entry, <<~RUBY)
    $LOAD_PATH.unshift File.join(__dir__, 'nestlib')
    require 'fg'
    p Fg::AFTER, Fg::Rel::NORM, Fg::LITERAL_FROZEN, Fg::Rel.new.reveal, Fg::Rel.private_instance_methods(false).sort
    p((Fg::Rel.new.hidden rescue :private))
  RUBY
  nest_list = File.join(dir, 'nest.txt')
  _o, n_err, n_st = Open3.capture3(RbConfig.ruby, tool, nest_entry, '-o', nest_list, '--report', '--no-prelude')
  check.call(n_st.success?, "the nested boot failed: #{n_err}")
  n_rel = File.readlines(nest_list, chomp: true).map { |l| l.delete_prefix(dir + '/') }
  check.call(n_rel.map { |l| l.sub(/-[0-9a-f]{6}\./, '-H.') } ==
             %w[nest.txt.parts/fg-H.1.rb nestlib/fg/merger.rb nest.txt.parts/fg-H.2.rb nest_boot.rb],
             "the requirer is split around the nested file: #{n_rel.inspect}")
  check.call(n_err.include?('split nested load') && n_err.include?('merger.rb'), "--report names the split: #{n_err}")
  part1, part2 = File.read(File.join(dir, n_rel[0])), File.read(File.join(dir, n_rel[2]))
  check.call(part1.lines.first.include?('frozen_string_literal') && part1.include?('VALUES =') && !part1.include?('NORM ='),
             'part 1 is the requirer up to the trigger statement')
  check.call(part2.lines.first.include?('frozen_string_literal'), 'the magic comment is repeated in part 2')
  nl = part2.lines.index { |l| l.include?('NORM = Merger::NORMAL') }
  check.call(nl == File.read(File.join(nest_lib, 'fg.rb')).lines.index { |l| l.include?('NORM = Merger::NORMAL') },
             'part 2 keeps the original line numbers')
  check.call(part2.lines[nl].start_with?('module Fg; class Rel; private; '), "part 2 repeats the openers and the visibility: #{part2.lines[nl]}")
  expected_nest, = Open3.capture3(RbConfig.ruby, nest_entry)
  require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
  ENV['MRBBC_LOWER_LENIENT'] = '1' # (rubygems/version.rb's YAML coder methods are not lowered, and the program never runs them)
  nest_list_pre = File.join(dir, 'nest_pre.txt')
  _o, e_pre, st_pre = Open3.capture3(RbConfig.ruby, tool, nest_entry, '-o', nest_list_pre)
  check.call(st_pre.success?, "the nested boot with the prelude failed: #{e_pre}")
  exe = ScriptWorldMrbbcBuild.build(sources: File.readlines(nest_list_pre, chomp: true), output: File.join(dir, 'nest'), value: '8')
  out, err, st = Open3.capture3(exe)
  check.call(st.success? && err.empty? && out == expected_nest, "the built program prints what CRuby prints:\n#{out}#{err}\nwant:\n#{expected_nest}")

  # a trigger the tool cannot place (inside a method body) or a split that would lose a local variable is not split, and --report says so
  haz_lib = File.join(dir, 'hazlib')
  FileUtils.mkdir_p(haz_lib)
  File.write(File.join(haz_lib, 'inner.rb'), "module Haz; Inner = 1; end\n")
  File.write(File.join(haz_lib, 'inner2.rb'), "module Haz; Inner2 = 2; end\n")
  File.write(File.join(haz_lib, 'haz.rb'), <<~RUBY)
    module Haz
      autoload :Inner, 'inner'
      autoload :Inner2, 'inner2'
      OWN = 1
      def self.m = Inner
      m
      keep = 5
      X = Inner2
      Y = keep
    end
  RUBY
  haz_entry = File.join(dir, 'haz_boot.rb')
  File.write(haz_entry, "$LOAD_PATH.unshift File.join(__dir__, 'hazlib')\nrequire 'haz'\nHaz")
  h_out, h_err, h_st = Open3.capture3(RbConfig.ruby, tool, haz_entry, '-o', File.join(dir, 'haz.txt'), '--report', '--no-prelude')
  check.call(h_st.success?, "the hazard boot failed: #{h_err}")
  h_list = File.readlines(File.join(dir, 'haz.txt'), chomp: true).map { |l| File.basename(l) }
  check.call(h_list == %w[inner.rb inner2.rb haz.rb haz_boot.rb], "an unplaceable trigger leaves the file whole: #{h_list.inspect}")
  check.call(h_err.include?('inside a method body') && h_err.include?('local variable keep'), "--report names both hazards: #{h_err}")

  # the exclusion table, on paths
  require tool
  dirs = ['/opt/ruby/lib/ruby/3.3.0']
  {
    '/opt/ruby/lib/ruby/3.3.0/set.rb' => true,
    '/opt/ruby/lib/ruby/3.3.0/monitor.rb' => true,
    '/opt/ruby/lib/ruby/3.3.0/monitor/x.rb' => false,
    '/home/u/gems/set.rb' => false,
    '/home/u/gems/securerandom-0.4.1/lib/securerandom.rb' => true,
    '/opt/ruby/lib/ruby/3.3.0/rubygems/specification.rb' => true,
    '/opt/ruby/lib/ruby/3.3.0/rubygems.rb' => true,
    '/x/bundler-2.5/lib/bundler/setup.rb' => true,
    '/opt/ruby/lib/ruby/3.3.0/did_you_mean/spell_checker.rb' => true,
    '/opt/ruby/lib/ruby/3.3.0/singleton.rb' => false,
    '/opt/ruby/lib/ruby/3.3.0/forwardable.rb' => false,
    '/x/lib/date_core.so' => true,
    '/x/lib/mygem/rubygems_like.rb' => true
  }.each do |path, left|
    check.call(!MrbbcGemSources.excluded(path, dirs).nil? == left, "excluded?(#{path}) should be #{left}")
  end
end
puts "mrbbc-gem-sources: #{checks} checks passed"
