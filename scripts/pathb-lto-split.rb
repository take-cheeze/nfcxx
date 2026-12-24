#!/usr/bin/env ruby
# Path B link-time optimization: cut an IR module into parts that are compiled side by side (docs/notes/pathb-lto.md,
# "Partitions").
#   scripts/pathb-lto-split.rb --parts=N [--min=BYTES] [--min-total=BYTES] --prefix=PATH MODULE.ir
#     --min: the least IR text of a part; --min-total: the least IR text of a module that is cut at all
# MODULE.ir is the merged module after the IR passes. Its functions go to N parts in the module's order, about the same
# amount of IR text each; PATH0.ir ... PATH<N-1>.ir are modules of their own:
#   - part 0 also has every object (global ...) and string (data ...) of the module, with their initializers;
#   - the other parts declare the objects and strings they name: (global NAME TYPE BYTES ALIGN [(thread)] (extern));
#   - every part has the module's (abi-type), (declare), (x87-thunk call|icall ...) and (extern) forms; an entry thunk
#     and an alias go with the function they name.
# Nothing else changes: a function keeps its linkage. An internal function, object or string that another part names is a
# local symbol of its part's object, so the caller makes it global there for the join (objcopy --globalize-symbols, the
# list PATH<K>.globalize), joins the parts' objects with ld -r, and makes the same names local again (PATH.localize).
# The parts must be compiled without the emitter's own pruning (pathb-ssa-build --no-prune): a definition that only another
# part names would be dropped.
# Standard output: the number of parts written (fewer than N for a small module, 0 when it is not cut). Exit status: 0;
# 3 the module has a form this script does not know (nothing written); 2 usage.
require_relative "pathb-lto-merge"

module PathbLtoSplit
  module_function

  STRING = PathbLtoMerge::STRING
  REF = PathbLtoMerge::REF
  # the least IR text worth a part of its own
  MIN_PART = 200_000
  LOC = /\(loc "(?:[^"\\]|\\.)*" \d+\)\s?/

  # (global NAME TYPE BYTES ALIGN ... INIT) as a declaration of the same object
  def extern_decl(form)
    first = form.text[/\A[^\n]*/]
    bare = first.gsub(STRING) { |m| "\"" + "S" * (m.bytesize - 2) + "\"" }
    at = [" (static)", " (weak)", " (weak attr)", " (thread)", " (init", " (unsupported init"].map { |m| bare.index(m) }.compact.min
    return nil unless at
    "#{first[0...at]}#{bare.include?(" (thread)") ? " (thread)" : ""} (extern))\n"
  end

  # (data NAME TYPE (string ...)) as a declaration: an object of that type (its size is the array's, which no use reads)
  def data_decl(form)
    first = form.text[/\A[^\n]*/]
    at = first.index(" (string ")
    return nil unless at
    "(global#{first[5...at]} 1 1 (extern))\n"
  end

  def main(argv)
    parts = 0
    min = MIN_PART
    least = 0
    prefix = nil
    file = nil
    argv.each do |a|
      if a.start_with?("--parts=") then parts = a.delete_prefix("--parts=").to_i
      elsif a.start_with?("--min=") then min = a.delete_prefix("--min=").to_i
      elsif a.start_with?("--min-total=") then least = a.delete_prefix("--min-total=").to_i
      elsif a.start_with?("--prefix=") then prefix = a.delete_prefix("--prefix=")
      else file = a
      end
    end
    unless parts >= 1 && prefix && file && File.file?(file)
      warn("usage: pathb-lto-split.rb --parts=N --prefix=PATH MODULE.ir")
      return 2
    end
    unit = PathbLtoMerge.parse_unit(file, 0)
    if unit.why
      warn("pathb-lto-split: #{file}: #{unit.why}")
      return 3
    end
    functions = unit.forms.select { |f| f.head == "function" }
    # A function's size is its text without the source locations of -g, so that -g does not move the cuts (or decide
    # whether a module is cut at all): the code must be the same with and without it.
    size = {}
    functions.each { |f| size[f] = f.text.gsub(LOC, "").bytesize }
    total = size.values.sum
    n = [parts, total / [min, 1].max, functions.size].min
    n = 0 if total < least
    if n < 2
      puts 0
      return 0
    end
    # the functions, in order, to parts of about total / n bytes
    part_of = {}
    k = 0
    filled = 0
    functions.each do |f|
      if filled >= total.to_f / n && k < n - 1
        k += 1
        filled = 0
      end
      part_of[f.name] ||= k
      filled += size[f]
    end
    out = Array.new(n) { [] }
    common = []
    objects = {}   # name => its definition (global or data), all in part 0
    unit.forms.each do |f|
      case f.head
      when "function" then out[part_of[f.name]] << f
      when "abi-type", "declare" then common << f
      when "global"
        if f.decl then common << f
        else
          objects[f.name] ||= f
          out[0] << f
        end
      when "data"
        objects[f.name] ||= f
        out[0] << f
      when "x87-thunk"
        if f.extra.start_with?("entry") then out[part_of[f.name] || part_of["\"__nfcxx_ldr_#{f.name[1...-1]}\""] || 0] << f
        else common << f
        end
      when "alias" then out[part_of[f.extra] || 0] << f
      else out[0] << f
      end
    end
    # what each part names
    calls = PathbLtoMerge.thunk_calls(common)   # (a part that calls through a thunk has the thunk, which calls the function)
    names = out.map do |forms|
      h = {}
      forms.each { |f| f.text.scan(REF) { |sigil, name| h[name] = true unless sigil.empty? } }
      h.keys.each { |n| h[calls[n]] = true if calls[n] }
      h
    end
    localize = {}
    n.times do |p|
      globalize = []
      out[p].each do |f|
        next unless PathbLtoMerge.internal?(f) && (0...n).any? { |q| q != p && names[q][f.name] }
        globalize << f.name[1...-1]
        localize[f.name[1...-1]] = true
      end
      text = unit.header.dup
      common.each { |f| text << f.text.rstrip << "\n" }
      if p > 0
        names[p].each_key do |name|
          f = objects[name]
          next unless f
          decl = f.head == "data" ? data_decl(f) : extern_decl(f)
          if decl.nil?
            warn("pathb-lto-split: #{file}: no declaration for #{name}")
            return 3
          end
          text << decl
        end
      end
      text << "\n"
      out[p].each { |f| text << f.text }
      File.binwrite("#{prefix}#{p}.ir", text)
      File.write("#{prefix}#{p}.globalize", globalize.map { |s| "#{s}\n" }.join)
    end
    File.write("#{prefix}.localize", localize.keys.map { |s| "#{s}\n" }.join)
    puts n
    0
  end
end

exit(PathbLtoSplit.main(ARGV)) if $PROGRAM_NAME == __FILE__
