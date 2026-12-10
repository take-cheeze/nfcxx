# frozen_string_literal: true

require 'fileutils'
require 'open3'
require_relative 'world_root'

# The C++ compiler and mrbbc consume the same RITE input, but own different runtimes and output formats.
module Bc2cppBackend
  class Error < StandardError; end
  CPP_INPUTS = %w[BC2CPP_BUILD_GEMS NATIVE_SRCS FOREIGN_RUBY_SRCS BC2CPP_LINKED_NATIVE_SRCS BC2CPP_LINKED_RUBY_SRCS
                  ONLY_OWNERS OTHER_OWNERS BC2CPP_TYPE_FACTS].freeze
  LOWER = File.expand_path('../build/mrbbc/mrbbc_lower', BC2CPP_TREE_ROOT).freeze
  C_EMITTER = File.expand_path('../scripts/pathb-c-emit.rb', BC2CPP_TREE_ROOT).freeze
  MRBBC_FLAGS = %w[--mrbbc-value --mrbbc-pointer --mrbbc-export-i64 --mrbbc-native --mrbbc-emit].freeze

  module_function

  def dispatch!(argv)
    exit run_mrbbc(argv) if take_argv!(argv) == 'mrbbc'
  rescue Error => e
    warn "bc2cpp: #{e.message}"
    exit 2
  end

  def take_argv!(argv)
    flags = argv.each_index.select { |i| argv[i] == '--backend' || argv[i].start_with?('--backend=') }
    raise Error, 'only one --backend is allowed' if flags.size > 1

    backend = 'cpp'
    unless flags.empty?
      index = flags.first
      flag = argv.delete_at(index)
      backend = flag == '--backend' ? argv.delete_at(index) : flag.delete_prefix('--backend=')
    end
    raise Error, '--backend must be cpp or mrbbc' unless %w[cpp mrbbc].include?(backend)

    if backend == 'cpp' && argv.any? { |arg| MRBBC_FLAGS.any? { |prefix| arg == prefix || arg.start_with?("#{prefix}=") } }
      raise Error, '--mrbbc options require --backend=mrbbc'
    end
    backend
  end

  # IR is published only after successful lowering; mrbbc's refusal status (3) and diagnostic are preserved.
  def take_flag_value(arg, args, flag)
    arg == flag ? args.shift : arg.delete_prefix("#{flag}=")
  end

  def run_mrbbc(argv)
    value = '8'
    pointer = nil
    emit = 'ir'
    no_ic = false
    shared_dispatch = false
    sources = []
    exports = []
    cli_natives = []
    seen_value = false
    seen_pointer = false
    seen_emit = false
    args = argv.dup
    until args.empty?
      arg = args.shift
      if arg == '--mrbbc-value' || arg.start_with?('--mrbbc-value=')
        raise Error, 'only one --mrbbc-value is allowed' if seen_value

        seen_value = true
        value = take_flag_value(arg, args, '--mrbbc-value')
        raise Error, '--mrbbc-value must be 8, 4 or 16' unless %w[8 4 16].include?(value)
      elsif arg == '--mrbbc-pointer' || arg.start_with?('--mrbbc-pointer=')
        raise Error, 'only one --mrbbc-pointer is allowed' if seen_pointer

        seen_pointer = true
        pointer = take_flag_value(arg, args, '--mrbbc-pointer')
        raise Error, '--mrbbc-pointer must be 8 or 4' unless %w[8 4].include?(pointer)
      elsif arg == '--mrbbc-emit' || arg.start_with?('--mrbbc-emit=')
        raise Error, 'only one --mrbbc-emit is allowed' if seen_emit

        seen_emit = true
        emit = take_flag_value(arg, args, '--mrbbc-emit')
        raise Error, '--mrbbc-emit must be ir or c' unless %w[ir c].include?(emit)
      elsif arg == '--mrbbc-export-i64' || arg.start_with?('--mrbbc-export-i64=')
        name = take_flag_value(arg, args, '--mrbbc-export-i64')
        raise Error, '--mrbbc-export-i64 requires a plain method name' unless name&.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
        raise Error, "duplicate i64 export: #{name}" if exports.include?(name)

        exports << name
      elsif arg == '--mrbbc-native' || arg.start_with?('--mrbbc-native=')
        name = take_flag_value(arg, args, '--mrbbc-native')
        raise Error, '--mrbbc-native requires a method name' if name.nil? || name.empty?

        cli_natives << name
      elsif arg == '--mrbbc-no-ic'
        no_ic = true
      elsif arg == '--mrbbc-shared-dispatch'
        shared_dispatch = true
      elsif arg.start_with?('-')
        raise Error, "the mrbbc backend does not accept #{arg}"
      else
        sources << arg
      end
    end
    if sources.empty?
      raise Error, 'usage: bc2cpp.rb --backend=mrbbc [--mrbbc-value=8|4|16] [--mrbbc-pointer=8|4] ' \
                   '[--mrbbc-emit=ir|c] [--mrbbc-native=NAME ...] [--mrbbc-export-i64=NAME ...] file.rb [file2.rb ...]'
    end

    unsupported = CPP_INPUTS.reject { |key| ENV[key].to_s.empty? }
    unsupported << 'BC2CPP_TYPE_CHECK_ONLY' if ENV['BC2CPP_TYPE_CHECK_ONLY'] == '1'
    unsupported << 'BC2CPP_SELF_REGISTERING' if ENV['BC2CPP_SELF_REGISTERING'] == '1'
    unless unsupported.empty?
      raise Error, "the mrbbc backend cannot honor C++ build inputs: #{unsupported.join(', ')}; pass the complete Ruby program as source files"
    end

    lower = ENV['BC2CPP_MRBBC_LOWER'] || LOWER
    unless File.file?(lower) && File.executable?(lower)
      warn "bc2cpp: mrbbc lowerer not executable: #{lower}; run scripts/setup-mrbbc.sh or set BC2CPP_MRBBC_LOWER"
      return 1
    end

    require_relative 'irep'
    symbol = ENV['OUT_SYMBOL'] || File.basename(sources.first, '.rb').gsub(/[^a-zA-Z0-9_]/, '_')
    out_dir = ENV['OUT_DIR'] || File.dirname(sources.first)
    FileUtils.mkdir_p(out_dir)
    # mrbbc compiles CRuby programs, which mruby 4.1 reads as CRuby does where the 4.0-based fork does not: a block's `it` is
    # the implicit parameter, `"#@a"` interpolates @a, and 4.1's codegen fixes apply (run_mrbc's mruby41).
    run_mrbc(sources, symbol, out_dir, mruby41: true)

    # BC2CPP_MRBBC_NATIVE=name,name: methods a native mrbgem provides (the lowerer's --native-method)
    natives = (ENV.fetch('BC2CPP_MRBBC_NATIVE', '').split(',').reject(&:empty?) | cli_natives)
    lower_args = ["--value=#{value}"]
    lower_args << "--pointer=#{pointer}" if pointer
    lower_args << '--no-ic' if no_ic
    lower_args << '--shared-dispatch' if shared_dispatch
    lower_args.concat(exports.map { |name| "--export-i64=#{name}" })
    lower_args.concat(natives.map { |name| "--native-method=#{name}" })
    # mrbgem layers (docs/notes/mrbbc-pathb.md): BC2CPP_MRBBC_GEMS=gem,gem the build's gems (set, even empty: only those and
    # their dependencies), BC2CPP_MRBBC_WITHOUT_GEMS=gem,gem the gems taken out (the lowerer's --gems and --without-gem)
    lower_args << "--gems=#{ENV['BC2CPP_MRBBC_GEMS']}" if ENV.key?('BC2CPP_MRBBC_GEMS')
    lower_args.concat(ENV.fetch('BC2CPP_MRBBC_WITHOUT_GEMS', '').split(',').reject(&:empty?).map { |g| "--without-gem=#{g}" })
    # BC2CPP_MRBBC_UNUSED_GEMS=1: the gems the program cannot name are taken out too (the lowerer's --without-unused-gems)
    lower_args << '--without-unused-gems' if ENV['BC2CPP_MRBBC_UNUSED_GEMS'] == '1'
    output, errors, status = Open3.capture3(lower, *lower_args, File.join(out_dir, "#{symbol}.mrb"))
    $stderr.write(errors)
    return status.exitstatus || 128 + status.termsig unless status.success?

    if output.empty?
      warn 'bc2cpp: mrbbc returned no IR'
      return 1
    end
    if emit == 'c'
      require 'rbconfig'
      ir_path = File.join(out_dir, "#{symbol}.ir")
      File.write(ir_path, output)
      c_out, c_err, c_status = Open3.capture3(RbConfig.ruby, C_EMITTER, ir_path)
      $stderr.write(c_err)
      return c_status.exitstatus || 128 + c_status.termsig unless c_status.success?

      $stdout.write(c_out)
    else
      $stdout.write(output)
    end
    0
  rescue SystemCallError => e
    warn "bc2cpp: mrbbc backend: #{e.message}"
    1
  end
end
