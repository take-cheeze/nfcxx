# Local object cache for mrustc-monomir.sh. Cache the link inputs together,
# leaving the actual link (including the current crate objects) to the driver.
require "digest"
require_relative "pathb-cg"

FILES = %w[prog.o crates].freeze

def mir_entry(cache, tmp)
  context = File.read(File.join(tmp, "mir-context"))
  # (a one-shot probe has Ruby's own only, which takes 5 ms for a small program's dump; the other gives the same in 1)
  mir = (defined?(SHA256) ? SHA256 : Digest::SHA256).file(File.join(tmp, "prog.mir")).hexdigest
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

# The digest of each input file, kept with the file's identity (device, inode, size and both change times) in
# <cache>/mrustc/file-digests: the compiler and the library's metadata are megabytes that every lookup, probe and store
# read and hashed again. A file whose times are within two seconds of now is hashed each time and not recorded, since
# a second write in the same clock tick would leave the identity as it was (git's racy timestamp rule).
class FileDigests
  RACY_NS = 2_000_000_000

  def initialize(cache)
    @path = File.join(cache, "mrustc", "file-digests")
    @known = begin
      table = Marshal.load(File.binread(@path))
      table.is_a?(Hash) ? table : {}
    rescue SystemCallError, ArgumentError, TypeError, EOFError
      {}
    end
    @added = false
    @now = Process.clock_gettime(Process::CLOCK_REALTIME, :nanosecond)
  end

  def digest(file)
    st = File.stat(file)
    mtime = st.mtime.to_i * 1_000_000_000 + st.mtime.nsec
    ctime = st.ctime.to_i * 1_000_000_000 + st.ctime.nsec
    id = [st.dev, st.ino, st.size, mtime, ctime]
    name = File.expand_path(file)
    entry = @known[name]
    return entry[1] if entry.is_a?(Array) && entry[0] == id && entry[1].is_a?(String) && entry[1].bytesize == 32

    sum = SHA256.file(file).digest
    if [mtime, ctime].max + RACY_NS < @now
      @known[name] = [id, sum]
      @added = true
    end
    sum
  end

  def save
    return unless @added

    require "fileutils"
    FileUtils.mkdir_p(File.dirname(@path))
    tmp = "#{@path}.#{Process.pid}.tmp"
    File.binwrite(tmp, Marshal.dump(@known))
    File.rename(tmp, @path)
  rescue SystemCallError
    File.unlink(tmp) if tmp && File.exist?(tmp)
  end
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

def key(tmp, src, compiler, std, assembler, args, cache = nil)
  return unless %w[MRUSTC_NFCC_KEEP MONOMIR_MIR_PATH PATHB_SSA_KEEP_QBE PATHB_SSA_TIMES
                   PATHB_SSA_REFORM_CHECK].all? { |var| ENV[var].to_s.empty? }
  generators = PathbCg.used
  return unless generators.all? { |file| File.executable?(file) }
  env = ENV.select { |k, _| k.start_with?("MRUSTC_", "PATHB_", "RUBY", "NFCXX_SSA_", "NFCXX_PATHB_C") }
  digest = SHA256.new
  digest << Marshal.dump([RUBY_DESCRIPTION, Dir.pwd, args, env.sort])
  files = [assembler, *generators, __FILE__, "scripts/mrustc-monomir.sh",
           "scripts/monomir-to-pathb.rb", "scripts/monomir-scalarize.rb", "scripts/monomir-loops.rb", "scripts/monomir-inline.rb", "scripts/monomir-drops.rb",
           "scripts/monomir-alloc.rb", "scripts/monomir-offset.rb",
           "scripts/monomir-vector.rb", "scripts/monomir-copies.rb", "scripts/monomir-loads.rb", "scripts/monomir-bytes.rb", "scripts/monomir-asm.rb",
           "scripts/monomir-std.rb", "scripts/monomir-iter.rb", "scripts/monomir-recursive.rb", "scripts/monomir-function-cache.rb", "scripts/monomir-parallel.rb", "scripts/monomir-preload.rb", "scripts/monomir-memo.rb", "scripts/mrustc-relink.rb", "scripts/mrustc-backend-session.rb", "scripts/pathb-ssa-build"]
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
  sums = cache && ENV["NFCXX_CACHE_NO_FILE_DIGESTS"].to_s.empty? ? FileDigests.new(cache) : nil
  contents = files.map { |f| [f, sums ? sums.digest(f) : SHA256.file(f).digest] }
  contents.each { |f, sum| digest << f << "\0" << sum }
  sums&.save
  if standalone
    # A second key replaces only the source contents with the exact MIR.
    # Keep the path, toolchain, options and library metadata in both keys.
    # The back end reads the MIR alone, so its keys (asm-context) are without the source's path, and programs share entries.
    # Nor is it told where the compiler and the library are (a session sets the variables, the plain driver has the
    # defaults): their contents are in the key.
    own = env.except("MRUSTC", "MRUSTC_STD")
    own["MRUSTC_TARGET_VER"] ||= "1.90"
    back = SHA256.new
    # (not Marshal's form, which has the strings' encodings: a literal's is another than the environment's)
    back << [RUBY_DESCRIPTION, Dir.pwd, args, own.sort].inspect
    contents.each { |f, sum| back << f << "\0" << sum }
    File.write(File.join(tmp, "asm-context"), back.hexdigest)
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

def link_key(hash, tmp, link_ld, link_cc)
  return if hash.to_s.empty? || link_cc.to_s.empty? || !File.file?(link_cc)

  crates_file = File.join(tmp, "crates")
  return unless File.file?(crates_file)

  crates = File.read(crates_file).lines.map(&:strip).reject(&:empty?)
  return if crates.empty?

  stamps = crates.map do |crate|
    return unless File.file?(crate)

    st = File.stat(crate)
    [crate.b, st.dev, st.ino, st.size, st.ctime.to_r]
  end
  cc_st = File.stat(link_cc)
  cc_stamp = [link_cc.b, cc_st.dev, cc_st.ino, cc_st.size, cc_st.ctime.to_r]
  SHA256.hexdigest(Marshal.dump([hash.b, link_ld.to_s.b, cc_stamp, stamps]))
end

def link_lookup(cache, hash, tmp, link_out, link_ld, link_cc)
  return false if link_out.to_s.empty? || link_cc.to_s.empty?

  lk = link_key(hash, tmp, link_ld, link_cc)
  return false unless lk

  entry = File.join(cache, "mrustc", "linked", lk)
  return false unless File.size?(entry)

  require "fileutils"
  require "tmpdir"
  dir = File.dirname(link_out)
  FileUtils.mkdir_p(dir)
  mode = File.stat(entry).mode & 0o777
  tmp_out = nil
  File.open(entry, "rb") do |src|
    Dir::Tmpname.create([File.basename(link_out), ".tmp"], dir) do |path|
      tmp_out = path
      File.open(tmp_out, "wb", mode) { |dst| IO.copy_stream(src, dst) }
    end
  end
  File.chmod(mode, tmp_out)
  FileUtils.rm_f(link_out)   # (ext4 writes a file out to the disk at once when a rename puts it in another's place)
  File.rename(tmp_out, link_out)
  true
rescue SystemCallError
  FileUtils.rm_f(tmp_out) if tmp_out
  false
end

# What tells whether an open file is still what it was: a write to it changes one of these. (Not its change time: a program
# that takes another's place unlinks this one, whose content stays.)
def content_stamp(io)
  st = io.stat
  [st.size, st.mtime.to_r]
end

# The linked program's entry. A helper of requests (@copies) copies the program after its answer, so that the build does not
# wait for it: from the file that is opened here, whatever then takes its name, and not when that file has changed.
def link_store(cache, hash, tmp, link_out, link_ld, link_cc)
  return if link_out.to_s.empty? || link_cc.to_s.empty? || !File.file?(link_out)

  lk = link_key(hash, tmp, link_ld, link_cc)
  return unless lk

  entry = File.join(cache, "mrustc", "linked", lk)
  return if File.size?(entry)

  unless File.directory?(File.dirname(entry))
    require "fileutils"
    FileUtils.mkdir_p(File.dirname(entry))
  end
  program = File.open(link_out, "rb")
  stamp = content_stamp(program)
  # A write in the clock tick of the linker's last one would leave the time as it is: the answer waits for the next tick.
  clock = defined?(Process::CLOCK_REALTIME_COARSE) ? Process::CLOCK_REALTIME_COARSE : Process::CLOCK_REALTIME
  20.times { Process.clock_gettime(clock, :nanosecond) > stamp[1] * 1_000_000_000 ? break : sleep(0.001) }
  copy = -> { link_copy(program, stamp, entry) }
  @copies ? @copies << copy : copy.call
end

def link_copy(program, stamp, entry)
  staged = File.join(File.dirname(entry), ".link-#{Process.pid}-#{File.basename(entry)}.tmp")
  mode = program.stat.mode & 0o777
  File.open(staged, File::WRONLY | File::CREAT | File::EXCL | File::BINARY, mode) do |to|
    IO.copy_stream(program, to)
    to.chmod(mode)
  end
  File.rename(staged, entry) if content_stamp(program) == stamp && File.size(staged) == stamp[0]
rescue SystemCallError => e
  warn "mrustc-cache: #{e.message}" unless @copies   # (the build has ended, and has its program)
ensure
  program.close
  File.unlink(staged) if File.exist?(staged)
end

def request(action, cache, tmp, src = nil, compiler = nil, std = nil, assembler = nil, *args)
  return probe(cache, tmp) ? "hit" : "miss" if action == "probe"
  # (`take FROM TO`: mv for the driver, which would start a process for it)
  return File.rename(cache, tmp) && nil if action == "take"

  if action == "link-store"
    hash = if compiler.nil? && std.nil? && assembler.nil? && args.empty?
             src
           else
             key(tmp, src, compiler, std, assembler, args, cache)
           end
    link_store(cache, hash, tmp, @link_out, @link_ld, @link_cc) if hash && hash != "frontend"
    return nil
  end

  hash = key(tmp, src, compiler, std, assembler, args, cache)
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
    return hash unless hit
    return "hit_linked" if link_lookup(cache, hash, tmp, @link_out, @link_ld, @link_cc)

    return "hit"
  elsif action == hash
    require "fileutils"
    require "tmpdir"
    publish(entry, tmp)
    if File.file?(File.join(tmp, "mir-context"))
      mir = mir_entry(cache, tmp)
      publish(mir, entry, link: true) unless File.directory?(mir)
    end
    link_store(cache, hash, tmp, @link_out, @link_ld, @link_cc)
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
  @copies = []
  while (count = STDIN.gets("\0", chomp: true))
    log, assembler, linker, link_out, link_ld, link_cc, *args = Array.new(Integer(count) + 6) { STDIN.readline("\0", chomp: true) }
    ENV["NFCXX_CACHE_LOG"] = log
    ENV["MRUSTC_AS"] = assembler.empty? ? nil : assembler
    ENV["MRUSTC_PARTIAL_LD"] = linker.empty? ? nil : linker
    @link_out = link_out.empty? ? nil : link_out
    @link_ld = link_ld
    @link_cc = link_cc.empty? ? nil : link_cc
    answer = request(*args).to_s
    # A build's own helper outlives it by the copy: whoever reads the build's error output does not wait for that.
    $stderr.reopen(File::NULL, "w") if @copies.any? && ENV["NFCXX_MRUSTC_CACHE_SESSION"].to_s.empty?
    puts answer
    @copies.shift.call until @copies.empty?
    # A build that missed stores its result: what that needs is loaded while the compiler runs.
    if args[0] == "lookup" && !answer.start_with?("hit")
      require "fileutils"
      require "tmpdir"
    end
  end
else
  @link_out = ENV["NFCXX_LINK_OUT"].to_s.empty? ? nil : ENV["NFCXX_LINK_OUT"]
  @link_ld = ENV["NFCXX_LD"].to_s
  @link_cc = ENV["NFCXX_LINK_CC"].to_s.empty? ? nil : ENV["NFCXX_LINK_CC"]
  result = request(*ARGV)
  puts result if result
end
