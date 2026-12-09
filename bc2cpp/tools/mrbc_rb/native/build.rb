# frozen_string_literal: true
# Builds mrbc_rb as a native executable through mrbbc (docs/notes/mrbc-rb-native.md): mrbc_rb's Ruby files, the gem's
# pure-Ruby Prism (prism_ruby.rb trims it) and prism_shim.rb are one closed program that bc2cpp's mrbbc backend lowers to
# Path B IR, QBE turns into assembly, and the link adds the mrbbc runtime (with libuv, as the compiled helpers have),
# Prism's C parser (the installed gem's src/*.c, the Gemfile.lock pin) and prism_native.c, its two native methods.
#
#   bundle exec ruby bc2cpp/tools/mrbc_rb/native/build.rb [-o OUTPUT] [--keep DIR] [--main FILE]
#     OUTPUT defaults to build/mrbc-rb-native/mrbc_rb; --keep DIR keeps the intermediate files (IR, assembly) there; --main FILE
#     replaces main.rb, the program's last file (its value is the exit status).
#   Environment: QBE, BC2CPP_MRBBC_LOWER, CC, MRBBC_VALUE (8, 4 or 16) and RT_CFLAGS as for the compiled helpers
#   (bc2cpp/tools/script_world/mrbbc_build.rb); PRISM_CFLAGS adds flags to Prism's compile (default -O2).
#
# The build needs CRuby with the prism gem (bundle exec) and the tools of the compiled helpers (scripts/setup-qbe.sh,
# scripts/setup-mrbbc.sh, libuv's development files, a C compiler); the executable needs none of them.
require 'etc'
require 'fileutils'
require 'open3'
require 'optparse'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative '../../script_world/mrbbc_build'
require_relative 'prism_ruby'

module MrbcRbNative
  ROOT = ScriptWorldMrbbcBuild::ROOT
  HERE = __dir__
  MRBC_RB = File.expand_path('..', __dir__)
  # mrbc_rb's files in load order (bin/mrbc_rb's require_relative order), then the entry
  SOURCES = %w[rite_dump annotations mrbc_rb cdump file_syms codedump cli].map { |n| File.join(MRBC_RB, "#{n}.rb") }.freeze
  NATIVE_METHODS = %w[prism_serialize_parse prism_serialize_lex].freeze

  def self.gem_root = Gem.loaded_specs.fetch('prism').full_gem_path

  # the C sources of Prism's parser in the gem
  def self.prism_c_sources = Dir[File.join(gem_root, 'src', '**', '*.c')].sort

  # Rewrites of mrbc_rb's own text, each with the same result in CRuby, for what the mrbbc runtime refuses: [file, old, new].
  # The build fails when an old text is not in its file once (mrbc_rb changed: the rewrite needs a look).
  # * `when '0'..'7'` (read_escape_bytes): a Range of Strings (the runtime's Ranges have Integer or nil bounds)
  # * `slice[0, 60]` (Annotations.recv_kind's text): [start, length] of a String with non-ASCII bytes (the runtime's String
  #   positions are bytes, and it refuses the character positions CRuby has); the regexp counts characters
  SUBST = [
    ['mrbc_rb.rb', "      when '0'..'7'\n", "      when '0', '1', '2', '3', '4', '5', '6', '7'\n"],
    ['annotations.rb', 'recv.location.slice[0, 60]', 'recv.location.slice[/\A.{0,60}/m]']
  ].freeze

  # SOURCES with the rewritten files written into dir (the others as they are: file_syms.rb finds its presym files next
  # to itself)
  def self.mrbc_rb_sources(dir)
    FileUtils.mkdir_p(dir)
    SOURCES.map do |src|
      rules = SUBST.select { |file, _, _| file == File.basename(src) }
      next src if rules.empty?

      text = File.read(src, encoding: 'UTF-8')
      rules.each do |file, old, new|
        raise "#{file}: #{old.strip.inspect} is not in it once (update SUBST in #{__FILE__})" unless text.scan(old).size == 1

        text = text.sub(old) { new }
      end
      out = File.join(dir, File.basename(src))
      File.write(out, text)
      out
    end
  end

  # the program's Ruby files in load order, with the trimmed Prism files and the rewritten mrbc_rb files written into dir
  def self.ruby_sources(dir, main = File.join(HERE, 'main.rb'))
    MrbcRbNativePrism.write(File.join(dir, 'prism')) + %w[prism_shim.rb digest_sha256.rb].map { |f| File.join(HERE, f) } +
      mrbc_rb_sources(File.join(dir, 'mrbc_rb_src')) + [main]
  end

  # The assembly of the QBE IL file ssa, as several files: QBE keeps every function of a file in memory to the end, and the
  # program's IL (about 200 MB) needs more than a usual machine has as one file. The functions are split into parts of about
  # CHUNK bytes, each with the file's types, the data definitions go to a part of their own and are exported (a function
  # reads them from another part), and the parts run on QBE_JOBS processes (default: the processors).
  CHUNK = 24 << 20

  def self.qbe_chunks(qbe, ssa, work)
    types = []
    data = []
    chunks = [+'']
    func = nil
    File.foreach(ssa) do |line|
      if func
        func << line
        if line.start_with?('}')
          chunks << +'' if chunks.last.bytesize > CHUNK
          chunks.last << func
          func = nil
        end
      elsif line.start_with?('type ')
        types << line
      elsif line.start_with?('data ')
        data << "export #{line}"
      elsif line.start_with?('export data ')
        data << line
      elsif line.start_with?('function ', 'export function ')
        func = +line
      elsif !line.strip.empty? && !line.start_with?('#')
        raise "#{ssa}: unexpected top-level line: #{line[0, 80]}"
      end
    end
    raise "#{ssa}: unterminated function" if func

    parts = [data.join] + chunks.reject(&:empty?)
    inputs = parts.each_with_index.map do |text, i|
      path = File.join(work, "part#{i}.ssa")
      File.binwrite(path, types.join + text)
      path
    end
    jobs = Integer(ENV.fetch('QBE_JOBS', Etc.nprocessors.to_s))
    queue = Queue.new
    inputs.each { |path| queue << path }
    failed = []
    Array.new([jobs, inputs.size].min) do
      Thread.new do
        while (path = (queue.pop(true) rescue nil))
          out, err, status = Open3.capture3(qbe, '-o', path.sub(/\.ssa\z/, '.s'), path)
          $stderr.write(out, err)
          failed << path unless status.success?
        end
      end
    end.each(&:join)
    abort "build command failed: qbe #{failed.join(' ')}" unless failed.empty?
    inputs.map { |path| path.sub(/\.ssa\z/, '.s') }
  end

  def self.build(output:, keep: nil, main: nil)
    value = ENV.fetch('MRBBC_VALUE', '8')
    raise ArgumentError, 'MRBBC_VALUE must be 8, 4 or 16' unless %w[8 4 16].include?(value)
    qbe = ScriptWorldMrbbcBuild.qbe
    abort 'run scripts/setup-qbe.sh first (or set QBE)' unless File.executable?(qbe)
    lower = ScriptWorldMrbbcBuild.ensure_lower
    cap = ScriptWorldMrbbcBuild.method(:capture)
    uv = Shellwords.split(cap.call('pkg-config', '--cflags', '--libs', 'libuv'))
    onig_inc, onig_lib = cap.call(File.join(ROOT, 'tests/mrbbc/runtime/onigmo.sh')).lines.map(&:chomp)
    output = File.expand_path(output)
    FileUtils.mkdir_p(File.dirname(output))
    work = keep ? File.expand_path(keep) : Dir.mktmpdir('.mrbc-rb-native-', File.dirname(output))
    FileUtils.mkdir_p(work)
    begin
      sources = main ? ruby_sources(work, File.expand_path(main)) : ruby_sources(work)
      env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z)/).to_h { |key| [key, nil] }
      env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => work, 'OUT_DIR' => work, 'OUT_SYMBOL' => 'program',
                 'BC2CPP_MRBBC_LOWER' => lower)
      ir = File.join(work, 'program.ir')
      File.binwrite(ir, cap.call(env, RbConfig.ruby, File.join(ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), '--backend=mrbbc',
                                 "--mrbbc-value=#{value}", *NATIVE_METHODS.map { |m| "--mrbbc-native=#{m}" }, *sources))
      ssa = File.join(work, 'program.ssa')
      File.binwrite(ssa, cap.call(RbConfig.ruby, File.join(ROOT, 'scripts/pathb-qbe-emit.rb'), ir))
      asm = qbe_chunks(qbe, ssa, work)

      cc = ENV.fetch('CC', 'cc')
      runtime = File.join(ROOT, 'tests/mrbbc/runtime')
      cflags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{value}", '-DMRBBC_LIBUV=1', *Shellwords.split(ENV.fetch('RT_CFLAGS', '')),
                "-I#{onig_inc}", *uv.grep(/\A-I/)]
      prism_flags = ['-std=c99', *Shellwords.split(ENV.fetch('PRISM_CFLAGS', '-O2')), "-I#{File.join(gem_root, 'include')}"]
      objects = begin
        removed = MrbbcRuntimeCache.removed_gems(lower, ScriptWorldMrbbcBuild.gem_args)
        [*MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: removed), MrbbcRuntimeCache.object(cc, 'mrbrt_uv.c', cflags),
         *prism_c_sources.map { |src| MrbbcRuntimeCache.object(cc, src, prism_flags) },
         MrbbcRuntimeCache.object(cc, File.join(HERE, 'prism_native.c'), [*cflags, "-I#{runtime}", *prism_flags.drop(1)])]
      rescue MrbbcRuntimeCache::Error => e
        abort "build command failed: #{e.message}"
      end
      exe = File.join(work, File.basename(output))
      cap.call(cc, *cflags, "-I#{runtime}", "-I#{HERE}", *asm, *objects, File.join(HERE, 'native_main.c'), onig_lib, *uv, '-lm',
               '-o', exe)
      FileUtils.mv(exe, output)
    ensure
      FileUtils.rm_rf(work) unless keep
    end
    output
  end
end

if $PROGRAM_NAME == __FILE__
  output = File.join(MrbcRbNative::ROOT, 'build/mrbc-rb-native/mrbc_rb')
  keep = nil
  main = nil
  OptionParser.new do |o|
    o.banner = 'usage: build.rb [-o OUTPUT] [--keep DIR] [--main FILE]'
    o.on('-o OUTPUT') { |v| output = v }
    o.on('--keep DIR') { |v| keep = v }
    o.on('--main FILE') { |v| main = v }
  end.parse!
  puts MrbcRbNative.build(output: output, keep: keep, main: main)
end
