#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed-world SOURCE LIST of a gem boot.
#
#   mrbbc-gem-sources.rb ENTRY.rb [--gem-home DIR] [-o sources.txt] [--ruby RUBY] [--report] [--no-prelude]
#
# mrbbc compiles a closed program: every file the program loads is compiled in, in load order, and `require` /
# `require_relative` are no-ops of the compiled program (mrbbc_require; the name is not looked up, so `$0`, `__FILE__` and
# the path a `require_relative` names do not matter to it). The files to give it are the ones CRuby loads for the entry.
#
# This runs ENTRY under CRuby (a subprocess; with --gem-home, GEM_HOME and GEM_PATH are DIR, so the gems of a
# `gem install --install-dir DIR` are found), records the delta of $LOADED_FEATURES the run adds and writes the `.rb` files of
# it in the order CRuby finished loading them (a file after the files it requires, which is the order to compile them in),
# one absolute path a line (the closed world's Ruby prelude, tests/mrbbc/runtime/closed_world_prelude.rb, FIRST unless
# --no-prelude: the methods of CRuby's core a closed program answers in Ruby), then ENTRY itself (it is the last: the requires in it are no-ops). A file the runtime already
# provides, or the emitter cannot and should not compile, is left out (the table below); `--report` prints each left-out
# file and the reason to stderr. The exit status of ENTRY must be 0: a run that fails has loaded only a part of the boot.
#
# Left out of the list (EXCLUDES; each row is decided by what tests/mrbbc/runtime/mrbrt.c implements, or by what a compiled
# program cannot do), in the order the rows are tried:
#
#   not a .rb file       a native extension (.so, .bundle, .dll): `date_core.so`, `monitor.so`, `stringio.so` ... CRuby's C
#                        code is not Ruby source; what the program needs of it must be a runtime builtin
#   set.rb               CRuby's stdlib Set: the runtime has Set (BC_SET, Ruby 4.0's core Set); the stdlib file would redefine it
#   monitor.rb           CRuby's stdlib Monitor and MonitorMixin: the runtime has both (BC_MONITOR, BC_MONITOR_MIXIN, one thread)
#   socket.rb            CRuby's stdlib socket.rb (it requires socket.so): a closed program has no sockets; the prelude has the Socket
#                        constants ipaddr.rb's class body reads
#   weakref.rb           CRuby's stdlib WeakRef: the runtime has WeakRef (BC_WEAKREF)
#   timeout.rb           the timeout gem or stdlib file: a watcher Thread, Mutex and ConditionVariable (a closed program is one
#                        thread); the closed-world prelude has a Timeout that runs the block without a limit
#   securerandom.rb      the securerandom gem or stdlib file: the runtime has SecureRandom (random_number, hex, uuid ...)
#   random/formatter.rb  Random::Formatter, which securerandom.rb includes: the runtime's SecureRandom does not need it
#   rubygems, bundler    rubygems.rb, rubygems/**, bundler.rb, bundler/**, bundled_gems.rb: the loader of the host Ruby, not (the list
#                        has rubygems/version.rb and deprecate.rb after the prelude: Gem::Version is plain Ruby gems compare with)
#                        the program's (a compiled program has no gem paths); `require` is a no-op there is nothing to load
#   did_you_mean, error_highlight, syntax_suggest, rbconfig.rb
#                        host diagnostics and host configuration CRuby loads for its own sake, not requires of the program
#
# NOT excluded although it is CRuby's stdlib: singleton.rb (the runtime has no Singleton: tests/mrbbc/runtime/mrbrt.c has no
# `Singleton` name, so singleton.rb stays and is compiled from source), forwardable.rb, logger, timeout.rb, json/*.rb and the
# rest: nothing in the runtime provides them, so they are compiled like a gem's file. The runtime provides the Set and Monitor
# of CRuby only by the names above; the table stays this small on purpose: a file the program needs and the runtime does not
# have is a refusal the closed-world report (mrbbc_lower --report-all) names, which is better than a silent drop.
#
# `--report` also warns about an ORDER HAZARD: a file listed before a file it `require_relative`s at its top level (or in a class
# or module body; MrbbcGemSources.order_hazards). That is a circular require (the file CRuby required from inside the other
# one finishes first, so the requirer lands first): a class it reopens or a constant it reads may not be defined yet in a
# closed program, which compiles the list in this order. The list itself is never reordered.
# Files loaded through a glob (`Dir[File.expand_path("validations/*.rb", __dir__)].each { |f| require f }`) are in the list
# like any other: it is the delta of $LOADED_FEATURES, so what the entry triggers is there (the entry must trigger it).
#
# The order is $LOADED_FEATURES's: a file is added to it after it has loaded, so a required file comes before its requirer
# (the order a closed program needs: definitions first). CRuby runs the code of a requirer before a require in the middle of
# it; the list cannot say that, so a boot that depends on it (a statement before the `require` that the required file reads)
# must be checked by running the program.
#
# docs/notes/discourse-closed-world-audit.md, "Closed-world source list of a gem boot".

require 'json'
require 'open3'
require 'optparse'
require 'rbconfig'
require 'tempfile'

# Each row: [name, matcher, reason]. A matcher is a Proc of (path, dirs) where dirs are CRuby's own library directories
# (the stdlib: rubylibdir, rubyarchdir, sitelibdir, vendorlibdir); a row for the stdlib file only tests `stdlib`.
module MrbbcGemSources
  stdlib_file = lambda do |name|
    ->(path, dirs) { dirs.any? { |d| path == File.join(d, name) } }
  end
  any_file = lambda do |re|
    ->(path, _dirs) { path.match?(re) }
  end

  EXCLUDES = [
    ['native extension', ->(path, _dirs) { File.extname(path) != '.rb' },
     'not Ruby source (a native extension): a runtime builtin, or an extension of the CRuby layer (scripts/mrbbc-cx-ext.rb)'],
    ['set.rb', stdlib_file.call('set.rb'), 'the runtime provides Set (BC_SET)'],
    ['monitor.rb', stdlib_file.call('monitor.rb'), 'the runtime provides Monitor and MonitorMixin (BC_MONITOR, BC_MONITOR_MIXIN)'],
    ['socket.rb', stdlib_file.call('socket.rb'), 'a closed program has no sockets (the closed-world prelude has the Socket constants ipaddr reads)'],
    ['weakref.rb', stdlib_file.call('weakref.rb'), 'the runtime provides WeakRef (BC_WEAKREF)'],
    ['timeout.rb', any_file.call(%r{(?:\A|/)timeout\.rb\z}), 'a watcher thread: a closed program is one thread (the closed-world prelude has Timeout)'],
    ['securerandom.rb', any_file.call(%r{(?:\A|/)securerandom\.rb\z}), 'the runtime provides SecureRandom'],
    ['random/formatter.rb', any_file.call(%r{/random/formatter\.rb\z}), 'Random::Formatter, which securerandom.rb includes: SecureRandom is the runtime\'s'],
    ['rubygems', any_file.call(%r{(?:\A|/)(?:rubygems(?:\.rb\z|/)|rubygems_[a-z_]*\.rb\z|bundled_gems\.rb\z)}),
     'the host Ruby\'s gem loader: a compiled program has no gem paths and require is a no-op'],
    ['bundler', any_file.call(%r{(?:\A|/)bundler(?:\.rb\z|/)}), 'the host Ruby\'s bundler: the same as rubygems'],
    ['host diagnostics',
     lambda do |path, dirs|
       dirs.any? do |d|
         rel = path.delete_prefix(d + '/')
         rel != path && rel.match?(%r{\A(?:(?:did_you_mean|error_highlight|syntax_suggest)(?:\.rb\z|/)|rbconfig\.rb\z)})
       end
     end,
     'diagnostics and configuration CRuby loads for itself (did_you_mean, error_highlight, syntax_suggest, rbconfig)']
  ].freeze

  # The reason a file is left out of the list, or nil when it stays.
  def self.excluded(path, dirs)
    EXCLUDES.each { |name, matcher, reason| return "#{name}: #{reason}" if matcher.call(path, dirs) }
    nil
  end

  HOOK = <<~'RUBY'
    # loaded into the entry's CRuby (-r): record $LOADED_FEATURES's delta when the program ends, however it ends
    base = $LOADED_FEATURES.dup << File.realpath(__FILE__)
    out = ENV.fetch('MRBBC_GEM_SOURCES_OUT')
    missing = []
    # the features a require could not load (an optional gem that is not installed: `require 'x' rescue LoadError`): the closed
    # program's require raises LoadError for them too (MRBBC_MISSING_FEATURES)
    TracePoint.new(:raise) do |tp|
      e = tp.raised_exception
      missing << e.path if e.is_a?(LoadError) && e.path.is_a?(String) && !missing.include?(e.path)
    end.enable
    at_exit do
      delta = $LOADED_FEATURES - base # before json is required below, which would add its own files
      # a feature that raised once and loaded later (rubygems activates the gem and retries) is not missing
      missing.reject! { |m| $LOADED_FEATURES.any? { |f| f.end_with?("/#{m}.rb", "/#{m}.so", "/#{m}") } }
      # the CRuby's own version in a name (concurrent-ruby's "concurrent/3.3/concurrent_ruby_ext") is any version in the closed
      # program, whose RUBY_VERSION is not this one: the segment is a `*`
      version = RUBY_VERSION[/\A\d+\.\d+/]
      missing.map! { |m| m.gsub("/#{version}/", '/*/') }
      dirs = %w[rubylibdir rubyarchdir sitelibdir sitearchdir vendorlibdir vendorarchdir].filter_map { |k| RbConfig::CONFIG[k] }
      require 'json'
      File.write(out, JSON.generate('features' => delta, 'dirs' => dirs.uniq, 'missing' => missing))
    end
  RUBY

  # Runs the entry; returns [features, dirs, missing] (missing: the features a require could not load). Raises when the entry fails.
  def self.record(entry, gem_home: nil, ruby: RbConfig.ruby)
    # a clean CRuby: the entry is run as `ruby ENTRY` would be, not under the bundle this tool was started in (bundler/setup would
    # hide the gems of --gem-home)
    env = { 'RUBYOPT' => nil, 'RUBYLIB' => nil, 'BUNDLE_GEMFILE' => nil, 'BUNDLE_BIN_PATH' => nil, 'BUNDLER_SETUP' => nil,
            'BUNDLER_VERSION' => nil, 'BUNDLER_ORIG_RUBYOPT' => nil }
    if gem_home
      env['GEM_HOME'] = gem_home
      env['GEM_PATH'] = gem_home
    end
    Tempfile.create(['mrbbc-gem-sources-hook', '.rb']) do |hook|
      hook.write(HOOK)
      hook.flush
      Tempfile.create(['mrbbc-gem-sources', '.json']) do |out|
        env['MRBBC_GEM_SOURCES_OUT'] = out.path
        # the entry runs with its own directory as the working directory, as `ruby ENTRY` run there would: a boot that
        # reads files next to itself (require_relative needs no cwd; File.read of a sibling does)
        stdout, stderr, status = Open3.capture3(env, ruby, "-r#{hook.path}", File.expand_path(entry),
                                                chdir: File.dirname(File.expand_path(entry)))
        raise "#{entry} failed (exit #{status.exitstatus.inspect}):\n#{stderr}#{stdout}" unless status.success?
        data = JSON.parse(File.read(out.path))
        return [data['features'], data['dirs'], data['missing'] || []]
      end
    end
  end

  # The closed world's Ruby prelude (tests/mrbbc/runtime/closed_world_prelude.rb): compiled before every other source.
  PRELUDE = File.expand_path('../tests/mrbbc/runtime/closed_world_prelude.rb', __dir__)
  # Pathname's core methods, for a program that loads the pathname library
  PATHNAME = File.expand_path('../tests/mrbbc/runtime/closed_world_pathname.rb', __dir__)
  # Bundler's constants, for a program that names them though its bundle is compiled in
  BUNDLER = File.expand_path('../tests/mrbbc/runtime/closed_world_bundler.rb', __dir__)

  # [kept, left_out(path, reason)] for a recorded run; the entry is the last of the kept, the prelude (with prelude: true)
  # the first. The prelude is never a CRuby feature: CRuby runs the entry without it.
  # Gem::Version (rubygems/version.rb and the deprecate.rb it requires): CRuby loads rubygems before the hook, so they are not in the
  # recorded delta, and rubygems itself is left out (EXCLUDES); a gem's `Gem::Version.new(...)` compare needs only these two
  RUBYGEMS_VERSION = %w[rubygems/deprecate.rb rubygems/version.rb].freeze
  # what a whole Gemfile's gems use besides: Gem::Requirement, Platform.local, Dependency#match?, Gem.win_platform?, the errors
  RUBYGEMS_PLAIN = [*RUBYGEMS_VERSION, *%w[rubygems/requirement.rb rubygems/win_platform.rb rubygems/platform.rb rubygems/errors.rb
                                           rubygems/dependency.rb]].freeze

  def self.rubygems_version_files(dirs, names = RUBYGEMS_VERSION)
    names.filter_map do |name|
      dirs.map { |d| File.join(d, name) }.find { |path| File.file?(path) }
    end
  end

  def self.plan(entry, features, dirs, prelude: false)
    entry = File.realpath(entry)
    kept = prelude ? [PRELUDE] : []
    kept << PATHNAME if prelude && features.any? { |path| File.basename(path) == 'pathname.rb' && dirs.include?(File.dirname(path)) }
    kept.concat(rubygems_version_files(dirs)) if prelude
    left = []
    features.each do |path|
      next if path == entry
      if (why = excluded(path, dirs))
        left << [path, why]
      else
        kept << path
      end
    end
    kept << entry
    [hoist_tail_requires(kept), left]
  end

  # The files a file requires LAST, after all of its other top-level code (a trailing `require "x"` or `require_relative "x"`
  # of a string literal, in the statements after the last that is not a require): ActiveRecord's errors.rb ends with
  # `require "active_record/associations/errors"`, which reopens what errors.rb defined above it. $LOADED_FEATURES lists a
  # required file before its requirer, so a closed program, which runs the files in list order, would run the required
  # one first. Each is a path in `kept` (a `require` names it by a suffix of the path under a load directory).
  def self.tail_requires(path, kept)
    require 'prism'
    body = Prism.parse_file(path).value.statements
    return [] if body.nil?
    names = []
    body.body.reverse_each do |stmt|
      break unless stmt.is_a?(Prism::CallNode) && stmt.receiver.nil? && %i[require require_relative].include?(stmt.name) &&
                   stmt.arguments&.arguments&.size == 1 && stmt.arguments.arguments.first.is_a?(Prism::StringNode)
      name = stmt.arguments.arguments.first.unescaped
      names.unshift([stmt.name, name.end_with?('.rb') ? name : "#{name}.rb"])
    end
    return [] if names.size == body.body.size # (only requires: nothing of the file's own comes first)
    names.filter_map do |kind, name|
      if kind == :require_relative
        full = File.expand_path(name, File.dirname(path))
        full if kept.include?(full)
      else
        kept.find { |k| k.end_with?("/#{name}") }
      end
    end
  rescue StandardError, LoadError
    [] # (a file that does not parse is not CRuby's)
  end

  # `kept` with each file's trailing requires moved to just after it (see tail_requires): the order a closed program needs
  # when the requirer's own code comes first. The trailing require is the last thing the requirer did before it finished, so
  # the file it loaded is the one listed right before it: only that one moves (a trailing require of a file CRuby had
  # loaded before is a no-op there, and its file is elsewhere in the list, so it stays).
  def self.hoist_tail_requires(kept)
    order = kept.dup
    kept.each do |path|
      next unless File.file?(path) && path != PRELUDE && path != PATHNAME
      deps = tail_requires(path, order).reject { |d| d == path }
      deps.reverse_each do |dep|
        at = order.index(path)
        break unless order.index(dep) == at - 1
        order[at - 1], order[at] = order[at], order[at - 1]
      end
    end
    order
  end

  # The `require_relative 'x'` calls a file makes while it loads (at its top level, and in the bodies of its classes and
  # modules, which run as the file loads; not in a def, a block, a lambda or a condition): the paths they name, as .rb files.
  def self.top_level_relatives(path)
    require 'prism'
    found = []
    walk = lambda do |node|
      case node
      when Prism::ProgramNode, Prism::StatementsNode, Prism::BeginNode
        node.compact_child_nodes.each { |c| walk.call(c) }
      when Prism::ClassNode, Prism::ModuleNode
        walk.call(node.body) if node.body
      when Prism::CallNode
        if node.receiver.nil? && node.name == :require_relative && node.arguments&.arguments&.size == 1 &&
           node.arguments.arguments.first.is_a?(Prism::StringNode)
          name = node.arguments.arguments.first.unescaped
          found << File.expand_path(name.end_with?('.rb') ? name : "#{name}.rb", File.dirname(path))
        end
      end
    end
    walk.call(Prism.parse_file(path).value)
    found
  end

  # The order hazards of a list: [file, dependency] pairs where a file comes BEFORE a file it `require_relative`s while it loads.
  # CRuby finishes a required file before its requirer, so this only happens with a circular require (the file that was
  # required from inside the other one finishes first): a class the file reopens or a constant it reads is not defined yet when
  # a closed program compiles the list in this order.
  def self.order_hazards(kept)
    index = {}
    kept.each_with_index { |p, i| index[p] = i }
    hazards = []
    kept.each_with_index do |path, i|
      next unless File.file?(path)
      begin
        top_level_relatives(path).each do |dep|
          hazards << [path, dep] if index.key?(dep) && index[dep] > i
        end
      rescue StandardError, LoadError
        next # (a file that does not parse is not CRuby's: nothing to say)
      end
    end
    hazards
  end
end

if $PROGRAM_NAME == __FILE__
  gem_home = nil
  output = nil
  ruby = RbConfig.ruby
  report = false
  cx_out = nil
  prelude = true
  parser = OptionParser.new do |o|
    o.banner = "usage: #{File.basename($PROGRAM_NAME)} ENTRY.rb [--gem-home DIR] [-o sources.txt] [--ruby RUBY] [--report]"
    o.on('--gem-home DIR', 'GEM_HOME and GEM_PATH of the run') { |v| gem_home = File.expand_path(v) }
    o.on('-o', '--output FILE', 'write the list here (default: stdout)') { |v| output = v }
    o.on('--ruby RUBY', 'the CRuby to run the entry with (default: this one)') { |v| ruby = v }
    o.on('--no-prelude', 'leave the closed world prelude (tests/mrbbc/runtime/closed_world_prelude.rb) out of the list') { prelude = false }
    o.on('--report', 'print the files left out, with the reason, to stderr') { report = true }
    o.on('--cx-exts FILE', 'write the CRuby layer extensions (scripts/mrbbc-cx-ext.rb) the left-out native files need, comma separated') { |v| cx_out = v }
  end
  parser.parse!
  abort(parser.to_s) unless ARGV.size == 1
  entry = ARGV.first
  abort("#{entry}: no such file") unless File.file?(entry)
  begin
    features, dirs, missing = MrbbcGemSources.record(entry, gem_home: gem_home, ruby: ruby)
  rescue RuntimeError => e
    abort(e.message)
  end
  kept, left = MrbbcGemSources.plan(entry, features, dirs, prelude: prelude)
  # the features CRuby could not load, as the program's constant MRBBC_MISSING_FEATURES (a source after the prelude), when the
  # list goes to a file
  if output && !missing.empty?
    path = "#{output}.missing_features.rb"
    File.write(path, "MRBBC_MISSING_FEATURES = #{missing.sort.inspect}.freeze\n")
    kept.insert(prelude ? 1 : 0, path)
  end
  text = kept.map { |p| "#{p}\n" }.join
  if output
    File.write(output, text)
  else
    $stdout.write(text)
  end
  warn "#{features.size} files loaded, #{kept.size - 1 - (prelude ? 1 : 0)} kept (and the entry#{prelude ? ' and the prelude' : ''}), #{left.size} left out"
  if report || cx_out
    require_relative 'mrbbc-cx-ext'
    natives = left.map(&:first).select { |path| %w[.so .bundle].include?(File.extname(path)) }
    warn "#{natives.size} native extensions left out:" if report
    natives.each { |path| warn "  #{path}: #{MrbbcCxExt.describe(path)}" } if report
    File.write(cx_out, natives.filter_map { |path| MrbbcCxExt.provider(path)&.name }.uniq.join(',') + "\n") if cx_out
  end
  left.each { |path, why| warn "  left out #{path}: #{why}" } if report
  if report
    MrbbcGemSources.order_hazards(kept).each do |path, dep|
      warn "  warning: order hazard: #{path} require_relatives #{dep} at its top level, but the list has #{dep} after it " \
           '(a circular require: what the file reopens or reads of it may not be defined yet)'
    end
  end
end
