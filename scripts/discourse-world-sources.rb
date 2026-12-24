#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed-world SOURCE LIST of the Discourse production boot: the app, its plugins and every Gemfile dependency the boot loads.
#
#   ruby scripts/discourse-world-sources.rb [--manifest FILE] [--native-requires DIR] [--missing-features FILE] [--gem-specs FILE] [--split-requires] [--defer-evaluated] [--waiting FILE] [-o sources.txt]
#
# Reads the manifest scripts/discourse-discover.sh writes (default build/discourse-discovery/manifest.json) and prints the Ruby
# files of its loaded features in load order, one absolute path a line, after the closed-world prelude. The exclusions are
# scripts/mrbbc-gem-sources.rb's (native extensions, the files the runtime provides, rubygems and bundler). Run it with the Ruby
# that booted: $RUBY paths resolve against this interpreter's library. A file the manifest names that is not on disk is an error.
require 'json'
require 'optparse'
require 'pathname'
require 'rbconfig'
require_relative 'mrbbc-gem-sources'

module DiscourseWorldSources
  ROOT = File.expand_path('..', __dir__)
  MANIFEST = File.join(ROOT, 'build/discourse-discovery/manifest.json')
  PRELUDE = File.join(ROOT, 'tests/mrbbc/runtime/closed_world_prelude.rb')

  # The name a native extension's feature is required by: its path below the load path, without the .so
  def self.native_feature(path)
    path.sub(%r{\A\$GEM/[^/]+/(?:lib|ext)/}, '').sub(%r{\A\$RUBY/\w+/}, '').delete_suffix('.so')
  end

  # The source that tells the program's require which features the boot could not load (MRBBC_MISSING_FEATURES: LoadError, as
  # concurrent-ruby's optional C extension has), or nil when the manifest records none. The Ruby's version in a name is any version.
  # With gemroot, also the extensions that the files the boot did not load need (unloaded_natives).
  def self.missing_source(data, gemroot = nil)
    missing = data.fetch('missing_features', []) + failed_features(data) + (gemroot ? unloaded_natives(data, gemroot) : [])
    return if missing.empty?

    version = data.fetch('ruby').fetch('version')[/\A\d+\.\d+/]
    names = missing.map { |name| name.gsub("/#{version}/", '/*/') }.uniq.sort
    "# frozen_string_literal: true\nMRBBC_MISSING_FEATURES = #{names.inspect}.freeze\n"
  end

  # The names of a gem's files that ran and are no features, as their own load raised: rss/xmlparser.rb, whose require of "xmlparser"
  # fails. A program that asks for one gets the LoadError it expects.
  def self.failed_features(data)
    known = data.fetch('loaded_features', []).to_h { |f| [f.fetch('path'), true] }
    data.fetch('compilations', []).filter_map do |c|
      c['path'][%r{\A\$GEM/[^/]+/lib/(.+)\.rb\z}, 1] if c['kind'] == 'file' && !known[c['path']]
    end.uniq
  end

  # The native extensions that only files the boot did not load require: the program has no code of them (bootsnap's, which the recorded
  # boot leaves out with DISABLE_BOOTSNAP, and Discourse's `require "bootsnap/setup"` rescues the LoadError)
  def self.unloaded_natives(data, gemroot)
    loaded = data.fetch('loaded_features').map { |f| native_feature(f.fetch('path')) }.to_h { |name| [name, true] }
    libs = Dir.glob("#{gemroot}/{gems,bundler/gems}/*/lib").sort
    autoload_paths(data, gemroot).flat_map do |path|
      gem, file = path.delete_prefix('$GEM/').split('/lib/', 2)
      source = libs.find { |dir| dir.end_with?("/#{gem}/lib") }
      named_files(Prism.parse(File.read("#{source}/#{file}", encoding: Encoding::UTF_8)).value, file)
    end.uniq.map { |name| name.delete_suffix('.so') }.select do |name|
      !loaded[name] && libs.any? { |dir| File.file?("#{dir}/#{name}.so") } && libs.none? { |dir| File.file?("#{dir}/#{name}.rb") }
    end
  end

  # Directories of the load path's that hold no code of a running site: rake tasks, generators, and what needs a test framework
  NOT_SERVED = %w[tasks generators templates spec test turbo_tests autospec discourse_dev].freeze

  # The application's files that the boot did not load and a request may (Zeitwerk's autoload of lib/, a require below the load path)
  def self.later_paths(data)
    root = data.fetch('root')
    known = [*data.fetch('scripts'), *data.fetch('loaded_features')].to_h { |f| [f.fetch('path'), true] }
    data.fetch('final_load_path', []).select { |dir| dir.start_with?('$WORLD/') }.flat_map do |dir|
      Dir.glob('**/*.rb', base: dir.sub('$WORLD', root)).sort.reject { |f| f.delete_suffix('.rb').split('/').intersect?(NOT_SERVED) }.map { |f| "#{dir}/#{f}" }
    end.uniq.reject { |path| known[path] }
  end

  # A file that needs a test framework
  TEST_FILE = /(?:\A|_)test(?:_case|_helper|s)?\z|\Afixtures\z/

  # The gems' files that a file of the application requires by a literal name and the boot did not load: a require in a method, of a gem
  # that the Gemfile lists with `require: false` (`require "http_accept_language"` in lib/http_language_parser.rb)
  def self.required_paths(data, gemroot)
    recorded = [*data.fetch('scripts'), *data.fetch('loaded_features')].map { |f| f.fetch('path') }
    provided = [*recorded, *data.fetch('recorder_features', []).map { |f| f.fetch('path') }].to_h { |path| [path[%r{/(?:lib|rubylibdir)/(.+)\.rb\z}, 1], true] }
    libs = Dir.glob("#{gemroot}/{gems,bundler/gems}/*/lib").sort
    [*recorded.grep(%r{\A\$WORLD/.*\.rb\z}), *later_paths(data)].uniq.flat_map do |path|
      file = path.sub('$WORLD', data.fetch('root'))
      text = File.file?(file) ? File.read(file, encoding: Encoding::UTF_8) : ''
      text.match?(/\brequire\b/) ? required_names(Prism.parse(text).value) : []
    end.uniq.filter_map do |name|
      name = name.delete_suffix('.rb')
      next if provided[name]

      lib = libs.find { |dir| File.file?("#{dir}/#{name}.rb") }
      "$GEM/#{File.basename(File.dirname(lib))}/lib/#{name}.rb" if lib
    end
  end

  def self.required_names(node, names = [])
    first = node.arguments&.arguments&.first if node.is_a?(Prism::CallNode) && node.receiver.nil? && node.name == :require
    names << first.unescaped if first.is_a?(Prism::StringNode)
    node.compact_child_nodes.each { |child| required_names(child, names) }
    names
  end

  # The gems' files that the boot did not load and an autoload of a file it loaded names (Active Record's `autoload :QueryLogs`,
  # Rack's `autoload :Cascade, "rack/cascade"`) or the application requires (required_paths), with the files of the same gem that those
  # files require or autoload in turn
  def self.autoload_paths(data, gemroot)
    known = [*data.fetch('scripts'), *data.fetch('loaded_features')].to_h { |f| [f.fetch('path'), true] }
    queue = known.keys.grep(%r{\A\$GEM/.*\.rb\z})
    found = required_paths(data, gemroot).reject { |path| known[path] }
    found.each { |path| known[path] = true }
    queue.concat(found)
    while (path = queue.shift)
      gem = path[%r{\A\$GEM/[^/]+/}]
      dir = %W[#{gemroot}/gems #{gemroot}/bundler/gems].map { |d| "#{d}/#{gem.delete_prefix('$GEM/')}" }.find { |d| File.directory?(d) } or next
      text = File.read("#{dir}#{path.delete_prefix(gem)}", encoding: Encoding::UTF_8)
      later = found.include?(path)
      next unless later || text.include?('autoload')

      named_files(Prism.parse(text).value, later ? path.delete_prefix("#{gem}lib/") : nil).each do |name|
        file = "#{gem}lib/#{name.delete_suffix('.rb')}.rb"
        next if known[file] || File.basename(file, '.rb').match?(TEST_FILE) || file.include?('/testing/') || !File.file?("#{dir}#{file.delete_prefix(gem)}")

        known[file] = true
        found << file
        queue << file
      end
    end
    found
  end

  # The features that the autoloads of a file name (with only a constant, Active Support's: the path of its full name, below the
  # directory of autoload_under), and with `file` (its own path in lib) what it requires too
  def self.named_files(node, file, scope = [], under = [nil], names = [])
    case node
    when Prism::ModuleNode, Prism::ClassNode then scope = [*scope, node.constant_path.slice]
    when Prism::CallNode
      first, second = node.arguments&.arguments
      under = [first.unescaped] if node.name == :autoload_under && first.is_a?(Prism::StringNode)
      if node.name == :autoload && first.is_a?(Prism::SymbolNode)
        if second.is_a?(Prism::StringNode) then names << second.unescaped
        elsif second.nil?
          name = [*scope, first.unescaped].join('/').gsub('::', '/').gsub(/([A-Z]+)(?=[A-Z][a-z])|([a-z\d])(?=[A-Z])/) { "#{$1 || $2}_" }.downcase
          names << [*(File.dirname(name) if name.include?('/')), *under.first, File.basename(name)].join('/')
        end
      elsif file && node.receiver.nil? && first.is_a?(Prism::StringNode)
        names << first.unescaped if node.name == :require
        names << Pathname.new(File.join(File.dirname(file), first.unescaped)).cleanpath.to_s if node.name == :require_relative
      end
    end
    node.compact_child_nodes.each { |child| named_files(child, file, scope, under, names) }
    names
  end

  # The visibility of the defs after it, which a class body reopened for a later part would not have
  def self.sets_visibility?(node)
    node.is_a?(Prism::CallNode) && node.receiver.nil? && node.arguments.nil? && node.block.nil? && %i[private protected module_function public].include?(node.name)
  end

  # {name => [first line, last line]} of the local variables of a body, the uses in its blocks included
  def self.local_lines(node, found = {})
    if node.respond_to?(:name) && node.class.name.include?('LocalVariable')
      lines = [*found[node.name], node.location.start_line, node.location.end_line]
      found[node.name] = lines.minmax
    end
    node.compact_child_nodes.each { |child| local_lines(child, found) unless child.is_a?(Prism::DefNode) || child.is_a?(Prism::ClassNode) || child.is_a?(Prism::ModuleNode) }
    found
  end

  # One statement of a file: its lines, whether the file can be cut before it, and whether it is more than a require of one file
  Statement = Struct.new(:from, :to, :cut, :code)

  # A require of one file and nothing else: nothing the required file could need
  def self.plain_require?(node)
    node.is_a?(Prism::CallNode) && node.receiver.nil? && %i[require require_relative].include?(node.name) && node.arguments&.arguments&.first.is_a?(Prism::StringNode)
  end

  # The statements of a body in order, appended to found. A class or module body in it is searched too: mrbc_rb opens the class again for
  # the later part, so it must have no superclass but a constant, and the file is not cut after a visibility that the class body set for the
  # defs that follow. Nor is a file cut between two uses of a local variable.
  def self.statements_in(body, found, cut: true)
    last_line = 0
    locals = body.each_with_object({}) { |node, all| local_lines(node, all) unless node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode) }.values
    body.each do |node|
      from = node.location.start_line
      to = node.location.end_line
      alone = cut && from > last_line && locals.none? { |first, last| first < from && last >= from }
      last_line = to
      type = node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode)
      plain = node.is_a?(Prism::ModuleNode) || (type && [nil, Prism::ConstantReadNode, Prism::ConstantPathNode].include?(node.superclass&.class))
      if alone && plain && node.body.is_a?(Prism::StatementsNode) && node.body.location.start_line > from
        found << Statement.new(from, node.body.location.start_line - 1, true, true)
        statements_in(node.body.body, found)
      else
        found << Statement.new(from, to, alone, !plain_require?(node))
      end
      cut = false if sets_visibility?(node)
    end
    found
  end

  # A file is run where its load ended, so the files it loads run before it. One that loads a file after code of its own
  # (active_record/errors.rb defines its classes, then requires associations/errors.rb, whose classes inherit from them; a constant in the
  # middle of a module body autoloads a file that reads the constants before it) is written as parts, FILE#L<first>-<last> (mrbc_rb reads
  # them), and the code before that statement stands before the loaded file and what that loaded. started: the place of each file in
  # the order the loads began; a file loaded within another one's load began later and ended earlier. within: {file => [the file whose
  # top level loaded it, the lines it was at]} (WorldDiscovery.load_site).
  def self.split_requires(files, started, within)
    require 'prism'
    parts = Hash.new { |h, k| h[k] = [] } # the index of a file => the parts that stand before it
    whole = {}
    children = Hash.new { |h, k| h[k] = [] }
    files.each_with_index { |file, i| children[within[file].first] << i if within[file] }
    files.each_with_index do |file, at|
      loaded = children.fetch(file, []).select { |i| i < at && started[files[i]] > started[file] }
      next if loaded.empty? || (result = Prism.parse_file(file)).failure?

      statements = statements_in(result.value.statements.body, [])
      first = 1
      place = 0
      loaded.each do |child|
        line = within[files[child]].last.last
        upto = statements.rindex { |s| s.from <= line } or next
        # (where the file cannot be cut before the statement, the last place before it where it can)
        cut = statements[0..upto].rindex(&:cut) or next
        from = statements[cut].from
        # the first file loaded within that one's load
        head = child
        head -= 1 while head > place && (started[files[head - 1]].nil? || started[files[head - 1]] > started[files[child]])
        place = child + 1
        next unless from > first && statements[0...cut].any? { |s| s.code && s.from >= first }

        parts[head] << [started[file], "#{file}#L#{first}-#{from - 1}"]
        first = from
      end
      whole[at] = "#{file}#L#{first}-#{File.foreach(file).count}" if first > 1
    end
    files.each_with_index.flat_map { |file, at| [*parts.fetch(at, []).sort_by.with_index { |(start, _), i| [start, i] }.map(&:last), whole.fetch(at, file)] }
  end

  # The modules that Zeitwerk makes for a directory without a file of its own (lib/second_factor/ => SecondFactor), as {name => the
  # index of the first file that needs it}: a file of the directory opens a constant in it (class SecondFactor::AuthManager), and no
  # file before it opens the module. One that some file opens as a class, or assigns, is that file's.
  def self.implicit_namespaces(files)
    require 'prism'
    opened = {} # name => the index and line of the first `module NAME`
    other = {}
    needs = []
    parsed = Hash.new { |all, path| all[path] = Prism.parse_file(path).value.statements }
    files.each_with_index do |entry, at|
      path, lines = entry.delete_suffix('#D').split('#L')
      first, last = lines ? lines.split('-').map(&:to_i) : [1, Float::INFINITY]
      directory = "/#{File.dirname(path).delete('_').downcase}/"
      walk = lambda do |node, nesting|
        next if node.nil? || node.location.start_line > last || node.location.end_line < first

        case node
        when Prism::ModuleNode, Prism::ClassNode
          written = node.constant_path.slice
          next unless written.match?(/\A[\w:]+\z/) # (class << self, class self::Name)

          outer = written.start_with?('::') ? [] : nesting
          names = written.delete_prefix('::').split('::')
          full = [*outer, *names]
          1.upto(names.size - 1) do |n|
            # (Policy::CanManage in module Workflows is Workflows::Policy's when that is the directory)
            levels = outer.size.downto(0).map { |k| [*outer.first(k), *names.first(n)].join('::') }
            depth = levels.index { |name| directory.include?("/#{name.gsub('::', '/').downcase}/") } or next
            needs << [levels[0..depth], [at, node.location.start_line]]
          end
          node.is_a?(Prism::ModuleNode) ? opened[full.join('::')] ||= [at, node.location.start_line] : other[full.join('::')] = true
          walk.(node.body, full)
        when Prism::ConstantWriteNode then other[[*nesting, node.name].join('::')] = true
        when Prism::DefNode then nil
        else node.compact_child_nodes.each { |child| walk.(child, nesting) }
        end
      end
      walk.(parsed[path], [])
    end
    needs.each_with_object({}) do |(names, at), found|
      next if names.any? { |name| other[name] || found[name] || (opened.fetch(name, at) <=> at) < 0 }

      # (the file itself may open the outer modules, but this one's source stands before the file)
      outer = names.last.split('::')
      outer.each_index.map { |i| outer[0..i].join('::') }.each do |name|
        found[name] ||= at.first unless other[name] || opened.fetch(name, at).first < at.first
      end
    end
  end

  # files with a one-line source in directory before the first file that needs each of implicit_namespaces
  def self.with_namespaces(files, directory)
    stubs = Hash.new { |h, k| h[k] = [] }
    implicit_namespaces(files).each do |name, at|
      stub = File.join(directory, "namespace_#{name.gsub('::', '__')}.rb")
      File.write(stub, "# frozen_string_literal: true\nmodule #{name}; end\n")
      stubs[at] << stub
    end
    files.each_with_index.flat_map { |file, at| [*stubs.fetch(at, []), file] }
  end

  # The files that an evaluated string of an instance loads (a plugin.rb, Plugin::Instance#activate!), and those they load in turn: they
  # run when the string's unit requires them (FILE#D, mrbc_rb's file_part.rb), since they read what the string defined before.
  def self.deferred_paths(data)
    rows = data.fetch('compilations', [])
    loaders = rows.filter_map { |c| c['path'] if c['kind'] == 'eval' && c['receiver_kind'] == 'instance' }.to_h { |path| [path, true] }
    rows.each_with_object({}) do |c, found|
      # (a file's load is recorded after its loader's)
      found[c['path']] = loaders[c['path']] = true if c['kind'] == 'file' && loaders.key?(c['caller'])
    end
  end

  # {path => true} of the files the boot loaded after the last file its entry (config/environment.rb) requires itself, so while the rest
  # of the entry ran: what Rails.application.initialize! loads, with the initializers and routes, which are `load`ed and are no features.
  # The features are in the order their loads ended, so all of config/application.rb's come before it.
  def self.waiting_paths(data)
    require 'prism'
    entry = data.fetch('entry')
    own = Prism.parse_file(entry.sub('$WORLD', data.fetch('root'))).value.statements.body.select { |node| plain_require?(node) }
    own = own.map { |node| File.join(File.dirname(entry), "#{node.arguments.arguments.first.unescaped.delete_suffix('.rb')}.rb") }
    features = data.fetch('loaded_features').map { |f| f.fetch('path') }
    last = features.rindex { |path| own.include?(path) } or abort "no require of #{entry} among the features"
    began = data.fetch('scripts').each_with_index.to_h { |script, i| [script.fetch('path'), i] }
    after = began.fetch(features[last])
    first = features.first(last + 1).filter_map { |path| began[path] }.max
    known = features.to_h { |path| [path, true] }
    loaded = began.keys.select { |path| !known[path] && began[path] > [after, first].max && path.start_with?('$WORLD/') }
    [*features.drop(last + 1), *loaded].to_h { |path| [path, true] }
  end

  # The source that tells the program the files that wait by the names a require may use, those below a directory of the load path:
  # MRBBC_DEFERRED_FEATURES, {"active_record/base" => path}
  def self.waiting_source(data, names, waiting)
    paths = data.fetch('final_load_path', []).map { |dir| "#{dir.delete_suffix('/')}/" }
    rows = waiting.filter_map { |path| [path, names[path]] if names[path] }.flat_map do |path, full|
      paths.select { |dir| path.start_with?(dir) }.map { |dir| [path.delete_prefix(dir).delete_suffix('.rb'), full] }
    end
    # (the first directory of the load path has the name)
    order = paths.each_with_index.to_h
    rows = rows.sort_by.with_index { |(name, full), i| [order.find { |dir, _| full.end_with?("#{dir.sub(/\A\$\w+/, '')}#{name}.rb") }&.last || order.size, i] }.uniq(&:first)
    "# frozen_string_literal: true\n#{rows.map { |name, full| "MRBBC_DEFERRED_FEATURES[#{name.dump}] = #{full.dump}\n" }.join}"
  end

  # [files, dropped {reason => count}]. missing_features: a file to write missing_source to, which stands after the prelude.
  # A stub whose next file requires the extension by its name is left out: nothing stands between them, and that file starts the
  # extension where CRuby does, in the middle of its own code (racc/parser.rb requires racc/cparse, whose Init names Racc::Parser, in
  # the body of that class).
  def self.drop_own_requires(files, native_requires)
    stubs = files.each_cons(2).filter_map do |stub, file|
      next unless File.dirname(stub) == native_requires
      name = File.read(stub)[/^require "(.*)"$/, 1]
      stub if name && File.read(file, encoding: Encoding::UTF_8).match?(/^\s*require\s*\(?\s*(['"])#{Regexp.escape(name)}(\.so)?\1/)
    end
    files.reject! { |f| stubs.include?(f) }
  end

  # Kernel#gem of a program whose gems are the bundle's: true for one of them that meets the requirements (pg's `gem "pg", "~> 1.1"`)
  GEM_FUNCTION = <<~RUBY
    module Kernel
      def gem(name, *requirements)
        Gem::Specification.find_by_name(name, *requirements)
        true
      end
      private :gem
    end
  RUBY

  # The source that gives the program's Gem.loaded_specs the gems of the bundle (closed_world_prelude.rb's Gem::Specification): the name,
  # version, directory and require paths of each gemspec under gemroot. A gem asks for its own at load (mini_racer.rb finds its
  # extension with it, anonymous_loader.rb the files it evaluates).
  def self.specs_source(gemroot)
    files = [*Dir["#{gemroot}/specifications/*.gemspec"], *Dir["#{gemroot}/bundler/gems/*/*.gemspec"]].sort
    rows = files.filter_map do |file|
      spec = Gem::Specification.load(file) or next
      # (a gem of a git repository is where its gemspec is)
      dir = file.include?('/bundler/gems/') ? File.dirname(file) : spec.full_gem_path
      paths = spec.require_paths.map { |path| path.sub('/bundler/gems/extensions/', '/bundler/extensions/') }
      "Gem::Specification.closed(#{spec.name.dump}, #{spec.version.to_s.dump}, #{dir.dump}, #{paths.inspect})\n"
    end
    "# frozen_string_literal: true\n#{rows.join}#{GEM_FUNCTION}"
  end

  # native_requires: a directory for one-line sources, `require "FEATURE"`, that stand where
  # the boot loaded each native extension. The boot runs an extension's Init in the middle of the file that requires it
  # (openssl.rb: openssl.so, then openssl/pkey.rb, which names constants the extension defines), and a closed program runs a
  # required file before its requirer, so without them the extension would start after the files that need it.
  # namespaces: a directory for the sources of with_namespaces.
  # gem_specs: a file to write specs_source to, which stands after Gem::Version's.
  def self.list(manifest = MANIFEST, native_requires: nil, missing_features: nil, gem_specs: nil, namespaces: nil, split: false, defer: false, waiting: nil)
    data = JSON.parse(File.read(manifest, encoding: Encoding::UTF_8))
    booted = data.fetch('ruby').fetch('version')
    abort "the boot ran Ruby #{booted}, this is #{RUBY_VERSION}: run with the Ruby that booted" unless booted == RUBY_VERSION

    base = File.dirname(manifest)
    gemroot = File.join(base, "gems/ruby/#{RbConfig::CONFIG['ruby_version']}")
    config = RbConfig::CONFIG
    stdlib = %w[rubylibdir rubyarchdir sitelibdir vendorlibdir].map { |k| config[k] }
    files = [PRELUDE, MrbbcGemSources::PATHNAME, MrbbcGemSources::BUNDLER]
    began = data.fetch('scripts', []).each_with_index.to_h { |script, i| [script.fetch('path'), i] }
    started = {}
    sites = data.fetch('compilations', []).each_with_object({}) { |c, all| all[c['path']] ||= c['within'] if c['kind'] == 'file' && c['within'] }
    abort "#{manifest}: no load sites (made by an older discovery): run scripts/discourse-discover.sh again" if split && sites.empty?
    names = {}
    require 'prism' if waiting
    if missing_features && (source = missing_source(data, (gemroot if waiting)))
      File.write(missing_features, source)
      files << missing_features
    end
    files.concat(MrbbcGemSources.rubygems_version_files([config['rubylibdir']], MrbbcGemSources::RUBYGEMS_PLAIN))
    if gem_specs
      File.write(gem_specs, specs_source(gemroot))
      files << gem_specs
    end
    dropped = Hash.new(0)
    # The recorder's own libraries (json, digest, fileutils) were loaded before the boot asked for them, so its features lack them:
    # they come first. The rest of what the recorder had is the host Ruby's (rubygems, did_you_mean, its core .so files).
    before = data.fetch('recorder_features', []).select { |f| f.fetch('path').start_with?('$GEM/', '$RUBY/rubylibdir/fileutils.rb') }
    features = [*before, *data.fetch('loaded_features')].uniq { |f| f.fetch('path') }
    waits = waiting ? waiting_paths(data) : {}
    # the initializers and routes, which Rails loads by path
    features += waits.keys.select { |p| p.start_with?('$WORLD/') && features.none? { |f| f['path'] == p } }.map { |p| { 'path' => p, 'kind' => 'ruby' } } if waiting
    later = waiting ? [*later_paths(data), *autoload_paths(data, gemroot)] : []
    later.each { |path| waits[path] = true }
    features += later.map { |path| { 'path' => path, 'kind' => 'ruby' } }
    features << { 'path' => data.fetch('entry'), 'kind' => 'ruby' } if waiting
    features.each_with_index do |feature, index|
      path = feature.fetch('path')
      if feature['kind'] != 'ruby'
        dropped['native extension'] += 1
        # (an extension of files that wait starts when they require it: the next file is its requirer, or one of the same load)
        next if waiting && waits.key?(features[index + 1..].find { |f| f['kind'] == 'ruby' }&.fetch('path'))

        if native_requires && path.end_with?('.so')
          name = native_feature(path)
          stub = File.join(native_requires, "#{name.gsub(/\W/, '_')}.rb")
          File.write(stub, "# frozen_string_literal: true\nrequire #{name.dump}\n")
          # (Init requires its own Ruby files at its end: json/ext/generator.so defines State, then json/ext/generator/state.rb
          # reopens it, and stands before the extension in the list)
          own = files.size
          own -= 1 while files[own - 1].include?("/#{name}/")
          files.insert(own, stub)
        end
        next
      end
      full = path.sub('$WORLD', data.fetch('root')).sub('$RUBY/rubylibdir', config['rubylibdir'])
      if path.start_with?('$GEM/')
        rel = path.delete_prefix('$GEM/')
        candidates = ["#{gemroot}/gems/#{rel}", "#{gemroot}/bundler/gems/#{rel}",
                      "#{config['prefix']}/lib/ruby/gems/#{config['ruby_version']}/gems/#{rel}"]
        full = candidates.find { |c| File.file?(c) } || candidates.first
      end
      if (reason = MrbbcGemSources.excluded(full, stdlib))
        dropped[reason[/\A[^:]+/]] += 1
      elsif File.file?(full)
        files << full
        started[full] = began[path]
        names[path] = full
      else
        abort "#{manifest}: no file for #{path} (#{full})"
      end
    end
    drop_own_requires(files, native_requires) if native_requires
    deferred = defer ? names.values_at(*deferred_paths(data).keys).compact.to_h { |file| [file, true] } : {}
    if waiting
      names.values_at(*waits.keys).compact.each { |file| deferred[file] = true }
      File.write(waiting, waiting_source(data, names, waits.keys))
      files.insert(1, waiting)
    end
    if split
      within = names.filter_map { |path, full| [full, [names[sites[path]['path']], sites[path]['lines']]] if sites[path] && names[sites[path]['path']] }.to_h
      deferred.each_key { |file| within.delete(file) }
      files = split_requires(files, started, within)
    end
    # (a file that waits is defined before the ones that run, so any of them may require it)
    files = files.partition { |file| !deferred.include?(file) }.then { |run, wait| [*run.first(2), *wait, *run.drop(2)] } if waiting
    files.map! { |file| deferred.include?(file) ? "#{file}#D" : file }
    # (Zeitwerk makes the namespaces itself when the files wait)
    files = with_namespaces(files, namespaces) if namespaces && !waiting
    [files, dropped]
  end
end

if $PROGRAM_NAME == __FILE__
  manifest = DiscourseWorldSources::MANIFEST
  out = nil
  native = missing = specs = namespaces = waiting = nil
  split = defer = false
  OptionParser.new do |o|
    o.on('--manifest FILE') { |v| manifest = File.expand_path(v) }
    o.on('--native-requires DIR', 'start each native extension where the boot loaded it') { |v| native = File.expand_path(v) }
    o.on('--missing-features FILE', 'the features the boot could not load, for the program\'s require') { |v| missing = File.expand_path(v) }
    o.on('--gem-specs FILE', 'the names, versions and directories of the gems, for the program\'s Gem.loaded_specs') { |v| specs = File.expand_path(v) }
    o.on('--namespaces DIR', 'write the modules Zeitwerk makes for a directory without a file of its own') { |v| namespaces = File.expand_path(v) }
    o.on('--split-requires', 'write a file that loads another one after code of its own as parts, FILE#L1-20, for mrbc_rb --mruby41') { split = true }
    o.on('--defer-evaluated', 'write a file that an evaluated string loads as FILE#D, which runs when that string requires it') { defer = true }
    o.on('--waiting FILE', "what the entry's own run loads (Rails.application.initialize!) as FILE#D, each file run by its require, autoload or load, " \
                           'then the entry; FILE names them') { |v| waiting = File.expand_path(v) }
    o.on('-o FILE') { |v| out = v }
  end.parse!
  files, dropped = DiscourseWorldSources.list(manifest, native_requires: native, missing_features: missing, gem_specs: specs, namespaces: namespaces, split: split, defer: defer, waiting: waiting)
  text = files.join("\n") + "\n"
  out ? File.write(out, text) : print(text)
  warn "discourse-world-sources: #{files.size} files; left out #{dropped.map { |k, v| "#{k} #{v}" }.join(', ')}"
end
