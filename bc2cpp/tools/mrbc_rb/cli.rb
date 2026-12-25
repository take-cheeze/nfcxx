# frozen_string_literal: true

# The command line of the fork's `mrbc`, as a library: MrbcRb::Cli.run(argv, stdin:, stdout:, stderr:, env:) -> exit status.
# bin/mrbc_rb is a thin wrapper over it; mruby_build.rb calls it in-process from mruby's rake. Nothing here calls exit, reads
# ENV or touches $stdout/$stderr directly: the streams and the environment are arguments (the fallback mrbc is a subprocess).
#
#   mrbc_rb [switches] programfile...
#
# Switches of mrbc.c and what this does with them:
#   -o<outfile> | -o <outfile>   implemented ("-" is stdout; required for several inputs, else the input's name with .mrb/.c)
#   -g                           implemented (debug info; the RITE binary the emitter makes)
#   -B<symbol> | -B <symbol>     implemented: C byte array (mrb_dump_irep_cfunc)
#   -S                           implemented with -B: the C struct dump (cdump.c); with -g only for one input file (see below)
#   -s                           implemented (static, for -B)
#   --remove-lv                  implemented (RITE binary without the LVAR section; cdump ignores it, as mrbc does)
#   -e, -E                       implemented (mrbc only prints "no longer needed" to stderr)
#   -c                           implemented (check syntax: "<prog>:<first input>:Syntax OK", by compiling with the emitter)
#   --version, --copyright, -h   implemented (the version text is the fork's: MRBC_RB_VERSION overrides it)
#   --no-optimize                implemented: the emitter's no_peephole? is always true and codegen_call sends every operator as a plain
#                                method call (the paths whose result without the optimizer is not verified are Unsupported)
#   --no-ext-ops                 implemented: the bytes do not change (the switch only makes genop_1/genop_2/genjmp2 fail when an
#                                operand needs an OP_EXT prefix), so the emitter refuses (Unsupported) exactly where it would emit one
#                                and mrbc reports the error
#   an input of "-"              implemented: standard input as the (first) program, named "-" in the debug section; the output name
#                                defaults to "-" (standard output), as in mrbc
#   -S without -B                implemented: mrbc ignores it (the binary is written)
#   --help                       an addition: the switches handled here and the fallback (HELP), exit 0
#   --it-param                   an addition: CRuby 3.4's implicit block parameter `it` (MrbcRb.it_param; the fork's parser
#                                reads a method call), for the mrbbc routes that compile CRuby programs. Nothing is handed
#                                to the real mrbc then (it would compile the call): what needs the fallback fails (exit 1)
#   --eval-locals                an addition: `eval(string)` is compiled as `eval(string, {name: name, ...})` with the local
#                                variables bound before it (MrbcRb.eval_locals), for hosts without a binding
#   --mruby41                    an addition: the mruby 4.1 language the emitter covers beyond the fork's parser: `it` as with
#                                --it-param, and brace-less interpolation `"#@ivar"`, `"#@@cvar"`, `"#$gvar"` (MrbcRb.embedded_vars;
#                                the fork reads the characters), and mruby 4.1's codegen fixes (MrbcRb.options[:mruby41]: a bare
#                                `nil?` condition tests self, a splatted array literal has no static length in a pattern, string
#                                literal patterns). No fallback either: the fork's mrbc compiles the 4.0 language
#                                An input may then be a part of a file, FILE#L<first>-<last>, or a file that runs
#                                when the program requires it, FILE#D (file_part.rb).
#   -v, --verbose                not implemented here (only the exits that need no compile print what mrbc prints first: the version
#                                line of -v with no input, an unreadable input or a usage error): mrbc prints the C parser's AST dump (parser_dump of the fork's own node types,
#                                with the line numbers its lexer reached) and then the disassembly with `irep 0x<address of the irep
#                                struct>` lines, which differ from run to run (ASLR), so no output of this command can be byte for
#                                byte what a run of mrbc -v printed. `--disasm` (an addition of this command) prints the instruction listing of -v
#                                alone, byte for byte what mrbc -v prints from its first `irep` line on, except the irep addresses (codedump.rb)
# Anything not implemented, a construct the emitter does not cover (MrbcRb::Unsupported), a source Prism rejects (mrbc then
# reports the syntax error itself) and an emitter crash is handed to the real mrbc named by MRBC_FALLBACK, run with
# the original arguments (its output and exit status are passed on). Without MRBC_FALLBACK the command fails (exit 1) and says what was not covered.
#
# -g with -S: cdump.c writes the symbol id of each file name, the number the symbol had in the C mrbc's symbol table. That is
# the presym count of the mrbc plus one for the first file, and for each further file it depends on what the lexer interned
# of the files before it: file_syms.rb reproduces it (MrbcRb::FileSyms), given the presym set of the mrbc build to match
# (MRBC_RB_PRESYM=fork|bootstrap|<file>, default: the fork's host mrbc, 1474 presyms; mruby's own bootstrap mrbc has 282).
#
# Environment:
#   MRBC_FALLBACK=<mrbc>   the real mrbc to run for what is not covered
#   MRBC_RB_PRESYM=fork|bootstrap|<file>   the presym set of the mrbc to match, for -g -S (see above)
#   MRBC_RB_LOG=<file>     one line per run: "<emitter|fallback|error>\t<reason>\t<args>"


require 'open3'
require_relative 'file_part'
require_relative 'mrbc_rb'
require_relative 'rite_dump'
require_relative 'cdump'
require_relative 'file_syms'
require_relative 'codedump'

module MrbcRb
  class Cli
    class NotCovered < StandardError; end

    # Thrown (as the status) to leave #run from anywhere; never escapes it.
    class Exit < StandardError
      attr_reader :status

      def initialize(status)
        super("exit #{status}")
        @status = status
      end
    end

    USAGE = <<~USAGE
      switches:
      -c           check syntax only
      -o<outfile>  place the output into <outfile>; required for multi-files
      -v           print version number, then turn on verbose mode
      -g           produce debugging information
      -B<symbol>   binary <symbol> output in C language format
      -S           dump C struct (requires -B)
      -s           define <symbol> as static variable
      --remove-lv  remove local variables
      --no-ext-ops prohibit using OP_EXTs
      --no-optimize disable peephole optimization
      --verbose    run at verbose mode
      --version    print the version
      --copyright  print the copyright
    USAGE
    HELP = <<~'HELP'
      This is the Ruby implementation of mrbc (bc2cpp/tools/mrbc_rb): it writes what the fork's C mrbc writes, byte for byte,
      without an mrbc binary. Handled here, as mrbc does (same output, same status):
        -o<outfile> | -o <outfile>   output file ("-" is standard output); default: the input's name with .mrb (.c with -B)
        -g                           debug information
        -B<symbol> | -B <symbol>     C byte array;  -S: the C struct dump (needs -B, ignored without it, as in mrbc)
        -s                           static symbol (with -B)
        --remove-lv                  no local variable names (the RITE binary; the C struct dump keeps them, as in mrbc)
        -c                           check syntax: "<prog>:<first input>:Syntax OK"
        -e, -E                       accepted (mrbc: "no longer needed" on stderr)
        --no-optimize, --no-ext-ops  as in mrbc (no peephole / no OP_EXT; an operand needing one is an error)
        -                            standard input as the first program
        several inputs               one program (-o is required)
        --version, --copyright, -h   mrbc's text (MRBC_RB_VERSION replaces the version line); -h and an unknown switch print the
                                     usage and exit 1
        --help                       this text (an addition; exit 0)
        --disasm                     an addition: the instruction listing `mrbc -v` prints (codedump.rb), without the AST dump
        --it-param                   an addition: a block's `it` is CRuby 3.4's implicit parameter (the block `{ _1 }`), not
                                     a call of the method `it` as in mrbc; never handed to the real mrbc (it would compile
                                     the call): what needs the fallback fails (exit 1)
        --eval-locals                an addition: `eval(string)` gets a second argument, a Hash of the caller's local
                                     variables, for a host whose Kernel#eval defines them for the source it runs
        --mruby41                    an addition: mruby 4.1's language where it differs from mrbc's: `it` as with --it-param,
                                     and `"#@ivar"`, `"#@@cvar"`, `"#$gvar"` interpolate the variable (mrbc reads the
                                     characters), and 4.1's codegen fixes: a bare `nil?` condition tests self, `[*a] in
                                     [1, 2]` is matched at run time, string literal patterns; no fallback either (exit 1)
      Not reproducible here, so handed to the real mrbc named by MRBC_FALLBACK, run with the original arguments (its output
      and status are passed on):
        -v, --verbose                the C parser's AST dump and `irep 0x<address>` lines (the address changes from run to run)
        a syntax error               mrbc words its own message
        a later input that cannot be opened (mrbc still writes the output of the others), a construct the emitter does not
        cover, an emitter crash
      Without MRBC_FALLBACK these fail (exit 1) and say what was not covered.
      Environment: MRBC_FALLBACK=<mrbc>, MRBC_RB_PRESYM=fork|bootstrap|<file> (the presym set -g -S matches), MRBC_RB_LOG=<file>
    HELP
    DEFAULT_VERSION = 'mruby 4.0.0 (2026-04-20)'
    COPYRIGHT_TEXT = 'mruby - Copyright (c) 2010-2026 mruby developers'

    # Runs the command; returns its exit status. +prog+ is what the messages call the program (mrbc prints argv[0]).
    def self.run(argv, stdin: $stdin, stdout: $stdout, stderr: $stderr, env: ENV, prog: $PROGRAM_NAME)
      new(argv, stdin, stdout, stderr, env, prog).run
    end

    def initialize(argv, stdin, stdout, stderr, env, prog)
      @argv = argv.map(&:to_s)
      @in = stdin
      @out = stdout
      @err = stderr
      @env = env
      @prog = prog
      @outfile = nil
      @initname = nil
      @dump_struct = @static = @debug = @no_lv = @check = @disasm = @no_ext_ops = @no_optimize = @it_param = @embedded_vars = @mruby41 = @eval_locals = false
      @verbose = @version_shown = false
      @verbose_flag = nil
      @stdin_data = nil
    end

    def run
      body
    rescue Exit => e
      e.status
    end

    private

    def finish(status) = raise(Exit.new(status))

    def log(served, reason = '-')
      path = @env.fetch('MRBC_RB_LOG', '')
      return if path.empty?

      File.open(path, 'a') { |f| f.puts [served, reason.to_s.tr("\n\t", '  '), @argv.join(' ')].join("\t") }
    end

    # The real mrbc for what the emitter does not cover: MRBC_FALLBACK, else the first mrbc on PATH that is not the wrapper.
    def fallback_mrbc
      explicit = @env.fetch('MRBC_FALLBACK', '')
      return explicit unless explicit.empty?

      wrapper = File.expand_path(File.join(__dir__, 'bin', 'mrbc_rb'))
      @env.fetch('PATH', '').split(File::PATH_SEPARATOR).map { |d| File.join(d, 'mrbc') }
          .find { |p| File.file?(p) && File.executable?(p) && File.expand_path(p) != wrapper } || ''
    end

    # Runs the real mrbc (MRBC_FALLBACK, or the one on PATH) with the original arguments; its output and status are this command's.
    def fallback(reason)
      if @it_param || @embedded_vars
        log('error', reason)
        why = @embedded_vars ? 'with --mruby41 there is no fallback (mrbc compiles the mruby 4.0 language)' : 'with --it-param there is no fallback (mrbc compiles `it` as a method call)'
        @err.puts "#{@prog}: not handled by the Ruby emitter (#{reason}); #{why}"
        finish 1
      end
      real = fallback_mrbc
      if real.empty?
        log('error', reason)
        @err.puts "#{@prog}: not handled by the Ruby emitter (#{reason}); set MRBC_FALLBACK=<mrbc> (or put mrbc on PATH) to run the real mrbc for it"
        finish 1
      end
      log('fallback', reason)
      stdin_data = @argv.include?('-') ? read_stdin : nil
      begin
        out, err, st = Open3.capture3(real, *@argv, stdin_data: stdin_data, binmode: true)
      rescue SystemCallError => e
        @err.puts "#{@prog}: cannot run MRBC_FALLBACK (#{e.message})"
        finish 1
      end
      write_stream(@out, out)
      write_stream(@err, err)
      finish(st.exitstatus || (st.termsig ? 128 + st.termsig : 1))
    end

    # The program of `mrbc -`: all of standard input, read once (a fallback gets the same bytes).
    def readable_input?(input)
      file = @mruby41 && FilePart.parse(input)&.first || input
      File.file?(file) && File.readable?(file)
    end

    # [source, name] of an input
    def input_source(input) = @mruby41 ? FilePart.read(input) : [File.binread(input), input]

    def read_stdin
      @stdin_data ||= begin
        @in.binmode if @in.respond_to?(:binmode)
        @in.read.to_s.b
      end
    end

    def write_stream(io, data)
      io.binmode if io.respond_to?(:binmode)
      io.write(data)
    end

    # mrbc.c parse_args. Returns the index of the first input.
    def parse_args
      argv = @argv
      i = 0
      while i < argv.size
        arg = argv[i]
        break unless arg.start_with?('-')
        # "-" alone is an input (stdin); mrbc.c switches on arg[1], a NUL, and takes it as the default case.
        break if arg == '-'

        case arg[1]
        when 'o'
          usage_error("an output file is already specified. (#{@outfile})") if @outfile
          if arg.size == 2 && argv[i + 1]
            i += 1
            @outfile = argv[i]
          else
            @outfile = arg[2..]
          end
        when 'S' then @dump_struct = true
        when 'B'
          if arg.size == 2 && argv[i + 1]
            i += 1
            @initname = argv[i]
          else
            @initname = arg[2..]
          end
          usage_error('function name is not specified.') if @initname.empty?
        when 'g' then @debug = true
        when 's' then @static = true
        when 'E', 'e' then @err.puts "#{@prog}: -e/-E option no longer needed."
        when 'c' then @check = true
        when 'h' then usage_error(nil)
        when 'v'
          # mrbc shows the version when it parses the first -v. Compiling in verbose mode is the real mrbc's (see #body, it
          # prints the version itself), so it is only printed here for the ways out that need no compile (#v_version).
          @verbose_flag = :v unless @verbose
          @verbose = true
        when '-'
          case arg
          when '--remove-lv' then @no_lv = true
          when '--version'
            v_version
            show_version
            finish 0
          when '--disasm' then @disasm = true
          when '--copyright'
            v_version
            @out.puts COPYRIGHT_TEXT
            finish 0
          when '--no-ext-ops' then @no_ext_ops = true
          when '--no-optimize' then @no_optimize = true
          when '--it-param' then @it_param = true
          when '--eval-locals' then @eval_locals = true
          when '--mruby41' then @it_param = @embedded_vars = @mruby41 = true
          when '--verbose' then @verbose = true
          when '--help' then help
          else usage_error(nil)
          end
        else
          break # the default case of mrbc.c: the rest are inputs
        end
        i += 1
      end
      i
    end

    # mrbc.c: a bad option prints its message (stderr) and then the usage (stdout), exit status 1.
    def usage_error(msg)
      v_version
      @err.puts "#{@prog}: #{msg}" if msg
      @out.puts "Usage: #{@prog} [switches] programfile..."
      USAGE.each_line { |l| @out.puts "  #{l}" }
      finish 1
    end

    # mrb_show_version
    def show_version = @out.puts(@env.fetch('MRBC_RB_VERSION', DEFAULT_VERSION))

    # The version line the first `-v` printed, for a run that ends without compiling (usage, a missing file, --version...).
    def v_version
      return unless @verbose_flag == :v && !@version_shown

      @version_shown = true
      show_version
    end

    # --help (an addition: mrbc has none, it prints its usage for any unknown switch and exits 1).
    def help
      @out.puts "Usage: #{@prog} [switches] programfile..."
      @out.puts HELP
      finish 0
    end

    def body
      first = begin
        parse_args
      rescue NotCovered => e
        fallback(e.message)
      end
      if first >= @argv.size
        v_version
        @err.puts "#{@prog}: no program file given"
        finish 1
      end
      inputs = @argv[first..]
      # -S without -B: mrbc's dump_file looks at -S only inside its -B branch, so the output is the plain binary.
      if @outfile.nil? && !@check && !@disasm
        if inputs.size > 1
          @err.puts "#{@prog}: output file should be specified to compile multiple files"
          finish 1
        end
        @outfile = outfile_name(inputs.first, @initname ? '.c' : '.mrb')
      end
      # mrbc reads standard input for a first input of "-"; a later "-" is a file of that name (mrbc then cannot open it).
      stdin_first = inputs.first == '-'
      unless stdin_first || readable_input?(inputs.first)
        v_version
        @err.puts "#{@prog}: cannot open program file. (#{inputs.first})"
        finish 1
      end
      # Verbose mode: the C parser's AST dump and the irep addresses, which only the real mrbc prints.
      fallback('verbose mode (-v, --verbose)') if @verbose
      fallback('an input is not readable') unless inputs.each_with_index.all? { |f, i| (i.zero? && stdin_first) || readable_input?(f) }

      sources = if @mruby41 && !stdin_first then FilePart.read_all(inputs)
                else inputs.each_with_index.map { |f, i| i.zero? && stdin_first ? [read_stdin, f] : input_source(f) }
                end
      compiled = begin
        MrbcRb.with_options(no_ext_ops: @no_ext_ops, no_optimize: @no_optimize, it_param: @it_param, embedded_vars: @embedded_vars, mruby41: @mruby41, eval_locals: @eval_locals) { MrbcRb.compile_files_result(sources) }
      rescue MrbcRb::Error => e
        fallback("#{e.class.name.split('::').last}(#{e.message})")
      rescue StandardError => e
        fallback("Crash(#{e.class}: #{e.message[0, 100]})")
      end

      if @disasm
        write_stream(@out, MrbcRb::Codedump.listing(compiled.tree))
        finish 0
      end
      if @check
        @out.puts "#{@prog}:#{inputs.first}:Syntax OK"
        finish 0
      end

      out = begin
        render(compiled, sources)
      rescue MrbcRb::RiteDump::Unsupported, StandardError => e
        fallback("dump(#{e.class}: #{e.message[0, 100]})")
      end
      write(out)
      log('emitter')
      0
    end

    # The output for a MrbcRb::Result: -S from the irep tree, the others from the image.
    def render(compiled, sources)
      if @initname && @dump_struct
        file_syms = MrbcRb::FileSyms.ids(sources, set: MrbcRb::FileSyms.presyms(@env.fetch('MRBC_RB_PRESYM', 'fork'))) if @debug
        tree = MrbcRb::CDump.strip(compiled.tree, debug: @debug, lvar: true)
        MrbcRb::CDump.dump(tree, @initname, static: @static, file_syms: file_syms)
      else
        bin = MrbcRb::RiteDump.strip(compiled.image, debug: @debug, lvar: !@no_lv)
        @initname ? MrbcRb::CDump.cfunc(bin, @initname, static: @static) : bin
      end
    end

    def write(out)
      if @outfile == '-'
        write_stream(@out, out)
      else
        File.binwrite(@outfile, out)
      end
    rescue SystemCallError
      @err.puts "#{@prog}: cannot open output file:(#{@outfile})"
      finish 1
    end

    # get_outfilename: the input with its last '.' extension replaced (a dot in a directory name counts, as in the C).
    def outfile_name(infile, ext)
      dot = infile.rindex('.')
      dot ? infile[0...dot] + ext : infile
    end
  end
end
