# frozen_string_literal: true

# -x c++-header and -x c-header (docs/notes/cxx-driver.md): CMake's target_precompile_headers makes X.gch so and then compiles with
# -include X. No header is precompiled here: -include X reads X itself, as gcc does without an X.gch. So the header is compiled as a
# source, for its errors and its dependency file, and the output is a line of text, for the build system that waits for the file
# (a gcc that meets it leaves it alone, as any X.gch it did not write).
module NfcxxPch
  LANGUAGES = { "c++-header" => "c++", "c-header" => "c" }.freeze
  TEXT = "nfcxx: no precompiled header; the header itself is read\n"
  TAKES_VALUE = %w[-I -D -U -include -imacros -isystem -iquote -idirafter -MF -MT -MQ -o -x].freeze

  module_function

  # [the arguments that compile the header as a source, the output], or nil when the arguments make no precompiled header
  def plan(args)
    header = false
    out = input = nil
    list = args.each_with_index.map do |a, i|
      before = i.positive? ? args[i - 1] : ""
      language = before == "-x" ? a : a[/\A-x(.+)/, 1]
      if LANGUAGES.key?(language)
        header = true
        next a.delete_suffix(language) + LANGUAGES[language]
      end
      out = a if before == "-o"
      out = a[2..] if a.start_with?("-o") && a.size > 2
      input = a if !a.start_with?("-") && !TAKES_VALUE.include?(before)
      a
    end
    return nil unless header && input && !args.include?("-E")

    list = ["-c", *list] unless list.include?("-c")
    list += ["-o", "#{input}.gch"] unless out
    [["-w", *list], out || "#{input}.gch"] # (its warnings come when it is included)
  end

  # runs driver (a command) on the planned arguments; returns the status
  def run(driver, plan)
    args, out = plan
    # Path B's front end where it is built: eccp (NFCXX_BACKEND=gcc, the default on macOS) takes no source named X.hxx
    cpfe = File.join(__dir__, "..", "build", "pathb", "cmake", "bin", "cpfe")
    system(File.executable?(cpfe) ? { "NFCXX_BACKEND" => "pathb" } : {}, *driver, *args)
    status = $?.exitstatus || 128 + $?.termsig
    File.write(out, TEXT) if status.zero?
    status
  end
end
