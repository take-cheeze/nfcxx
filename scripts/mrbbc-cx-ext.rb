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
require 'etc'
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
  # FLAGS: compile flags besides the row's. LAYER: sources of the CRuby layer (cruby_compat) that stand for a part of the gem.
  Ext = Struct.new(:name, :row, :features, :inline, :natives, :note, :flags, :layer, keyword_init: true)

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
            note: 'strscan 3.1.8: StringScanner (tzinfo\'s POSIX time zone parser)'),
    Ext.new(name: 'psych', row: 'psych', features: [%w[psych psych]], inline: [], natives: [],
            note: 'psych 5.3.1 against the system libyaml: the C half (its Ruby half is the program\'s)'),
    Ext.new(name: 'json_parser', row: 'json_parser', features: [%w[json/ext/parser parser]], inline: [], natives: [],
            note: 'json: JSON::Ext::Parser (its Ruby half is the program\'s)'),
    Ext.new(name: 'json_generator', row: 'json_generator', features: [%w[json/ext/generator generator]], inline: [], natives: [],
            note: 'json: JSON::Ext::Generator'),
    Ext.new(name: 'cgi_escape', row: 'cgi_escape', features: [%w[cgi/escape escape]], inline: [], natives: [],
            note: 'cgi: CGI::Escape'),
    # (its Init_escape is cgi/escape's name too, so it is compiled under another)
    Ext.new(name: 'erb_escape', row: 'erb_escape', features: [%w[erb/escape erb_escape]], inline: [], natives: [],
            flags: %w[-DInit_escape=Init_erb_escape], note: 'erb 6.0.7: ERB::Escape.html_escape'),
    Ext.new(name: 'openssl', row: 'openssl', features: [%w[openssl openssl]], inline: [], natives: [],
            note: 'openssl 4.0.2 against the system libssl: the C half (its Ruby half is the program\'s)'),
    Ext.new(name: 'pg', row: 'pg', features: [['pg_ext', 'pg_ext'], ['4.0/pg_ext', 'pg_ext']], inline: [], natives: [],
            note: 'pg 1.7.0 against the system libpq: the C half'),
    Ext.new(name: 'msgpack', row: 'msgpack', features: [['msgpack_ext', 'msgpack'], ['msgpack/msgpack', 'msgpack']], inline: [],
            natives: [], note: 'msgpack: the C half'),
    Ext.new(name: 'oj', row: 'oj', features: [['oj/oj', 'oj']], inline: [], natives: [], note: 'oj: the C half'),
    Ext.new(name: 'cbor', row: 'cbor', features: [['cbor/cbor', 'cbor']], inline: [], natives: [], note: 'cbor: the C half'),
    Ext.new(name: 'fast_blank', row: 'fast_blank', features: [%w[fast_blank fast_blank]], inline: [], natives: [],
            note: 'fast_blank 1.0.1: String#blank?'),
    Ext.new(name: 'racc', row: 'racc', features: [['racc/cparse', 'cparse']], inline: [], natives: [], note: 'racc 1.8.1: racc/cparse'),
    Ext.new(name: 'rinku', row: 'rinku', features: [%w[rinku rinku]], inline: [], natives: [], note: 'rinku 2.0.6: Rinku.auto_link'),
    Ext.new(name: 'smarter_json', row: 'smarter_json', features: [['smarter_json/smarter_json', 'smarter_json']], inline: [],
            natives: [], note: 'smarter_json 1.2.6: the C half'),
    Ext.new(name: 'ed25519', row: 'ed25519', features: [%w[ed25519_ref10 ed25519_ref10]], inline: [], natives: [],
            note: 'ed25519 1.4.0: the ref10 implementation'),
    Ext.new(name: 'landlock', row: 'landlock', features: [['landlock/landlock', 'landlock']], inline: [], natives: [],
            note: 'landlock 0.6.0: the Linux sandbox calls'),
    Ext.new(name: 'ffi', row: 'ffi', features: [['ffi_c', 'ffi_c'], ['4.0/ffi_c', 'ffi_c']], inline: [],
            # (AbstractMemory's accessors, whose names its macros put together)
            natives: %w[int8 uint8 int16 uint16 int32 uint32 int64 uint64 long ulong char uchar short ushort int uint long_long ulong_long
                        float32 float64 float double pointer].flat_map { |type|
              %w[put get write read put_array_of get_array_of write_array_of read_array_of].map { |op| "#{op}_#{type}" }
            },
            note: 'ffi 1.17.4 against the system libffi: the C half'),
    Ext.new(name: 'nokogiri', row: 'nokogiri', features: [['nokogiri/nokogiri', 'nokogiri'], ['nokogiri/4.0/nokogiri', 'nokogiri']], inline: [],
            natives: [], note: 'nokogiri 1.19.7 against the system libxml2 and libxslt, with its Gumbo: the C half'),
    Ext.new(name: 'protobuf', row: 'protobuf', features: [['google/protobuf_c', 'protobuf_c'], ['google/4.0/protobuf_c', 'protobuf_c']],
            inline: [], natives: [], note: 'google-protobuf 4.36.2 with its upb: the C half'),
    Ext.new(name: 'mini_racer', row: 'mini_racer', inline: [], natives: [], layer: %w[mini_racer_loader.c],
            features: [%w[mini_racer_extension mini_racer_extension], %w[mini_racer_loader mini_racer_loader]],
            note: 'mini_racer 0.22.1 with V8 (the libv8-node gem beside it): the C half; the layer loads it')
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
    'io/nonblock' => 'not provided: IO#nonblock= (openssl/ssl.rb requires it, which the boot never runs)',
    'socket' => 'not provided: Socket.gethostname, ipaddr\'s AF_INET constants (stub as constants, see the audit note)'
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

  # The commands, one a processor at a time; the first failure (in their order) is raised once all have ended
  def run_all!(commands)
    queue = commands.each_with_index.to_a
    errors = []
    Array.new([Etc.nprocessors, queue.size].min) do
      Thread.new do
        while (cmd, i = queue.shift)
          begin
            run!(*cmd)
          rescue StandardError => e
            errors << [i, e]
          end
        end
      end
    end.each(&:join)
    raise errors.min_by(&:first).last unless errors.empty?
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

  # The copy of the gem installed under DIR (a bundle's gems directory), whatever its version: a program that has that
  # gem's Ruby files needs the C half of the same release. nil when DIR has none, or only a precompiled gem without all of its
  # sources (nokogiri's has no Gumbo): the pinned release is then used, which must be the same one.
  def installed_dir(r, dir)
    Dir[File.join(dir, "#{r.gem}-*")].sort.reverse.find do |g|
      next unless File.basename(g).match?(/\A#{Regexp.escape(r.gem)}-\d/)
      next true if File.directory?(File.join(g, r.dir)) && complete?(r, g)

      File.basename(g).start_with?("#{r.gem}-#{r.version}") || raise("#{g} lacks sources of its extension, and #{GEMS_TXT} pins #{r.version}")
      false
    end
  end

  # Whether a gem's directory has every source that its row names (a glob: at least one file)
  def complete?(r, gdir)
    ext = File.join(gdir, r.dir)
    r.srcs == '-' || r.srcs.split(',').all? { |s| Dir[File.join(ext, s)].any? }
  end

  def sources(r, gdir)
    ext = File.join(gdir, r.dir)
    (r.srcs == '-' ? ['*.c'] : r.srcs.split(',')).flat_map { |s| s.include?('*') ? Dir[File.join(ext, s)].sort : [File.join(ext, s)] }
  end

  # `-lz` and `-Wl,` flags are link flags; the rest compile flags (a quoted string value is written \"..\" for mkmf)
  def split_flags(flags)
    flags.map { |f| f.gsub('\\"', '"') }.partition { |f| !f.start_with?('-l', '-Wl,') }
  end

  Prepared = Struct.new(:exts, :send_rb, :natives, :objects, :driver, :runtime, :libs, :cxx, :gems, keyword_init: true)

  # What a program needs for the named extensions, built in WORK: the objects (the extensions', the CRuby layer's and the
  # driver), the dispatcher that goes before the program (send_rb), the native method names and the link libraries. INSTALLED:
  # a gems directory whose copies are used in place of the pinned ones.
  def prepare(names, work, installed: nil, opt: '-O1')
    exts = names.map { |n| extension(n) }
    FileUtils.mkdir_p(work)
    onig_inc = run!(File.join(RT, 'naraku.sh')).lines.first.chomp
    cflags = %w[-DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1]
    objs = []
    libs = []
    files = []
    natives = []
    gems = {}
    cruby_rt = File.join(work, 'cruby_rt.o')
    compiles = [['cc', '-std=gnu11', opt, '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', *cflags, "-I#{CX}",
                 "-I#{onig_inc}", '-c', File.join(CX, 'cruby_rt.c'), '-o', cruby_rt]]
    exts.each do |e|
      r = row(e.row)
      g = (installed && installed_dir(r, installed)) || gem_dir(r)
      gems[e.name] = g
      srcs = sources(r, g) + (e.layer || []).map { |f| File.join(CX, f) }
      files.concat(srcs)
      compile, link = split_flags(r.flags.map { |f| f.gsub('@GEM@', g) } + (e.flags || []))
      libs.concat(link)
      natives.concat(e.natives)
      # a directory of its own: extconf.h (mkmf's create_header, from the -DNAME[=VALUE] flags) and object names are per extension
      dir = File.join(work, e.name)
      FileUtils.mkdir_p(dir)
      File.write(File.join(dir, 'extconf.h'), compile.grep(/\A-D/).map do |f|
        n, v = f.delete_prefix('-D').split('=', 2)
        "#ifndef #{n}\n#define #{n} #{v || 1}\n#endif\n"
      end.join)
      srcs.each do |c|
        o = File.join(dir, "#{File.basename(c, '.*')}.o")
        compiles << ['cc', '-std=gnu11', opt, '-Werror=implicit-function-declaration', *cflags, *compile, "-I#{CX}", "-I#{onig_inc}",
                     "-I#{File.join(g, r.dir)}", "-I#{dir}", '-c', c, '-o', o]
        objs << o
      end
    end
    run_all!(compiles)
    mrbc = File.join(ROOT, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb')
    lower = File.join(ROOT, 'build/mrbbc/mrbbc_lower')
    send_rb = run!(*ruby_command, File.join(CX, 'gen_send.rb'), mrbc, lower, work, *files)
    native_names = (run!(*ruby_command, File.join(CX, 'gen_names.rb'), *files).split + natives).uniq
    # the driver: Init functions run at the program's own `require` of their feature (digest/md5 -> Init_md5)
    main = exts.flat_map { |e| e.features }.select { |f, i| f == i }.map { |_, i| "X(#{i})" }
    mapped = exts.flat_map { |e| e.features }.reject { |f, i| f == i }.map { |f, i| "XA(\"#{f}\", #{i})" }
    driver = File.join(work, 'driver.o')
    run!('cc', '-std=gnu11', opt, '-Wall', '-Werror', *cflags, '-DCX_INITS=', "-DCX_FEATURES=#{main.join(' ')}",
         "-DCX_FEATURE_MAP=#{mapped.join(' ')}", "-I#{CX}", '-c', File.join(CX, 'driver.c'), '-o', driver)
    cxx = files.any? { |f| f.end_with?('.cc', '.cpp') } ? 'c++' : 'cc'
    Prepared.new(exts: exts, send_rb: send_rb, natives: native_names, objects: objs, driver: driver, runtime: cruby_rt,
                 libs: libs.uniq, cxx: cxx, gems: gems)
  end

  # The closed world's prelude without the stand-ins of the linked extensions (`# STAND-IN openssl` to `# END STAND-IN`): the
  # extension defines the real classes, and a stand-in's superclass or its raising `new` would be in their way. The lines are
  # left empty, so the others keep their numbers.
  def prelude(names, text = File.read(File.join(RT, 'closed_world_prelude.rb')))
    out = nil
    text.lines.map do |line|
      out = names.include?(line[/\A# STAND-IN (\w+)/, 1]) if line.start_with?('# STAND-IN ')
      blank = out
      out = nil if line.start_with?('# END STAND-IN')
      blank ? "\n" : line
    end.join
  end

  def ruby_command
    return ENV['RUBY_CMD'].split if ENV['RUBY_CMD']

    File.exist?(File.join(ROOT, 'Gemfile')) ? %w[bundle exec ruby] : [RbConfig.ruby]
  end

  # Build PROGRAM with the named extensions into OUT. Returns OUT.
  def build(names, program, out, keep: nil)
    work = keep || Dir.mktmpdir('mrbbc-cx-ext')
    p = prepare(names, work)
    onig_inc, onig_lib = run!(File.join(RT, 'naraku.sh')).lines.map(&:chomp)
    cflags = %w[-DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1]
    ruby = ruby_command
    run!('cc', '-std=gnu11', '-O1', '-w', *cflags, "-I#{onig_inc}", '-c', File.join(RT, 'mrbrt.c'), '-o', File.join(work, 'mrbrt.o'))
    # the program: the dispatcher of the extensions' calls by name, the gems' Ruby parts, then PROGRAM
    inline = p.exts.flat_map { |e| e.inline.map { |f| File.join(p.gems[e.name], f) } }
    prog = File.join(work, 'program.rb')
    File.write(prog, p.send_rb + inline.map { |f| File.read(f) + "\n" }.join + File.read(program))
    env = { 'BC2CPP_MRBBC_NATIVE' => p.natives.join(','), 'OUT_DIR' => work, 'OUT_SYMBOL' => 'app', 'MRBBC_CLOSED_REQUIRES' => '1' }  # (the gems' files are inlined: a require loads nothing)
    File.write(File.join(work, 'app.ir'), run_env(env, *ruby, File.join(ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), '--mrbbc-value=8', prog))
    File.write(File.join(work, 'app.ssa'), run!(*ruby, File.join(ROOT, 'scripts/pathb-qbe-emit.rb'), File.join(work, 'app.ir')))
    File.write(File.join(work, 'app.s'), run!(File.join(ROOT, 'scripts/mrbbc-codegen'), File.join(work, 'app.ssa')))
    run!('cc', '-c', '-x', 'assembler', File.join(work, 'app.s'), '-o', File.join(work, 'app.o'))
    run!(p.cxx, p.driver, File.join(work, 'app.o'), *p.objects, p.runtime, File.join(work, 'mrbrt.o'), onig_lib, '-lm', *p.libs,
         '-o', out)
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
  installed = nil
  mode = nil
  arg = nil
  parser = OptionParser.new do |o|
    o.banner = "usage: #{File.basename($PROGRAM_NAME)} --list | --status | --provides FEATURE | --build EXT,EXT PROGRAM.rb -o OUT"
    o.on('--list', 'the extensions the layer provides') { mode = :list }
    o.on('--status', 'every native feature of the AR boot and how a closed program gets it') { mode = :status }
    o.on('--provides FEATURE', 'the extension that provides a native feature or .so path') { |v| mode = :provides; arg = v }
    o.on('--build EXTS', 'lower PROGRAM with these extensions (comma separated) and link them') { |v| mode = :build; arg = v }
    o.on('--prepare EXTS', 'build the objects, prelude.rb, send.rb and natives.txt of these extensions into -o DIR') { |v| mode = :prepare; arg = v }
    o.on('--gems DIR', 'with --prepare: use the gems installed in DIR (their own versions)') { |v| installed = File.expand_path(v) }
    o.on('-o', '--output FILE', 'the executable (--prepare: the directory)') { |v| out = File.expand_path(v) }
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
  when :prepare
    abort(parser.to_s) unless out
    p = MrbbcCxExt.prepare(arg.split(',').map(&:strip), out, installed: installed, opt: '-O2')
    File.write(File.join(out, 'send.rb'), p.send_rb)
    File.write(File.join(out, 'prelude.rb'), MrbbcCxExt.prelude(p.exts.map(&:name)))
    File.write(File.join(out, 'natives.txt'), p.natives.join("\n") + "\n")
    File.write(File.join(out, 'link.txt'), [p.driver, p.runtime, *p.objects, *p.libs].join("\n") + "\n")
  when :build
    abort(parser.to_s) unless ARGV.size == 1 && out
    MrbbcCxExt.build(arg.split(',').map(&:strip), File.expand_path(ARGV.first), out, keep: keep)
  else
    abort(parser.to_s)
  end
end
