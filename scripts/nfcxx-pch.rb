# frozen_string_literal: true

require "tmpdir"
require "fileutils"

# -x c++-header and -x c-header (docs/notes/cxx-driver.md): CMake's target_precompile_headers makes X.gch so and then compiles with
# -include X. When Path B's cpfe is built with fixed-address mmap (USE_FIXED_ADDRESS_FOR_MMAP=1, scripts/setup-pathb.sh), we emit a
# real EDG precompiled header at X.gch via --create_pch so subsequent -include X compiles auto-load it with --use_pch (and a gcc
# that meets it leaves it alone, as any X.gch it did not write). Otherwise (no Path B cpfe, or an older cpfe without fixed-address
# mmap, or NFCXX_NO_PCH=1) the header is compiled as a source for its errors and dependency file and X.gch is a line of text.
module NfcxxPch
  LANGUAGES = { "c++-header" => "c++", "c-header" => "c" }.freeze
  TEXT = "nfcxx: no precompiled header; the header itself is read\n"
  TAKES_VALUE = %w[-I -D -U -include -imacros -isystem -iquote -idirafter -MF -MT -MQ -o -x].freeze

  module_function

  # [the arguments that compile the header as a source, the output, input, lang], or nil when the arguments make no precompiled header
  def plan(args)
    header = false
    lang = nil
    out = input = nil
    list = args.each_with_index.map do |a, i|
      before = i.positive? ? args[i - 1] : ""
      language = before == "-x" ? a : a[/\A-x(.+)/, 1]
      if LANGUAGES.key?(language)
        header = true
        lang = LANGUAGES[language]
        next a.delete_suffix(language) + lang
      end
      out = a if before == "-o"
      out = a[2..] if a.start_with?("-o") && a.size > 2
      input = a if !a.start_with?("-") && !TAKES_VALUE.include?(before)
      a
    end
    return nil unless header && input && !args.include?("-E")

    list = ["-c", *list] unless list.include?("-c")
    list += ["-o", "#{input}.gch"] unless out
    [["-w", *list], out || "#{input}.gch", input, lang] # (its warnings come when it is included)
  end

  def cpfe_path
    env_cpfe = ENV["PATHB_CPFE"].to_s
    env_cpfe.empty? ? File.join(__dir__, "..", "build", "pathb", "cmake", "bin", "cpfe") : env_cpfe
  end

  # True when cpfe was built with USE_FIXED_ADDRESS_FOR_MMAP=1 (so --use_pch remaps cleanly under ASLR).
  def native_pch?(cpfe)
    return false if ENV["NFCXX_NO_PCH"] == "1" || !File.executable?(cpfe)

    File.binread(cpfe).include?("mmap_address\0")
  rescue SystemCallError
    false
  end

  # Rewrite ARGS (from plan) to compile an empty stub with -include INPUT and -o STUB_OBJ so cpfe creates a real PCH at OUT.
  def rewrite_for_pch(args, input, out, stub_src, stub_obj)
    out_args = []
    has_mt = false
    has_md = false
    i = 0
    while i < args.size
      a = args[i]
      if a == "-o"
        out_args.push("-o", stub_obj)
        i += 2
        next
      elsif a.start_with?("-o") && a.size > 2
        out_args.push("-o", stub_obj)
        i += 1
        next
      elsif a == "-MT" || a == "-MQ"
        has_mt = true
        out_args.push(a, args[i + 1].to_s)
        i += 2
        next
      elsif a.start_with?("-MT", "-MQ") && a.size > 3
        has_mt = true
      elsif a == "-MD" || a == "-MMD"
        has_md = true
      elsif TAKES_VALUE.include?(a)
        out_args.push(a, args[i + 1].to_s)
        i += 2
        next
      elsif a == input
        i += 1
        next
      end
      out_args << a
      i += 1
    end
    out_args.push("-MT", out) if has_md && !has_mt
    out_args.push("-include", input, stub_src)
  end

  # runs driver (a command) on the planned arguments; returns the status
  def run(driver, plan)
    args, out, input, lang = plan
    cpfe = cpfe_path
    if input && native_pch?(cpfe)
      abs_out = File.expand_path(out)
      FileUtils.mkdir_p(File.dirname(abs_out))
      FileUtils.rm_f(abs_out)
      ext = lang == "c" ? ".c" : ".cpp"
      status = nil
      Dir.mktmpdir("nfcxx-pch") do |tmp|
        stub_src = File.join(tmp, "pch_stub#{ext}")
        stub_obj = File.join(tmp, "pch_stub.o")
        File.write(stub_src, "")
        pch_args = rewrite_for_pch(args, input, out, stub_src, stub_obj)
        env = { "NFCXX_BACKEND" => "pathb", "NFCC_BACKEND" => "pathb", "NFCXX_PATHB_CREATE_PCH" => abs_out }
        system(env, *driver, *pch_args)
        status = $?.exitstatus || 128 + $?.termsig
      end
      # If cpfe succeeded without writing a PCH (e.g. an empty header with no tokens/directives), keep the stand-in text.
      File.write(out, TEXT) if status.zero? && !File.size?(abs_out)
      return status
    end

    # Path B's front end where it is built. Else the driver may use eccp (NFCXX_BACKEND=gcc), which takes no source named
    # X.hxx: the header is then what an empty source includes.
    if File.executable?(cpfe)
      system({ "NFCXX_BACKEND" => "pathb", "NFCC_BACKEND" => "pathb" }, *driver, *args)
      status = $?.exitstatus || 128 + $?.termsig
    else
      status = nil
      Dir.mktmpdir("nfcxx-pch") do |tmp|
        stub_src = File.join(tmp, "pch_stub#{lang == "c" ? ".c" : ".cpp"}")
        File.write(stub_src, "")
        system(*driver, *rewrite_for_pch(args, input, out, stub_src, File.join(tmp, "pch_stub.o")))
        status = $?.exitstatus || 128 + $?.termsig
      end
    end
    File.write(out, TEXT) if status.zero?
    status
  end
end
