# frozen_string_literal: true

require 'fileutils'
require 'open3'
require 'optparse'
require 'rbconfig'
require_relative 'formats'

module Bc2cppBackend
  class Error < StandardError; end

  ROOT = File.expand_path('../../..', __dir__).freeze
  C_EMITTER = File.join(ROOT, 'scripts/pathb-c-emit.rb').freeze
  CPP_INPUTS = Bc2cppFormats::CPP_INPUTS
  FORMATS = Bc2cppFormats::FORMATS
  LOWERERS = Bc2cppFormats::LOWERERS

  module_function

  def run(argv)
    options = {}
    mrbbc = {}
    exports = []
    natives = []
    parser = OptionParser.new do |opts|
      opts.banner = 'Usage: bc2cpp [options] file [file.rb ...]'
      opts.on('--input=FORMAT', FORMATS.keys, "Input format (#{FORMATS.keys.join(', ')}). Defaults to the filename extension.") do |value|
        set_once(options, :input, value, '--input')
      end
      opts.on('--emit=FORMAT', %w[ir c], 'Output Path B IR (default) or C (mruby inputs).') do |value|
        set_once(options, :emit, value, '--emit/--mrbbc-emit')
      end
      opts.on('--mrbbc-value=SIZE', %w[8 4 16]) { |value| set_once(mrbbc, :value, value, '--mrbbc-value') }
      opts.on('--mrbbc-pointer=SIZE', %w[8 4]) { |value| set_once(mrbbc, :pointer, value, '--mrbbc-pointer') }
      opts.on('--mrbbc-emit=FORMAT', %w[ir c]) do |value|
        set_once(mrbbc, :emit, value, '--mrbbc-emit')
        set_once(options, :emit, value, '--emit/--mrbbc-emit')
      end
      opts.on('--mrbbc-export-i64=NAME') do |name|
        raise Error, '--mrbbc-export-i64 requires a plain method name' unless name.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
        raise Error, "duplicate i64 export: #{name}" if exports.include?(name)

        exports << name
      end
      opts.on('--mrbbc-native=NAME') do |name|
        raise Error, '--mrbbc-native requires a method name' if name.empty?

        natives << name
      end
      opts.on('--mrbbc-no-ic') { mrbbc[:no_ic] = true }
      opts.on('--mrbbc-shared-dispatch') { mrbbc[:shared_dispatch] = true }
      opts.on('--mrbbc-compact') { mrbbc[:compact] = '--compact' }
      opts.on('--mrbbc-no-compact') { mrbbc[:compact] = '--no-compact' }
      opts.on('-h', '--help') { puts opts; return 0 }
    end
    sources = parser.parse(argv).map { |path| path.start_with?('-') ? "./#{path}" : path }
    raise Error, parser.banner if sources.empty?

    input = options[:input] || FORMATS.key(File.extname(sources.first))
    raise Error, 'unknown input extension; use --input=FORMAT' unless input

    mruby = %w[ruby rite].include?(input)
    if !mruby && (!mrbbc.empty? || !exports.empty? || !natives.empty?)
      raise Error, 'mrbbc options require Ruby source or RITE bytecode'
    end
    raise Error, '--emit=c requires Ruby source or RITE bytecode' if options[:emit] == 'c' && !mruby

    if input != 'ruby' && sources.size != 1
      raise Error, "#{input} lowering requires exactly one bytecode file"
    end
    if input == 'ruby' && !options[:input] && sources.any? { |path| File.extname(path) != '.rb' }
      raise Error, 'all inputs must be Ruby source; use --input=ruby for other source extensions'
    end

    if mruby
      run_mrbbc(input, sources, options.fetch(:emit, 'ir'), mrbbc, exports, natives)
    else
      lowerer = LOWERERS.fetch(input)
      lower = ENV.fetch("BC2CPP_#{lowerer.upcase}", File.join(ROOT, 'build/slot-bytecode', lowerer))
      unless File.executable?(lower) && File.file?(lower)
        warn "bc2cpp: #{input} lowerer not executable: #{lower}; run scripts/setup-slot-bytecode.sh #{input}"
        return 1
      end

      lower_and_emit(lower, sources, options.fetch(:emit, 'ir'))
    end
  rescue Error, OptionParser::ParseError => e
    warn "bc2cpp: #{e.message}"
    2
  rescue SystemCallError => e
    warn "bc2cpp: #{e.message}"
    1
  end

  def set_once(options, key, value, flag)
    raise Error, "only one #{flag} is allowed" if options.key?(key)

    options[key] = value
  end

  def run_mrbbc(input, sources, emit, options, exports, cli_natives)
    unsupported = CPP_INPUTS.reject { |key| ENV[key].to_s.empty? }
    unsupported << 'BC2CPP_TYPE_CHECK_ONLY' if ENV['BC2CPP_TYPE_CHECK_ONLY'] == '1'
    unsupported << 'BC2CPP_SELF_REGISTERING' if ENV['BC2CPP_SELF_REGISTERING'] == '1'
    unless unsupported.empty?
      raise Error, "the mrbbc backend cannot honor C++ build inputs: #{unsupported.join(', ')}; pass the complete Ruby program as source files"
    end

    lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(ROOT, 'build/mrbbc/mrbbc_lower'))
    unless File.file?(lower) && File.executable?(lower)
      warn "bc2cpp: mrbbc lowerer not executable: #{lower}; run scripts/setup-mrbbc.sh or set BC2CPP_MRBBC_LOWER"
      return 1
    end

    bytecode = if input == 'ruby'
                 compile_ruby(sources)
               else
                 sources.first
               end

    # BC2CPP_MRBBC_NATIVE=name,name: methods a native mrbgem provides (the lowerer's --native-method)
    natives = (ENV.fetch('BC2CPP_MRBBC_NATIVE', '').split(',').reject(&:empty?) | cli_natives)
    lower_args = ["--value=#{options.fetch(:value, '8')}", '--sym-names']
    lower_args << "--pointer=#{options[:pointer]}" if options[:pointer]
    lower_args << '--no-ic' if options[:no_ic]
    # a counting runtime (RT_CFLAGS, mrbbc_build.rb: the verifier or MRBBC_RC) counts the register copies too
    rt_cflags = ENV.fetch('RT_CFLAGS', '')
    if rt_cflags.include?('MRBBC_RC_DEFERRED=1') then lower_args << '--rc-heap-counts'
    elsif rt_cflags.match?(/MRBBC_RC_VERIFY|MRBBC_RC=1/) then lower_args << '--rc-counts'
    end
    # a runtime with worker threads (RT_CFLAGS=-DMRBBC_THREADS=1, docs/notes/mrbbc-thread-ractor.md): its state is each thread's
    # own, and so are the cache cells of the lowered code's sites
    lower_args << '--thread-state' if rt_cflags.include?('MRBBC_THREADS=1')
    # a moving collector keeps no global that holds an object: no constant slots, no closed constants
    lower_args.push('--no-static-const', '--no-closed-consts') if rt_cflags.include?('MRBBC_GC_MMTK=1')
    # a runtime with source positions (RT_CFLAGS=-DMRBBC_SOURCE_POSITIONS=1) needs the lowering's: each frame keeps the file and
    # line of its last call and its method's name, for the backtrace of an uncaught error (docs/notes/mrbbc-pathb.md)
    lower_args << '--source-positions' if rt_cflags.match?(/MRBBC_SOURCE_POSITIONS=1/)
    lower_args << '--gc-split' if rt_cflags.include?('MRBBC_GC_SPLIT=1')
    lower_args << '--shared-dispatch' if options[:shared_dispatch]
    lower_args << options[:compact] if options[:compact]
    lower_args.concat(exports.map { |name| "--export-i64=#{name}" })
    lower_args.concat(natives.map { |name| "--native-method=#{name}" })
    # mrbgem layers (docs/notes/mrbbc-pathb.md): BC2CPP_MRBBC_GEMS=gem,gem the build's gems (set, even empty: only those and
    # their dependencies), BC2CPP_MRBBC_WITHOUT_GEMS=gem,gem the gems taken out (the lowerer's --gems and --without-gem)
    lower_args << "--gems=#{ENV['BC2CPP_MRBBC_GEMS']}" if ENV.key?('BC2CPP_MRBBC_GEMS')
    # BC2CPP_MRBBC_MODULE_NATIVES=FILE: module functions that C does (the lowerer's --module-natives)
    table = ENV['BC2CPP_MRBBC_MODULE_NATIVES'].to_s
    unless table.empty?
      lower_args << "--module-natives=#{table}"
      File.foreach(table) { |line| lower_args << "--native-method=#{line.split[1]}" unless line.start_with?('#') || line.strip.empty? }
    end
    # BC2CPP_MRBBC_NO_FLT_INLINE=1: the lowerer's --no-flt-inline
    lower_args << '--no-flt-inline' if ENV['BC2CPP_MRBBC_NO_FLT_INLINE'] == '1'
    # RT_CFLAGS=-DMRBBC_FLONUM=0 (a runtime with every Float an object) and BC2CPP_MRBBC_NO_FLONUM=1: the lowerer's --no-flonum
    lower_args << '--no-flonum' if rt_cflags.include?('-DMRBBC_FLONUM=0') || ENV['BC2CPP_MRBBC_NO_FLONUM'] == '1'
    # BC2CPP_MRBBC_NO_VER_KERNEL=1: the lowerer's --no-ver-kernel (no unboxed loop bodies)
    lower_args << '--no-ver-kernel' if ENV['BC2CPP_MRBBC_NO_VER_KERNEL'] == '1'
    # BC2CPP_MRBBC_NO_VER_HOIST=1: the lowerer's --no-ver-hoist (an unboxed loop body tests each index and sum where it is used)
    lower_args << '--no-ver-hoist' if ENV['BC2CPP_MRBBC_NO_VER_HOIST'] == '1'
    # BC2CPP_MRBBC_NO_ITER_RANGE_STEP=1: the lowerer's --no-iter-range-step (each's Range step is always the runtime's)
    lower_args << '--no-iter-range-step' if ENV['BC2CPP_MRBBC_NO_ITER_RANGE_STEP'] == '1'
    # BC2CPP_MRBBC_NO_ITER_RANGE_TEMP=1: the lowerer's --no-iter-range-temp (the Range of `(a..b).each { }` is always made)
    lower_args << '--no-iter-range-temp' if ENV['BC2CPP_MRBBC_NO_ITER_RANGE_TEMP'] == '1'
    # BC2CPP_MRBBC_NO_NUM_SHORT=1: the lowerer's --no-num-short (to_i and a two-item literal min/max always call the runtime)
    lower_args << '--no-num-short' if ENV['BC2CPP_MRBBC_NO_NUM_SHORT'] == '1'
    # BC2CPP_MRBBC_NO_FLT_ROUND=1: the lowerer's --no-flt-round (abs, ceil and floor of an unboxed Float box it and send)
    lower_args << '--no-flt-round' if ENV['BC2CPP_MRBBC_NO_FLT_ROUND'] == '1'
    # BC2CPP_MRBBC_NO_FLOW_CORE_RESULTS=1: the lowerer's --no-flow-core-results (no kinds for comparisons and core-only sends)
    lower_args << '--no-flow-core-results' if ENV['BC2CPP_MRBBC_NO_FLOW_CORE_RESULTS'] == '1'
    # BC2CPP_MRBBC_NO_FLOW_MAP_SITES=1: the lowerer's --no-flow-map-sites (no element kinds for a literal's map)
    lower_args << '--no-flow-map-sites' if ENV['BC2CPP_MRBBC_NO_FLOW_MAP_SITES'] == '1'
    # BC2CPP_MRBBC_NO_FLOW_ITER_PARAMS=1: the lowerer's --no-flow-iter-params (no kind for a counting block's parameter)
    lower_args << '--no-flow-iter-params' if ENV['BC2CPP_MRBBC_NO_FLOW_ITER_PARAMS'] == '1'
    # BC2CPP_MRBBC_NO_FLOW_INT_OPS=1: the lowerer's --no-flow-int-ops (no kinds for an Integer's bit operators and %)
    lower_args << '--no-flow-int-ops' if ENV['BC2CPP_MRBBC_NO_FLOW_INT_OPS'] == '1'
    # BC2CPP_MRBBC_NO_FLOW_NIL_ARITH=1: the lowerer's --no-flow-nil-arith (no kind for arithmetic on a maybe:Integer)
    lower_args << '--no-flow-nil-arith' if ENV['BC2CPP_MRBBC_NO_FLOW_NIL_ARITH'] == '1'
    # BC2CPP_MRBBC_CHECK_CORE_RESULTS=1: the lowerer's --check-core-results (a test build: assert the builtins' result kinds,
    # with a runtime built -DMRBBC_CHECK_RESULTS)
    lower_args << '--check-core-results' if ENV['BC2CPP_MRBBC_CHECK_CORE_RESULTS'] == '1'
    # BC2CPP_MRBBC_NO_STRUCT_FLOW=1: the lowerer's --no-struct-flow (the members of Struct classes have no kinds)
    lower_args << '--no-struct-flow' if ENV['BC2CPP_MRBBC_NO_STRUCT_FLOW'] == '1'
    # BC2CPP_MRBBC_NO_ROW_DISPATCH=1: the lowerer's --no-row-dispatch (a splat send of a table's row is not guarded direct calls)
    lower_args << '--no-row-dispatch' if ENV['BC2CPP_MRBBC_NO_ROW_DISPATCH'] == '1'
    # BC2CPP_MRBBC_NO_UNPACK_KINDS=1: the lowerer's --no-unpack-kinds (no kinds for what a multiple assignment reads)
    lower_args << '--no-unpack-kinds' if ENV['BC2CPP_MRBBC_NO_UNPACK_KINDS'] == '1'
    # BC2CPP_MRBBC_NO_UNPACK1_KINDS=1: the lowerer's --no-unpack1-kinds (no kind for unpack1 of a literal number format)
    lower_args << '--no-unpack1-kinds' if ENV['BC2CPP_MRBBC_NO_UNPACK1_KINDS'] == '1'
    # BC2CPP_MRBBC_NO_INT_ITER_DROP=1: the lowerer's --no-int-iter-drop (a times block's value is lost on an unknown receiver)
    lower_args << '--no-int-iter-drop' if ENV['BC2CPP_MRBBC_NO_INT_ITER_DROP'] == '1'
    # BC2CPP_MRBBC_NO_ARRAY_NEW=1: the lowerer's --no-array-new (no kind for what Array.new gives)
    lower_args << '--no-array-new' if ENV['BC2CPP_MRBBC_NO_ARRAY_NEW'] == '1'
    # BC2CPP_MRBBC_NO_INIT_FREE_BLOCKS=1: the lowerer's --no-init-free-blocks (a block or warn in initialize hands self on)
    lower_args << '--no-init-free-blocks' if ENV['BC2CPP_MRBBC_NO_INIT_FREE_BLOCKS'] == '1'
    # BC2CPP_MRBBC_NO_FE_LAST_WRITE=1: the lowerer's --no-fe-last-write (fast code logs an undo entry for every write)
    lower_args << '--no-fe-last-write' if ENV['BC2CPP_MRBBC_NO_FE_LAST_WRITE'] == '1'
    lower_args.concat(type_flow_args(ENV['BC2CPP_MRBBC_TYPE_FLOW_IN'].to_s, table, natives))
    lower_args.concat(ENV.fetch('BC2CPP_MRBBC_WITHOUT_GEMS', '').split(',').reject(&:empty?).map { |g| "--without-gem=#{g}" })
    # BC2CPP_MRBBC_UNUSED_GEMS=1: the gems the program cannot name are taken out too (the lowerer's --without-unused-gems)
    lower_args << '--without-unused-gems' if ENV['BC2CPP_MRBBC_UNUSED_GEMS'] == '1'
    # BC2CPP_MRBBC_NO_CONST_FINAL=1: the program may reassign and remove constants (the lowerer's --no-const-final)
    lower_args << '--no-const-final' if ENV['BC2CPP_MRBBC_NO_CONST_FINAL'] == '1'
    # BC2CPP_MRBBC_REFUSE_CORE_REDEF=1: a program that defines a core class's method again is refused, not lowered (the
    # lowerer's --refuse-core-redef)
    lower_args << '--refuse-core-redef' if ENV['BC2CPP_MRBBC_REFUSE_CORE_REDEF'] == '1'
    # BC2CPP_MRBBC_NO_CONST_NARROW=1: the lowerer's --no-const-narrow (one const_get, const_set or remove_const switches every
    # closed constant off)
    lower_args << '--no-const-narrow' if ENV['BC2CPP_MRBBC_NO_CONST_NARROW'] == '1'
    # BC2CPP_MRBBC_CLOSED_NATIVE=FILE: core constants, one per line, that the program reads once at its start (the lowerer's
    # --closed-native)
    core = ENV['BC2CPP_MRBBC_CLOSED_NATIVE'].to_s
    lower_args << "--closed-native=#{core}" unless core.empty? || rt_cflags.include?('MRBBC_GC_MMTK=1')
    lower_args.concat(attr_link_args(input == 'ruby' ? sources : []))
    lower_and_emit(lower, lower_args + [bytecode], emit)
  end

  # ATTR_LINK (docs/notes/mrbbc-pathb.md): the lowerer's --attr-link. BC2CPP_MRBBC_ATTR_LINK=FILE names the link; without it,
  # a program with model files (under an app/models directory) below a db/structure.sql or db/schema.rb gets the one
  # scripts/mrbbc-attr-link.rb writes from them. BC2CPP_MRBBC_NO_ATTR_LINK=1 turns both off.
  def attr_link_args(sources)
    return [] if ENV['BC2CPP_MRBBC_NO_ATTR_LINK'] == '1'

    given = ENV['BC2CPP_MRBBC_ATTR_LINK'].to_s
    return ["--attr-link=#{given}"] unless given.empty?
    return [] unless sources.any? { |path| path.include?('/app/models/') }

    dir = ENV['OUT_DIR'] || File.dirname(sources.first)
    FileUtils.mkdir_p(dir)
    list = File.join(dir, 'attr-link.sources')
    link = File.join(dir, 'attr.link')
    File.write(list, sources.map { |path| "#{File.expand_path(path)}\n" }.join)
    FileUtils.rm_f(link)
    # (without the caller's Bundler: the script needs only Ruby's own Prism)
    env = { 'RUBYOPT' => nil, 'BUNDLE_GEMFILE' => nil, 'RUBYLIB' => nil }
    errors, status = Open3.capture2e(env, RbConfig.ruby, File.join(ROOT, 'scripts/mrbbc-attr-link.rb'), "--sources=#{list}", '-o', link)
    raise Error, "scripts/mrbbc-attr-link.rb: #{errors}" unless status.success?

    File.file?(link) ? ["--attr-link=#{link}"] : []
  end

  # BC2CPP_MRBBC_TYPE_FLOW_IN=SCOPE: type flow for the classes under SCOPE (the lowerer's --type-flow-in). Natives turn it off
  # unless the lowerer is told all that they spell, which only a module-natives TABLE's contract gives: its C functions call
  # no method and touch no instance variable, so they spell their own names and modules alone. With any other native
  # (NATIVES) nothing is told, and the flow stays off.
  def type_flow_args(scope, table, natives)
    return [] if scope.empty?

    args = ["--type-flow-in=#{scope}"]
    return args if table.empty? || !natives.empty?

    rows = File.readlines(table).map(&:split).reject { |row| row.empty? || row[0].start_with?('#') }
    dir = ENV.fetch('OUT_DIR')
    FileUtils.mkdir_p(dir)
    { 'native-names' => rows.map { |row| row[1] }, 'native-owners' => rows.map { |row| row[0] } }.each do |option, words|
      path = File.join(dir, "#{option}.txt")
      File.write(path, words.uniq.map { |word| "#{word}\n" }.join)
      args << "--#{option}=#{path}"
    end
    args
  end

  def compile_ruby(sources)
    require_relative 'irep'
    symbol = ENV['OUT_SYMBOL'] || File.basename(sources.first, '.rb').gsub(/[^a-zA-Z0-9_]/, '_')
    out_dir = ENV['OUT_DIR'] || File.dirname(sources.first)
    FileUtils.mkdir_p(out_dir)
    # Use the mruby 4.1 emitter for CRuby-compatible implicit block parameters and interpolation.
    run_mrbc(sources, symbol, out_dir, mruby41: true)
    File.join(out_dir, "#{symbol}.mrb")
  end

  # Do not publish partial output when a producer or emitter refuses an input.
  def lower_and_emit(lower, args, emit)
    output, errors, status = Open3.capture3(lower, *args, binmode: true)
    $stderr.write(errors)
    return status.exitstatus || 128 + status.termsig unless status.success?

    if output.empty?
      warn "bc2cpp: #{File.basename(lower)} returned no IR"
      return 1
    end

    if emit == 'c'
      output, errors, status = Open3.capture3(RbConfig.ruby, C_EMITTER, stdin_data: output, binmode: true)
      $stderr.write(errors)
      return status.exitstatus || 128 + status.termsig unless status.success?
    end
    $stdout.write(output)
    0
  end
end
