# frozen_string_literal: true
# The mrbbc runtime (tests/mrbbc/runtime: mrbrt.c, mrbrt_uv.c, mrbrt_call.c) compiled once per compiler, flags and source,
# and kept as an object file that every later link with the same ones reuses. mrbrt.c is about 25,000 lines: at -O2 one
# compile takes longer than lowering, emitting and assembling a test program together, and the native tests link it
# hundreds of times with a handful of flag sets.
#
# The key is a digest of the compiler (its path and `--version`), the flags, the source's path and the contents of the source,
# of the files it #includes with quotes (transitively) and of every header of the flags' -I directories (Onigmo), so an edit
# to any of them compiles afresh. With -DMRBBC_SEPARATE_GEMS=1 (runtime_objects) mrbrt.c does not include its gem parts
# (mrbrt_gem_*.c, each the builtins of one mrbgem): each is an object of its own, and an edit to one compiles only that one. Objects go to build/mrbbc/rt-cache (MRBBC_RT_CACHE overrides). Parallel builds of one key wait on a
# lock file and compile it once; the object is written to a temporary name and renamed, so a reader never sees a partial one.
require 'digest'
require 'fileutils'
require 'open3'

module MrbbcRuntimeCache
  ROOT = File.expand_path('../../..', __dir__)
  RUNTIME = File.join(ROOT, 'tests/mrbbc/runtime')

  # The host layer a hosted build links (mrbrt_uv.h), by MRBBC_HOST_BACKEND: libuv (when pkg-config finds it),
  # posix (the fallback when libuv is absent), or the path of a C file of the caller's own, which mrbrt_host_default.c completes.
  def self.host_backend
    env = ENV['MRBBC_HOST_BACKEND'].to_s
    return env unless env.empty?

    @default_host_backend ||= begin
      _, st = Open3.capture2e('pkg-config', '--exists', 'libuv')
      st.success? ? 'libuv' : 'posix'
    rescue SystemCallError
      'posix'
    end
  end

  def self.host_sources
    case host_backend
    when 'libuv' then [File.join(RUNTIME, 'mrbrt_uv.c')]
    when 'posix' then [File.join(RUNTIME, 'mrbrt_posix.c')]
    else [File.join(RUNTIME, 'mrbrt_host_default.c'), File.expand_path(host_backend)]
    end
  end

  # pkg-config's compiler and linker words for the host layer; run is the caller's command capture
  def self.host_libraries(run)
    host_backend == 'libuv' ? run.call('pkg-config', '--cflags', '--libs', 'libuv').split : []
  end

  def self.host_objects(cc, flags)
    host_sources.map { |source| object(cc, source, [*flags, "-I#{RUNTIME}"]) }
  end

  # A failed compile: the compiler's output is the message.
  class Error < StandardError; end

  # Profile-guided optimisation of the runtime (gcc), by BC2CPP_MRBBC_PGO: "generate:DIR" builds objects that write their
  # counts into DIR when the program exits, "use:DIR" builds from those counts. The objects are DIR/NAME.o, not the cache's:
  # gcc finds a count file by its object's name, so both builds name them alike. [mode, DIR], or nil when unset.
  def self.pgo
    spec = ENV['BC2CPP_MRBBC_PGO'].to_s
    return nil if spec.empty?

    mode, out = spec.split(':', 2)
    raise Error, "BC2CPP_MRBBC_PGO=#{spec}: give generate:DIR or use:DIR" unless %w[generate use].include?(mode) && out && !out.empty?

    [mode, File.expand_path(out)]
  end

  # The words the link of a program with such objects needs
  def self.pgo_link_flags = pgo&.first == 'generate' ? ['-fprofile-generate'] : []

  def self.pgo_object(cc, source, flags)
    mode, out = pgo
    FileUtils.mkdir_p(out)
    name = File.basename(source, '.*')
    object = File.join(out, "#{name}.o")
    raise Error, "BC2CPP_MRBBC_PGO: no profile of #{name} in #{out}" if mode == 'use' && !File.exist?(File.join(out, "#{name}.gcda"))

    # (partial training: what the training run did not reach is optimised as without a profile, not for size)
    extra = mode == 'generate' ? ['-fprofile-generate'] : ['-fprofile-use', '-fprofile-partial-training']
    output, status = Open3.capture2e(cc, *flags, *extra, '-c', source, '-o', object)
    raise Error, "#{cc} #{File.basename(source)}: #{output}" unless status.success?

    object
  end

  def self.dir
    ENV.fetch('MRBBC_RT_CACHE', File.join(ROOT, 'build/mrbbc/rt-cache'))
  end

  # The gem parts of the runtime (mrbrt_gem_*.c), by the mrbgem whose builtins each has (docs/notes/mrbbc-pathb.md, "mrbgem
  # layers"): the file of mruby-NAME is mrbrt_gem_NAME.c with the dashes as underscores, so a new part needs no entry here.
  # The rest of the runtime has weak stand-ins for their functions, so a build may leave one out.
  GEM_PARTS = Dir[File.join(RUNTIME, 'mrbrt_gem_*.c')].sort.to_h do |path|
    name = File.basename(path, '.c')
    ["mruby-#{name.delete_prefix('mrbrt_gem_').tr('_', '-')}", File.basename(path)]
  end.freeze
  SEPARATE = '-DMRBBC_SEPARATE_GEMS=1'

  # The objects of mrbrt.c and its gem parts compiled apart (-DMRBBC_SEPARATE_GEMS=1 is added to flags), without the parts
  # of the gems in removed (full names, as removed_gems gives them).
  def self.runtime_objects(cc, flags, removed: [])
    flags = [*flags, SEPARATE]
    parts = GEM_PARTS.reject { |gem, _| removed.include?(gem) }.values
    ['mrbrt.c', *parts].map { |source| object(cc, source, flags) }
  end

  # The gems a build of mrbbc_lower (lower) with args leaves out: the "-name" lines of its --list-gems.
  def self.removed_gems(lower, args)
    out, err, status = Open3.capture3(lower, *args, '--list-gems')
    raise Error, "#{lower} --list-gems: #{err}" unless status.success?

    out.lines.map(&:chomp).select { |line| line.start_with?('-') }.map { |line| line[1..] }
  end

  # The files source #includes with quotes, and theirs (the gem parts not when they are separate), with source.
  def self.includes(source, separate, seen = [])
    return seen if seen.include?(source) || !File.file?(source)

    seen << source
    File.read(source).scan(/^\s*#\s*include\s+"([^"]+)"/).flatten.each do |name|
      next if separate && name.start_with?('mrbrt_gem_')

      includes(File.expand_path(name, File.dirname(source)), separate, seen)
    end
    seen
  end

  def self.compiler_id(cc)
    @compiler_ids ||= {}
    @compiler_ids[cc] ||= begin
      out, status = Open3.capture2e(cc, '--version')
      status.success? ? out : ''
    rescue SystemCallError
      ''
    end
  end

  # The object of source (a path, or a name in tests/mrbbc/runtime) compiled by cc with flags (`-c` and `-o` are added).
  # Raises Error with the compiler's output when the compile fails.
  def self.object(cc, source, flags)
    source = File.expand_path(source, RUNTIME)
    return pgo_object(cc, source, flags) if pgo && source.start_with?("#{RUNTIME}/") && source.end_with?('.c')

    deps = includes(source, flags.include?(SEPARATE))
    deps += flags.grep(/\A-I./).flat_map { |flag| Dir[File.join(flag[2..], '*.h')].sort }
    digest = Digest::SHA256.new
    [cc, compiler_id(cc), source, *flags].each { |part| digest << part << "\0" }
    deps.each { |file| digest << file << "\0" << File.binread(file) << "\0" }
    out = File.join(dir, "#{File.basename(source, '.*')}-#{digest.hexdigest[0, 32]}.o")
    return out if File.exist?(out)

    FileUtils.mkdir_p(dir)
    File.open("#{out}.lock", File::RDWR | File::CREAT, 0o644) do |lock|
      lock.flock(File::LOCK_EX)
      unless File.exist?(out)
        tmp = "#{out}.#{Process.pid}.tmp"
        output, status = Open3.capture2e(cc, *flags, '-c', source, '-o', tmp)
        unless status.success?
          FileUtils.rm_f(tmp)
          raise Error, "#{cc} #{File.basename(source)}: #{output}"
        end
        File.rename(tmp, out)
      end
    end
    out
  end
end
