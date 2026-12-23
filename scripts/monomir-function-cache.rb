# Reuse Path B function text only after whole-module MIR rewrites. Never
# deserialize objects from disk. The cache contains checksummed IR text.
require "fileutils"
require "tempfile"

class MonomirFunctionCache
  def self.open(input, context, maps = nil)
    stamp = File.read(File.join(File.dirname(input), "mir-context"))
    version = Digest::SHA256.hexdigest(Marshal.dump([stamp, context,
      ENV["MRUSTC_MONOMIR_BSF"], ENV["MRUSTC_MONOMIR_VECTORIZE"]]))
    new(File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "lowered", version), maps)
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
      @prefix = Digest::SHA256.digest(Marshal.dump([$array_types.keys, $literal_names.values]))
    end
    key = if @maps
            Digest::SHA256.hexdigest(@prefix + Marshal.dump([fn, scoped_maps(fn)]))
          else
            Digest::SHA256.hexdigest(@prefix + Marshal.dump(fn))
          end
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

    Tempfile.create(".lowered", @dir) do |file|
      file.puts fingerprint(text)
      file.write(text)
      file.close
      File.rename(file.path, @path)
    end
  rescue SystemCallError
    nil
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
    (Digest::SHA256.new << File.basename(@path) << text).hexdigest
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
