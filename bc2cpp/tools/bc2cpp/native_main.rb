# frozen_string_literal: true

# Native mrbbc-compiled entry point for bc2cpp (bc2cpp/tools/bc2cpp/native_build.rb).
# Compiles Ruby sources in-process via the native mrbc_rb + Prism frontend, then lowers
# RITE or slot bytecode through mrbbc_lower / slot lowerers and Open3.capture3.

module Bc2cppNative
  CPP_INPUTS = Bc2cppFormats::CPP_INPUTS
  FORMATS = Bc2cppFormats::FORMATS
  LOWERERS = Bc2cppFormats::LOWERERS
  BANNER = 'Usage: bc2cpp [options] file [file.rb ...]'

  def self.set_once(options, key, value, flag)
    raise "only one #{flag} is allowed" if options.key?(key)

    options[key] = value
  end

  def self.usage
    puts BANNER
    puts "  --input=FORMAT          Input format (#{FORMATS.keys.join(', ')}). Defaults to the filename extension."
    puts '  --emit=FORMAT           Output Path B IR (default) or C (mruby inputs).'
    puts '  --mrbbc-value=SIZE      Value layout size: 8, 4, or 16.'
    puts '  --mrbbc-pointer=SIZE    Pointer size: 8 or 4.'
    puts '  --mrbbc-emit=FORMAT     ir or c.'
    puts '  --mrbbc-export-i64=NAME Export plain method as i64.'
    puts '  --mrbbc-native=NAME     Declare a native method name.'
    puts '  --mrbbc-no-ic           Disable inline caches.'
    puts '  --mrbbc-shared-dispatch Use shared dispatch.'
    puts '  --mrbbc-[no-]compact    Smaller, slower code (default: only for a very large program).'
    puts '  -h, --help              Show this help.'
  end

  def self.parse_args(argv)
    options = {}
    mrbbc = {}
    exports = []
    natives = []
    sources = []
    i = 0
    take_val = lambda do |flag, inline|
      return inline unless inline.nil?

      i += 1
      raise "missing argument: #{flag}" if i >= argv.size

      argv[i]
    end

    while i < argv.size
      arg = argv[i]
      if arg == '--'
        i += 1
        while i < argv.size
          p = argv[i]
          sources << (p.start_with?('-') ? "./#{p}" : p)
          i += 1
        end
        break
      elsif arg == '-h' || arg == '--help'
        usage
        return [nil, nil, nil, nil, 0]
      elsif arg == '--mrbbc-no-ic'
        mrbbc[:no_ic] = true
      elsif arg == '--mrbbc-shared-dispatch'
        mrbbc[:shared_dispatch] = true
      elsif arg == '--mrbbc-compact'
        mrbbc[:compact] = '--compact'
      elsif arg == '--mrbbc-no-compact'
        mrbbc[:compact] = '--no-compact'
      elsif arg.start_with?('--input=') || arg == '--input'
        v = take_val.call('--input', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise "invalid argument: --input=#{v}" unless FORMATS.key?(v)

        set_once(options, :input, v, '--input')
      elsif arg.start_with?('--emit=') || arg == '--emit'
        v = take_val.call('--emit', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise "invalid argument: --emit=#{v}" unless %w[ir c].include?(v)

        set_once(options, :emit, v, '--emit/--mrbbc-emit')
      elsif arg.start_with?('--mrbbc-value=') || arg == '--mrbbc-value'
        v = take_val.call('--mrbbc-value', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise "invalid argument: --mrbbc-value=#{v}" unless %w[8 4 16].include?(v)

        set_once(mrbbc, :value, v, '--mrbbc-value')
      elsif arg.start_with?('--mrbbc-pointer=') || arg == '--mrbbc-pointer'
        v = take_val.call('--mrbbc-pointer', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise "invalid argument: --mrbbc-pointer=#{v}" unless %w[8 4].include?(v)

        set_once(mrbbc, :pointer, v, '--mrbbc-pointer')
      elsif arg.start_with?('--mrbbc-emit=') || arg == '--mrbbc-emit'
        v = take_val.call('--mrbbc-emit', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise "invalid argument: --mrbbc-emit=#{v}" unless %w[ir c].include?(v)

        set_once(mrbbc, :emit, v, '--mrbbc-emit')
        set_once(options, :emit, v, '--emit/--mrbbc-emit')
      elsif arg.start_with?('--mrbbc-export-i64=') || arg == '--mrbbc-export-i64'
        name = take_val.call('--mrbbc-export-i64', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise '--mrbbc-export-i64 requires a plain method name' unless name.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
        raise "duplicate i64 export: #{name}" if exports.include?(name)

        exports << name
      elsif arg.start_with?('--mrbbc-native=') || arg == '--mrbbc-native'
        name = take_val.call('--mrbbc-native', arg.include?('=') ? arg.split('=', 2)[1] : nil)
        raise '--mrbbc-native requires a method name' if name.empty?

        natives << name
      elsif arg.start_with?('-')
        raise "invalid option: #{arg}"
      else
        sources << arg
      end
      i += 1
    end

    [options, mrbbc, exports, natives, sources]
  end

  def self.ext_format(path)
    ext = File.extname(path)
    FORMATS.each do |k, v|
      return k if v == ext
    end
    nil
  end

  def self.sanitize_symbol(name)
    out = +''
    name.each_byte do |b|
      ok = (b >= 48 && b <= 57) || (b >= 65 && b <= 90) || (b >= 97 && b <= 122) || b == 95
      out << (ok ? b.chr : '_')
    end
    out
  end

  def self.compile_ruby(sources)
    symbol = ENV['OUT_SYMBOL']
    if symbol.nil? || symbol.empty?
      symbol = sanitize_symbol(File.basename(sources.first, '.rb'))
    end
    out_dir = ENV['OUT_DIR']
    out_dir = File.dirname(sources.first) if out_dir.nil? || out_dir.empty?
    FileUtils.mkdir_p(out_dir)
    mrb_path = File.join(out_dir, "#{symbol}.mrb")
    rc = MrbcRb::Cli.run(['--mruby41', '-o', mrb_path, *sources])
    raise 'mrbc_rb compilation failed' unless rc == 0

    mrb_path
  end

  def self.lower_and_emit(root, lower, args, emit)
    output, errors, status = Open3.capture3(lower, *args, binmode: true)
    $stderr.write(errors)
    return status.exitstatus || 1 unless status.success?

    if output.empty?
      $stderr.puts "bc2cpp: #{File.basename(lower)} returned no IR"
      return 1
    end

    if emit == 'c'
      ruby_cmd = ENV['RUBY']
      ruby_cmd = 'ruby' if ruby_cmd.nil? || ruby_cmd.empty?
      c_emitter = File.join(root, 'scripts/pathb-c-emit.rb')
      output, errors, status = Open3.capture3(ruby_cmd, c_emitter, stdin_data: output, binmode: true)
      $stderr.write(errors)
      return status.exitstatus || 1 unless status.success?
    end
    $stdout.write(output)
    0
  end

  # ATTR_LINK, as backend.rb's attr_link_args
  def self.attr_link_args(root, sources)
    return [] if ENV['BC2CPP_MRBBC_NO_ATTR_LINK'] == '1'

    given = ENV['BC2CPP_MRBBC_ATTR_LINK'].to_s
    return ["--attr-link=#{given}"] unless given.empty?
    return [] unless sources.any? { |path| path.include?('/app/models/') }

    dir = ENV['OUT_DIR']
    dir = File.dirname(sources.first) if dir.nil? || dir.empty?
    FileUtils.mkdir_p(dir)
    list = File.join(dir, 'attr-link.sources')
    link = File.join(dir, 'attr.link')
    File.write(list, sources.map { |path| "#{File.expand_path(path)}\n" }.join)
    File.delete(link) if File.file?(link)
    ruby_cmd = ENV['RUBY']
    ruby_cmd = 'ruby' if ruby_cmd.nil? || ruby_cmd.empty?
    _out, errors, status = Open3.capture3(ruby_cmd, File.join(root, 'scripts/mrbbc-attr-link.rb'), "--sources=#{list}", '-o', link)
    raise "scripts/mrbbc-attr-link.rb: #{errors}" unless status.success?

    File.file?(link) ? ["--attr-link=#{link}"] : []
  end

  def self.run_mrbbc(root, input, sources, emit, options, exports, cli_natives)
    unsupported = CPP_INPUTS.reject { |key| ENV[key].to_s.empty? }
    unsupported << 'BC2CPP_TYPE_CHECK_ONLY' if ENV['BC2CPP_TYPE_CHECK_ONLY'] == '1'
    unsupported << 'BC2CPP_SELF_REGISTERING' if ENV['BC2CPP_SELF_REGISTERING'] == '1'
    unless unsupported.empty?
      raise "the mrbbc backend cannot honor C++ build inputs: #{unsupported.join(', ')}; pass the complete Ruby program as source files"
    end

    lower = ENV['BC2CPP_MRBBC_LOWER']
    lower = File.join(root, 'build/mrbbc/mrbbc_lower') if lower.nil? || lower.empty?
    unless File.file?(lower) && File.executable?(lower)
      $stderr.puts "bc2cpp: mrbbc lowerer not executable: #{lower}; run scripts/setup-mrbbc.sh or set BC2CPP_MRBBC_LOWER"
      return 1
    end

    bytecode = input == 'ruby' ? compile_ruby(sources) : sources.first
    natives = ENV.fetch('BC2CPP_MRBBC_NATIVE', '').split(',').reject(&:empty?) | cli_natives
    lower_args = ["--value=#{options.fetch(:value, '8')}", '--sym-names']
    lower_args << "--pointer=#{options[:pointer]}" if options[:pointer]
    lower_args << '--no-ic' if options[:no_ic]
    lower_args << '--rc-counts' if ENV.fetch('RT_CFLAGS', '').match?(/MRBBC_RC_VERIFY|MRBBC_RC=1/)
    lower_args << '--shared-dispatch' if options[:shared_dispatch]
    lower_args << options[:compact] if options[:compact]
    exports.each { |name| lower_args << "--export-i64=#{name}" }
    natives.each { |name| lower_args << "--native-method=#{name}" }
    lower_args << "--gems=#{ENV['BC2CPP_MRBBC_GEMS']}" if ENV.key?('BC2CPP_MRBBC_GEMS')
    ENV.fetch('BC2CPP_MRBBC_WITHOUT_GEMS', '').split(',').reject(&:empty?).each { |g| lower_args << "--without-gem=#{g}" }
    lower_args << '--without-unused-gems' if ENV['BC2CPP_MRBBC_UNUSED_GEMS'] == '1'
    # BC2CPP_MRBBC_NO_CONST_FINAL=1: the program may reassign and remove constants (the lowerer's --no-const-final)
    lower_args << '--no-const-final' if ENV['BC2CPP_MRBBC_NO_CONST_FINAL'] == '1'
    # BC2CPP_MRBBC_REFUSE_CORE_REDEF=1: a program that defines a core class's method again is refused, not lowered (the
    # lowerer's --refuse-core-redef)
    lower_args << '--refuse-core-redef' if ENV['BC2CPP_MRBBC_REFUSE_CORE_REDEF'] == '1'
    # BC2CPP_MRBBC_NO_CONST_NARROW=1: the lowerer's --no-const-narrow (one const_get, const_set or remove_const switches every
    # closed constant off)
    lower_args << '--no-const-narrow' if ENV['BC2CPP_MRBBC_NO_CONST_NARROW'] == '1'
    core = ENV['BC2CPP_MRBBC_CLOSED_NATIVE'].to_s
    lower_args << "--closed-native=#{core}" unless core.empty?
    attr_link_args(root, input == 'ruby' ? sources : []).each { |arg| lower_args << arg }
    lower_and_emit(root, lower, lower_args + [bytecode], emit)
  end

  def self.run(argv)
    root = ENV['BC2CPP_REPO_ROOT']
    root = BC2CPP_DEFAULT_ROOT if root.nil? || root.empty?
    options, mrbbc, exports, natives, sources = parse_args(argv)
    return 0 if options.nil?
    raise BANNER if sources.empty?

    input = options[:input] || ext_format(sources.first)
    raise 'unknown input extension; use --input=FORMAT' unless input

    mruby = %w[ruby rite].include?(input)
    if !mruby && (!mrbbc.empty? || !exports.empty? || !natives.empty?)
      raise 'mrbbc options require Ruby source or RITE bytecode'
    end
    raise '--emit=c requires Ruby source or RITE bytecode' if options[:emit] == 'c' && !mruby
    raise "#{input} lowering requires exactly one bytecode file" if input != 'ruby' && sources.size != 1
    if input == 'ruby' && !options[:input] && sources.any? { |path| File.extname(path) != '.rb' }
      raise 'all inputs must be Ruby source; use --input=ruby for other source extensions'
    end

    if mruby
      run_mrbbc(root, input, sources, options.fetch(:emit, 'ir'), mrbbc, exports, natives)
    else
      lowerer = LOWERERS.fetch(input)
      lower = ENV["BC2CPP_#{lowerer.upcase}"]
      lower = File.join(root, 'build/slot-bytecode', lowerer) if lower.nil? || lower.empty?
      unless File.executable?(lower) && File.file?(lower)
        $stderr.puts "bc2cpp: #{input} lowerer not executable: #{lower}; run scripts/setup-slot-bytecode.sh #{input}"
        return 1
      end
      lower_and_emit(root, lower, sources, options.fetch(:emit, 'ir'))
    end
  rescue RuntimeError => e
    $stderr.puts "bc2cpp: #{e.message}"
    2
  rescue SystemCallError => e
    $stderr.puts "bc2cpp: #{e.message}"
    1
  end
end

Bc2cppNative.run(ARGV)
