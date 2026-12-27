# Loaded by the Rust driver with ruby -r on object misses. Conversion and
# e-graph optimization are function-local. Keep module-dependent pruning,
# ABI layout, globals and module assembly in the normal build on every edit.
require "digest"
require "fileutils"
require "tempfile"
require_relative "pathb-asm-entry"

class PathbFunctionCache
  # Some minimal Ruby installations omit JSON. Keep the text reader there.
  JSON_ERRORS = begin
    require "json"
    [JSON::JSONError]
  rescue LoadError
    []
  end

  # monomir-to-pathb prints each function on one line or with every
  # interior line indented. Leave other layouts to the ordinary reader.
  FUNCTION = /^\(function ("[^"\n]+")(?: .+\)$|\n(?:  [^\n]*\n)*\)$)/

  # A constant array of pointers, which may be a table of label addresses.
  LABEL_TABLE = /^(\(global "([^"\n]+)" \(array \d+ \(const \(ptr .*?)(?=^\(|\z)/m

  def parse(text)
    version = Digest::SHA256.new
    version << (JSON_ERRORS.empty? ? "text" : "json")
    version << RUBY_DESCRIPTION << text.each_line.first << atom_mode.to_s
    if defined?($pathb_ssa_source_digest) && $pathb_ssa_source_digest
      version << $pathb_ssa_source_digest
    else
      %w[pathb-ssa-build pathb-ssa.rb pathb-egraph.rb pathb-ssa-qbe.rb pathb-nothrow.rb pathb-function-cache.rb].each do |name|
        version << Digest::SHA256.file(File.join(__dir__, name)).digest
      end
    end
    dir = File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "ssa", version.hexdigest)
    Qbe.singleton_class.prepend(PathbCachedEmission)
    Qbe.emission_version = version.hexdigest
    @paths = {}
    @hits = {}
    @cached = {}
    @summaries = {}
    @original = {}
    FileUtils.mkdir_p(dir)
    tables = {}
    text.scan(LABEL_TABLE) { |form, name| tables[%(@"#{name}")] = form }
    reduced = text.gsub(FUNCTION) do |body|
      name = Regexp.last_match(1)
      # (the switch of a computed goto is made from the contents of its table: Converter#direct_dispatch)
      used = tables.empty? ? [] : tables.select { |n, _| body.include?(n) }.values
      path = File.join(dir, Digest::SHA256.hexdigest(body + used.join))
      @paths[name] = path
      pair = read(path, name)
      next body unless pair

      @cached[name] = pair.last
      @summaries[name] = pair.first
      "(function #{name})"
    end
    forms = yield reduced
    return forms if @summaries.empty? || !forms.is_a?(Array)

    forms.map { |f| head(f) == "function" && @summaries[f[1].raw] || f }
  rescue SystemCallError
    yield text
  end

  def prepare(forms, live)
    misses = 0
    input = forms.map do |form|
      next form unless head(form) == "function"
      name = form[1].raw
      next form if live && !live.key?(name.delete('"'))

      if @cached[name]
        @hits[name] = @cached[name]
      else
        misses += 1
        @original[name] = form
      end
    end
    log = ENV["NFCXX_CACHE_LOG"]
    if log && !log.empty?
      File.open(log, "a") { |f| f.puts "mrustc-ssa hits=#{@hits.size} misses=#{misses}" }
    end
    input
  rescue SystemCallError
    input
  end

  # Store the already normalized SSA as nested token arrays. JSON preserves
  # boundaries without re-scanning every parenthesis on a cache hit. Reuse
  # the module reader's atom table for strings and quoted references.
  def encode(array)
    array.map do |item|
      case item
      when Array then encode(item)
      when Ref then item.sigil + item.raw
      when Str then item.raw
      else item
      end
    end
  end

  def decode(array)
    array.map! do |item|
      case item
      when Array then decode(item)
      when String then ($read_atoms_mode == atom_mode && $read_atoms[item]) || read_atom(item)
      else raise Fail, "invalid SSA cache token"
      end
    end
  end

  def read(path, name)
    checksum, text = File.read(path).split("\n", 2)
    return unless text && checksum == Digest::SHA256.hexdigest(text)

    if JSON_ERRORS.empty?
      forms = read_forms(text)
    else
      forms = JSON.parse(text, max_nesting: 512)
      return unless forms.is_a?(Array)

      decode(forms)
    end
    return unless forms.size == 2 && head(forms.first) == "function" && head(forms.last) == "ssa-function"

    forms if forms.all? { |f| f[1].is_a?(Str) && f[1].raw == name }
  rescue SystemCallError, Fail, ArgumentError, *JSON_ERRORS
    nil
  end

  def hit?(form)
    @hits[form[1].raw].equal?(form)
  end

  def store(form, result)
    path = @paths[form[1].raw]
    return unless path && result.size == 1

    # Initial pruning must see even references eliminated by optimization.
    # Preserve linkage, section and startup attributes for that same pass.
    original = @original.fetch(form[1].raw)
    attrs = original.drop(2).select do |part|
      STARTUP_HEAD.key?(head(part)) || %w[static extern weak section].include?(head(part))
    end
    refs = {}
    collect_symbol_refs(original, refs)
    summary = original.take(2) + attrs + refs.keys.map { |n| Ref.new("@", %("#{n}")) }
    text = if JSON_ERRORS.empty?
             sx(summary) + "\n" + sx(result.first)
           else
             JSON.generate(encode([summary, result.first]), max_nesting: 512)
           end
    Tempfile.create(".ssa", File.dirname(path)) do |file|
      file.puts Digest::SHA256.hexdigest(text)
      file.write(text)
      file.close
      File.rename(file.path, path)
    end
  rescue SystemCallError, *JSON_ERRORS
    nil
  end
end

# Reuse the emitter's text only after pruning and construction of the
# current module context. QBE still sees the complete module on each build.
module PathbCachedEmission
  attr_writer :emission_version

  def function_text(ctx, form)
    return super if ubsan || safe || asan || prof || debug_lines || aarch64 || ptr32 || darwin || cxx
    return super unless cacheable_link?(ctx)

    unless @emission_context.equal?(ctx)
      @emission_context = ctx
      @emission_dir = emission_directory(ctx)
    end
    return super unless @emission_dir

    unless @emission_hits
      @emission_hits = @emission_misses = 0
      at_exit { report_emission }
    end
    key = emission_key(ctx, form)
    path = File.join(@emission_dir, key)
    cached = read_emission(path, key)
    if cached
      @emission_hits += 1
      return cached
    end

    @emission_misses += 1
    text = super
    save_emission(path, key, text) if cacheable_link?(ctx)
    text
  end

  private

  # A function adding module-level asm or source locations must run again
  # to register them. Stop using this cache as soon as either is present.
  def cacheable_link?(ctx)
    !ctx[:link][:asm_texts] && ctx[:link][:ubfiles].empty? && hidden_thunks.empty?
  end

  def emission_key(ctx, form)
    refs = {}
    collect_symbol_refs(form, refs)
    syms = refs.keys.sort
    local_refs = {}
    syms.each do |n|
      quoted = %("#{n}")
      local_refs[n] = ctx[:refs][n] if ctx[:refs].key?(n)
      local_refs[quoted] = ctx[:refs][quoted] if ctx[:refs].key?(quoted)
    end
    local_funcs = if ctx[:link].key?(:funcs)
                    syms.select { |n| ctx[:link][:funcs].include?(Qbe.symbol(n)) || ctx[:link][:funcs].include?(Qbe.symbol(%("#{n}"))) }
                  else
                    :none
                  end
    local_nothrow = syms.select { |n| nothrow.key?(n) || nothrow.key?(Qbe.symbol(%("#{n}"))) }
    Digest::SHA256.hexdigest(Marshal.dump([form, local_refs, local_funcs, local_nothrow, @extra_link_digest, @abi_digest]))
  end

  def emission_directory(ctx)
    inputs = [@emission_version, module_has_data, got_extern, pic, no_pie, trap_checks, xadd, cmpxchg, jtab, weak_order]
    version = Digest::SHA256.hexdigest(Marshal.dump(inputs))
    @abi_digest = Digest::SHA256.digest(Marshal.dump(ctx[:abi]))
    extra_link = ctx[:link].reject { |k, _| k == :funcs || k == :asm_texts || k == :ubfiles }
    @extra_link_digest = Digest::SHA256.digest(Marshal.dump(extra_link))
    dir = File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "emission", version)
    FileUtils.mkdir_p(dir)
    dir
  rescue SystemCallError, TypeError
    nil
  end

  def report_emission
    log = ENV["NFCXX_CACHE_LOG"]
    return if log.to_s.empty?

    File.open(log, "a") { |f| f.puts "mrustc-emission hits=#{@emission_hits} misses=#{@emission_misses}" }
  rescue SystemCallError
    nil
  end

  def read_emission(path, key)
    return unless File.file?(path)

    entry = File.read(path)
    return unless entry.valid_encoding?

    checksum, text = entry.split("\n", 2)
    text if text && checksum == Digest::SHA256.hexdigest(key + text)
  rescue SystemCallError
    nil
  end

  def save_emission(path, key, text)
    Tempfile.create(".qbe", @emission_dir) do |file|
      file.puts Digest::SHA256.hexdigest(key + text)
      file.write(text)
      file.close
      File.rename(file.path, path)
    end
  rescue SystemCallError
    nil
  end
end

# The assembly cache's SSA side (the keys are MonomirAsmCache's, scripts/monomir-function-cache.rb). The translator
# leaves asm-keys beside the IR: the functions it lowered, with their keys, and the ones it left out because an entry
# holds. After QBE the module's assembly is cut at QBE's `end function` and `end data` comments: each lowered function
# is stored, and the text of each restored one is appended.
#
# An entry lists no other function's key: the text depends on a callee only through the translator's rewrites (which
# are in the function's own key) and the exception tables' analysis (functions with tables are not stored).
#
# An entry is one function's text with what only it brings: the string and byte literals and the address cells it
# refers to (named by their content or their target, so two copies are the same) and its floating point constants.
# QBE's labels are numbered through the module, so they are renamed by the key. Every other symbol the text names is a
# weak or global one that the module defines again in each build (a static, another function) or a library's. A
# function that names a local symbol of any other kind is not stored.
# The assembler of a build with restored functions, started before the SSA step: it reads their text, which is most of the
# module's, from a pipe while the others are converted, and what is new at the end. The object defines what the one of the
# whole file does, with the functions in another order. Where anything is not as it should be there is no object, and the
# driver assembles the file.
class PathbAsmStream
  class << self
    attr_accessor :to       # [the assembler's path, the object to write], set by the backend worker for a build
    attr_reader :current

    def start(text, labels)
      drop
      @current = new(*to, text, labels) if to
    rescue SystemCallError
      @current = nil
    end

    def drop
      @current&.drop
      @current = nil
    end
  end

  # What the SSA step wrote: QBE's assembly, the module's tail and the helpers, and the size of the restored text after them.
  attr_writer :parts

  # labels: the data that TEXT defines.
  def initialize(as, object, text, labels)
    @labels = labels
    from, @to = IO.pipe
    @pid = spawn([as, as], "-o", object, "-", in: from, out: File::NULL, err: File::NULL)
    from.close
    @first = Thread.new do
      @to.write(text.gsub("_x24_", "$"))
      true
    rescue SystemCallError, IOError
      false
    end
  end

  # Writes the rest of a module whose assembly has SIZE bytes, before it was changed in any way. False: there is no object.
  def finish(size)
    asm, tail, helper, restored = @parts
    return drop unless asm && asm.bytesize + tail.bytesize + helper.bytesize + restored == size

    blocks = asm.split("\n\n", -1).reject do |block|
      next false unless block.end_with?("/* end data */")

      names = block.scan(/^"?([^\s":]+)"?:$/).map { |label,| label.gsub("$", "_x24_") }
      known = names.count { |name| @labels.key?(name) }
      return drop if known.positive? && known < names.size

      known.positive?
    end
    return drop unless @first.value

    @to.write((blocks.join("\n\n") + tail + helper).gsub("_x24_", "$"))
    @to.close
    true
  rescue SystemCallError
    drop
  end

  # Whether the object is there, once finish has returned true.
  def done?
    pid = @pid
    @pid = nil
    pid ? Process.wait2(pid)[1].success? : false
  end

  def drop
    if @pid
      Process.kill(:KILL, @pid)
      @first.join
      @to.close unless @to.closed?
      Process.wait(@pid)
      @pid = nil
    end
    false
  end
end

class PathbAsmCache
  TOKEN = /[A-Za-z_.$][\w.$]*/
  COPIED = /\A(?:strlit_|bytelit_|pathb_got\.)/
  # The labels that are numbered through the module: QBE's blocks and constants; tools/pathb-cg's, which has jump tables, shared returns and
  # the like too (.LxjtN_M).
  NUMBERED = /\.L(bb|fp|x[a-z]+)(\d+(?:_\d+)?)\b/

  def self.open
    tmp = ENV["NFCXX_ASM_CACHE"]
    return nil if tmp.to_s.empty?

    lines = File.readlines(File.join(tmp, "asm-keys"), chomp: true)
    cache = new(tmp, lines.shift, lines)
    PathbAsmStream.start(*cache.restored_text) if PathbAsmStream.to && cache.restored?
    cache
  rescue SystemCallError
    nil
  end

  def initialize(tmp, dir, lines)
    @tmp = tmp
    @dir = dir
    @share = PathbAsmEntry.shared(dir)   # (what another program can use is stored there as well)
    @keys = {}      # the assembly's name of a function => its key
    @names = {}     # the assembly's name => the IR's
    @lowered = []       # the functions the translator lowered
    @defined = []       # the statics it wrote
    @restored = {}      # a function's name in the assembly => its entry
    @restored_data = {} # a static's => its entry
    @stable = {}        # the statics and fixed globals: every module of the version defines them
    lines.each do |line|
      state, key, = line.split(" ", 3)
      @stable[key.gsub("$", "_x24_")] = true if state == "S"
    end
    lines.each do |line|
      state, key, name = line.split(" ", 3)
      next if state == "S"

      sym = name.gsub("$", "_x24_")
      @keys[sym] = key
      @names[sym] = name
      case state
      when "R"
        entry = read(key) or raise Fail, "the assembly cache lost the entry of #{name}"
        (@stable[sym] ? @restored_data : @restored)[sym] = entry
      when "D" then @defined << sym
      else @lowered << sym
      end
    end
  end

  def restored?
    !(@restored.empty? && @restored_data.empty?)
  end

  # The names (the IR's) that the restored text refers to: what of them the module defines is kept by the prune.
  def roots
    (@restored.each_value.flat_map(&:refs) + @restored_data.each_value.flat_map(&:refs)).uniq
  end

  # The text of the restored entries, and the labels of the data in it. KNOWN: data that the module defines itself (the
  # copies of a literal have one name).
  def restored_text(known = {})
    PathbAsmEntry.text(@restored.to_a + @restored_data.to_a, known)
  end

  # The module's own assembly (tools/pathb-cg's or QBE's) and its tail (the weak marks and helpers): the entries of the lowered functions
  # are written, and the text to append for the restored ones is the result.
  def finish(qbe_asm, tail)
    functions, data, weak, tail_labels = cut(qbe_asm, tail)
    @restored.each_key { |sym| raise Fail, "the assembly cache restores #{sym}, which the module defines" if functions.key?(sym) }
    @restored_data.each_key { |sym| raise Fail, "the assembly cache restores #{sym}, which the module defines" if data.key?(sym) }
    out, = restored_text(data)
    size = out.bytesize
    helpers = PathbAsmEntry.helpers(out, tail_labels)
    PathbAsmStream.current&.parts = [qbe_asm, tail, helpers, size]
    out << helpers
    File.write(File.join(@tmp, "asm-done"), "#{@restored.size + @restored_data.size}\n")
    log = ENV["NFCXX_CACHE_LOG"]
    unless log.to_s.empty?
      File.open(log, "a") do |f|
        f.puts "mrustc-asm-emit restored=#{@restored.size} stored=#{@stored} statics=#{@restored_data.size}"
        (@skipped || []).each { |line| f.puts "mrustc-asm-skip #{line}" }
      end
    end
    out
  end

  # The entries of a whole assembly file that another program wrote (the compiled helper, which has no hooks):
  # scripts/pathb-asm-store.rb. The module's tail starts at the stack note, the generator's last line.
  def store_file(asm)
    at = asm.rindex("\n.section .note.GNU-stack")
    return false unless at

    at = asm.index("\n", at + 1) || asm.size
    cut(asm[0...at], asm[at..] || "")
    true
  end

  # The names (the IR's) of the lowered functions that have an entry now.
  def stored_names
    @lowered.select { |sym| File.file?(File.join(@dir, @keys[sym])) }.map { |sym| @names[sym] }
  end

  private

  # The assembly cut into its definitions, and the lowered functions stored.
  def cut(qbe_asm, tail)
    functions = {}
    data = {}
    floats = {}
    qbe_asm.split("\n\n").each do |block|
      if block.match?(%r{^/\* end function \S+ \*/\z})
        # (the label, not the comment's name: QBE may escape a `$` in the label only)
        # (and in one spelling: a `$` of a hashed name is `_x24_` in some of QBE's lines and itself in others, which
        # the driver makes the same at the end)
        m = block.match(/^([^\s":]+):$/)
        functions[m[1].gsub("$", "_x24_")] = block if m
      elsif block.end_with?("/* end data */")
        block.scan(/^"?([^\s":]+)"?:$/) { |label,| data[label.gsub("$", "_x24_")] = block }
      elsif block.match?(/^\.Lx?fp\d+:$/)
        cut_floats(block, floats)
      end
    end
    weak = tail.scan(/^\.weak (\S+)$/).flatten.to_h { |n| [n.gsub("$", "_x24_"), true] }
    tail_labels = tail.scan(/^([A-Za-z_.$][\w.$]*):$/).flatten.to_h { |n| [n, true] }
    store(functions, data, floats, weak, tail_labels)
    [functions, data, weak, tail_labels]
  end

  # The constants, each with its section and alignment: QBE writes a block for each, tools/pathb-cg one for all of them, by size.
  def cut_floats(block, floats)
    align = label = nil
    block.each_line do |line|
      case line
      when /\A\.p2align/ then align = line
      when /\A(\.Lx?fp\d+):$/
        label = Regexp.last_match(1)
        floats[label] = +".section .rodata\n#{align}#{line}"
      when /\A\t\.(?:quad|int)/ then floats[label] << line
      else label = nil
      end
    end
  end

  def store(functions, data, floats, weak, tail_labels)
    @stored = 0
    @skipped = []
    plans = {}
    @lowered.each do |sym|
      text = functions[sym]
      unless text && text.match?(/\A\.text\n\.balign \d+\n(?:\.globl \S+\n)?\S+:\n/)
        @skipped << "#{@names[sym]}: #{text ? 'section' : 'not emitted'}"
        next
      end

      # Exception tables are the one place the emitter reads a fact of another function's body (which callees let no
      # exception out, the IL's ehnothrow), and their labels are outside the function's text: such a function is not
      # stored. The Rust route writes none (a panic is not an unwind through tables).
      if text.match?(/\.cfi_(?:personality|lsda)|gcc_except_table/)
        @skipped << "#{@names[sym]}: exception tables"
        next
      end
      plan, why = plan_for(sym, text, functions, data, floats, tail_labels, nil)
      plans[sym] = plan if plan
      @skipped << "#{@names[sym]}: #{why}" unless plan
    end
    # A static: its block, with the pieces of its initializer (the data named after it).
    @defined.each do |sym|
      text = data[sym]
      unless text && text.start_with?(".data\n", ".bss\n")
        @skipped << "#{@names[sym]}: #{text ? 'section' : 'not emitted'}"
        next
      end
      plan, why = plan_for(sym, text, functions, data, floats, tail_labels, "#{sym}_")
      plans[sym] = plan if plan
      @skipped << "#{@names[sym]}: #{why}" unless plan
    end
    FileUtils.mkdir_p(@dir)
    plans.each do |sym, plan|
      # A function it names is one the translator writes in every module of the version: lowered or restored (a key)
      # or fixed. The 128-bit helpers, written only when a user of one is lowered, have no key.
      missing = plan[:calls].find { |callee| !@keys[callee] }
      if missing || !@keys[sym]
        @skipped << "#{@names[sym]}: names #{missing}, which has no key"
        next
      end
      deps = {}

      path = File.join(@dir, @keys[sym])
      next if File.file?(path)

      tag = @keys[sym][0, 16]
      rename = ->(s) { s.gsub(NUMBERED) { ".L#{$1}_#{tag}_#{$2}" } }
      blocks = plan[:data].map { |label, text| [label, text] }
      plan[:floats].each { |label| blocks << [rename.call(label), rename.call(floats[label])] }
      body = +"deps"
      deps.each { |dep, key| body << " #{@names[dep] || dep.gsub('_x24_', '$')}=#{key}" unless dep == sym }
      body << "\n" << (weak[sym] ? "weak" : "strong") << "\n"
      body << "refs " << plan[:refs].map { |r| r.gsub("_x24_", "$") }.join(" ") << "\n"
      body << blocks.size.to_s << "\n"
      blocks.each { |label, text| body << "#{label} #{text.bytesize}\n" << text }
      body << rename.call(functions[sym] || data[sym])
      write(@dir, path, body)
      @stored += 1
      # (`main`, which is the same in every program, names the program's)
      if @share && (sym == "main" || !(body.match?(PathbAsmEntry::PROGRAM) || sym.match?(PathbAsmEntry::PROGRAM)))
        write_shared(@keys[sym], body)
      end
    end
    [@dir, @share].compact.each do |dir|
      File.write(File.join(dir, "ok"), "") if File.directory?(dir) && !File.file?(File.join(dir, "ok"))
    end
  rescue SystemCallError
    nil
  end

  def write(dir, path, body)
    Tempfile.create(".asm", dir) do |file|
      file.binmode
      file.write(Digest::SHA256.hexdigest(body), "\n", body)
      file.close
      File.chmod(0o644, file.path)
      File.rename(file.path, path)
    end
  end

  # The store has no owner that would clean it: a version takes so many entries, and the versions used last stay.
  SHARED_ENTRIES = 8192
  SHARED_VERSIONS = 4

  def write_shared(key, body)
    unless @share_room
      root = File.dirname(@share)
      unless File.directory?(@share)
        FileUtils.mkdir_p(@share)
        old = Dir.children(root).grep(/\A\h{64}\z/).map { |name| File.join(root, name) }.sort_by { |dir| File.mtime(dir) }
        old.delete(@share)
        old[0...-(SHARED_VERSIONS - 1)].to_a.each { |dir| FileUtils.rm_rf(dir) }
      end
      @share_room = SHARED_ENTRIES - Dir.children(@share).size
    end
    path = File.join(@share, key)
    return if @share_room <= 0 || File.file?(path)

    write(@share, path, body)
    @share_room -= 1
  rescue SystemCallError
    @share = nil   # (a place that cannot be written: the build has its own)
  end

  # What the text of a definition names: the data to copy into its entry, the functions and stable globals it refers
  # to. [plan] or [nil, why it is not stored]. own: the prefix of the local data that is the definition's own.
  def plan_for(sym, text, functions, data, floats, tail_labels, own)
    plan = { calls: [], refs: [], data: {}, floats: [] }
    work = text.scan(TOKEN).uniq
    seen = {}
    own_labels = text.scan(/^(\.Lx?[a-z]+\d[\d_]*):/).to_h { |label,| [label, true] }
    until work.empty?
      t = work.pop.gsub("$", "_x24_")
      next if seen[t] || t == sym

      seen[t] = true
      if t.start_with?(".L")
        if floats.key?(t) then plan[:floats] << t
        elsif !own_labels.key?(t) then return [nil, "label #{t}"]
        end
      elsif data.key?(t)
        if t.match?(COPIED) || (own && t.start_with?(own) && !@stable[t])
          plan[:data][t] = data[t]
          work.concat(data[t].scan(TOKEN))
        elsif @stable[t]
          plan[:refs] << t
        else
          return [nil, "data #{t}"]
        end
      elsif functions.key?(t) || @restored.key?(t)
        plan[:calls] << t
        plan[:refs] << t
      elsif @stable[t] || @keys[t]
        # (a static or a function of the module that this assembly does not hold: of another part of a build in parts)
        plan[:refs] << t
      elsif tail_labels.key?(t) && !PathbAsmEntry::HELPERS.key?(t)
        return [nil, "helper #{t}"]
      end
    end
    [plan]
  end

  def read(key)
    body = PathbAsmEntry.body(@dir, key)
    body && PathbAsmEntry.parse(body)
  end
end

# Extend only the Ruby driver's top-level receiver. The standalone mrbbc
# build compiles that driver without loading this optional Ruby library.
module PathbIncrementalBuild
  def read_forms(text)
    return super unless text.start_with?("(ir-module ")

    @function_cache = PathbFunctionCache.new
    @function_cache.parse(text) { |input| super(input) }
  end

  def reform(form)
    # A cache hit has already passed through the SSA text reader.
    return [form] if head(form) == "ssa-function" && @function_cache&.hit?(form)

    super
  end

  # The assembly cache: what the restored functions refer to stays in the module (a static only they use would be
  # pruned, and the copy in the assembly would be missing).
  def live_names(forms, *rest)
    live = super
    cache = asm_cache
    return live unless cache&.restored?

    defs = {}
    forms.each { |f| defs[f[1].raw.delete('"')] = f if %w[function global data].include?(head(f)) && f[1].is_a?(Str) }
    work = cache.roots.select { |n| defs.key?(n) && !live.key?(n) }
    work.each { |n| live[n] = true }
    until work.empty?
      refs = {}
      collect_symbol_refs(defs[work.pop], refs)
      refs.each_key do |r|
        n = r.delete('"')
        next if live.key?(n) || !defs.key?(n)

        live[n] = true
        work << n
      end
    end
    live
  end

  # Opened once a build, at the first use. A build that cannot append the text (an option the cache is refused for)
  # stops if the translator restored anything: those functions are in no other place.
  def asm_cache
    return @asm_cache if @asm_cache_opened

    @asm_cache_opened = true
    return @asm_cache = nil if ENV["NFCXX_ASM_CACHE"].to_s.empty?

    begin
      @asm_cache = asm_cache_usable? ? PathbAsmCache.open : nil
    rescue Fail => e
      error_exit(e.message)
    end
    error_exit("the translator restored functions from the assembly cache, which this build cannot append") if !@asm_cache && asm_cache_restores?
    @asm_cache
  end

  def asm_cache_usable?
    RUBY_PLATFORM.include?("linux") && qbe_target == "amd64_sysv" && ENV["NFCXX_SSA_CHUNK_MB"].to_s.empty? &&
      ($qbe_flags.empty? || $qbe_flags == ["-V"]) &&
      !(Qbe.ubsan || Qbe.safe || Qbe.asan || Qbe.prof || Qbe.debug_lines || Qbe.aarch64 || Qbe.ptr32 || Qbe.darwin || Qbe.cxx || Qbe.pic)
  end

  def asm_cache_restores?
    File.foreach(File.join(ENV["NFCXX_ASM_CACHE"], "asm-keys")).any? { |l| l.start_with?("R ") }   # (functions and statics)
  rescue SystemCallError
    false
  end

  def marker_asm(il, target, qbe_asm)
    tail = super
    cache = asm_cache
    return tail unless cache

    @asm_cache = nil
    begin
      tail + cache.finish(qbe_asm, tail)
    rescue Fail => e
      error_exit(e.message)
    end
  end

  # (release cuts the converted entries of the array it is given: prepare's own, and the cache keeps the forms itself)
  def convert(forms, live, *rest)
    return super unless @function_cache

    super(@function_cache.prepare(forms, live), live, *rest)
  end

  def optimize_ssa_function(form)
    return super unless @function_cache
    return [form] if @function_cache.hit?(form)

    result = super
    @function_cache.store(form, result)
    result
  end
end

$ssa_form_hooks = true   # the converted functions are passed on as forms (scripts/pathb-ssa-build)
extend PathbIncrementalBuild
