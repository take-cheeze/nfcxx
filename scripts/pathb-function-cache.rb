# Loaded by the Rust driver with ruby -r on object misses. Conversion and
# e-graph optimization are function-local. Keep module-dependent pruning,
# ABI layout, globals and QBE emission in the normal build on every edit.
require "digest"
require "fileutils"
require "tempfile"

class PathbFunctionCache
  def prepare(forms, live)
    version = Digest::SHA256.new
    version << RUBY_DESCRIPTION << sx(forms.first)
    %w[pathb-ssa-build pathb-ssa.rb pathb-egraph.rb pathb-ssa-qbe.rb pathb-nothrow.rb pathb-function-cache.rb].each do |name|
      version << Digest::SHA256.file(File.join(__dir__, name)).digest
    end
    dir = File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "ssa", version.hexdigest)
    FileUtils.mkdir_p(dir)
    @paths = {}
    @hits = {}
    input = forms.map do |form|
      next form unless head(form) == "function"
      name = form[1].raw
      next form if live && !live.key?(name.delete('"'))

      path = File.join(dir, Digest::SHA256.hexdigest(sx(form)))
      @paths[name] = path
      cached = read(path, name)
      next form unless cached

      @hits[name] = true
      cached
    end
    log = ENV["NFCXX_CACHE_LOG"]
    if log && !log.empty?
      File.open(log, "a") { |f| f.puts "mrustc-ssa hits=#{@hits.size} misses=#{@paths.size - @hits.size}" }
    end
    input
  rescue SystemCallError
    @paths = @hits = {}
    forms
  end

  def read(path, name)
    checksum, text = File.read(path).split("\n", 2)
    return unless text && checksum == Digest::SHA256.hexdigest(text)

    forms = read_forms(text)
    fn = forms.first
    fn if forms.size == 1 && head(fn) == "ssa-function" && fn[1].raw == name
  rescue SystemCallError, Fail
    nil
  end

  def hit?(form)
    @hits[form[1].raw]
  end

  def store(form, result)
    path = @paths[form[1].raw]
    return unless path && result.size == 1

    text = sx(result.first)
    Tempfile.create(".ssa", File.dirname(path)) do |file|
      file.puts Digest::SHA256.hexdigest(text)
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
  def convert(forms, live, file)
    @function_cache = PathbFunctionCache.new
    super(@function_cache.prepare(forms, live), live, file)
  end

  def optimize_ssa_function(form)
    return [form] if @function_cache.hit?(form)

    result = super
    @function_cache.store(form, result)
    result
  end
end

extend PathbIncrementalBuild
