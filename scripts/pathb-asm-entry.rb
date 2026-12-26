# frozen_string_literal: true
# An entry of the assembly cache (docs/notes/mrustc-speed.md, "The assembly cache"): the assembly of one function or static
# with the data that is its own. The translator (scripts/monomir-function-cache.rb) and the SSA step
# (scripts/pathb-function-cache.rb) both read them; the second writes them.
#
# An entry is a file named by its key in the directory of a version, which is in the build's cache directory or in the store
# that all programs share (NFCXX_ASM_SHARED, empty or unset: none; "The assembly that all programs share", there).
require "digest"

module PathbAsmEntry
  Entry = Struct.new(:weak, :deps, :refs, :data, :text)
  # The one binary crate of a program is `bin` in mangled names: what names it is of no use to another program.
  PROGRAM = /c[A-Z]3bin/
  # The helper of the checked operations, which the SSA step writes in each module that calls it (weak): "check" of
  # scripts/pathb-ssa-build for x86-64, which tests/mrustc/run-shared.sh compares with this one.
  CHECK = ["\t.text", "\t.weak pathb_check", "\t.type pathb_check, @function", "pathb_check:", "\ttestl %edi, %edi",
           "\tje .Lpathb_check_ok", "\tsubq $8, %rsp", "\tcall abort", ".Lpathb_check_ok:", "\tret",
           "\t.size pathb_check, .-pathb_check"].join("\n").freeze
  # The one of a full fence ("fence" there), which the drop of every Arc calls.
  FENCE = ["\t.text", "\t.weak __pathb_fence", "\t.type __pathb_fence, @function", "__pathb_fence:", "\tmfence", "\tret",
           "\t.size __pathb_fence, .-__pathb_fence"].join("\n").freeze
  # Those that the text of an entry may call: they come with it.
  HELPERS = { "pathb_check" => CHECK, "__pathb_fence" => FENCE }.freeze

  module_function

  # The shared store's directory of the version that DIR is of, or nil.
  def shared(dir)
    root = ENV["NFCXX_ASM_SHARED"].to_s
    root.empty? ? nil : File.join(root, File.basename(dir))
  end

  def paths(dir, key)
    other = shared(dir)
    own = File.join(dir, key)
    other ? [own, File.join(other, key)] : [own]
  end

  # The text of the entry KEY after its checksum line, from the first place that has a whole one; nil when none has.
  def body(dir, key)
    paths(dir, key).each do |path|
      # (in a session the worker has read and checked the entries of the last build: $nfcxx_asm_entries; and where both steps
      # run in one process the second takes what the first read)
      known = ($nfcxx_asm_entries && $nfcxx_asm_entries[path]) || ($nfcxx_asm_read && $nfcxx_asm_read[path])
      return known if known
      next unless File.file?(path)

      checksum, text = File.binread(path).split("\n", 2)
      next unless text && checksum == Digest::SHA256.hexdigest(text)

      ($nfcxx_asm_read ||= {})[path] = text
      return text
    end
    nil
  rescue SystemCallError
    nil
  end

  # The helpers that TEXT calls, but for those that HAVE has.
  def helpers(text, have = {})
    HELPERS.map { |name, code| !have.key?(name) && text.include?(name) ? "#{code}\n" : "" }.join
  end

  # The names that the entry with this text refers to (as `parse` reads them, and nothing else).
  def refs(body)
    first = body.index("\nrefs ") or return []

    body[first + 6...body.index("\n", first + 1)].split
  end

  def parse(body)
    deps_line, weak, refs_line, count, rest = body.split("\n", 5)
    return nil unless deps_line.start_with?("deps") && refs_line.start_with?("refs") && rest

    deps = {}
    deps_line.split.drop(1).each do |dep|
      name, key = dep.split("=", 2)
      deps[name.gsub("$", "_x24_")] = key
    end
    data = {}
    Integer(count).times do
      head, rest = rest.split("\n", 2)
      label, size = head.split(" ", 2)
      size = Integer(size)
      data[label] = rest.byteslice(0, size)
      rest = rest.byteslice(size, rest.bytesize)
    end
    Entry.new(weak == "weak", deps, refs_line.split.drop(1), data, rest.dup.force_encoding("UTF-8"))
  rescue ArgumentError, NoMethodError
    nil
  end

  # The assembly of ENTRIES (a list of [the symbol, its entry]) and the labels of the data in it. KNOWN: data that the
  # module defines itself (the copies of a literal have one name). apart: the text is an object of its own, so what the rest of
  # the module can name is visible: a static function is weak there, as it is in the parts of a module (monomir_write_parts).
  def text(entries, known = {}, apart: false)
    out = +""
    seen = known.dup
    entries.each do |sym, entry|
      out << entry.text << "\n\n"
      out << ".weak #{sym}\n" if entry.weak || (apart && !entry.text.include?(".globl "))
      entry.data.each do |label, text|
        next if seen.key?(label)

        seen[label] = true
        out << text << "\n\n"
      end
    end
    [out, seen]
  end
end
