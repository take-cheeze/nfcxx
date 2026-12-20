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
# it (or before an `autoload` constant it references in its body); a list in $LOADED_FEATURES order cannot say that, so the
# tool SPLITS the requirer: the hook wraps Kernel#require and require_relative (an autoload calls `require`), records each load made
# while its requirer was itself loading (requirer, trigger line, files loaded), and the planner cuts the requirer at the
# statement that holds the trigger line: part 1 (everything before it), the nested files, part 2 (the statement and the rest).
# The parts are files next to the list (OUTPUT.parts/NAME-HASH.N.rb; with stdout a tmp dir) with the `module X` / `class Y`
# openers repeated and closed, the original line numbers (blank padding), the magic comments repeated and a bare `private`
# kept in effect; the last line of a part names the original file. A trigger inside a def / block, or a split that would lose a
# local variable, is not split: `--report` names it ("unresolved nested load"). ActiveRecord's relation.rb is the case: its
# `include FinderMethods` line reaches the autoload of Relation::Merger, which reads Relation::VALUE_METHODS.
#
# docs/notes/discourse-closed-world-audit.md, "Closed-world source list of a gem boot".

require 'fileutils'
require 'json'
require 'open3'
require 'optparse'
require 'rbconfig'
require 'tempfile'
require 'tmpdir'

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
    # NESTING: every require / require_relative that loads a file is an event (the file that called it, the line, the files it
    # loaded). A call made from a file while that file itself is loading is a NESTED load of it (an `autoload` constant
    # reference, or a `require` in the middle of the file: CRuby runs it right there, in the middle of the file's body).
    # The loader of a file is the require call that adds it to $LOADED_FEATURES (the last file of the call's delta).
    events = []
    realpaths = Hash.new { |h, f| h[f] = (File.realpath(f) rescue f) }
    track = lambda do |loc, call|
      before = $LOADED_FEATURES.size
      start = events.size
      begin
        call.call
      ensure
        delta = $LOADED_FEATURES.size > before ? $LOADED_FEATURES[before..] : []
        unless delta.empty?
          own = realpaths[delta.last]
          events[start..].each { |e| e[:parent] ||= delta.last if e[:caller] == own }
          events << { caller: loc && realpaths[loc.absolute_path || loc.path], line: loc&.lineno, children: delta }
        end
      end
    end
    orig_require = Kernel.instance_method(:require)
    $mrbbc_gem_sources_hook = [track, orig_require]
    Kernel.prepend(Module.new do
      def require(name)
        track, orig = $mrbbc_gem_sources_hook
        track.call(caller_locations(1, 1)&.first, -> { orig.bind_call(self, name) })
      end

      def require_relative(name)
        track, orig = $mrbbc_gem_sources_hook
        loc = caller_locations(1, 1)&.first
        base = loc&.absolute_path
        track.call(loc, -> { orig.bind_call(self, base ? File.expand_path(name, File.dirname(base)) : name) })
      end
      private :require, :require_relative
    end)
    at_exit do
      delta = $LOADED_FEATURES - base # before json is required below, which would add its own files
      nested = events.select { |e| e[:parent] }.map { |e| { 'parent' => e[:parent], 'line' => e[:line], 'children' => e[:children] } }
      # a feature that raised once and loaded later (rubygems activates the gem and retries) is not missing
      missing.reject! { |m| $LOADED_FEATURES.any? { |f| f.end_with?("/#{m}.rb", "/#{m}.so", "/#{m}") } }
      # the CRuby's own version in a name (concurrent-ruby's "concurrent/3.3/concurrent_ruby_ext") is any version in the closed
      # program, whose RUBY_VERSION is not this one: the segment is a `*`
      version = RUBY_VERSION[/\A\d+\.\d+/]
      missing.map! { |m| m.gsub("/#{version}/", '/*/') }
      dirs = %w[rubylibdir rubyarchdir sitelibdir sitearchdir vendorlibdir vendorarchdir].filter_map { |k| RbConfig::CONFIG[k] }
      require 'json'
      File.write(out, JSON.generate('features' => delta, 'dirs' => dirs.uniq, 'missing' => missing, 'nested' => nested))
    end
  RUBY

  # Runs the entry; returns [features, dirs, missing, nested] (missing: the features a require could not load; nested: the loads
  # made while their requirer was itself loading, [{'parent', 'line', 'children'}]). Raises when the entry fails.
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
        return [data['features'], data['dirs'], data['missing'] || [], data['nested'] || []]
      end
    end
  end

  # The closed world's Ruby prelude (tests/mrbbc/runtime/closed_world_prelude.rb): compiled before every other source.
  PRELUDE = File.expand_path('../tests/mrbbc/runtime/closed_world_prelude.rb', __dir__)

  # [kept, left_out(path, reason)] for a recorded run; the entry is the last of the kept, the prelude (with prelude: true)
  # the first. The prelude is never a CRuby feature: CRuby runs the entry without it.
  # Gem::Version (rubygems/version.rb and the deprecate.rb it requires): CRuby loads rubygems before the hook, so they are not in the
  # recorded delta, and rubygems itself is left out (EXCLUDES); a gem's `Gem::Version.new(...)` compare needs only these two
  def self.rubygems_version_files(dirs)
    %w[rubygems/deprecate.rb rubygems/version.rb].filter_map do |name|
      dirs.map { |d| File.join(d, name) }.find { |path| File.file?(path) }
    end
  end

  # ---- NESTED LOADS: splitting a file at the statement that triggers a nested load ----
  #
  # CRuby loads a file that an `autoload` constant reference (or a `require` in the middle of a file) names right there, while
  # the requirer's body is running: the requirer's code BEFORE that point is defined when the nested file runs, the code after
  # it is not. $LOADED_FEATURES lists the nested file before its requirer, so a list in that order runs it before anything of
  # the requirer exists (ActiveRecord::Relation::Merger reads Relation::VALUE_METHODS, which relation.rb defines before the
  # statement that reaches the `Merger` autoload). The hook records each nested load (parent file, trigger line, files loaded);
  # the planner splits the parent at the statement that holds the trigger line: part 1 = everything before that statement, the
  # nested files (CRuby's order), part 2 = the statement and what follows. A part is a source file of its own
  # (OUTPUT.parts/NAME-HASH.N.rb) with the enclosing `module X` / `class Y` openers repeated (no superclass: the class exists
  # already) and `end`s closing the cut, so it parses on its own. Lines keep the original numbers (part 2 starts with blank
  # lines up to the cut), the magic comments (frozen_string_literal) of the original are repeated, and the last line of a
  # part names the original file. A split that cannot be made is left whole and --report names it:
  #   * the trigger is inside a method body, a block or a lambda (the statement that runs later is not the statement that holds the line)
  #   * a local variable the code before the cut assigns is read by the code after it (a part is a scope of its own)
  #   * the enclosing class has a body Prism cannot split (a `begin` body), or a part does not parse
  Point = Struct.new(:cut, :cut_line, :chain, :children, :lines, :visibility)

  MAGIC_COMMENT = /\A\s*#.*\b(?:frozen_string_literal|encoding|coding|warn_indent|shareable_constant_value)\b\s*:/
  VISIBILITY_CALLS = %i[private protected module_function public].freeze

  def self.require_call?(node)
    require 'prism'
    node.is_a?(Prism::CallNode) && node.receiver.nil? && %i[require require_relative].include?(node.name)
  end

  # A statement that only loads: a require, or a conditional / begin around requires that defines nothing (psych.rb's
  # `if RUBY_ENGINE == 'jruby' ... else require 'psych.so' end`): nothing of the file's own is before it.
  def self.loading_only?(node)
    return true if require_call?(node)
    return false unless [Prism::IfNode, Prism::UnlessNode, Prism::CaseNode, Prism::BeginNode, Prism::ElseNode].any? { |k| node.is_a?(k) }
    found = false
    stack = [node]
    until stack.empty?
      n = stack.pop
      case n
      when Prism::DefNode, Prism::ClassNode, Prism::ModuleNode, Prism::ConstantWriteNode, Prism::ConstantPathWriteNode,
           Prism::GlobalVariableWriteNode, Prism::InstanceVariableWriteNode, Prism::LocalVariableWriteNode
        return false
      end
      found = true if require_call?(n)
      stack.concat(n.compact_child_nodes)
    end
    found
  end

  # Local variables (names) a node assigns / reads, not looking into a new scope (def, class, module, singleton class).
  def self.local_names(node, kinds, into = [])
    return into unless node
    case node
    when Prism::DefNode, Prism::ClassNode, Prism::ModuleNode, Prism::SingletonClassNode then return into
    end
    into << node.name if kinds.any? { |k| node.is_a?(k) } && node.respond_to?(:name)
    node.compact_child_nodes.each { |c| local_names(c, kinds, into) }
    into
  end

  def self.writes
    [Prism::LocalVariableWriteNode, Prism::LocalVariableOperatorWriteNode, Prism::LocalVariableOrWriteNode,
     Prism::LocalVariableAndWriteNode, Prism::LocalVariableTargetNode]
  end

  def self.reads = [Prism::LocalVariableReadNode]

  # [chain, stmts, idx] for the statement of the innermost class / module body that holds `line`, or [nil, reason].
  def self.locate(program, line)
    chain = []
    stmts = program.statements
    loop do
      idx = stmts.body.index { |s| s.location.start_line <= line && line <= s.location.end_line }
      return [nil, "line #{line} is not inside a statement"] unless idx
      s = stmts.body[idx]
      body = s.respond_to?(:body) ? s.body : nil
      nests = s.is_a?(Prism::ClassNode) || s.is_a?(Prism::ModuleNode) || s.is_a?(Prism::SingletonClassNode)
      inside = nests && body && body.location.start_line <= line && line <= s.location.end_line
      if nests && body && !body.is_a?(Prism::StatementsNode) && inside
        return [nil, "the enclosing #{s.class.name.split('::').last.sub('Node', '').downcase} body is not a plain list of statements"]
      end
      if inside && body.is_a?(Prism::StatementsNode) && body.location.start_line <= line
        # (the line is in the body, below the opener line)
        chain << s
        stmts = body
        next
      end
      # the statement `s` holds the line: it must not be a def / block / lambda that holds it
      stack = [s]
      until stack.empty?
        n = stack.pop
        next unless n.location.start_line <= line && line <= n.location.end_line
        case n
        when Prism::DefNode then return [nil, "the trigger is inside a method body (line #{line})"]
        when Prism::BlockNode, Prism::LambdaNode then return [nil, "the trigger is inside a block (line #{line})"]
        end
        n.compact_child_nodes.each { |c| stack << c }
      end
      return [chain, stmts, idx]
    end
  end

  # The split points of `path` for the given [[line, children]] triggers: [points sorted by cut, notes (hazards)].
  def self.split_points(path, triggers)
    require 'prism'
    src = File.binread(path)
    parsed = Prism.parse(src)
    return [[], ["does not parse"]] unless parsed.success?
    program = parsed.value
    points = {}
    notes = []
    triggers.group_by(&:first).map { |line, ts| [line, ts.flat_map(&:last).uniq] }.each do |line, children|
      chain, stmts, idx = locate(program, line)
      unless chain
        notes << "line #{line} (#{children.size} file#{children.size == 1 ? '' : 's'}): #{stmts}"
        next
      end
      stmt = stmts.body[idx]
      # nothing of the file's own before the statement (only requires at the top level): the nested file comes first anyway
      before_all = chain.empty? ? stmts.body[0...idx] : [:opener]
      next if before_all.all? { |b| b != :opener && loading_only?(b) }
      # only requires from the statement on at the top level: a trailing require (hoist_tail_requires puts it after the file)
      next if chain.empty? && stmts.body[idx..].all? { |b| loading_only?(b) }
      # the previous statement must end on an earlier line, and the statement must start its line
      prev_end = idx.positive? ? stmts.body[idx - 1].location.end_line : (chain.empty? ? 0 : chain.last.location.start_line)
      if prev_end >= stmt.location.start_line
        notes << "line #{line}: the statement at line #{stmt.location.start_line} shares its line with the previous one"
        next
      end
      line_start = src.rindex("\n".b, stmt.location.start_offset - 1)
      line_start = line_start ? line_start + 1 : 0
      unless src.byteslice(line_start...stmt.location.start_offset).strip.empty?
        notes << "line #{line}: the statement at line #{stmt.location.start_line} does not start its line"
        next
      end
      # local variables are a scope of their own: each level (the top level, each class body of the chain)
      levels = [[program.statements, chain.empty? ? idx : stmts_index(program.statements, chain.first), chain.empty?]]
      chain.each_with_index do |c, i|
        body = c.body
        inner = i + 1 < chain.size ? stmts_index(body, chain[i + 1]) : idx
        levels << [body, inner, i + 1 == chain.size]
      end
      bad = nil
      levels.each do |body, at, innermost|
        wrote = body.body[0...at].flat_map { |b| local_names(b, writes) }.uniq
        after = innermost ? body.body[at..] : body.body[(at + 1)..]
        read_after = after.flat_map { |b| local_names(b, reads) }.uniq
        wrote_after = after.flat_map { |b| local_names(b, writes) }.uniq
        shared = (wrote & read_after) - wrote_after
        bad ||= shared unless shared.empty?
      end
      if bad
        notes << "line #{line}: the code after the split reads local variable#{bad.size == 1 ? '' : 's'} #{bad.join(', ')} " \
                 'assigned before it (a part is a scope of its own)'
        next
      end
      # a bare `private` / `protected` / `module_function` before the cut stays in effect after it: repeat it in the opener
      visibility = [nil] + chain.each_with_index.map do |c, i|
        nxt = chain[i + 1]
        bare_visibility(c.body, nxt ? stmts_index(c.body, nxt) : idx)
      end
      pt = (points[line_start] ||= Point.new(line_start, stmt.location.start_line, chain, [], [], visibility))
      pt.children.concat(children).uniq!
      pt.lines << line
    end
    [points.values.sort_by(&:cut), notes]
  end

  def self.stmts_index(stmts, node)
    stmts.body.index { |s| s.equal?(node) }
  end

  # The last bare `private` / `protected` / `module_function` / `public` of the statements before `upto` ("private" or nil).
  def self.bare_visibility(stmts, upto)
    last = stmts.body[0...upto].reverse.find do |s|
      s.is_a?(Prism::CallNode) && s.receiver.nil? && s.arguments.nil? && s.block.nil? && VISIBILITY_CALLS.include?(s.name)
    end
    last && last.name != :public ? last.name.to_s : nil
  end

  def self.opener(node, source)
    case node
    when Prism::ClassNode then "class #{source.byteslice(node.constant_path.location.start_offset...node.constant_path.location.end_offset)}"
    when Prism::ModuleNode then "module #{source.byteslice(node.constant_path.location.start_offset...node.constant_path.location.end_offset)}"
    when Prism::SingletonClassNode then "class << #{source.byteslice(node.expression.location.start_offset...node.expression.location.end_offset)}"
    end
  end

  # The texts of the parts of `path` split at `points` (points.size + 1 parts).
  def self.part_texts(path, points)
    src = File.binread(path)
    lines = src.lines
    magic = []
    lines.each_with_index do |l, i|
      break unless l.strip.empty? || l.lstrip.start_with?('#')
      magic << i if l.match?(MAGIC_COMMENT)
    end
    note = ->(n) { "# mrbbc-gem-sources: part #{n} of #{path}\n" }
    cuts = points.map(&:cut)
    texts = []
    points.size.succ.times do |i|
      from = i.zero? ? 0 : cuts[i - 1]
      to = i == points.size ? src.bytesize : cuts[i]
      body = src.byteslice(from...to)
      head = +''
      unless i.zero?
        pt = points[i - 1]
        # blank lines up to the cut keep the original numbers; the magic comments stay where they were
        pad = pt.cut_line - 1
        head << (0...pad).map { |k| magic.include?(k) ? lines[k] : "\n" }.join
        head << pt.chain.each_with_index.map { |c, k| [opener(c, src), pt.visibility[k + 1]].compact.join('; ') }.join('; ')
        head << '; ' unless pt.chain.empty?
      end
      tail = +''
      if i < points.size
        tail << "\n" unless body.end_with?("\n")
        tail << (points[i].chain.size.zero? ? '' : "#{'end; ' * points[i].chain.size}\n")
        tail << note.call(i + 1)
      else
        tail << "\n" unless body.end_with?("\n")
        tail << note.call(i + 1)
      end
      texts << (head.b + body + tail.b).force_encoding(src.encoding)
    end
    texts
  end

  # `nested` (the hook's nested loads) and `parts_dir` (where the parts of a split file are written) turn on the splitting of a
  # file at the statement that triggers a nested load (see above); `info` receives :origins (part path => the original file),
  # :splits (report lines) and :hazards (the nested loads that could not be placed).
  def self.plan(entry, features, dirs, prelude: false, nested: [], parts_dir: nil, info: {})
    entry = File.realpath(entry)
    kept = prelude ? [PRELUDE] : []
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
    kept = hoist_tail_requires(kept)
    info[:origins] ||= {}
    info[:splits] ||= []
    info[:hazards] ||= []
    kept = split_nested(kept, nested, parts_dir, info, entry) if parts_dir && !nested.empty?
    [kept, left]
  end

  # `kept` with each file that triggers nested loads replaced by its parts, the nested files between them.
  def self.split_nested(kept, nested, parts_dir, info, entry)
    require 'digest'
    require 'fileutils'
    items = kept.map { |p| [p, p] } # [file to compile, the original file it is a part of]
    nested.group_by { |n| n['parent'] }.each do |parent, events|
      next unless kept.include?(parent) && parent != entry && parent != PRELUDE && File.file?(parent)
      # an event inside another one of the same file (a method of the file called while a nested file loads) is part of it
      events = events.reject { |e| events.any? { |o| !o.equal?(e) && o['children'].size > e['children'].size && (e['children'] - o['children']).empty? } }
      triggers = events.filter_map do |e|
        children = e['children'].select { |c| kept.include?(c) }
        [e['line'], children] unless children.empty? || e['line'].nil?
      end
      next if triggers.empty?
      begin
        points, notes = split_points(parent, triggers)
        notes.each { |n| info[:hazards] << "#{parent}: #{n}" }
        next if points.empty?
        texts = part_texts(parent, points)
        require 'prism'
        if (bad = texts.index { |t| !Prism.parse(t).success? })
          info[:hazards] << "#{parent}: part #{bad + 1} does not parse (not split)"
          next
        end
      rescue StandardError, LoadError => e
        info[:hazards] << "#{parent}: #{e.class}: #{e.message} (not split)"
        next
      end
      FileUtils.mkdir_p(parts_dir)
      stem = "#{File.basename(parent, '.rb')}-#{Digest::MD5.hexdigest(parent)[0, 6]}"
      files = texts.each_with_index.map do |text, i|
        f = File.join(parts_dir, "#{stem}.#{i + 1}.rb")
        File.write(f, text)
        info[:origins][f] = parent
        f
      end
      moved = points.map { |pt| pt.children }
      taken = items.select { |_, o| moved.flatten.include?(o) }
      items -= taken
      at = items.index { |_, o| o == parent }
      seq = []
      files.each_with_index do |f, i|
        seq << [f, parent]
        seq.concat(taken.select { |_, o| moved[i].include?(o) }) if i < points.size
      end
      items[at, 1] = seq
      points.each_with_index do |pt, i|
        info[:splits] << "#{parent}: split before line #{pt.cut_line} (#{files[i + 1]}) for #{pt.children.size} nested " \
                         "file#{pt.children.size == 1 ? '' : 's'}: #{pt.children.map { |c| File.basename(c) }.join(', ')}"
      end
    end
    items.map(&:first)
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
      next unless File.file?(path) && path != PRELUDE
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
  def self.top_level_relatives(path, origin = path)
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
          found << File.expand_path(name.end_with?('.rb') ? name : "#{name}.rb", File.dirname(origin))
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
  def self.order_hazards(kept, origins = {})
    index = {}
    kept.each_with_index { |p, i| index[origins.fetch(p, p)] ||= i }
    hazards = []
    kept.each_with_index do |path, i|
      next unless File.file?(path)
      begin
        top_level_relatives(path, origins.fetch(path, path)).each do |dep|
          hazards << [origins.fetch(path, path), dep] if index.key?(dep) && index[dep] > i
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
    features, dirs, missing, nested = MrbbcGemSources.record(entry, gem_home: gem_home, ruby: ruby)
  rescue RuntimeError => e
    abort(e.message)
  end
  info = {}
  parts_dir = output ? "#{output}.parts" : File.join(Dir.mktmpdir('mrbbc-gem-sources'), 'parts')
  FileUtils.rm_rf(parts_dir) if output
  kept, left = MrbbcGemSources.plan(entry, features, dirs, prelude: prelude, nested: nested, parts_dir: parts_dir, info: info)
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
    info[:splits].each { |l| warn "  split nested load: #{l}" }
    info[:hazards].each { |l| warn "  warning: unresolved nested load (the file is not split): #{l}" }
    MrbbcGemSources.order_hazards(kept, info[:origins]).each do |path, dep|
      warn "  warning: order hazard: #{path} require_relatives #{dep} at its top level, but the list has #{dep} after it " \
           '(a circular require: what the file reopens or reads of it may not be defined yet)'
    end
  end
end
