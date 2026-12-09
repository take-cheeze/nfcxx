#!/usr/bin/env ruby
# nfcc's Haskell inputs (experimental, docs/notes/haskell.md): a .hs (or literate .lhs) input is the Main module of a program. MicroHs
# (build/microhs/home/.mcabal/bin/mhs, scripts/setup-microhs.sh, with its installed packages) translates the whole program, with every module it imports, to one C
# file in a temporary directory, and that file takes the .hs input's place on the command line. A link also gets MicroHs's
# runtime (eval.c and main.c, compiled once per backend by nfcc itself into build/microhs/rts/BACKEND/libmhsrts.a) and -lm.
#
# Options of this step, taken out of the command line before nfcc sees it:
#   -Xmhs OPT       pass OPT to mhs (for example -Xmhs -XCPP, -Xmhs -iDIR)
#   --hs-runtime    link MicroHs's runtime although no .hs input is on the line (the link of objects made with -c)
#
#   NfccHs.rewrite(argv) -> the command line nfcc compiles, or raises NfccHs::Failed

require "fileutils"
require "rbconfig"
require "tmpdir"

module NfccHs
  ROOT = File.expand_path("..", __dir__)

  class Failed < StandardError
    attr_reader :status

    def initialize(message, status)
      super(message)
      @status = status
    end
  end

  # options whose value is the next argument, so that a value ending in .hs is not an input
  SEPARATE = %w[-o -I -D -U -L -l -x -include -imacros -isystem -iquote -idirafter -MF -MT -MQ -Xlinker -Xassembler
                -Xpreprocessor -u -T --param].freeze
  # options that end before the link: the runtime is not added
  NO_LINK = %w[-c -S -E -M -MM -fsyntax-only].freeze

  module_function

  def src = ENV["MICROHS_SRC"].to_s.empty? ? File.join(ROOT, "build/microhs-src") : ENV["MICROHS_SRC"]
  def prefix = File.join(ROOT, "build/microhs/home/.mcabal")
  def mhs = File.join(prefix, "bin/mhs")
  # the package directory of the install (base and the packages of scripts/setup-microhs.sh, precompiled)
  def packages = Dir.glob(File.join(prefix, "mhs-*")).select { |d| File.directory?(d) }.max.to_s
  def runtime_dir = File.join(src, "src/runtime")
  def runtime_includes = ["-I#{runtime_dir}", "-I#{runtime_dir}/unix"]

  # true when ARGV has something for this step to do
  def wanted?(argv)
    hs_inputs(argv).any? || argv.include?("--hs-runtime") || argv.include?("-Xmhs")
  end

  # the indexes of the .hs and .lhs inputs of ARGV
  def hs_inputs(argv)
    idx = []
    argv.each_with_index do |a, i|
      next unless (a.end_with?(".hs") || a.end_with?(".lhs")) && !a.start_with?("-")
      next if i > 0 && (SEPARATE.include?(argv[i - 1]) || argv[i - 1] == "-Xmhs")

      idx << i
    end
    idx
  end

  # the command line nfcc compiles; TMP holds the translation
  def rewrite(argv, tmp)
    mhs_opts = []
    runtime = false
    rest = []
    i = 0
    while i < argv.size
      a = argv[i]
      if a == "-Xmhs"
        raise Failed.new("nfcc: -Xmhs needs an argument", 2) if i + 1 >= argv.size

        mhs_opts << argv[i + 1]
        i += 2
        next
      end
      if a == "--hs-runtime"
        runtime = true
      else
        rest << a
      end
      i += 1
    end

    inputs = hs_inputs(rest)
    if inputs.size > 1
      raise Failed.new("nfcc: one Haskell Main module per command (#{inputs.map { |k| rest[k] }.join(", ")}); " \
                       "the modules it imports are found next to it or with -Xmhs -iDIR", 2)
    end
    linking = (rest & NO_LINK).empty?
    unless inputs.empty?
      check_built
      k = inputs[0]
      src_dir = File.dirname(rest[k])
      rest[k] = translate(rest[k], mhs_opts, tmp)
      # the translation is in TMP, so the headers that foreign imports name ("f.h f") are found next to the .hs source
      rest.concat(["-I#{src_dir}", *runtime_includes])
      runtime ||= linking
    end
    rest.concat([runtime_archive, "-lm"]) if runtime && linking
    rest
  end

  def check_built
    return if File.executable?(mhs) && !packages.empty?

    raise Failed.new("nfcc: MicroHs is not built; run scripts/setup-microhs.sh (docs/notes/haskell.md)", 2)
  end

  # the C translation of the program whose Main module is HS: TMP/<name>.c, so default object names are unchanged
  def translate(hs, mhs_opts, tmp)
    raise Failed.new("nfcc: #{hs}: No such file or directory", 1) unless File.file?(hs)

    out = File.join(tmp, "#{File.basename(hs).sub(/\.l?hs\z/, "")}.c")
    # mhs unliterates a .lhs file only when it finds it by module name, and then the module must be named after the file, so a
    # literate Main module is unliterated here (lines and columns kept) and given to mhs as a path
    target = hs.end_with?(".lhs") ? unliterate(hs, tmp) : hs
    # -a clears the package path (no ~/.mcabal of the user), -aDIR names the install's
    argv = [mhs, "-q", "-a", "-a#{packages}", "-i#{File.dirname(hs)}", *mhs_opts, target, "-o#{out}"]
    $stderr.puts(argv.join(" ")) if ENV["NFCC_HS_VERBOSE"].to_s == "1"
    raise Failed.new("", $?.exitstatus || 1) unless system(*argv)

    out
  end

  # TMP/lhs/<name>.hs: the code of the literate source LHS, Bird style ("> " lines) or \\begin{code} blocks, every other line
  # blank and the ">" a space, so mhs's line and column numbers are the .lhs file's
  def unliterate(lhs, tmp)
    in_code = false
    lines = File.readlines(lhs, chomp: true).map do |line|
      if in_code
        in_code = false if line.start_with?("\\end{code}")
        in_code ? line : ""
      elsif line.start_with?("\\begin{code}")
        in_code = true
        ""
      elsif line.start_with?(">")
        " #{line[1..]}"
      else
        ""
      end
    end
    dir = File.join(tmp, "lhs")
    FileUtils.mkdir_p(dir)
    path = File.join(dir, "#{File.basename(lhs, ".lhs")}.hs")
    File.write(path, lines.join("\n") + "\n")
    path
  end

  # build/microhs/rts/BACKEND/libmhsrts.a, built by nfcc (this driver) with the environment's backend when it is missing or
  # older than bin/mhs (scripts/setup-microhs.sh removes the directory when it rebuilds). LZMA is left out of the runtime: its
  # match finder uses SSE vector types that Path B does not have, and a program from mhs -o X.c does not use it.
  def runtime_archive
    backend = ENV["NFCXX_BACKEND"].to_s
    backend = "default" if backend.empty?
    dir = File.join(ROOT, "build/microhs/rts", backend)
    lib = File.join(dir, "libmhsrts.a")
    return lib if File.file?(lib) && File.mtime(lib) >= File.mtime(mhs)

    FileUtils.mkdir_p(dir)
    work = Dir.mktmpdir("rts.", dir)
    begin
      objs = %w[eval main].map do |name|
        obj = File.join(work, "#{name}.o")
        cmd = [RbConfig.ruby, File.join(ROOT, "scripts/nfcc.rb"), "-O2", "-w", "-DWANT_LZMA=0", *runtime_includes, "-c",
               File.join(runtime_dir, "#{name}.c"), "-o", obj]
        log = File.join(work, "#{name}.log")
        unless system(*cmd, out: log, err: [:child, :out])
          raise Failed.new("#{File.read(log)}nfcc: building MicroHs's runtime (#{name}.c) failed", 1)
        end

        obj
      end
      tmp_lib = File.join(work, "libmhsrts.a")
      raise Failed.new("nfcc: ar failed on MicroHs's runtime", 1) unless system("ar", "rcs", tmp_lib, *objs)

      File.rename(tmp_lib, lib) # atomic: a concurrent build replaces it with an equal archive
    ensure
      FileUtils.rm_rf(work)
    end
    lib
  end
end
