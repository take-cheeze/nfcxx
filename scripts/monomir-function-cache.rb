# Reuse Path B function text only after whole-module MIR rewrites. Never
# deserialize objects from disk. The cache contains checksummed IR text.
# The translator built with mrbbc has this file in it as well (scripts/nfcxx-mrbbc.rb), and shares the entries with Ruby's.
require "digest"
require "fileutils"

# The digest of a value (Strings, Symbols, Integers, nil, true, false, Arrays and Hashes), by its content alone. Not
# Marshal's: that writes a String met twice as a reference, and which Strings are one object differs between the Ruby that
# runs a script and the compiled one.
module MonomirCacheKey
  module_function

  def digest(value) = Digest::SHA256.hexdigest(add(+"", value))

  def add(out, value)
    case value
    when String then out << "s" << value.bytesize.to_s << ":" << value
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
      out << "y" << name.bytesize.to_s << ":" << name
    when Integer then out << "i" << value.to_s << ";"
    when nil then out << "n"
    when true then out << "t"
    when false then out << "f"
    else raise TypeError, "no cache key for a #{value.class}"
    end
    out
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

class MonomirFunctionCache
  def self.open(input, context, maps = nil)
    root = ENV["NFCXX_CACHE"].to_s
    return nil if root.empty?

    stamp = File.read(File.join(File.dirname(input), "mir-context"))
    version = MonomirCacheKey.digest([stamp, context, ENV["MRUSTC_MONOMIR_BSF"], ENV["MRUSTC_MONOMIR_VECTORIZE"]])
    new(File.join(root, "mrustc", "lowered", version), maps)
  rescue SystemCallError
    nil
  end

  def initialize(dir, maps = nil)
    @dir = dir
    @maps = maps
    if maps
      @rev_paths = {}
      maps[:fn_path_map].each { |k, v| @rev_paths[v] ||= k }
      @fwd_by_wrapper = Hash.new { |h, k| h[k] = [] }
      maps[:forwarders].each { |key, val| @fwd_by_wrapper[key[0]] << [key, val] }
      @drop_glues = {}
      maps[:drop_plans].each_key { |g| @drop_glues[g] = true }
    end
    FileUtils.mkdir_p(dir)
    @hits = @misses = 0
  end

  # Lowering can introduce array layouts and literal data. Only cache a
  # function if it adds neither, and require the same declarations on entry.
  # Both tables grow monotonically during the loop.
  def lookup(fn)
    @path = nil
    @misses += 1
    # Function-valued arguments can consult the raw dump for a signature.
    return if $unknown_intrinsics || fn[:body].include?("fn ")

    counts = [$array_types.size, $literal_names.size]
    if counts != @counts
      @counts = counts
      @prefix = MonomirCacheKey.digest([$array_types.keys, $literal_names.values])
    end
    key = MonomirCacheKey.digest([@prefix, fn, @maps && scoped_maps(fn)])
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

  def scoped_maps(fn)
    extern_map = @maps[:extern_map]
    iter_paths = @maps[:iterator_paths]
    drop_plans = @maps[:drop_plans]
    fn_sigs = @maps[:fn_sigs]
    ids = {}
    fn[:header].scan(/[A-Za-z_][A-Za-z0-9_$]*/) { |id| ids[id] = true }
    fn[:body].scan(/[A-Za-z_][A-Za-z0-9_$]*/) { |id| ids[id] = true }
    ext = []; iters = []; paths = []; sigs = []; fwds = []; drops = []
    queue = []
    seen_drops = {}
    ids.each_key do |id|
      ext << [id, extern_map[id]] if extern_map.key?(id)
      iters << [id, iter_paths[id]] if iter_paths.key?(id)
      paths << [id, @rev_paths[id]] if @rev_paths.key?(id)
      sigs << [id, fn_sigs[id]] if fn_sigs.key?(id)
      if @fwd_by_wrapper.key?(id)
        @fwd_by_wrapper[id].each { |pair| fwds << pair }
      end
      if @drop_glues.key?(id) && !seen_drops[id]
        seen_drops[id] = true
        queue << id
      end
    end
    until queue.empty?
      g = queue.shift
      plan = drop_plans[g]
      next unless plan
      drops << [g, plan]
      plan.each do |target, _|
        if @drop_glues.key?(target) && !seen_drops[target]
          seen_drops[target] = true
          queue << target
        end
      end
    end
    [ext.sort, iters.sort, paths.sort, sigs.sort, fwds.sort_by(&:first), drops.sort_by(&:first)]
  end
end

# The assembly of a function, kept by a key of its MIR (docs/notes/mrustc-speed.md, "The assembly cache"). A function
# whose entry is found is not lowered: the SSA step (PathbAsmCache in scripts/pathb-function-cache.rb) appends the kept
# text to the module's assembly, and writes the entries of the functions that were lowered.
#
# The key of a function is the digest of its MIR after the whole-module rewrites, under a version that covers the
# toolchain and options (mir-context), the types, every function header, the drop plans and forwarders (the context of
# MonomirFunctionCache) with the statics' names and types. A callee's body is not in it: the text depends on one only
# through those rewrites, and through the exception tables' analysis, which is why the SSA step stores no function that has
# tables. Nor is a static's initializer, for the same reason: the text names the static, and what a rewrite took from the
# initializer (a method of a vtable, MonomirLoops) is in the MIR by then. (An entry's `deps` line can name functions that must still have their key; none is written now.)
class MonomirAsmCache
  FORMAT = "asm-2"

  def self.open(input, context)
    tmp = File.dirname(input)
    return nil unless ENV["NFCXX_ASM_CACHE"] == tmp

    stamp = File.read(File.join(tmp, "mir-context"))
    version = MonomirCacheKey.digest([FORMAT, stamp, context,
                                      ENV["MRUSTC_MONOMIR_BSF"], ENV["MRUSTC_MONOMIR_VECTORIZE"]])
    new(tmp, File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "asm", version))
  rescue SystemCallError, KeyError
    nil
  end

  def initialize(tmp, dir)
    @tmp = tmp
    @dir = dir
    @version = File.basename(dir)
    @keys = {}
    @state = {}
    # The SSA step marks the directory once it has stored under this version: the options it refuses the cache for
    # are part of the version, so a marked directory is one it will append restored text for.
    @restore = File.file?(File.join(dir, "ok"))
    @hits = @misses = 0
  end

  # Every function with a body, before the first is lowered: a restored function's entry is checked against the keys
  # of the functions it refers to, which may come later in the module. A name declared twice has no key.
  def declare(name, fn, sound)
    name = name.gsub("__DOLLAR__", "$")
    if @keys.key?(name) || !sound || name.match?(/\s/)
      @keys[name] = nil
    else
      @keys[name] = MonomirCacheKey.digest([@version, fn])
    end
  end

  # A definition the translator writes itself, the same in every module of this version (the allocator shims, main):
  # the functions get a key by their name, for the entries that call them, and the globals are named as stable.
  def fixed(functions, globals)
    functions.each { |name| @keys[name] = Digest::SHA256.hexdigest(@version + "fixed " + name) }
    @stable = globals.map { |name| name.gsub("__DOLLAR__", "$") }
  end

  # A static (init: its initializer): its text depends on that, and on its type and the names it refers to, which are in
  # the version. True when the entry holds, and the static's lines are to be left out of the IR.
  def restore_static(name, init)
    name = name.gsub("__DOLLAR__", "$")
    return false if name.match?(/\s/) || @keys.key?(name)

    @keys[name] = key = MonomirCacheKey.digest([@version, "static", name, init])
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

  # Whether a function could be restored in this run (the version's directory is one the SSA step has stored under).
  def restores?
    @restore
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
    path = File.join(@dir, key)
    # (in a session the worker has read and checked the entries of the last build: $nfcxx_asm_entries)
    body = $nfcxx_asm_entries && $nfcxx_asm_entries[path]
    unless body
      return false unless File.file?(path)

      checksum, body = File.binread(path).split("\n", 2)
      return false unless body && checksum == Digest::SHA256.hexdigest(body)

      # (for the SSA step where it runs in this process, scripts/mrustc-backend-session.rb: it reads no file again)
      ($nfcxx_asm_read ||= {})[path] = body
    end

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
