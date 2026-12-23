#!/usr/bin/env ruby
# Class layout dumps for the C++ driver (docs/notes/layout-dump.md). The driver (scripts/nfcxx.rb) calls
# NfcxxLayoutDump.plan / strip before anything else; this file also runs as a program:
#
#   ruby scripts/nfcxx-layout-dump.rb [-I DIR] [-D M] [-std=c++NN] ... FILE.cpp ...   (dumps each file's classes to stdout)
#
# The spellings of the compilers' dump options (the article's list), each mapped to the same report
# (be/nfcxx_layout.c, built by scripts/setup-layout-edg.sh):
#
#   -fdump-record-layouts          clang -cc1          the record layouts (offsets, bases, the vtable pointer, sizes)
#   -fdump-vtable-layouts          clang -cc1          the virtual functions of each class
#   -fdump-lang-class              gcc                 the class report, to <stem>.class in the working directory
#   -fdump-lang-class=FILE         gcc                 the same, written to FILE (stdout and stderr name the streams)
#   /d1reportAllClassLayout        MSVC                the report for every class of the source
#   /d1reportSingleClassLayout<C>  MSVC                the report for class C only
#
# The report is nfcxx's own text (see be/nfcxx_layout.c): the offsets and sizes are the front end's, but the text is
# not the output of gcc, clang or MSVC. The dump covers C (.c) and C++ (.cpp .cc .cxx .C .c++) inputs; the others are skipped.
# The options that shape the front end (-I, -D, -U, -isystem, -include, -std=) are passed on, as the AST dump does.

require "fileutils"
require "open3"
require_relative "launch"
require_relative "host-sys"

module NfcxxLayoutDump
  ROOT = Launch.root_of(__FILE__)
  SOURCE_EXT = %w[.c .cpp .cc .cxx .C .c++].freeze
  DEFAULT_CPFE = File.join(ROOT, "build", "layout-edg", "cmake", "bin", "cpfe")
  DEFAULT_BASE = File.join(ROOT, "build", "layout-edg", "edg-base")

  # The dump request: what to print (records, vtables), which class (nil: all), where (:stdout, :stderr or a file), and
  # the front-end options and input files that the dump takes from the command line.
  Plan = Struct.new(:records, :vtables, :all, :class_name, :sink, :opts, :files, keyword_init: true)

  # Returns a Plan when argv has a dump option, else nil. Raises ArgumentError for a dump option it cannot use.
  def self.plan(argv)
    plan = nil
    opts = []
    files = []
    rest = argv.dup
    until rest.empty?
      a = rest.shift
      case a
      when "-fdump-record-layouts"
        plan = ensure_plan(plan); plan.records = true
      when "-fdump-vtable-layouts"
        plan = ensure_plan(plan); plan.vtables = true
      when "-fdump-lang-class"
        plan = ensure_plan(plan); plan.records = true; plan.sink = :per_file
      when /\A-fdump-lang-class=(.+)\z/
        plan = ensure_plan(plan); plan.records = true
        plan.sink = case $1
                    when "stdout" then :stdout
                    when "stderr" then :stderr
                    else $1
                    end
      when "/d1reportAllClassLayout"
        plan = ensure_plan(plan); plan.records = true; plan.all = true; plan.sink = :stdout
      when /\A\/d1reportSingleClassLayout(.+)\z/
        plan = ensure_plan(plan); plan.records = true; plan.class_name = $1; plan.sink = :stdout
      when "-I", "-isystem", "-include", "-D", "-U"
        opts << a << rest.shift.to_s
      when /\A-[IDU]./, /\A-isystem./, /\A-std=/
        opts << a
      else
        files << a unless a.start_with?("-") || a.start_with?("/d1")
      end
    end
    return nil unless plan

    plan.opts = opts
    plan.files = files
    plan.sink ||= :stdout
    plan.vtables ||= false
    plan
  end

  def self.ensure_plan(plan)
    plan || Plan.new(records: false, vtables: false, all: false, class_name: nil, sink: nil, opts: [], files: [])
  end

  # The command line without the dump options (the argument of -fdump-lang-class=FILE too, and the MSVC names).
  def self.strip(argv)
    out = []
    rest = argv.dup
    until rest.empty?
      a = rest.shift
      case a
      when "-fdump-record-layouts", "-fdump-vtable-layouts", "-fdump-lang-class", "/d1reportAllClassLayout"
        next
      when /\A-fdump-lang-class=/, /\A\/d1reportSingleClassLayout/
        next
      else
        out << a
      end
    end
    out
  end

  # The front-end options for one file: the dialect and the host's include paths, as scripts/nfcxx-ast-dump.rb sets them.
  def self.frontend_args(opts)
    std = nil
    rest = opts.dup
    keep = []
    until rest.empty?
      a = rest.shift
      if a.start_with?("-std=")
        std = a.delete_prefix("-std=")
      elsif a == "-I" || a == "-isystem"
        keep << "-I#{HostSys.abs_path(rest.shift.to_s)}"
      elsif a.start_with?("-I")
        keep << "-I#{HostSys.abs_path(a[2..])}"
      elsif a.start_with?("-isystem")
        keep << "-I#{HostSys.abs_path(a[8..])}"
      elsif a == "-D" || a == "-U"
        keep << a << rest.shift.to_s
      elsif a == "-include"
        keep.push("--preinclude", HostSys.abs_path(rest.shift.to_s))
      else
        keep << a
      end
    end
    mode = if std && std.match?(/\A(c\+\+|gnu\+\+)/)
             ["--c++#{std.sub(/\A.*?\+\+/m, "")}", "--g++"]
           else
             ["--c++17", "--g++"]
           end
    gnu = HostSys.gnu_version
    [mode, (gnu ? ["--gnu_version=#{gnu}"] : []), keep]
  end

  # Runs the front end on one file. Returns [stdout, status]; the diagnostics go to stderr.
  def self.dump_file(cpfe, base, plan, file)
    f = Launch.realpath!(file)
    c_source = File.extname(f) == ".c"
    mode, gnu_opts, opts = frontend_args(plan.opts)
    # a C file is read in C mode (what nfcxx-ast-dump.rb uses): the C11 dialect with GNU extensions, __STRICT_ANSI__ off
    mode = ["--c11", "--gcc", "-U__STRICT_ANSI__"] if c_source
    sys_inc = HostSys.sys_includes(c_source ? "c" : "c++").reject(&:empty?).map { |d| "--sys_include=#{d}" }
    env = { "NFCXX_LAYOUT_RECORDS" => plan.records ? "1" : "", "NFCXX_LAYOUT_VTABLES" => plan.vtables ? "1" : "",
            "NFCXX_LAYOUT_CLASS" => plan.class_name.to_s, "NFCXX_LAYOUT_ALL" => plan.all ? "1" : "" }
    run = lambda do |used|
      Open3.capture3(env, cpfe, "-D__CHAR_BIT__=8", *mode, "--wdir", "/", *gnu_opts, *used, *opts, *sys_inc,
                     "--sys_include=#{base}/include", f, chdir: base)
    end
    out, err, st = c_source ? run.call([]) : HostSys.used_templates { |used| run.call(used) }
    $stderr.write(err)
    [out, st.exitstatus || 128 + (st.termsig || 0)]
  end

  # Runs the dump for every C++ input. Returns the first non-zero status, else 0.
  def self.run(plan)
    cpfe = Launch.env_or("LAYOUT_EDG_CPFE", DEFAULT_CPFE)
    base = Launch.env_or("LAYOUT_EDG_BASE", DEFAULT_BASE)
    unless File.executable?(cpfe)
      warn "nfcxx: layout dump: the front end is not built; run scripts/setup-layout-edg.sh"
      return 2
    end
    inputs = plan.files.select { |f| SOURCE_EXT.include?(File.extname(f)) }
    if inputs.empty?
      warn "nfcxx: layout dump: no C or C++ input (#{SOURCE_EXT.join(" ")}); nothing dumped"
      return 0
    end
    status = 0
    File.write(plan.sink, "") if plan.sink.is_a?(String)   # a file: start it empty, the inputs append
    inputs.each do |file|
      out, code = dump_file(cpfe, base, plan, file)
      status = code unless code.zero?
      next unless code.zero?

      case plan.sink
      when :stdout then $stdout.write(out)
      when :stderr then $stderr.write(out)
      when :per_file then File.write(File.basename(file, ".*") + ".class", out)
      else File.write(plan.sink, out, mode: "a")
      end
    end
    status
  end
end

if $PROGRAM_NAME == __FILE__
  plan = NfcxxLayoutDump.plan(["-fdump-record-layouts", *ARGV])
  exit NfcxxLayoutDump.run(plan)
end
