#!/usr/bin/env ruby
# frozen_string_literal: true

# The files that wait for the first use of their constant (Module#autoload, as Zeitwerk sets a Rails application up), for a require
# below the load path or for a load: scripts/discourse-world-sources.rb --waiting writes them as FILE#D with a source of their names,
# and tests/mrbbc/autoload, built from them, prints what CRuby prints: the same files run at the same places.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_autoload.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/discourse-world-sources'

dir = File.expand_path('../mrbbc/autoload', __dir__)
expected, err, st = Open3.capture3(RbConfig.ruby, File.join(dir, 'main.rb'))
raise "reference: #{err}" unless st.success?

checks = 0
Dir.mktmpdir('mrbbc-autoload') do |tmp|
  libs = Dir.glob('lib/**/*.rb', base: dir).sort
  unloaded = ['lib/plain.rb'] # a file that the recorded boot did not load: it is found below the load path (later_paths)
  # what scripts/world-discover.rb records of a run (init/setup.rb is `load`ed: a script, and no feature)
  manifest = {
    'ruby' => { 'version' => RUBY_VERSION }, 'root' => dir, 'entry' => '$WORLD/main.rb', 'recorder_compilations' => [],
    'compilations' => [{ 'kind' => 'file', 'path' => '$WORLD/boot.rb', 'caller' => '$WORLD/main.rb', 'line' => 5,
                         'within' => { 'path' => '$WORLD/main.rb', 'lines' => [5] } }],
    'owner_ancestors' => [], 'final_load_path' => ['$WORLD/lib'],
    'scripts' => ['main.rb', 'boot.rb', *(libs - unloaded), 'init/setup.rb'].map { |f| { 'path' => "$WORLD/#{f}" } },
    'loaded_features' => ['boot.rb', *(libs - unloaded)].map { |f| { 'path' => "$WORLD/#{f}", 'kind' => 'ruby' } }
  }
  path = File.join(tmp, 'manifest.json')
  File.write(path, JSON.generate(manifest))
  waiting = File.join(tmp, 'waiting.rb')
  files, = DiscourseWorldSources.list(path, split: true, defer: true, waiting: waiting)
  names = files.map { |f| f.delete_prefix("#{dir}/") }
  waits = names.select { |f| f.end_with?('#D') }.map { |f| f.delete_suffix('#D') }.sort
  raise "waiting: #{waits}" unless waits == [*libs, 'init/setup.rb'].sort
  raise "files: #{names}" unless names[1] == waiting && names.last(2) == %w[boot.rb main.rb]
  raise File.read(waiting) unless File.read(waiting).include?(%(MRBBC_DEFERRED_FEATURES["named/part"] = "#{dir}/lib/named/part.rb"))

  %w[8 4].each do |value|
    # main.rb wraps Kernel#require as Zeitwerk does, which the closed world refuses without --allow-core-redef
    exe = ScriptWorldMrbbcBuild.build(sources: files, output: File.join(tmp, "autoload-#{value}"), value: value, allow_core_redef: true)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

      checks += 1
    end
  end
end

# A gem's autoloads that the recorded boot did not reach (autoload_paths): each file that one names, and what that file requires or
# autoloads in turn; not a file for tests, nor one that only a name in a comment has. The strings that Module#delegate evaluates there are
# units, though the recorded boot did not run them (mrbbc-eval-units.rb's delegate_strings; delegate.rb below writes Active Support's text)
Dir.mktmpdir('mrbbc-autoload-gem') do |tmp|
  gem = File.join(tmp, "gems/ruby/#{RbConfig::CONFIG['ruby_version']}/gems/parts-1.0")
  { 'delegate.rb' => <<~'RUBY', 'parts.rb' => <<~RUBY, 'parts/named.rb' => <<~RUBY, 'parts/deep/base.rb' => <<~RUBY, 'parts/deep/html_part.rb' => <<~RUBY, 'parts/test_case.rb' => "raise\n",
      module ActiveSupport
        class DelegationError < NoMethodError
          def self.nil_target(name, to) = new("#{name} delegated to #{to}, but #{to} is nil")
        end
      end
      class Module
        def delegate(*names, to:, allow_nil: nil)
          code = names.flat_map do |name|
            args = name.match?(/[^\]]=\z/) ? "arg" : "..."
            next ["def #{name}(#{args})", "  _ = #{to}", "  if !_.nil? || nil.respond_to?(:#{name})", "    _.#{name}(#{args})", "  end", "end"] if allow_nil

            ["def #{name}(#{args})", "  _ = #{to}", "  _.#{name}(#{args})", "rescue ::NoMethodError => e", "  if _.nil? && e.name == :#{name}",
             "    ::Kernel.raise ::ActiveSupport::DelegationError.nil_target(:#{name}, :'#{to}')", "  else", "    ::Kernel.raise", "  end", "end"]
          end
          module_eval(code.join(";"), "delegate", 1)
        end
      end
    RUBY
      require "delegate"
      module Named
        def autoload(name, path = nil) = super(name, path || "parts/\#{@under}\#{name.to_s.gsub(/([A-Z]+)([A-Z][a-z])/, '\\1_\\2').downcase}")
        def autoload_under(path)
          @under = "\#{path}/"
          yield
        end
      end
      module Parts
        extend Named
        # autoload :Unused
        autoload :Named, "parts/named"
        autoload :TestCase, "parts/test_case"
        autoload_under("deep") { autoload :HTMLPart }
      end
    RUBY
      module Parts
        class Named
          autoload :Late, "parts/late"
          attr_accessor :text
          delegate :<=>, :=~, :match?, :default=, to: :text
          delegate :size, to: :text, allow_nil: true
          def late = Late.new.name
        end
      end
    RUBY
      class Parts::Base
        def name = "base of \#{self.class}"
      end
    RUBY
      require_relative "base"
      class Parts::HTMLPart < Parts::Base
      end
    RUBY
    'parts/late.rb' => %(require "parts/deep/base"\nclass Parts::Named::Late < Parts::Base\nend\n), 'parts/unused.rb' => "raise\n" }.each do |name, text|
    file = File.join(gem, 'lib', name)
    FileUtils.mkdir_p(File.dirname(file))
    File.write(file, text)
  end
  # (a gem of `require: false`: only a method of the application requires it, main.rb's lazy)
  lazy = gem.sub('parts-1.0', 'lazy_part-2.0')
  FileUtils.mkdir_p(File.join(lazy, 'lib/lazy_part/in'))
  File.write(File.join(lazy, 'lib/lazy_part.rb'), %(module LazyPart\n  puts "loaded"\nend\nrequire "lazy_part/in/parser"\n))
  File.write(File.join(lazy, 'lib/lazy_part/in/parser.rb'), %(require_relative "../../lazy_part/../lazy_part/version"\nclass LazyPart::Parser\n  def parse(s) = [s, LazyPart::VERSION]\nend\n))
  File.write(File.join(lazy, 'lib/lazy_part/version.rb'), %(module LazyPart\n  VERSION = "2.0"\nend\n))
  # (one with an extension the boot did not load: the program has no code of it, so its require is a LoadError)
  fast = gem.sub('parts-1.0', 'fast_part-1.0')
  FileUtils.mkdir_p(File.join(fast, 'lib/fast_part'))
  File.write(File.join(fast, 'lib/fast_part.rb'), %(require "fast_part/fast_part"\nputs "fast"\n))
  File.write(File.join(fast, 'lib/fast_part/fast_part.so'), 'not an extension')
  main = File.join(tmp, 'main.rb')
  File.write(main, "require_relative 'boot'\ndef fast\n  require \"fast_part\"\nrescue LoadError\n  :slow\nend\np fast\ndef lazy(s)\n  require \"lazy_part\"\n  LazyPart::Parser.new.parse(s)\nend\n" \
                   "p defined?(LazyPart), lazy('en'), lazy('fr')\np Parts::Named.new.late, Parts::HTMLPart.new.name\n" \
                   "n = Parts::Named.new\np n.size\nn.text = 'abc'\np n =~ /c/, n.size, n.match?(/x/), n <=> 'abd'\nn.text = {}\nn.default = 4\n" \
                   "p n.text[:a]\nn.text = nil\nbegin\n  n.match?(/x/)\nrescue ActiveSupport::DelegationError => e\n  p e.message\nend\n")
  File.write(File.join(tmp, 'boot.rb'), "require 'parts'\n")
  expected, err, st = Open3.capture3(RbConfig.ruby, '-I', File.join(gem, 'lib'), '-I', File.join(lazy, 'lib'), '-I', File.join(fast, 'lib'), main)
  raise "reference: #{err}" unless st.success?

  manifest = {
    'ruby' => { 'version' => RUBY_VERSION }, 'root' => tmp, 'entry' => '$WORLD/main.rb', 'recorder_compilations' => [],
    'compilations' => [['$GEM/parts-1.0/lib/parts.rb', '$WORLD/boot.rb'], ['$GEM/parts-1.0/lib/delegate.rb', '$GEM/parts-1.0/lib/parts.rb']].map do |file, from|
      { 'kind' => 'file', 'path' => file, 'caller' => from, 'line' => 1, 'within' => { 'path' => from, 'lines' => [1] } }
    end,
    'owner_ancestors' => [], 'final_load_path' => %w[$GEM/parts-1.0/lib $GEM/lazy_part-2.0/lib $GEM/fast_part-1.0/lib],
    'scripts' => %w[$WORLD/main.rb $WORLD/boot.rb $GEM/parts-1.0/lib/parts.rb $GEM/parts-1.0/lib/delegate.rb].map { |f| { 'path' => f } },
    'loaded_features' => %w[$GEM/parts-1.0/lib/delegate.rb $GEM/parts-1.0/lib/parts.rb $WORLD/boot.rb].map { |f| { 'path' => f, 'kind' => 'ruby' } }
  }
  path = File.join(tmp, 'manifest.json')
  File.write(path, JSON.generate(manifest))
  files, = DiscourseWorldSources.list(path, split: true, defer: true, waiting: File.join(tmp, 'waiting.rb'), missing_features: File.join(tmp, 'missing.rb'))
  waits = files.grep(/#D\z/).map { |f| f.delete_prefix("#{gem}/lib/").delete_prefix("#{lazy}/lib/").delete_prefix("#{fast}/lib/").delete_suffix('#D') }.sort
  raise "gem files: #{waits}" unless waits == %w[fast_part.rb lazy_part.rb lazy_part/in/parser.rb lazy_part/version.rb parts/deep/base.rb parts/deep/html_part.rb parts/late.rb parts/named.rb]

  units = File.join(tmp, 'units')
  [['manifest', path, '-o', "#{units}.json"], ['generate', "#{units}.json", '-o', "#{units}.rb"]].each do |args|
    _, err, st = Open3.capture3(RbConfig.ruby, File.expand_path('../../scripts/mrbbc-eval-units.rb', __dir__), *args)
    raise "units: #{err}" unless st.success?
  end
  exe = ScriptWorldMrbbcBuild.build(sources: ["#{units}.rb", *files], output: File.join(tmp, 'parts'), value: '8')
  out, err, st = Open3.capture3(exe)
  raise "gem autoload:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

  checks += 1
end
puts "autoload: #{checks} checks passed"
