# Local object cache for mrustc-monomir.sh. Cache the link inputs together,
# leaving the actual link (including the current crate objects) to the driver.
# OpenSSL can use hardware SHA acceleration for the compiler and crate files.
begin
  require "openssl"
  SHA256 = OpenSSL::Digest::SHA256
rescue LoadError
  require "digest"
  SHA256 = Digest::SHA256
end
require "fileutils"
require "tmpdir"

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
           "scripts/monomir-to-pathb.rb", "scripts/monomir-std.rb", "scripts/pathb-ssa-build"]
  files.concat(Dir["scripts/pathb-*.rb"])
  if self_contained?(src, args)
    files.concat([src, compiler])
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
  digest.hexdigest
end

action, cache, tmp, src, compiler, std, assembler, *args = ARGV
begin
  hash = key(tmp, src, compiler, std, assembler, args)
  exit unless hash
  if hash == "frontend"
    puts hash
    exit
  end
  entry = File.join(cache, "mrustc", hash)
  files = %w[prog.o crates]
  if action == "lookup"
    hit = File.directory?(entry) && files.all? { |f| File.size?(File.join(entry, f)) }
    if hit
      files.each { |f| FileUtils.cp(File.join(entry, f), tmp) }
    end
    puts(hit ? "hit" : hash)
    log = ENV["NFCXX_CACHE_LOG"]
    File.open(log, "a") { |f| f.puts "mrustc #{hit ? 'hit' : 'miss'} #{hash} #{src}" } if log && !log.empty?
  elsif action == hash
    # Recheck inputs after compilation and publish only a complete pair.
    parent = File.dirname(entry)
    FileUtils.mkdir_p(parent)
    staging = Dir.mktmpdir(".store-", parent)
    files.each { |f| FileUtils.cp(File.join(tmp, f), staging) }
    File.rename(staging, entry)
  end
rescue SystemCallError => e
  warn "mrustc-cache: #{e.message}" unless e.is_a?(Errno::ENOTEMPTY) || e.is_a?(Errno::EEXIST)
ensure
  FileUtils.rm_rf(staging) if staging && File.directory?(staging)
end
