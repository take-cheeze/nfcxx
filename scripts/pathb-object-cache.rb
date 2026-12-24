# Optional Rust driver preload. Keep data and local symbols in the main
# object. Exported functions that need only global names can stand alone.
require "digest"
require "fileutils"
require "tempfile"
require_relative "pathb-cg"

# The Rust driver fingerprints the source path, compiler, backend, flags and
# libraries in mir-context. A scalar leaf depends only on that context and
# its own MIR. Keep the alias only after verifying its emitted QBE references.
class RustLeafCache
  SCALAR = /(?:[iu](?:8|16|32|64|size)|bool|f32|f64)/
  WORD = /\A(?:#{SCALAR}|var\d+|arg\d+|let|ASSIGN|BINOP|UNIOP|CAST|as|RETURN|DIVERGE|CALL|goto|else|GOTO|IF|wrapping_(?:mul|add|sub))\z/

  def self.open(tmp) = new(tmp)

  def initialize(tmp)
    @tmp = tmp
    @keys = {}
    @dir = self.class.directory(tmp)
  end

  def self.directory(tmp)
    File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "leaves", File.read(File.join(tmp, "mir-context")))
  end

  def restore(name, header, body)
    return false if body.bytesize < 2048 || !name.match?(/\AZR\w+\z/)
    return false unless header.match?(/\A#{Regexp.escape(name)}\((?:#{SCALAR}(?:,\s*#{SCALAR})*)?\): #{SCALAR}\z/)
    # mrustc writes floats as hexadecimal significands with binary exponents.
    # Ignore just those literal tokens while checking identifiers. The key
    # still covers every bit of the unchanged MIR, including the exponent.
    tokens = body.gsub(/\b0x[0-9a-fA-F]+(?:\.[0-9a-fA-F]+)?p[+-]?\d+\b/, "0")
    return false unless tokens.scan(/[a-zA-Z_]\w*/).all? { |word| WORD.match?(word) }

    key = Digest::SHA256.hexdigest(header + "\n" + body)
    path = File.join(@dir, key)
    if File.size?(path)
      # The cache and the compiler's temporary directory may be on
      # different filesystems. Only expose a complete copy to the linker.
      staging = File.join(@tmp, "restore")
      FileUtils.cp(path, staging)
      File.rename(staging, File.join(@tmp, "leaf-#{key}.o"))
      return true
    end
    @keys[name] = key
    false
  rescue SystemCallError
    false
  end

  def finish
    File.write(File.join(@tmp, "leaves"), @keys.map { |name, key| "#{name} #{key}\n" }.join) unless @keys.empty?
  end
end

module PathbObjectCache
  # Spawning QBE and as for each tiny shim dominates cold builds.
  MIN_BYTES = 2048
  FUNCTION = /^export function [^\n]*?\$([^\s(]+)\([^\n]*\) \{\n.*?^\}\n?/m

  # Milliseconds spent in each part of a build, printed with the hit counts when
  # a cache log is set. The object route runs QBE and `as` once per split
  # function, so the counts alone do not show where its extra cold time goes.
  def self.timed(phase)
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    yield
  ensure
    (@timings ||= Hash.new(0.0))[phase] += Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
  end

  def self.timing_report
    return "" unless @timings

    @timings.map { |phase, seconds| " #{phase}=#{(seconds * 1000).round}" }.join
  end

  def assemble_split(il, file)
    return super unless RUBY_PLATFORM.include?("linux") && qbe_target == "amd64_sysv"
    return super unless ENV["NFCXX_SSA_CHUNK_MB"].to_s.empty? && ($qbe_flags - ["-V", "-N"]).empty?
    return super if il.match?(/^# pathb-(?!weak |asm check$)/)

    local = il.scan(/^(?:thread )?(?:function (?:\S+ )?|data )\$([^\s(=]+)/).flatten.to_h { |n| [n, true] }
    weak = il.scan(/^# pathb-weak (\S+)$/).flatten.to_h { |n| [n, true] }
    types = il.lines.grep(/^type /).join
    version = Digest::SHA256.new
    [__FILE__, *PathbCg.used, ENV.fetch("MRUSTC_AS")].each { |f| version << Digest::SHA256.file(f).digest }
    version << Marshal.dump($qbe_flags) << types
    dir = File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "objects", version.hexdigest)
    FileUtils.mkdir_p(dir)
    work = File.dirname(file)
    early = Dir.glob("leaf-*.o", base: work).size
    index = File.join(work, "leaves")
    leaves = File.file?(index) ? File.readlines(index).map(&:split).to_h : {}
    objects = {}
    hits = early
    rest = il.gsub(FUNCTION) do |body|
      name = Regexp.last_match(1)
      return super if objects.key?(name)
      next body if body.bytesize < MIN_BYTES
      next body if body.scan(PathbSsaSplit::SYM).any? { |sym,| local[sym] }

      marker = weak[name] ? ".weak #{name}\n" : ""
      path = File.join(dir, Digest::SHA256.hexdigest(marker + body) + ".o")
      if File.size?(path)
        hits += 1
      else
        # If the function needs module context, keep it in the normal unit.
        next body unless compile_object(path, types + body, marker)
      end
      if leaves[name] && weak[name] && body.scan(PathbSsaSplit::SYM).flatten.drop(1).all? { |s| s == "pathb_check" }
        dest = RustLeafCache.directory(work)
        FileUtils.mkdir_p(dest)
        begin
          File.link(path, File.join(dest, leaves[name]))
        rescue Errno::EEXIST
          # Concurrent publication.
        end
      end
      objects[name] = path
      ""
    end
    return super if objects.empty? && early.zero?

    rest = rest.gsub(/^# pathb-weak (\S+)$/) { |line| objects.key?(Regexp.last_match(1)) ? "" : line }
    asm, err, full = PathbObjectCache.timed(:codegen) { super(rest, file) }
    return super unless asm

    # Publish the object directory only after every part is available. The driver
    # combines the objects with ld -r before caching or linking the program.
    output = File.join(File.dirname(file), "parts")
    tmp = Dir.mktmpdir("parts-", File.dirname(file))
    objects.each_value.with_index { |path, i| FileUtils.cp(path, File.join(tmp, format("%08d.o", i))) }
    log = ENV["NFCXX_CACHE_LOG"]
    File.open(log, "a") { |f| f.puts "mrustc-objects hits=#{hits} misses=#{objects.size + early - hits} early=#{early}#{PathbObjectCache.timing_report}" } if log && !log.empty?
    File.rename(tmp, output) unless objects.empty?
    [asm, err, full]
  rescue SystemCallError
    super
  end

  def compile_object(path, il, marker)
    asm, = PathbObjectCache.timed(:split_codegen) { assemble(il) }
    return false unless asm

    # When this leaf is reused before MIR translation, the module may no
    # longer emit the weak checked-arithmetic helper it needs.
    if il.include?("$pathb_check(")
      asm += asm_helper("check", qbe_target).join("\n") + "\n"
    end
    Tempfile.create(".object", File.dirname(path)) do |tmp|
      tmp.close
      _, diagnostic, status = PathbObjectCache.timed(:as) do
        Open3.capture3(ENV.fetch("MRUSTC_AS"), "-o", tmp.path, "-", stdin_data: (asm + marker).gsub("_x24_", "$"))
      end
      return false unless status.success? && diagnostic.empty?

      File.rename(tmp.path, path)
    end
    true
  end
end

extend PathbObjectCache
