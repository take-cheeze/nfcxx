# frozen_string_literal: true
# The mrbbc runtime (tests/mrbbc/runtime: mrbrt.c, mrbrt_uv.c, mrbrt_call.c) compiled once per compiler, flags and source,
# and kept as an object file that every later link with the same ones reuses. mrbrt.c is about 25,000 lines: at -O2 one
# compile takes longer than lowering, emitting and assembling a test program together, and the native tests link it
# hundreds of times with a handful of flag sets.
#
# The key is a digest of the compiler (its path and `--version`), the flags, the source's path and the contents of every
# .c, .h and .inc file of the runtime directory and every header of the flags' -I directories (Onigmo), so an edit to any of
# them compiles afresh. Objects go to build/mrbbc/rt-cache (MRBBC_RT_CACHE overrides). Parallel builds of one key wait on a
# lock file and compile it once; the object is written to a temporary name and renamed, so a reader never sees a partial one.
require 'digest'
require 'fileutils'
require 'open3'

module MrbbcRuntimeCache
  ROOT = File.expand_path('../../..', __dir__)
  RUNTIME = File.join(ROOT, 'tests/mrbbc/runtime')

  # A failed compile: the compiler's output is the message.
  class Error < StandardError; end

  def self.dir
    ENV.fetch('MRBBC_RT_CACHE', File.join(ROOT, 'build/mrbbc/rt-cache'))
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
    deps = Dir[File.join(RUNTIME, '*.{c,h,inc}')].sort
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
