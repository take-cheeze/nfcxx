#!/usr/bin/env ruby
# frozen_string_literal: true
# The native extensions of a closed program, through the CRuby layer (tests/mrbbc/runtime/cruby_compat): the real C
# extensions of date, bigdecimal, digest, etc, zlib and strscan, compiled unmodified against the layer's headers and linked
# into the lowered program. A closed program's source list (scripts/mrbbc-gem-sources.rb) leaves a `.so` out; the extension
# is then loaded by the program's own `require`: the runtime's require hook (tests/mrbbc/runtime/cruby_compat/driver.c,
# CX_FEATURES) runs the extension's Init_ function once, as CRuby's loader does, and the Ruby part of the gem (lib/date.rb,
# lib/bigdecimal.rb ...), which the source list keeps, is compiled with the program.
#
#   ruby scripts/mrbbc-cx-ext.rb --list                      the extensions, with their gem, pin and features
#   ruby scripts/mrbbc-cx-ext.rb --provides FEATURE-OR-PATH  the extension that provides a native feature (exit 1: none)
#   ruby scripts/mrbbc-cx-ext.rb --status                     what the closed AR boot needs of each native extension
#   ruby scripts/mrbbc-cx-ext.rb --build date,etc PROGRAM.rb -o OUT [--keep DIR]
#
# --build lowers PROGRAM (with the extensions' Ruby parts and the dispatcher of their calls before it), compiles each extension's
# C sources with `-I cruby_compat` and links them with the runtime, the layer and the driver whose feature table names the
# extensions. The pins (gem, version, SHA-256, sources, flags) are tests/mrbbc/runtime/cruby_compat/test/gems.txt's rows; a gem
# is fetched from rubygems.org once (CRUBY_COMPAT_GEMS or build/cruby_compat/gems). Needs what tests/mrbbc/runtime/cruby_compat/test/run.sh
# needs (scripts/setup-mrbbc.sh and setup-qbe.sh done, a C compiler, the Onigmo library, curl for the gems).
require 'fileutils'
require 'open3'
require 'optparse'
require 'rbconfig'
require 'tmpdir'

module MrbbcCxExt
  ROOT = File.expand_path('..', __dir__)
  RT = File.join(ROOT, 'tests/mrbbc/runtime')
  CX = File.join(RT, 'cruby_compat')
  GEMS_TXT = File.join(CX, 'test/gems.txt')

  # NAME: the name of --build and --list. ROW: the gems.txt row that pins the extension (its sources, flags and link libraries).
  # FEATURES: the `require` names (without .so) that load an Init function: [feature, init]. INLINE: the gem's own Ruby files
  # (relative to its root) that go into the program in this order, whose requires of the features above load the extension.
  # NATIVES: names the lowering must take as dynamic sends (a gem's Ruby part calls them in a branch of another Ruby).
  Ext = Struct.new(:name, :row, :features, :inline, :natives, :note, keyword_init: true)

  EXTENSIONS = [
    Ext.new(name: 'date', row: 'date', features: [['date_core', 'date_core']], inline: ['lib/date.rb'], natives: [],
            note: 'date 3.6.0: Date and DateTime (the C core of date.rb)'),
    Ext.new(name: 'bigdecimal', row: 'bigdecimal_rb', features: [['bigdecimal', 'bigdecimal']],
            inline: ['lib/bigdecimal.rb', 'lib/bigdecimal/util.rb'], natives: %w[to_java move_point_right],
            note: 'bigdecimal 4.1.4 (the AR boot\'s gem): BigDecimal, bigdecimal/util (BigMath.log and exp need Math.lgamma: not in the runtime)'),
    Ext.new(name: 'digest', row: 'digest',
            features: [%w[digest digest], %w[digest/md5 md5], %w[digest/sha1 sha1], %w[digest/sha2 sha2], %w[digest/rmd160 rmd160]],
            inline: ['lib/digest/version.rb', 'ext/digest/lib/digest/loader.rb', 'lib/digest.rb',
                     'ext/digest/lib/digest/sha2/loader.rb', 'lib/digest/sha2.rb'],
            natives: %w[read], note: 'digest 3.2.1: Digest::MD5, SHA1, SHA256/384/512, RMD160 (its own implementations, no OpenSSL)'),
    Ext.new(name: 'etc', row: 'etc', features: [%w[etc etc]], inline: [], natives: [], note: 'etc 1.4.6: Etc.nprocessors, systmpdir, getpwuid ...'),
    Ext.new(name: 'zlib', row: 'zlib', features: [%w[zlib zlib]], inline: [], natives: [],
            note: 'zlib 3.2.1 against the system libz: crc32, adler32, Deflate, Inflate, gzip and gunzip of Strings'),
    Ext.new(name: 'strscan', row: 'strscan', features: [%w[strscan strscan]], inline: [], natives: [],
            note: 'strscan 3.1.8: StringScanner (tzinfo\'s POSIX time zone parser)')
  ].freeze

  # What a closed program's native feature is when no extension above provides it (the .so files of the AR boot, as
  # CRuby 3.3.6 loads them): the runtime has it, a Ruby fallback exists, or it is out of reach.
  OTHER = {
    'enumerator' => 'core: the runtime\'s Enumerator', 'fiber' => 'core: the runtime\'s Fiber', 'rational' => 'core: the runtime\'s Rational',
    'complex' => 'core: the runtime\'s Complex', 'enc/encdb' => 'core: encodings (UTF-8, ASCII-8BIT, US-ASCII)',
    'enc/trans/transdb' => 'core: no transcoding tables', 'monitor' => 'runtime builtin: Monitor, MonitorMixin',
    'pathname' => 'runtime builtin: Pathname', 'stringio' => 'runtime builtin: StringIO',
    'json/ext/parser' => 'runtime builtin: JSON (mruby-json)', 'json/ext/generator' => 'runtime builtin: JSON (mruby-json)',
    'cgi/escape' => 'not needed: cgi/util.rb has the Ruby escapeHTML (the layer\'s test cgi_escape runs the C one)',
    'erb/escape' => 'not needed: erb/util.rb has the Ruby html_escape (the layer\'s test erb_escape runs the C one)',
    'io/nonblock' => 'not provided: IO#nonblock= (openssl/ssl.rb requires it, which the boot never runs)',
    'socket' => 'not provided: Socket.gethostname, ipaddr\'s AF_INET constants (stub as constants, see the audit note)',
    'psych' => 'not provided: YAML (see the audit note: load-time calls are Psych.load_tags / add_builtin_type / dump_tags)',
    'openssl' => 'not provided: OpenSSL (see the audit note: load-time use is the constants of OpenSSL::Cipher::CipherError and Digest classes)'
  }.freeze

  Row = Struct.new(:test, :gem, :version, :sha, :dir, :init, :srcs, :flags)

  module_function

  def rows
    @rows ||= File.readlines(GEMS_TXT, chomp: true).filter_map do |line|
      next if line.strip.empty? || line.start_with?('#')

      t, g, v, s, d, i, src, *flags = line.split
      Row.new(t, g, v, s, d, i, src, flags)
    end
  end

  def row(name) = rows.find { |r| r.test == name } || raise("#{GEMS_TXT} has no row #{name}")
  def extension(name) = EXTENSIONS.find { |e| e.name == name } || raise("no extension #{name} (#{EXTENSIONS.map(&:name).join(', ')})")

  # The feature name of a native file or feature: `.../x86_64-linux/digest/md5.so` and `digest/md5` are digest/md5
  def feature_of(path_or_feature)
    base = path_or_feature.sub(/\.(so|bundle)\z/, '')
    known = EXTENSIONS.flat_map { |e| e.features.map(&:first) } + OTHER.keys
    known.sort_by { |k| -k.size }.find { |k| base == k || base.end_with?("/#{k}") }
  end

  # The extension that provides a native feature or path, or nil
  def provider(path_or_feature)
    f = feature_of(path_or_feature) or return nil
    EXTENSIONS.find { |e| e.features.any? { |ft, _| ft == f } }
  end

  # One line for the report of a left-out native file
  def describe(path_or_feature)
    if (e = provider(path_or_feature))
      "CRuby layer: #{e.name} (#{e.note}); mrbbc-cx-ext.rb --build #{e.name}"
    elsif (f = feature_of(path_or_feature)) && OTHER.key?(f)
      OTHER[f]
    else
      'no provider: the runtime has no builtin for it'
    end
  end

  def gems_dir = ENV.fetch('CRUBY_COMPAT_GEMS', File.join(ROOT, 'build/cruby_compat/gems'))

  def run!(*cmd, **opts)
    out, st = Open3.capture2e(*cmd.map(&:to_s), chdir: ROOT, **opts)
    raise "#{cmd.first(3).join(' ')} failed:\n#{out}" unless st.success?

    out
  end

  # the gem's directory: fetched once (SHA-256 checked) and unpacked
  def gem_dir(r)
    g = File.join(gems_dir, "#{r.gem}-#{r.version}")
    return g if File.directory?(File.join(g, r.dir.split('/').first))

    FileUtils.mkdir_p(gems_dir)
    file = "#{g}.gem"
    run!('curl', '-fsSL', '--retry', '3', '-o', file, "https://rubygems.org/downloads/#{r.gem}-#{r.version}.gem")
    sum = run!('sha256sum', file).split.first
    raise "#{file} does not match its pinned SHA-256 (#{r.sha})" unless sum == r.sha

    tmp = "#{g}.tmp"
    FileUtils.rm_rf(tmp)
    FileUtils.mkdir_p(tmp)
    run!('bash', '-c', 'tar -xOf "$1" data.tar.gz | tar -xz -C "$2"', '-', file, tmp)
    FileUtils.mv(tmp, g)
    g
  end

  def sources(r, gdir)
    ext = File.join(gdir, r.dir)
    r.srcs == '-' ? Dir[File.join(ext, '*.c')].sort : r.srcs.split(',').map { |s| File.join(ext, s) }
  end

  # `-lz` and `-Wl,` flags are link flags; the rest compile flags (a quoted string value is written \"..\" for mkmf)
  def split_flags(flags)
    flags.map { |f| f.gsub('\\"', '"') }.partition { |f| !f.start_with?('-l', '-Wl,') }
  end

  # Build PROGRAM with the named extensions into OUT. Returns OUT.
  def build(names, program, out, keep: nil)
    exts = names.map { |n| extension(n) }
    work = keep || Dir.mktmpdir('mrbbc-cx-ext')
    FileUtils.mkdir_p(work)
    onig = run!(File.join(RT, 'naraku.sh')).lines.map(&:chomp)
    onig_inc, onig_lib = onig[0], onig[1]
    cflags = %w[-DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1]
    ruby = [RbConfig.ruby]
    ruby = %w[bundle exec ruby] if ENV['RUBY_CMD'].nil? && File.exist?(File.join(ROOT, 'Gemfile'))
    ruby = ENV['RUBY_CMD'].split if ENV['RUBY_CMD']
    objs = []
    libs = []
    files = []
    cx_flags = []
    inline = []
    natives = []
    exts.each do |e|
      r = row(e.row)
      g = gem_dir(r)
      srcs = sources(r, g)
      files.concat(srcs)
      compile, link = split_flags(r.flags)
      libs.concat(link)
      cx_flags << [r, compile, g]
      natives.concat(e.natives)
      inline.concat(e.inline.map { |f| File.join(g, f) })
    end
    # extconf.h of each extension's flags (mkmf's create_header): the flags that are -DNAME[=VALUE]
    cx_flags.each do |_, compile, _|
      File.open(File.join(work, 'extconf.h'), 'a') do |h|
        compile.grep(/\A-D/).each do |f|
          d = f.delete_prefix('-D')
          n, v = d.split('=', 2)
          h.puts "#ifndef #{n}\n#define #{n} #{v || 1}\n#endif"
        end
      end
    end
    # runtime and layer objects
    run!('cc', '-std=gnu11', '-O1', '-w', *cflags, "-I#{onig_inc}", '-c', File.join(RT, 'mrbrt.c'), '-o', File.join(work, 'mrbrt.o'))
    run!('cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', *cflags, "-I#{CX}", "-I#{onig_inc}",
         '-c', File.join(CX, 'cruby_rt.c'), '-o', File.join(work, 'cruby_rt.o'))
    cx_flags.each do |r, compile, g|
      sources(r, g).each do |c|
        o = File.join(work, "#{File.basename(c, '.*')}.o")
        run!('cc', '-std=gnu11', '-O1', '-Werror=implicit-function-declaration', *cflags, *compile, "-I#{CX}", "-I#{onig_inc}",
             "-I#{File.join(g, r.dir)}", "-I#{work}", '-c', c, '-o', o)
        objs << o
      end
    end
    # the program: the dispatcher of the extensions' calls by name, the gems' Ruby parts, then PROGRAM
    mrbc = File.join(ROOT, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb')
    lower = File.join(ROOT, 'build/mrbbc/mrbbc_lower')
    send_rb = run!(*ruby, File.join(CX, 'gen_send.rb'), mrbc, lower, work, *files)
    all = send_rb + inline.map { |f| File.read(f) + "\n" }.join + File.read(program)
    prog = File.join(work, 'program.rb')
    File.write(prog, all)
    native_names = (run!(*ruby, File.join(CX, 'gen_names.rb'), *files).split + natives).uniq.join(',')
    env = { 'BC2CPP_MRBBC_NATIVE' => native_names, 'OUT_DIR' => work, 'OUT_SYMBOL' => 'app', 'MRBBC_CLOSED_REQUIRES' => '1' }  # (the gems' files are inlined: a require loads nothing)
    File.write(File.join(work, 'app.ir'), run_env(env, *ruby, File.join(ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), '--mrbbc-value=8', prog))
    File.write(File.join(work, 'app.ssa'), run!(*ruby, File.join(ROOT, 'scripts/pathb-qbe-emit.rb'), File.join(work, 'app.ir')))
    File.write(File.join(work, 'app.s'), run!(File.join(ROOT, 'build/qbe/qbe'), File.join(work, 'app.ssa')))
    run!('cc', '-c', '-x', 'assembler', File.join(work, 'app.s'), '-o', File.join(work, 'app.o'))
    # the driver: Init functions run at the program's own `require` of their feature (digest/md5 -> Init_md5)
    main = exts.flat_map { |e| e.features }.select { |f, i| f == i }.map { |_, i| "X(#{i})" }
    mapped = exts.flat_map { |e| e.features }.reject { |f, i| f == i }.map { |f, i| "XA(\"#{f}\", #{i})" }
    run!('cc', '-std=gnu11', '-O1', '-Wall', '-Werror', *cflags, '-DCX_INITS=', "-DCX_FEATURES=#{main.join(' ')}",
         "-DCX_FEATURE_MAP=#{mapped.join(' ')}", "-I#{CX}", '-c', File.join(CX, 'driver.c'), '-o', File.join(work, 'driver.o'))
    cxx = files.any? { |f| f.end_with?('.cc', '.cpp') } ? 'c++' : 'cc'
    run!(cxx, File.join(work, 'driver.o'), File.join(work, 'app.o'), *objs, File.join(work, 'cruby_rt.o'), File.join(work, 'mrbrt.o'),
         onig_lib, '-lm', *libs.uniq, '-o', out)
    out
  ensure
    FileUtils.rm_rf(work) if keep.nil? && work
  end

  # run! with an environment
  def run_env(env, *cmd)
    out, err, st = Open3.capture3(env, *cmd.map(&:to_s), chdir: ROOT)
    raise "#{cmd.first(3).join(' ')} failed:\n#{err}" unless st.success?

    out
  end

  # What the closed AR boot needs of each native extension, as a table
  def status
    EXTENSIONS.each { |e| puts format('%-11s %-13s %s', e.name, e.features.map(&:first).join(','), e.note) }
    OTHER.each { |f, why| puts format('%-11s %-13s %s', '-', f, why) }
  end
end

if $PROGRAM_NAME == __FILE__
  out = nil
  keep = nil
  mode = nil
  arg = nil
  parser = OptionParser.new do |o|
    o.banner = "usage: #{File.basename($PROGRAM_NAME)} --list | --status | --provides FEATURE | --build EXT,EXT PROGRAM.rb -o OUT"
    o.on('--list', 'the extensions the layer provides') { mode = :list }
    o.on('--status', 'every native feature of the AR boot and how a closed program gets it') { mode = :status }
    o.on('--provides FEATURE', 'the extension that provides a native feature or .so path') { |v| mode = :provides; arg = v }
    o.on('--build EXTS', 'lower PROGRAM with these extensions (comma separated) and link them') { |v| mode = :build; arg = v }
    o.on('-o', '--output FILE', 'the executable') { |v| out = File.expand_path(v) }
    o.on('--keep DIR', 'keep the work directory here') { |v| keep = File.expand_path(v) }
  end
  parser.parse!
  case mode
  when :list
    MrbbcCxExt::EXTENSIONS.each do |e|
      r = MrbbcCxExt.row(e.row)
      puts "#{e.name}\t#{r.gem} #{r.version}\t#{e.features.map(&:first).join(',')}\t#{e.note}"
    end
  when :status then MrbbcCxExt.status
  when :provides
    e = MrbbcCxExt.provider(arg)
    e ? puts(e.name) : exit(1)
  when :build
    abort(parser.to_s) unless ARGV.size == 1 && out
    MrbbcCxExt.build(arg.split(',').map(&:strip), File.expand_path(ARGV.first), out, keep: keep)
  else
    abort(parser.to_s)
  end
end
