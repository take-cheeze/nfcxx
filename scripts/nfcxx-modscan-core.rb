# The source scans of nfcxx's C++ module build (scripts/nfcxx-modscan.rb is their command line, and its header says what each
# one does). A file of its own so that a compiled helper (scripts/nfcxx-mrbbc.rb: nfcxx-modules-plan) takes the scans without
# the command line.
module NfcxxModscan
  DECL_NAME = /\A[ \t]*export[ \t]+module[ \t]+([A-Za-z_][A-Za-z0-9_.]*)[ \t]*;/
  IMPORT = /\A[ \t]*(?:export[ \t]+)?import[ \t]+([A-Za-z_][A-Za-z0-9_.]*)[ \t]*;/
  PARTITION = /\A[ \t]*(?:export[ \t]+)?module[ \t]+[A-Za-z_][A-Za-z0-9_.]*[ \t]*:/
  HEADER_UNIT = /\A[ \t]*(?:export[ \t]+)?import[ \t]+[<"]/
  # mod_is_module_src's line test (the bash grep -E: [[:space:]] is space, tab, newline, vertical tab, form feed, carriage return)
  MODULE_LINE = /\A[[:space:]]*(?:export[[:space:]]+)?(?:module|import)[[:space:]]+[A-Za-z_<"]/

  # what a line can have before a raw string that is no part of it: a comment, a string or a character (its digits' separators are not)
  RAW_TOKEN = %r{//|/\*.*?(?:\*/|\z)|(?:\b(?:u8|[uUL])?R)"([^()\\\s"]*)\(|"(?:\\.|[^"\\])*"|(?<![0-9A-Za-z_])'(?:\\.|[^'\\])*'}n

  module_function

  # each line of PATH as bytes (binary), as grep reads it, but the lines that begin inside a raw string (protobuf's tests have
  # .proto files in them, with `import "..."`); raises the system error when PATH cannot be read
  def each_line_bytes(path)
    close = nil
    File.open(path, "rb") do |f|
      f.each_line do |line|
        at = 0
        if close
          at = line.index(close)
          next unless at

          at += close.bytesize
        else
          yield line
        end
        close = line.include?('R"') ? raw_open(line, at) : nil
      end
    end
  end

  # the end `)DELIM"` of the raw string that LINE leaves open, looking from AT, or nil
  def raw_open(line, at)
    while (m = RAW_TOKEN.match(line, at))
      return nil if m[0] == "//"

      at = m.end(0)
      next unless m[1]

      close = ")#{m[1]}\""
      at = line.index(close, at)
      return close unless at

      at += close.bytesize
    end
    nil
  end

  # true when some line of FILE is a module declaration or import (mod_is_module_src)
  def module_src?(path)
    each_line_bytes(path) do |line|
      return true if MODULE_LINE.match?(line)
    end
    false
  end

  # the NAME of the first "export module NAME;" line, or nil
  def decl_name(path)
    each_line_bytes(path) do |line|
      m = DECL_NAME.match(line)
      return m[1] if m
    end
    nil
  end

  # every NAME of an "import NAME;" / "export import NAME;" line, in order
  def import_names(path)
    names = []
    each_line_bytes(path) do |line|
      m = IMPORT.match(line)
      names << m[1] if m
    end
    names
  end

  # [status, message]: [0, nil] when the source is accepted, else [2, nfcxx's message] for a partition, a header unit or an
  # import of a standard library module
  def check_source(path)
    each_line_bytes(path) do |line|
      return [2, "nfcxx: #{path}: module partitions are not supported yet (docs/notes/modules.md)"] if PARTITION.match?(line)
      return [2, "nfcxx: #{path}: header units are not supported yet (docs/notes/modules.md)"] if HEADER_UNIT.match?(line)
    end
    import_names(path).each do |name|
      next unless name == "std" || name.start_with?("std.")

      return [2, "nfcxx: #{path}: import #{name}: the standard library modules are not built yet (docs/notes/modules.md)"]
    end
    [0, nil]
  end
end
