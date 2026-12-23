# Loaded by the Rust driver with ruby -r on object misses. Conversion and
# e-graph optimization are function-local. Keep module-dependent pruning,
# ABI layout, globals and module assembly in the normal build on every edit.
require "digest"
require "fileutils"
require "tempfile"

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
    reduced = text.gsub(FUNCTION) do |body|
      name = Regexp.last_match(1)
      path = File.join(dir, Digest::SHA256.hexdigest(body))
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
    return super if safe || asan || prof || debug_lines || aarch64 || ptr32 || darwin || cxx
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
    inputs = [@emission_version, module_has_data, got_extern, pic, no_pie, trap_checks, xadd, cmpxchg, jtab]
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

  def convert(forms, live, file)
    return super unless @function_cache

    super(@function_cache.prepare(forms, live), live, file)
  end

  def optimize_ssa_function(form)
    return super unless @function_cache
    return [form] if @function_cache.hit?(form)

    result = super
    @function_cache.store(form, result)
    result
  end
end

extend PathbIncrementalBuild
