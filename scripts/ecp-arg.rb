#!/usr/bin/env ruby
# nfcxx's ecp_arg, ported from the bash function (stage 4 of docs/notes/driver-port-plan.md): ARG as eccp receives it when eccp
# runs in a temporary directory, so the paths that name files here are made absolute first. The bash original is
# tests/nfcxx-ecp-arg/oracle.sh, and tests/nfcxx-ecp-arg/run.sh is the differential test. nfcxx's shim calls this only when
# eccp runs in a temporary directory (moves=1); with moves=0 the argument is passed as it is.
#
#   ruby scripts/ecp-arg.rb ARG     prints the argument for eccp (one line)
#   ruby scripts/ecp-arg.rb --batch MOVES ARG...
#       the same for each ARG (MOVES is 0 or 1, nfcxx's moves), in one process: each answer is a record "v" ANSWER followed by
#       a NUL byte, and a run that finishes ends with the record "z" (the end marker: the bash stops when it is missing). The
#       answers are the bash's $(...) values (trailing newlines removed), so the driver reads them as it read the one-line form.
#
# abs_path is host-sys.rb's: the absolute path of a path that need not exist (its directory must exist, else it is unchanged).

require_relative "host-sys"
require_relative "driver-state"

module EcpArg
  module_function

  # the bash `dirname`/`basename` of a value (bash's dirname "" is "."; Ruby's File.dirname "" is "." too)
  def abs(path)
    HostSys.abs_path(path)
  end

  # bash: IFS=, read -r -a parts <<< "$x": the fields, a final delimiter ending the last field (not an empty field)
  def split_fields(text)
    parts = text.split(",", -1)
    parts.pop if !parts.empty? && parts.last.empty?
    parts
  end

  # a file named in a -Wl, option is made absolute when it exists here (or, for a file the link writes, when its directory exists)
  def wl_option(arg)
    res = "-Wl"
    prevp = nil
    split_fields(arg[4..]).each do |p|
      # the operand of -soname (-h) is the name the library records, not a file
      if %w[-soname --soname -h].include?(prevp)
        res += ",#{p}"
        prevp = p
        next
      end
      prevp = p
      p = if p.start_with?("-soname=") || p.start_with?("--soname=")
            p
          elsif p.start_with?("--dependency-file=") || p.start_with?("-Map=") || p.start_with?("--Map=")
            # files the link writes (CMake 4 passes -Wl,--dependency-file=...): absolute when their directory exists here
            key, value = p.split("=", 2)
            if File.exist?(value) || File.directory?(File.dirname(value))
              "#{key}=#{abs(File.dirname(value))}/#{File.basename(value)}"
            else
              p
            end
          elsif p.include?("=")
            key, value = p.split("=", 2)
            File.exist?(value) ? "#{key}=#{abs(value)}" : p
          else
            File.exist?(p) ? abs(p) : p
          end
      res += ",#{p}"
    end
    res
  end

  # the value a bash $(...) keeps of TEXT: its trailing newlines removed
  def substitution(text)
    text.sub(/\n+\z/, "")
  end

  # the argument as eccp receives it
  def ecp_arg(arg)
    if arg.start_with?("-I") && arg.length > 2
      "-I#{abs(arg[2..])}"
    elsif arg.start_with?("-L") && arg.length > 2
      "-L#{abs(arg[2..])}"
    elsif arg.start_with?("-Wl,")
      wl_option(arg)
    elsif arg.start_with?("-")
      arg
    else
      abs(arg)
    end
  end

  # the command line (see the top); the status. The Ruby entry below and the compiled helper (ecp-arg-main.rb,
  # scripts/nfcxx-mrbbc.rb) both run it.
  def main(argv)
    argv = argv.map { |arg| arg.b }   # bytes: a path need not be valid in the locale's encoding
    if argv.first == "--batch"
      _, moves, *args = argv
      unless %w[0 1].include?(moves)
        $stderr.write("ecp-arg: --batch MOVES ARG...\n")
        return 1
      end
      $stdout.binmode
      answers = args.map { |arg| substitution(moves == "1" ? ecp_arg(arg) : arg) }
      DriverState.write_groups($stdout, [["ecp", answers]])
      DriverState.write_end($stdout)
    else
      unless argv.length == 1
        $stderr.write("ecp-arg: one argument\n")
        return 1
      end
      puts ecp_arg(argv[0])
    end
    0
  end
end

exit EcpArg.main(ARGV) if $PROGRAM_NAME == __FILE__
