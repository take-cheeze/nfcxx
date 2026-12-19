# Local object cache for mrustc-monomir.sh. Cache the link inputs together,
# leaving the actual link (including the current crate objects) to the driver.
require "digest"

FILES = %w[prog.o crates].freeze

def mir_entry(cache, tmp)
  context = File.read(File.join(tmp, "mir-context"))
  mir = Digest::SHA256.file(File.join(tmp, "prog.mir")).hexdigest
  File.join(cache, "mrustc", "mir", context, mir)
end

def restore(entry, tmp)
  return false unless FILES.all? { |name| File.size?(File.join(entry, name)) }

  FILES.each { |name| IO.copy_stream(File.join(entry, name), File.join(tmp, name)) }
  true
end

# On an edit, only hash the small MIR dump. The initial lookup already
# fingerprinted the toolchain. The normal store rechecks it before publishing.
def probe(cache, tmp)
  restore(mir_entry(cache, tmp), tmp)
rescue SystemCallError
  false
end

# Keep one-shot probes small.
exit probe(*ARGV.drop(1)) if ARGV.first == "probe"

# OpenSSL can use hardware SHA acceleration for the compiler and crate files.
begin
  # Load just the native digest bindings on the lookup path.
  require "openssl.so"
  require "openssl/digest"
  SHA256 = OpenSSL::Digest::SHA256
rescue LoadError
  SHA256 = Digest::SHA256
end

def self_contained?(src, args)
  # mrustc's depfile does not list include! inputs. Restrict the fast path to
  # self-contained sources and options that cannot request extra outputs.
  return if File.binread(src).match?(/\b(?:mod|include(?:_str|_bytes)?|env|option_env|macro_rules|extern\s+crate)\b/)
  flags = args.dup
  until flags.empty?
    case flags.shift
    when "-O" then next
    when "--edition", "--cfg" then return if flags.shift.nil?
    else return
    end
  end

  true
end

def key(tmp, src, compiler, std, assembler, args)
  return unless %w[MRUSTC_NFCC_KEEP MONOMIR_MIR_PATH PATHB_SSA_KEEP_QBE PATHB_SSA_TIMES
                   PATHB_SSA_REFORM_CHECK].all? { |var| ENV[var].to_s.empty? }
  qbe = ENV.fetch("NFCXX_QBE", "build/qbe/qbe")
  return unless File.executable?(qbe)
  env = ENV.select { |k, _| k.start_with?("MRUSTC_", "PATHB_", "RUBY", "NFCXX_SSA_") }
  digest = SHA256.new
  digest << Marshal.dump([RUBY_DESCRIPTION, Dir.pwd, args, env.sort])
  files = [assembler, qbe, __FILE__, "scripts/mrustc-monomir.sh",
           "scripts/monomir-to-pathb.rb", "scripts/monomir-scalarize.rb", "scripts/monomir-loops.rb", "scripts/monomir-inline.rb", "scripts/monomir-drops.rb",
           "scripts/monomir-alloc.rb", "scripts/monomir-offset.rb",
           "scripts/monomir-vector.rb", "scripts/monomir-copies.rb", "scripts/monomir-loads.rb", "scripts/monomir-bytes.rb",
           "scripts/monomir-std.rb", "scripts/monomir-function-cache.rb", "scripts/pathb-ssa-build"]
  files << ENV["MRUSTC_PARTIAL_LD"] if ENV["MRUSTC_PARTIAL_LD"]
  files.concat(Dir["scripts/pathb-*.rb"])
  standalone = self_contained?(src, args)
  if standalone
    files << compiler
    # The .rlib files may be empty markers. The serialized types and MIR are
    # separate files, and a new crate can change name resolution.
    files.concat(Dir.glob("*.rlib{,.hir,.mir}", base: std).map { |f| File.join(std, f) })
  else
    # Let mrustc resolve modules, includes, macros and --extern first. The
    # resulting MIR and any crate layout dumps are the backend's inputs.
    mir = File.join(tmp, "prog.mir")
    return "frontend" unless File.file?(mir)
    digest << SHA256.file(mir).digest
    files.concat(File.binread(mir).scan(/^crate "(.*)";$/).flatten.select { |f| File.file?(f) })
  end
  files.each { |f| digest << f << "\0" << SHA256.file(f).digest }
  if standalone
    # A second key replaces only the source contents with the exact MIR.
    # Keep the path, toolchain, options and library metadata in both keys.
    digest << src << "\0"
    File.write(File.join(tmp, "mir-context"), digest.hexdigest)
    digest << SHA256.file(src).digest
  end
  digest.hexdigest
end

def publish(entry, from, link: false)
  parent = File.dirname(entry)
  FileUtils.mkdir_p(parent)
  staging = Dir.mktmpdir(".store-", parent)
  FILES.each do |name|
    src = File.join(from, name)
    link ? File.link(src, File.join(staging, name)) : FileUtils.cp(src, staging)
  end
  File.rename(staging, entry)
rescue Errno::ENOTEMPTY, Errno::EEXIST
  # Another compiler published the same immutable entry.
ensure
  FileUtils.rm_rf(staging) if staging && File.directory?(staging)
end

def request(action, cache, tmp, src = nil, compiler = nil, std = nil, assembler = nil, *args)
  return probe(cache, tmp) ? "hit" : "miss" if action == "probe"

  hash = key(tmp, src, compiler, std, assembler, args)
  return hash if !hash || hash == "frontend"

  entry = File.join(cache, "mrustc", hash)
  if action == "lookup"
    hit = restore(entry, tmp)
    log = ENV["NFCXX_CACHE_LOG"]
    if log && !log.empty?
      begin
        File.open(log, "a") { |f| f.puts "mrustc #{hit ? 'hit' : 'miss'} #{hash} #{src}" }
      rescue SystemCallError => e
        warn "mrustc-cache: #{e.message}"
      end
    end
    return hit ? "hit" : hash
  elsif action == hash
    require "fileutils"
    require "tmpdir"
    publish(entry, tmp)
    if File.file?(File.join(tmp, "mir-context"))
      mir = mir_entry(cache, tmp)
      publish(mir, entry, link: true) unless File.directory?(mir)
    end
  end
  nil
rescue SystemCallError => e
  warn "mrustc-cache: #{e.message}"
  nil
end

if ARGV == ["--session"]
  # The shell normalizes relative log paths and selects the assembler and
  # partial linker. All other settings are inherited from the same parent.
  $stdout.sync = true
  while (count = STDIN.gets("\0", chomp: true))
    log, assembler, linker, *args = Array.new(Integer(count) + 3) { STDIN.readline("\0", chomp: true) }
    ENV["NFCXX_CACHE_LOG"] = log
    ENV["MRUSTC_AS"] = assembler.empty? ? nil : assembler
    ENV["MRUSTC_PARTIAL_LD"] = linker.empty? ? nil : linker
    puts request(*args).to_s
  end
else
  result = request(*ARGV)
  puts result if result
end
