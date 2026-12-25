# Reuse Path B function text only after whole-module MIR rewrites. Never
# deserialize objects from disk. The cache contains checksummed IR text.
# The translator built with mrbbc has this file in it as well (scripts/nfcxx-mrbbc.rb), and shares the entries with Ruby's.
require "digest"
require "fileutils"
require_relative "pathb-asm-entry"

# The digest of a value (Strings, Symbols, Integers, nil, true, false, Arrays and Hashes), by its content alone. Not
# Marshal's: that writes a String met twice as a reference, and which Strings are one object differs between the Ruby that
# runs a script and the compiled one.
module MonomirCacheKey
  module_function

  def digest(value) = Digest::SHA256.hexdigest(add(+"", value))

  def add(out, value)
    case value
    when String then out << "s" << value.bytesize.to_s << ":" << value << ";"   # (`;`: MonomirScope finds names in this)
    when Array
      out << "a" << value.size.to_s << ":"
      value.each { |item| add(out, item) }
    when Hash
      out << "h" << value.size.to_s << ":"
      value.each do |key, item|
        add(out, key)
        add(out, item)
      end
    when Symbol
      name = value.to_s
      out << "y" << name.bytesize.to_s << ":" << name << ";"
    when Integer then out << "i" << value.to_s << ";"
    when nil then out << "n"
    when true then out << "t"
    when false then out << "f"
    else raise TypeError, "no cache key for a #{value.class}"
    end
    out
  end

  # What the translator depends on besides the dump beside INPUT: the toolchain, the options and the libraries. The program's
  # path is not in it (asm-context), so two programs have the same.
  def stamp(input)
    dir = File.dirname(input)
    own = File.join(dir, "asm-context")
    File.read(File.file?(own) ? own : File.join(dir, "mir-context"))
  end

  # An entry is whole or not there: a file of this process's own, renamed. nil when the directory cannot be written.
  def store(path, text)
    staged = "#{path}.#{Process.pid}"
    File.write(staged, text)
    File.rename(staged, path)
  rescue SystemCallError
    nil
  end
end

# What the lowering of a function can read of its module, by name: the records of the names in the function's text, of the
# names in those records, and so on. A record has all that the module says of one name: the type and its fields, a static's
# type, a function's header lines, the name it is linked by, the drop plan of a glue, the wrappers that forward to a call.
# Two modules that agree on these lower the function to the same text, whatever else they have: a new type or function
# is in the keys of those that can reach it only. (tests/mrustc/check-scope.rb traces the lowering's reads.)
#
# Most edits leave the tables as they are, so the digests are kept in the cache under one of the tables (`load`, `save`):
# the next build computes those of the functions with another text only.
class MonomirScope
  # Every name of a dump is mangled. One that is not is read as if every function named it (`rest`), but the source path
  # of a function is read for an operand `fn PATH` alone, which has it in its text.
  NAME = /ZR[\w$]+/
  PATH_OPERAND = /\bfn (?!ZR|\()/

  # sources: a small value that the tables follow from (nil: none is known), for what a session's worker keeps.
  def initialize(types:, statics:, static_types:, externs:, paths:, iterators:, drop_plans:, forwarders:, lines:, sources: nil)
    @sources = sources
    @tables = [types, statics, static_types, externs, paths, iterators, drop_plans, forwarders, lines]
    @last = {}   # what the last build kept, by the digest of the text
    @kept = {}   # and this one
    @types = types
    @statics = {}
    statics.each { |name| @statics[name] = true }
    @static_types = static_types
    @externs = externs
    @paths = paths
    @iterators = iterators
    @drop_plans = drop_plans
    @wrappers = {}
    forwarders.each { |key, target| (@wrappers[key[0]] ||= []) << [key, target] }
    @lines = {}
    lines.each { |line| (@lines[line[/\Afn ([^\s(:]+)/, 1].to_s] ||= []) << line }
    @records = {}
    @refs = {}
    @reach = {}
  end

  # The digests of the last build whose tables and translator (MonomirCacheKey.stamp) were these.
  def load(input)
    root = ENV["NFCXX_CACHE"].to_s
    return if root.empty?

    dir = File.join(root, "mrustc", "scope")
    FileUtils.mkdir_p(dir)
    stamp = MonomirCacheKey.stamp(input)
    @context = @sources && defined?(MonomirMemo) &&
               MonomirMemo.keep(:scope_tables, [stamp, @sources]) { MonomirCacheKey.digest([stamp, @tables]) }
    @file = File.join(dir, @context || MonomirCacheKey.digest([stamp, @tables]))
    return unless File.file?(@file)

    checksum, text = File.read(@file).split("\n", 2)
    return unless text && checksum == Digest::SHA256.hexdigest(text)

    text.each_line(chomp: true) do |line|
      key, digest = line.split(" ", 2)
      @last[key] = digest
    end
  rescue SystemCallError
    nil
  end

  # The key of a function or static from the last build, which the block makes, where the tables are the same. DATA: all
  # else that it depends on.
  def kept_key(data)
    return yield unless @context

    MonomirMemo.keep(:asm_key, [@context, data]) { yield }
  end

  def save
    return unless @file && @added

    # (the digests that a kept key saved asking for are still those of these tables)
    @kept = @last.merge(@kept) if @context && @last.size < 4096
    text = @kept.map { |key, digest| "#{key} #{digest}\n" }.join
    MonomirCacheKey.store(@file, Digest::SHA256.hexdigest(text) + "\n" + text)
    @added = false
  end

  # A digest of the records of the names that no function's text can be searched for.
  def rest
    keep("rest") { rest_digest }
  end

  # The part of the module that a function or a static with TEXTS depends on, as a string for its key.
  def digest(*texts)
    keep(Digest::SHA256.hexdigest(texts.join("\0"))) { texts_digest(texts) }
  end

  private def rest_digest
    names = [@types, @statics, @static_types, @iterators, @drop_plans, @wrappers, @lines].flat_map(&:keys)
    names += @externs.keys.map { |name| name.gsub("__DOLLAR__", "$") }
    names = names.uniq.reject { |name| name.match?(/\AZR[\w$]+\z/) }
    MonomirCacheKey.digest(names.map { |name| record(name) })
  end

  # The names that TEXTS can reach (those without a record too), in an order that depends on the texts and records alone:
  # what `digest` covers (it takes the names' own digests, `reach`). For the checks, which compare it with the lowering's reads.
  def names(*texts, named: operands(texts))
    seen = {}
    queue = []
    texts.each { |text| text.scan(NAME).uniq.each { |name| seen[name] ||= queue << name } }
    named.each { |_, name| seen[name] ||= queue << name }
    at = 0
    while (name = queue[at])
      at += 1
      refs(name).each { |ref| seen[ref] ||= queue << ref }
    end
    queue
  end

  private

  def keep(key)
    @kept[key] ||= @last[key] || begin
      @added = true
      yield
    end
  end

  def texts_digest(texts)
    out = +""
    seen = {}
    texts.each { |text| text.scan(NAME) { |name| seen[name] = true } }
    operands(texts).each do |path, name|
      MonomirCacheKey.add(out, [path, name])
      seen[name] = true
    end
    seen.each_key { |name| out << name << " " << reach(name) << "\n" }
    Digest::SHA256.hexdigest(out)
  end

  # A digest of all that NAME can reach: its record, those of the names in that, and so on. Each is computed once, from those of
  # the names that the record has, where a key used to be made of the records themselves: most functions reach the same few
  # hundred, which were then written and hashed for each function. Records name each other in circles (a type and its drop
  # glue): the names of a circle reach the same, and have one digest (Tarjan's strongly connected components, without recursion).
  def reach(name)
    return @reach[name] if @reach.key?(name)

    number = { name => 0 }   # in the order they are met
    low = { name => 0 }      # the least number that is still open and reached from the name
    open = [name]            # those without a digest yet
    path = [name]
    at = [0]
    until path.empty?
      top = path[-1]
      ref = refs(top)[at[-1]]
      if ref
        at[-1] += 1
        next if @reach.key?(ref)

        if number.key?(ref)
          low[top] = number[ref] if number[ref] < low[top]
        else
          number[ref] = low[ref] = number.size
          open << ref
          path << ref
          at << 0
        end
      else
        path.pop
        at.pop
        low[path[-1]] = low[top] if !path.empty? && low[top] < low[path[-1]]
        close_circle(open, top) if low[top] == number[top]
      end
    end
    @reach[name]
  end

  # The digest of the names of OPEN from TOP on, which are one circle, or one name.
  def close_circle(open, top)
    circle = [open.pop]
    circle << open.pop until circle[-1] == top
    if circle.size == 1 && record(top).empty?
      @reach[top] = "no #{top}"
      return
    end
    circle.sort!
    outside = {}
    out = +""
    circle.each do |name|
      out << record(name)
      refs(name).each { |ref| outside[@reach[ref]] = true if @reach.key?(ref) }
    end
    outside.keys.sort.each { |digest| out << digest << "\n" }
    digest = Digest::SHA256.hexdigest(out)
    circle.each { |name| @reach[name] = digest }
  end

  # The functions that an operand `fn PATH` of TEXTS can be, by path.
  def operands(texts)
    texts = texts.select { |text| text.match?(PATH_OPERAND) }
    texts.empty? ? [] : @paths.select { |path, _| texts.any? { |text| text.include?(path) } }.to_a
  end

  def record(name)
    @records[name] || begin
      linked = @externs[name.include?("$") ? name.gsub("$", "__DOLLAR__") : name]
      parts = [@types[name], @statics[name], @static_types[name], linked, @paths[name], @iterators[name],
               @drop_plans[name], @wrappers[name], @lines[name]]
      @records[name] = parts.all?(&:nil?) ? "" : MonomirCacheKey.add(+"", [name, parts])
    end
  end

  def refs(name)
    @refs[name] ||= record(name).scan(NAME).uniq
  end
end

class MonomirFunctionCache
  def self.open(input, scope)
    root = ENV["NFCXX_CACHE"].to_s
    return nil if root.empty?

    stamp = MonomirCacheKey.stamp(input)
    version = MonomirCacheKey.digest([stamp, scope.rest, ENV["MRUSTC_MONOMIR_BSF"], ENV["MRUSTC_MONOMIR_VECTORIZE"]])
    new(File.join(root, "mrustc", "lowered", version), scope)
  rescue SystemCallError
    nil
  end

  def initialize(dir, scope)
    @dir = dir
    @scope = scope
    FileUtils.mkdir_p(dir)
    @hits = @misses = 0
  end

  # Lowering can introduce array layouts and literal data. Only cache a
  # function if it adds neither, and require the same declarations on entry.
  # Both tables only grow while the loop runs, so their sizes tell their states apart; where MonomirParallel puts an
  # earlier state back, the table of arrays is another object.
  def lookup(fn)
    @path = nil
    @misses += 1
    # Function-valued arguments can consult the raw dump for a signature.
    return if $unknown_intrinsics || fn[:body].include?("fn ")

    counts = [$array_types.size, $literal_names.size]
    unless counts == @counts && $array_types.equal?(@arrays)
      @counts = counts
      @arrays = $array_types
      @prefix = MonomirCacheKey.digest([$array_types.keys, $literal_names.values])
    end
    key = MonomirCacheKey.digest([@prefix, fn, @scope.digest(fn[:header], fn[:body])])
    @path = File.join(@dir, key)
    return unless File.file?(@path)

    entry = File.read(@path)
    return unless entry.valid_encoding?

    checksum, text = entry.split("\n", 2)
    return unless text && checksum == fingerprint(text)

    @hits += 1
    @misses -= 1
    text
  rescue SystemCallError
    nil
  end

  def store(text)
    return unless @path && !$unknown_intrinsics && @counts == [$array_types.size, $literal_names.size]

    MonomirCacheKey.store(@path, fingerprint(text) + "\n" + text)
  end

  def counts
    [@hits, @misses]
  end

  def add_counts(counts)
    @hits += counts[0]
    @misses += counts[1]
  end

  def report
    log = ENV["NFCXX_CACHE_LOG"]
    return if log.to_s.empty?

    File.open(log, "a") { |f| f.puts "mrustc-lowered hits=#{@hits} misses=#{@misses}" }
  rescue SystemCallError
    nil
  end

  private

  def fingerprint(text)
    Digest::SHA256.hexdigest(File.basename(@path) + text)
  end
end

# The functions of a program that something refers to. An entry of the assembly cache has what was inlined in it, so most of what the
# library's functions call is named by none once they are restored: those functions were lowered by each build, and the SSA
# step dropped them, so they never had an entry either. What is always there (statics, exports, the shims with main) is
# followed from: a function with an entry refers to what that names, and one without to the names in its MIR. As the lowering can
# name more (a drop glue it writes in place names what that drops), its text is given to `lowered`, and what is new is lowered then.
class MonomirNeeded
  NAME = /ZR[\w$]+/

  # functions: the MIR of those that may be left out, by name.
  def initialize(asm_cache, functions)
    @cache = asm_cache
    @functions = {}
    functions.each { |name, text| (@functions[plain(name)] ||= []) << text }
    @seen = {}
    @queue = []
  end

  def names(list)
    list.each do |name|
      name = plain(name)
      next if @seen[name] || !@functions.key?(name)

      @seen[name] = true
      @queue << name
    end
  end

  # What a text of the IR refers to. asm: it has inline assembly, which can name a function in its own way.
  def lowered(line, asm = false)
    if asm then names(line.scan(NAME))
    elsif line.include?('&"') || line.include?('@"') then names(line.scan(/[&@]"(ZR[\w$]+)"/).flatten)
    end
  end

  # Follows what was named; the names that have to be lowered. (Those with an entry are restored.)
  def take
    out = {}
    until @queue.empty?
      name = @queue.pop
      if @cache.left?(name)
        names(@cache.refs(name))
      else
        out[name] = true
        @functions[name].each { |text| names(text.scan(NAME)) }
      end
    end
    out
  end

  private def plain(name) = name.include?("__DOLLAR__") ? name.gsub("__DOLLAR__", "$") : name
end

# The assembly of a function, kept by a key of its MIR (docs/notes/mrustc-speed.md, "The assembly cache"). A function
# whose entry is found is not lowered: the SSA step (PathbAsmCache in scripts/pathb-function-cache.rb) appends the kept
# text to the module's assembly, and writes the entries of the functions that were lowered.
#
# The key of a function is the digest of its MIR after the whole-module rewrites and of what that can reach of the module's
# types, headers and tables (MonomirScope), under a version that covers the toolchain and options (asm-context). A
# callee's body is not in it: the text depends on one only through those rewrites, and through the exception tables'
# analysis, which is why the SSA step stores no function that has tables. Nor is a static's initializer, for the same
# reason: the text names the static, and what a rewrite took from the initializer (a method of a vtable, MonomirLoops) is in
# the MIR by then. (An entry's `deps` line can name functions that must still have their key; none is written now.)
class MonomirAsmCache
  FORMAT = "asm-3"

  def self.open(input, scope)
    tmp = File.dirname(input)
    return nil unless ENV["NFCXX_ASM_CACHE"] == tmp

    stamp = MonomirCacheKey.stamp(input)
    version = MonomirCacheKey.digest([FORMAT, stamp, scope.rest,
                                      ENV["MRUSTC_MONOMIR_BSF"], ENV["MRUSTC_MONOMIR_VECTORIZE"]])
    new(tmp, File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "asm", version), scope)
  rescue SystemCallError, KeyError
    nil
  end

  def initialize(tmp, dir, scope)
    @tmp = tmp
    @scope = scope
    @dir = dir
    @version = File.basename(dir)
    @keys = {}
    @state = {}
    # The SSA step marks the directory once it has stored under this version: the options it refuses the cache for
    # are part of the version, so a marked directory is one it will append restored text for.
    @restore = PathbAsmEntry.paths(dir, "ok").any? { |path| File.file?(path) }
    @hits = @misses = 0
  end

  # Every function with a body, before the first is lowered: a restored function's entry is checked against the keys
  # of the functions it refers to, which may come later in the module. A name declared twice has no key.
  def declare(name, fn, sound)
    name = name.gsub("__DOLLAR__", "$")
    if @keys.key?(name) || !sound || name.match?(/\s/)
      @keys[name] = nil
    else
      @keys[name] = @scope.kept_key([@version, fn]) do
        MonomirCacheKey.digest([@version, fn, @scope.digest(fn[:header], fn[:body])])
      end
    end
  end

  # A definition the translator writes itself, the same in every module (the allocator shims, main):
  # the functions get a key by their name, for the entries that call them, and the globals are named as stable.
  def fixed(functions, globals)
    functions.each { |name| @keys[name] = Digest::SHA256.hexdigest(@version + "fixed " + name) }
    @stable = globals.map { |name| name.gsub("__DOLLAR__", "$") }
  end

  # A static (init: its initializer): its text depends on that, and on its type and the names it refers to. True when the entry holds, and the static's lines are to be left out of the IR.
  def restore_static(name, init)
    raw = name = name.gsub("__DOLLAR__", "$")
    return false if name.match?(/\s/) || @keys.key?(name)

    @keys[name] = key = @scope.kept_key([@version, "static", name, init]) do
      MonomirCacheKey.digest([@version, "static", name, init, @scope.digest(raw, init)])
    end
    @state[name] = "D"
    return false unless @restore && entry?(key)

    @state[name] = "R"
    true
  end

  # A function lowered here from its header alone (the atomic loads and stores).
  def lowered(name)
    name = name.gsub("__DOLLAR__", "$")
    @state[name] = "L" if @keys[name]
  end

  def restore(name)
    name = name.gsub("__DOLLAR__", "$")
    key = @keys[name]
    return false unless key

    @state[name] = "L"
    @misses += 1
    return false unless @restore

    return false unless entry?(key)

    @state[name] = "R"
    @hits += 1
    @misses -= 1
    true
  end

  def restored?
    @state.value?("R")
  end

  # Whether NAME is left to its entry: asked once, before any is lowered (MonomirNeeded).
  def left?(name)
    (@asked ||= {}).fetch(name) { @asked[name] = restore(name) }
  end

  # The names that the entry of NAME refers to; none when it has none.
  def refs(name)
    key = @keys[name.gsub("__DOLLAR__", "$")]
    body = key && @restore && PathbAsmEntry.body(@dir, key)
    body ? PathbAsmEntry.refs(body) : []
  end

  # The same for all statics that are left to their entries.
  def static_refs
    @state.select { |_, state| state == "R" }.keys.flat_map { |name| refs(name) }
  end

  # The restored functions and statics as an assembly file of its own, for a build whose SSA step cannot append them (the
  # compiled one), and the names (the IR's) that they refer to; nil when an entry cannot be used so.
  def kept
    entries = @state.select { |_, state| state == "R" }.map do |name, _|
      body = PathbAsmEntry.body(@dir, @keys[name])
      entry = body && PathbAsmEntry.parse(body)
      return nil unless entry

      [name.gsub("$", "_x24_"), entry]
    end
    text, = PathbAsmEntry.text(entries, apart: true)
    refs = {}
    entries.each { |_, entry| entry.refs.each { |name| refs[name] = true } }
    text << PathbAsmEntry.helpers(text)
    [text.gsub("_x24_", "$") + ".section .note.GNU-stack,\"\",@progbits\n", refs.keys]
  end

  # What a child that lowered a share of the functions noted (the translator's first build in several processes).
  def states
    @state
  end

  def merge_states(states)
    states.each do |name, state|
      next if @state[name] == state

      @state[name] = state
      state == "R" ? @hits += 1 : @misses += 1 unless state == "D"
    end
  end

  # An entry that is whole (its checksum) and whose listed functions, if any, still have their keys.
  def entry?(key)
    body = PathbAsmEntry.body(@dir, key) or return false

    deps = body[0, body.index("\n") || 0]
    return false unless deps.start_with?("deps")

    deps.split.drop(1).all? do |dep|
      sym, want = dep.split("=", 2)
      want && @keys[sym] == want
    end
  rescue SystemCallError, ArgumentError
    false
  end

  # asm-keys: the directory, then `STATE KEY NAME` for each function with a key that this run lowered (L) and each
  # static it wrote (D), or left to its entry (R, both), and `S NAME` for each static and fixed global, which every
  # module of this version defines. A lowered function is not listed, and so not stored, when an intrinsic was not translated.
  def finish
    lines = [@dir]
    @state.each { |name, state| lines << "#{state} #{@keys[name]} #{name}" unless state == "L" && $unknown_intrinsics }
    (@stable || []).each { |name| lines << "S #{name}" }
    File.write(File.join(@tmp, "asm-keys"), lines.join("\n") + "\n")
    log = ENV["NFCXX_CACHE_LOG"]
    File.open(log, "a") { |f| f.puts "mrustc-asm hits=#{@hits} misses=#{@misses}" } unless log.to_s.empty?
  rescue SystemCallError
    raise if @state.value?("R")
  end
end
