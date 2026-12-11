#!/usr/bin/env ruby
# The source scans of nfcxx's C++ module build (docs/notes/modules.md), ported from nfcxx's bash mod_is_module_src,
# mod_decl_name, mod_imports and mod_check_src. Each reads the declarations at the start of a line only. The sources are
# read as bytes (any encoding, as grep reads them): a comment with a non-UTF-8 byte is not an error.
#
#   ruby scripts/nfcxx-modscan.rb is-module FILE   exit 0 when FILE declares or imports a module (grep's line test), 1 when
#                                                  not, 2 when FILE cannot be read (grep's status)
#   ruby scripts/nfcxx-modscan.rb decl-name FILE   prints NAME of "export module NAME;" (the first such line), or nothing
#   ruby scripts/nfcxx-modscan.rb imports FILE     prints each NAME of "import NAME;" / "export import NAME;"
#   ruby scripts/nfcxx-modscan.rb check FILE       refuses (exit 2, nfcxx's message on stderr) a module partition, a header
#                                                  unit, or an import of a standard library module
#
# The same functions are the module NfcxxModscan (scripts/nfcxx-modscan-core.rb), which scripts/nfcxx-modules.rb (its build)
# and scripts/nfcxx-modules-plan.rb (the driver's scans, made in its process) require.
# tests/nfcxx-modscan/run.sh checks each against the bash functions on the module sources and on edge cases.
require_relative "nfcxx-modscan-core"

if $PROGRAM_NAME == __FILE__
  cmd, path = ARGV
  # the scans read the file; a file that cannot be read is a status of its own (grep's 2), not a crash
  unless %w[is-module decl-name imports check].include?(cmd) && path
    warn "usage: nfcxx-modscan.rb is-module|decl-name|imports|check FILE"
    exit 2
  end
  case cmd
  when "is-module"
    begin
      exit(NfcxxModscan.module_src?(path) ? 0 : 1)
    rescue SystemCallError => e
      # grep's status for a file it cannot read (mod_is_module_src: a false test)
      warn "nfcxx-modscan: #{path}: #{SystemCallError.new(e.errno).message}"
      exit 2
    end
  when "decl-name"
    name = NfcxxModscan.decl_name(path)
    puts name if name
  when "imports" then NfcxxModscan.import_names(path).each { |name| puts name }
  when "check"
    rc, msg = NfcxxModscan.check_source(path)
    if rc != 0
      warn msg
      exit rc
    end
  end
end
