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

  module_function

  # each line of PATH as bytes (binary), as grep reads it; raises the system error when PATH cannot be read
  def each_line_bytes(path, &block)
    File.open(path, "rb") { |f| f.each_line(&block) }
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
