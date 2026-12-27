# frozen_string_literal: true

# The questions a build system asks a compiler before it compiles anything (docs/notes/cxx-driver.md): --version, -dumpmachine and the
# other -dump and -print options, a lone -v, and the linker's version (-Wl,--version with no input). nfcxx builds against the host's
# libstdc++ and links with the host's linker, so the host compiler answers all but --version. Meson knows a compiler by the words
# "Free Software Foundation" in its --version, and then takes the version from -E -dM.
require_relative "host-sys"

module NfcxxQuery
  ASKS = %w[-dumpmachine -dumpversion -dumpfullversion -dumpspecs --help --target-help -qversion].freeze
  LINKER = %w[-Wl,--version -Wl,-v -Wl,-V].freeze
  OWN = /\A--(?:backend|dialect|gnu-version)=/

  module_function

  # the banner of --version, or the command that answers args, or nil: args ask nothing
  def plan(args, env = ENV)
    return banner(args, env) if args.include?("--version")
    return nil unless args == ["-v"] || args.any? { |a| ASKS.include?(a) || a.start_with?("-print-", "--print-") } || linker?(args)

    [HostSys.cxx, *args.grep_v(OWN)]
  end

  def linker?(args) = args.any? { |a| LINKER.include?(a) } && args.all? { |a| a.start_with?("-") && a != "-" }

  def banner(args, env)
    asked = args.grep(/\A--backend=/).last.to_s.delete_prefix("--backend=")
    asked = env["NFCXX_BACKEND"].to_s if asked.empty?
    asked = RUBY_PLATFORM.match?(/\A(?:x86_64|aarch64)-linux/) ? "pathb" : "gcc" if asked.empty?
    "nfcxx (nfcxx C++ driver 0.1, backend #{asked}) #{version}\n" \
      "g++-compatible driver over Path B and gcc; the host compiler is #{host_line(HostSys.cxx)}\n"
  end

  # as -dumpfullversion has it; the front end's number for a host compiler that has none (clang)
  def version
    n = HostSys.gnu_version.to_i
    [n / 10_000, n / 100 % 100, n % 100].join(".")
  end

  # the first line of the host compiler's --version, with whose compiler it is
  def host_line(cmd)
    text = IO.popen([cmd, "--version"], err: File::NULL, &:read)
    line = text.lines.first.to_s.chomp
    text.include?("Free Software Foundation") ? "#{line} (GCC, Free Software Foundation, Inc.)" : line
  rescue SystemCallError
    ""
  end
end
