# The host C and C++ library discovery, ported to Ruby from the bash host-sys.sh (its original is tests/host-sys/oracle.sh):
# abs_path, host_dialect, host_clang_version, host_gnu_version, host_qbe_target and host_sys_includes, with the same probes
# and the same values. A module for the Ruby scripts; the bash scripts call its command line (see the end of this file).
# tests/host-sys/run.sh is the differential test.
require "open3"
require "tmpdir"
require "fileutils"

# The C and C++ compilers when NFCXX_CC and NFCXX_CXX are not set: a cross target's (scripts/pathb-dump.rb), else gcc and g++.
# Globals and not the environment, which a compiled build cannot change.
$host_sys_cc = "gcc"
$host_sys_cxx = "g++"
$host_sys_flags = []   # options that choose the headers, for a cross compiler with several (--target=rv32)

module HostSys
  module_function

  # Yields the EDG options of a front-end run that instantiates the templates a C++ file uses. cpfe lists them for EDG's
  # prelinker, by default in <stem>.ti in its working directory. Nothing here reads the list, but EDG wants a regular file, so it
  # goes to a private temporary directory: the base directory may be read-only, and two files of one name may compile at once.
  # Only Path B's front end: libclang-edg's and the layout one (EDG's C++ back-end configuration) write no list and refuse the option.
  def used_templates
    # (mktmpdir and an ensure, not its block form: the compiled helpers take this form)
    dir = Dir.mktmpdir("cpfe-ti")
    begin
      yield ["-tused", "--template_info_file=#{File.expand_path(dir)}/used.ti"]
    ensure
      FileUtils.rm_rf(dir)
    end
  end

  # abs_path PATH: the absolute path of PATH, which need not exist (what realpath -m does)
  # a directory that exists without search permission is not entered (bash's cd fails), so the path is returned as it is
  def abs_path(path)
    dir = File.dirname(path)
    base = File.basename(path)
    return path unless File.directory?(dir) && File.executable?(dir)

    "#{File.realpath(dir)}/#{base}"
  rescue SystemCallError
    path
  end

  # NFCXX_FILE_SPELLING (be/nfcxx_repro.h): the front end gets real paths, and __FILE__ has the names as the command line gave
  # them, as with gcc: a source and what it includes from beside it, and a header of an include directory (-I, -isystem).
  def file_spelling(files, dirs)
    pairs = files.map { |f| [real_name(f), f] }
    pairs.concat(files.map { |f| ["#{File.dirname(real_name(f))}/", f.include?("/") ? "#{f.rpartition("/")[0]}/" : ""] })
    dirs.each do |d|
      given = d.end_with?("/") ? d : "#{d}/"
      pairs.push(["#{abs_path(d)}/", given], ["#{real_name(d)}/", given])
    end
    pairs.reject { |pair| pair.any? { |name| name.include?("\t") || name.include?("\n") } }.map { |pair| pair.join("\t") }.uniq.join("\n")
  end

  # the path the front end gets for a file: resolved, or for a missing file its directory's resolved path
  def real_name(path)
    File.exist?(path) ? File.realpath(path) : abs_path(path)
  end

  # the host C++ compiler (NFCXX_CXX, default g++)
  def cxx
    ENV["NFCXX_CXX"].to_s.empty? ? $host_sys_cxx : ENV["NFCXX_CXX"]
  end

  # the first line of a command's --version (empty when it cannot run)
  def version_line(cmd)
    out, _err, _st = Open3.capture3(cmd, "--version")
    out.lines.first.to_s.chomp
  rescue SystemCallError
    ""
  end

  def dialect
    version_line(cxx).match?(/clang/i) ? "clang" : "g++"
  end

  # --clang_version value (major*10000 + minor*100 + patch, capped at 20.0.0) or nil
  def clang_version
    m = version_line(cxx).match(/version ([0-9][0-9.]*)/)
    ver = m && m[1]
    return nil if ver.nil? || ver.empty?

    maj, min, pat = ver.split(".")
    v = maj.to_i * 10000 + min.to_i * 100 + pat.to_i
    v = 200000 if v > 200000
    v.to_s
  end

  # --gnu_version value (major*10000 + minor*100 + patch of -dumpfullversion), 150000 for clang without a version, or nil
  def gnu_version
    ver = begin
      out, _err, st = Open3.capture3(cxx, "-dumpfullversion")
      st.success? ? out.chomp : ""
    rescue SystemCallError
      ""
    end
    return "150000" if ver.empty? && dialect == "clang"
    return nil if ver.empty?

    maj, min, pat = ver.split(".")
    (maj.to_i * 10000 + min.to_i * 100 + pat.to_i).to_s
  end

  # What `uname FLAG` prints (-s or -m), once a process. Where the first uname of PATH is the system's program, Linux answers
  # from /proc with no process made (a compile asked six times, 1.3 ms each); a stand-in is run, as a test's must be. The
  # program is told from a stand-in by its size: a script that prints a name is a few lines, coreutils' uname is 35 kB (and
  # the file is not opened: a compiled helper reads a file whole, and a multi-call coreutils is 10 MB).
  # (/proc has the kernel's machine, which `linux32` changes for uname: such a process runs uname too.)
  UNAME_PROGRAM = 16_384
  def uname(flag)
    $host_sys_uname ||= {}
    $host_sys_uname[flag] ||= uname_proc(flag) || Open3.capture2("uname", flag).first.chomp
  end

  def uname_proc(flag)
    file = { "-s" => "/proc/sys/kernel/ostype", "-m" => "/proc/sys/kernel/arch" }[flag]
    return nil unless file && File.file?(file) && File.file?("/proc/self/personality")
    return nil unless File.read("/proc/self/personality").strip.to_i(16) % 256 == 0

    dir = ENV["PATH"].to_s.split(":").find { |d| !d.empty? && File.file?(File.join(d, "uname")) && File.executable?(File.join(d, "uname")) }
    return nil unless dir && File.size(File.join(dir, "uname")) >= UNAME_PROGRAM

    text = File.read(file).chomp
    text.empty? ? nil : text
  rescue SystemCallError
    nil
  end

  # host_qbe_target: QBE's default target for this host (arm64_apple, arm64, amd64_apple or amd64_sysv)
  def qbe_target
    m = uname("-m")
    s = uname("-s")
    case m
    when "arm64", "aarch64" then s == "Darwin" ? "arm64_apple" : "arm64"
    when "riscv64" then "rv64"
    else s == "Darwin" ? "amd64_apple" : "amd64_sysv"
    end
  end

  # the include directories of the host compiler's search list, one per entry (NFCXX_SYS_INCLUDES overrides them)
  def sys_includes(lang = "c++")
    if !ENV["NFCXX_SYS_INCLUDES"].to_s.empty?
      return ENV["NFCXX_SYS_INCLUDES"].split(":", -1)
    end

    cmd = lang == "c" ? (ENV["NFCXX_CC"].to_s.empty? ? $host_sys_cc : ENV["NFCXX_CC"]) : cxx
    # (asked twice a compile, for the same compiler and options: the second answer is the first)
    $host_sys_dirs ||= {}
    key = [cmd, *$host_sys_flags, lang].join("\0")
    return $host_sys_dirs[key].dup if $host_sys_dirs[key]

    _out, err, _st = Open3.capture3(cmd, *$host_sys_flags, "-E", "-x", lang, "-v", "-", stdin_data: "")
    dirs = []
    on = false
    err.each_line do |l|
      if l.include?("search starts here:") then on = true
      elsif l.include?("End of search list") then on = false
      elsif on && !l.include?("framework directory")
        dirs << (l.start_with?(" ") ? l.sub(/\A +/, "").chomp : l.chomp)
      end
    end
    $host_sys_dirs[key] = dirs.dup
    dirs
  rescue SystemCallError
    []
  end

  # The command line the bash scripts call (one function per run, the bash name and arguments); the status:
  #   ruby scripts/host-sys.rb host_dialect | host_clang_version | host_gnu_version | host_qbe_target
  #   ruby scripts/host-sys.rb host_sys_includes [c]      one directory per line
  #   ruby scripts/host-sys.rb abs_path PATH
  # The Ruby entry below and the compiled helper (host-sys-main.rb, scripts/nfcxx-mrbbc.rb) both run it.
  def main(argv)
    fn, *args = argv
    case fn
    when "abs_path"
      if args.empty?
        $stderr.write("host-sys: abs_path needs a path\n")
        return 1
      end
      puts abs_path(args[0])
    when "host_dialect"
      puts dialect
    when "host_clang_version"
      v = clang_version
      puts v if v
    when "host_gnu_version"
      v = gnu_version
      puts v if v
    when "host_qbe_target"
      puts qbe_target
    when "host_file_spelling"   # FILE [DIR...]
      puts file_spelling([args.fetch(0)], args.drop(1))
    when "host_sys_includes"
      sys_includes(args.fetch(0, "c++")).each { |d| puts d }
    else
      # the name as bytes, so the message is the same in any locale (and in the compiled helper)
      $stderr.write("host-sys: unknown function #{(fn && fn.b).inspect}\n")
      return 1
    end
    0
  end
end

exit HostSys.main(ARGV) if $PROGRAM_NAME == __FILE__
