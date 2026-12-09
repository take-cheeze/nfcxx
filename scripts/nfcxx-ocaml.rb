# The .ml input of the driver (docs/notes/ocaml-pathb.md): `nfcxx prog.ml [-o prog]` builds an OCaml program through the
# OCaml bytecode front end (tools/ocamlbc) and Path B, by scripts/ocaml-build.sh: ocamlc (4.14, or OxCaml's named
# by OCAMLC) compiles the sources to a bytecode executable, and every instruction of it, the standard library
# included, is lowered to the IR. The route is taken before every other one when an input ends in .ml; it has its own
# options, and refuses the driver's others:
#   -o FILE                    the executable (default a.out)
#   --emit-ir                  print the Path B IR on stdout (or into -o FILE) and stop
#   --keep-intermediates       keep the bytecode, IR, QBE IL and assembly in a directory named on stderr
#                              (NFCXX_KEEP_INTERMEDIATES=1 too)
#   -g                         ocamlc -g: the debug events, for backtraces with the source locations
#   -O0 -O1 -O2 -O3 -Os -w     taken and ignored, so build systems that pass them work
# Several .ml inputs are one program, linked in the order given (as ocamlc links them). Any other input, or -c, -S, -E or
# -shared, is refused (status 2): the program is linked with OCaml's runtime as a whole.
module NfcxxOcaml
  Plan = Struct.new(:inputs, :output, :emit_ir, :keep, :debug)

  IGNORED = %w[-O0 -O1 -O2 -O3 -Os -w].freeze

  module_function

  def ml_input?(arg)
    !arg.start_with?("-") && arg.end_with?(".ml")
  end

  # The plan of these arguments, nil when no input is a .ml file, or [:refuse, message].
  def plan(args, env = ENV)
    return nil unless args.any? { |a| ml_input?(a) }

    p = Plan.new([], nil, false, env["NFCXX_KEEP_INTERMEDIATES"] == "1", false)
    i = 0
    while i < args.length
      a = args[i]
      case a
      when "-o"
        return [:refuse, "nfcxx: -o needs a file name"] if i + 1 >= args.length
        p.output = args[i + 1]
        i += 1
      when /\A-o(.+)/ then p.output = Regexp.last_match(1)
      when "--emit-ir" then p.emit_ir = true
      when "--keep-intermediates" then p.keep = true
      when "-g" then p.debug = true
      when *IGNORED then nil
      when /\A-/ then return [:refuse, "nfcxx: #{a} is not taken with a .ml input (docs/notes/ocaml-pathb.md)"]
      else
        unless ml_input?(a)
          return [:refuse, "nfcxx: an OCaml program is built from .ml files alone (given: #{a})"]
        end
        p.inputs << a
      end
      i += 1
    end
    p.output ||= "a.out" unless p.emit_ir
    p
  end

  # Runs the plan; returns the exit status (1 for an ocamlc error, 3 for a refusal of the front end).
  def run(plan, root)
    if plan.is_a?(Array)
      $stderr.puts(plan[1])
      return 2
    end
    plan.inputs.each do |f|
      next if File.exist?(f)
      $stderr.puts("nfcxx: #{f}: No such file or directory")
      return 1
    end
    build = File.join(root, "scripts", "ocaml-build.sh")
    flags = plan.debug ? ["--ocamlc-flag", "-g"] : []
    if plan.emit_ir
      out = plan.output ? File.open(plan.output, "w") : $stdout
      pid = Process.spawn(build, "--emit-ir", *flags, *plan.inputs, out: out)
      Process.wait(pid)
      out.close if plan.output
      return $?.exitstatus || 128 + $?.termsig
    end
    cmd = [build, *flags, *plan.inputs, "-o", plan.output]
    cmd << "--keep" if plan.keep
    system(*cmd)
    $?.exitstatus || 128 + $?.termsig
  end
end
