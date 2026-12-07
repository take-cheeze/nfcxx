# The .php input of the driver (docs/notes/php-pathb.md): `nfcxx prog.php [-o prog]` builds a PHP program through the PHP front
# end (tools/phpfe) and Path B, by scripts/php-build.sh. The route is taken before every other one when an input ends in .php;
# it has its own options, and refuses the driver's others rather than ignore them:
#   -o FILE                    the executable (default a.out)
#   --emit-ir                  print the Path B IR on stdout (or into -o FILE) and stop
#   --keep-intermediates       keep the IR, QBE IL and assembly in a directory named on stderr (NFCXX_KEEP_INTERMEDIATES=1 too)
#   --php-strict-types         check the program's types first (tools/phpfe/php_check.cpp); a type error fails the build (status 4)
#   -O0 -O1 -O2 -O3 -Os -g -w  taken and ignored, so build systems that pass them work
# A composer.json input is a Composer project, installed (vendor/autoload.php): `nfcxx composer.json [entry.php] -o prog`
# builds it with its packages (php-build.sh --composer, "Composer projects" in docs/notes/php-pathb.md), from the entry
# named, else the first "bin" of composer.json.
# A .php input with another input, or with -c, -S, -E or -shared, is refused (status 2): the program is linked with the PHP
# runtime as a whole, and there is no separate object or library form yet.
require "tmpdir"

module NfcxxPhp
  Plan = Struct.new(:input, :output, :emit_ir, :keep, :strict_types, :composer)

  IGNORED = %w[-O0 -O1 -O2 -O3 -Os -g -w].freeze

  module_function

  def php_input?(arg)
    !arg.start_with?("-") && (arg.end_with?(".php") || composer_input?(arg))
  end

  def composer_input?(arg)
    File.basename(arg) == "composer.json"
  end

  # The plan of these arguments, nil when no input is a .php file, or [:refuse, message].
  def plan(args, env = ENV)
    return nil unless args.any? { |a| php_input?(a) }

    p = Plan.new(nil, nil, false, env["NFCXX_KEEP_INTERMEDIATES"] == "1")
    inputs = []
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
      when "--php-strict-types" then p.strict_types = true
      when *IGNORED then nil
      when /\A-/ then return [:refuse, "nfcxx: #{a} is not taken with a .php input (docs/notes/php-pathb.md)"]
      else inputs << a
      end
      i += 1
    end
    composer, files = inputs.partition { |a| composer_input?(a) }
    if composer.length > 1 || files.length > 1 || (composer.empty? && files.length != 1) ||
       files.any? { |f| !f.end_with?(".php") }
      return [:refuse, "nfcxx: a .php input is built alone: one PHP file (and a composer.json) and no other input " \
                       "(given: #{inputs.join(' ')})"]
    end
    p.composer = composer.first
    p.input = files.first
    p.output ||= "a.out" unless p.emit_ir
    p
  end

  # Runs the plan; returns the exit status (php_lower's 3 for a construct outside the subset).
  def run(plan, root)
    if plan.is_a?(Array)
      $stderr.puts(plan[1])
      return 2
    end
    build = File.join(root, "scripts", "php-build.sh")
    [plan.composer, plan.input].compact.each do |f|
      next if File.exist?(f)
      $stderr.puts("nfcxx: #{f}: No such file or directory")
      return 1
    end
    project = plan.composer ? ["--composer", File.dirname(plan.composer)] : []
    inputs = [*(plan.input ? [plan.input] : []), *project]
    if plan.emit_ir
      out = plan.output ? File.open(plan.output, "w") : $stdout
      pid = Process.spawn(build, "--emit-ir", *(plan.strict_types ? ["--php-strict-types"] : []), *inputs, out: out)
      Process.wait(pid)
      out.close if plan.output
      return $?.exitstatus || 128 + $?.termsig
    end
    cmd = [build, *inputs, "-o", plan.output]
    cmd << "--php-strict-types" if plan.strict_types
    if plan.keep
      dir = Dir.mktmpdir("nfcxx-php.")
      $stderr.puts("nfcxx: intermediates kept in #{dir}")
      cmd += ["--keep", dir]
    end
    system(*cmd)
    $?.exitstatus || 128 + $?.termsig
  end
end
