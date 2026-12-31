# The linker of a link that names none: nfld (docs/notes/nfld.md). nfcc and nfcxx call NfcxxDefaultLd.apply before
# anything reads their arguments.
#
# The host compiler makes the link, and it looks for its `ld` in the directories of COMPILER_PATH before its own (gcc,
# clang): scripts/nfld-default is put first there. Its ld runs nfld's native build, and the system's linker when that
# build is missing or stale and for what nfld does not do. A linker that the command names keeps the command's meaning:
# -fuse-ld=NAME makes the compiler look for ld.NAME, which that directory does not have, and a -B directory is read
# before COMPILER_PATH.
#
#   -fuse-ld=system, NFCXX_LD=system   the host compiler's own linker, as before nfld was the default
#   -fuse-ld=nfld, NFCXX_LD=nfld       nfld with either of its builds (scripts/nfld-or-ld), as before
#   -fuse-ld=NAME, NFCXX_LD=NAME       ld.NAME, as before (nfcc gives the host compiler the option, and does not read
#                                      NFCXX_LD for another name)
# The last -fuse-ld= of the command decides, and the command before the environment.
module NfcxxDefaultLd
  SCRIPTS = __dir__
  DEFAULT_DIR = File.join(SCRIPTS, "nfld-default")
  OR_LD_DIR = File.join(SCRIPTS, "nfld-or-ld")

  # The linker's name as the command and the environment give it ("" when neither does).
  def self.asked(argv, env)
    name = env["NFCXX_LD"].to_s
    name = env["NFCXX_LD_ASKED"].to_s if name.empty?
    argv.each { |a| name = a[9..] if a.start_with?("-fuse-ld=") }
    name
  end

  # DIR is where the host compiler looks for its ld first, unless one of nfld's directories is there already (a driver
  # that this one started keeps what this one chose).
  def self.search_first(env, dir)
    dirs = env["COMPILER_PATH"].to_s.split(":").reject(&:empty?)
    return if dirs.include?(DEFAULT_DIR) || dirs.include?(OR_LD_DIR)
    env["COMPILER_PATH"] = [dir, *dirs].join(":")
  end

  # ARGV and ENV as the driver goes on with them; returns the name asked for. The name is NFCXX_LD_ASKED from here
  # on, so that a driver this one starts links the same way (not NFCXX_LD: the drivers check that one before they compile,
  # and a name of the command only at the link). names_nfld: the driver passes -fuse-ld= to the host compiler as
  # it is (nfcc), which knows neither nfld nor system; nfcxx's planners take those names themselves.
  def self.apply(argv, env, names_nfld: false)
    name = asked(argv, env)
    if name.empty?
      search_first(env, DEFAULT_DIR)
      return name
    end
    env["NFCXX_LD_ASKED"] = name
    if names_nfld && (name == "system" || name == "nfld")
      argv.reject! { |a| a.start_with?("-fuse-ld=") }
      search_first(env, OR_LD_DIR) if name == "nfld"
    end
    name
  end
end
