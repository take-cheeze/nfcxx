#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed-world SOURCE LIST of the Discourse production boot: the app, its plugins and every Gemfile dependency the boot loads.
#
#   ruby scripts/discourse-world-sources.rb [--manifest FILE] [--native-requires DIR] [--missing-features FILE] [--split-requires] [-o sources.txt]
#
# Reads the manifest scripts/discourse-discover.sh writes (default build/discourse-discovery/manifest.json) and prints the Ruby
# files of its loaded features in load order, one absolute path a line, after the closed-world prelude. The exclusions are
# scripts/mrbbc-gem-sources.rb's (native extensions, the files the runtime provides, rubygems and bundler). Run it with the Ruby
# that booted: $RUBY paths resolve against this interpreter's library. A file the manifest names that is not on disk is an error.
require 'json'
require 'optparse'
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
  def self.missing_source(data)
    missing = data.fetch('missing_features', [])
    return if missing.empty?

    version = data.fetch('ruby').fetch('version')[/\A\d+\.\d+/]
    names = missing.map { |name| name.gsub("/#{version}/", '/*/') }.uniq.sort
    "# frozen_string_literal: true\nMRBBC_MISSING_FEATURES = #{names.inspect}.freeze\n"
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

  # [files, dropped {reason => count}]. missing_features: a file to write missing_source to, which stands after the prelude.
  # native_requires: a directory for one-line sources, `require "FEATURE"`, that stand where
  # the boot loaded each native extension. The boot runs an extension's Init in the middle of the file that requires it
  # (openssl.rb: openssl.so, then openssl/pkey.rb, which names constants the extension defines), and a closed program runs a
  # required file before its requirer, so without them the extension would start after the files that need it.
  def self.list(manifest = MANIFEST, native_requires: nil, missing_features: nil, split: false)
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
    if missing_features && (source = missing_source(data))
      File.write(missing_features, source)
      files << missing_features
    end
    files.concat(MrbbcGemSources.rubygems_version_files([config['rubylibdir']], MrbbcGemSources::RUBYGEMS_PLAIN))
    dropped = Hash.new(0)
    # The recorder's own libraries (json, digest, fileutils) were loaded before the boot asked for them, so its features lack them:
    # they come first. The rest of what the recorder had is the host Ruby's (rubygems, did_you_mean, its core .so files).
    before = data.fetch('recorder_features', []).select { |f| f.fetch('path').start_with?('$GEM/', '$RUBY/rubylibdir/fileutils.rb') }
    [*before, *data.fetch('loaded_features')].uniq { |f| f.fetch('path') }.each do |feature|
      path = feature.fetch('path')
      if feature['kind'] != 'ruby'
        dropped['native extension'] += 1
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
    if split
      within = names.filter_map { |path, full| [full, [names[sites[path]['path']], sites[path]['lines']]] if sites[path] && names[sites[path]['path']] }.to_h
      files = split_requires(files, started, within)
    end
    [files, dropped]
  end
end

if $PROGRAM_NAME == __FILE__
  manifest = DiscourseWorldSources::MANIFEST
  out = nil
  native = missing = nil
  split = false
  OptionParser.new do |o|
    o.on('--manifest FILE') { |v| manifest = File.expand_path(v) }
    o.on('--native-requires DIR', 'start each native extension where the boot loaded it') { |v| native = File.expand_path(v) }
    o.on('--missing-features FILE', 'the features the boot could not load, for the program\'s require') { |v| missing = File.expand_path(v) }
    o.on('--split-requires', 'write a file that loads another one after code of its own as parts, FILE#L1-20, for mrbc_rb --mruby41') { split = true }
    o.on('-o FILE') { |v| out = v }
  end.parse!
  files, dropped = DiscourseWorldSources.list(manifest, native_requires: native, missing_features: missing, split: split)
  text = files.join("\n") + "\n"
  out ? File.write(out, text) : print(text)
  warn "discourse-world-sources: #{files.size} files; left out #{dropped.map { |k, v| "#{k} #{v}" }.join(', ')}"
end
