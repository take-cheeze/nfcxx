# Optional Rust driver preload. Keep data and local symbols in the main
# object. Exported functions that need only global names can stand alone.
require "digest"
require "fileutils"
require "tempfile"

module PathbObjectCache
  # Spawning QBE and as for each tiny shim dominates cold builds.
  MIN_BYTES = 2048
  FUNCTION = /^export function [^\n]*?\$([^\s(]+)\([^\n]*\) \{\n.*?^\}\n?/m

  def assemble_split(il, file)
    return super unless RUBY_PLATFORM.include?("linux") && qbe_target == "amd64_sysv"
    return super unless ENV["NFCXX_SSA_CHUNK_MB"].to_s.empty? && $qbe_flags.empty?
    return super if il.match?(/^# pathb-(?!weak |asm check$)/)

    local = il.scan(/^(?:thread )?(?:function (?:\S+ )?|data )\$([^\s(=]+)/).flatten.to_h { |n| [n, true] }
    weak = il.scan(/^# pathb-weak (\S+)$/).flatten.to_h { |n| [n, true] }
    types = il.lines.grep(/^type /).join
    version = Digest::SHA256.new
    [__FILE__, qbe_binary, ENV.fetch("MRUSTC_AS")].each { |f| version << Digest::SHA256.file(f).digest }
    version << types
    dir = File.join(ENV.fetch("NFCXX_CACHE"), "mrustc", "objects", version.hexdigest)
    FileUtils.mkdir_p(dir)
    objects = {}
    hits = 0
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
      objects[name] = path
      ""
    end
    return super if objects.empty?

    rest = rest.gsub(/^# pathb-weak (\S+)$/) { |line| objects.key?(Regexp.last_match(1)) ? "" : line }
    asm, err, full = super(rest, file)
    return super unless asm

    # Publish the object directory only after every part is available. The driver
    # combines the objects with ld -r before caching or linking the program.
    output = File.join(File.dirname(file), "parts")
    tmp = Dir.mktmpdir("parts-", File.dirname(file))
    objects.each_value.with_index { |path, i| FileUtils.cp(path, File.join(tmp, format("%08d.o", i))) }
    log = ENV["NFCXX_CACHE_LOG"]
    File.open(log, "a") { |f| f.puts "mrustc-objects hits=#{hits} misses=#{objects.size - hits}" } if log && !log.empty?
    File.rename(tmp, output)
    [asm, err, full]
  rescue SystemCallError
    super
  end

  def compile_object(path, il, marker)
    asm, = assemble(il)
    return false unless asm

    Tempfile.create(".object", File.dirname(path)) do |tmp|
      tmp.close
      _, diagnostic, status = Open3.capture3(ENV.fetch("MRUSTC_AS"), "-o", tmp.path, "-",
                                            stdin_data: (asm + marker).gsub("_x24_", "$"))
      return false unless status.success? && diagnostic.empty?

      File.rename(tmp.path, path)
    end
    true
  end
end

extend PathbObjectCache
