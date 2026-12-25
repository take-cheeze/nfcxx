#!/usr/bin/env ruby
# Path B link-time optimization: merge the IR modules of several translation units into one module (docs/notes/pathb-lto.md).
#   scripts/pathb-lto-merge.rb [--report] -o merged.ir a.ir b.ir ...
# The merged module is what scripts/pathb-cc.rb --lto-ir compiles, so the IR passes (the inliner first) see every unit.
# Standard output: one line per input, "merged FILE" or "left FILE: REASON" (a unit that cannot join stays an object of its
# own, which is always sound: the objects of -flto are complete objects). Exit status: 0 a module of two or more units was
# written; 3 nothing to merge (fewer than two units can join, or two units define the same strong symbol: the ordinary link
# then reports it); 2 a usage or input error.
#
# What a merge does to the text (the grammar is docs/notes/pathb-stage2.md, section 6):
#   - internal names ((static) functions and objects, and every (data ...) string) are per unit. One that another merged unit
#     also names is renamed NAME.ltoK (K: the unit's index) in its unit, at its definition and at each &"NAME" / @"NAME".
#   - COMDAT definitions ((weak)) of the same symbol: the first unit's is kept, as the link keeps one. A strong definition
#     replaces a (weak) or (weak attr) one, a (weak attr) one a (weak) one.
#   - (extern) declarations of an object the module now defines are dropped; else one is kept, a weak one only when every
#     unit declares it weak. (declare "f" (weak)) likewise: dropped when the module defines f or a unit refers to f without it.
#   - (abi-type ...) and (x87-thunk call ...) lines are kept once.
# --internalize=FILE (the link of a program; FILE: one symbol per line, the names that the other files of the link define or
# refer to): an external definition of the merged module, strong or COMDAT, whose name is not in FILE becomes (static). Then
# the passes treat it as any internal definition: one that every caller inlined is dropped, one with a single call is inlined
# whatever its size. Not for a (weak attr) definition, an alias or its target, a function with an x87 entry thunk, a (used)
# or (section ...) definition, one whose name is a word of an inline asm template, and not at all when a template may put a
# name together (asm_words).
# The count is the last line of standard output, "internal N".
# --device: the units are the device IR of .cu files (scripts/pathb-lto-cuda.rb). Without -flto the device code of each unit is
# a program of its own, so units may define the same function or kernel, strong (a kernel in a header two units include):
# each keeps its own, internal, under a name of its own (NAME__nfcxx_ltoK). --renames=FILE gets a line "K<tab>NAME<tab>NEW" for
# each renamed function. The passes over virtual calls and constant parameters do not run (a kernel has no call to look at).
# A unit is left out when: its layout line differs from the first unit's; it has a top-level form this script does not know;
# an (abi-type) of its own differs from a merged unit's of the same name; it needs a rename of a name that an
# inline asm template spells (or may spell: asm_words), or the name belongs to an alias or an x87 thunk.

require_relative "pathb-lto-constparam"
require_relative "pathb-lto-devirt"

module PathbLtoMerge
  module_function

  STRING = /"(?:[^"\\]|\\.)*"/
  REF = /([&@]?)("(?:[^"\\]|\\.)*")/
  KNOWN = %w[function global data declare abi-type x87-thunk alias contract asm-decl].freeze

  # A top-level form of a unit: its text, head, quoted name (with the quotes), and for definitions the linkage
  Form = Struct.new(:text, :head, :name, :linkage, :decl, :extra)

  Unit = Struct.new(:path, :index, :header, :layout, :forms, :refs, :fn_refs, :why, :renames)

  # The top-level forms: every line that starts with "(" starts one (nested lines are indented, strings escape newlines)
  def split_forms(text)
    forms = []
    start = nil
    pos = 0
    text.each_line do |line|
      if line.start_with?("(")
        forms << text[start...pos] if start
        start = pos
      end
      pos += line.bytesize
    end
    forms << text[start...pos] if start
    forms
  end

  # The symbols, quoted, that a file-scope asm block names when all it does is to make them external (libstdc++'s <iostream> has
  # .globl _ZSt21ios_base_library_initv, so that the link takes that object of the library), or nil for any other asm
  def asm_symbols(text)
    lines = [text[/\A\(asm-decl ([0-9a-f]*)\)/, 1].to_s].pack("H*").delete("\0").split(/[\n;]/).map(&:strip).reject(&:empty?)
    names = lines.map { |l| l[/\A\.glob(?:a?l)\s+([A-Za-z_.$][\w.$]*)\z/, 1] }
    names.include?(nil) ? nil : names.map { |n| "\"#{n}\"" }
  end

  # The linkage of a function form: the (static), (weak) or (weak attr) among the header forms that follow its (params ...),
  # before its first slot, in the front end's text (one header form per line) and in the text scripts/pathb-ir-opt.rb
  # writes (a function on one line). Other attributes may come first: (noinline) (static).
  def function_linkage(text)
    i = text.index("(params")
    return :strong unless i
    n = text.bytesize
    16.times do
      # to the end of the form that starts at i
      depth = 0
      while i < n
        c = text.getbyte(i)
        if c == 34   # a string: to its closing quote
          i += 1
          while i < n && text.getbyte(i) != 34
            i += 1 if text.getbyte(i) == 92
            i += 1
          end
        elsif c == 40 then depth += 1
        elsif c == 41
          depth -= 1
          break if depth == 0
        end
        i += 1
      end
      i += 1
      i += 1 while i < n && (text.getbyte(i) == 32 || text.getbyte(i) == 10)
      case text[i, 14].to_s
      when /\A\(static\)/ then return :static
      when /\A\(weak attr\)/ then return :weakattr
      when /\A\(weak\)/ then return :weak
      when /\A\(slot /, /\A[^(]/, "" then return :strong
      end
    end
    :strong
  end

  def parse_unit(path, index)
    text = File.binread(path)
    text.force_encoding("ASCII-8BIT")
    raw = split_forms(text)
    unit = Unit.new(path, index, nil, nil, [], {}, {}, nil, {})
    if raw.empty? || !raw[0].start_with?("(ir-module ")
      unit.why = "not a Path B IR module"
      return unit
    end
    unit.header = raw[0]
    unit.layout = raw[0][/\(layout .*\)\)\s*\z/m].to_s.strip
    raw.drop(1).each do |t|
      head = t[/\A\(([a-z0-9-]+)/, 1]
      unless KNOWN.include?(head)
        unit.why = "a top-level form (#{head}) that the merge does not know"
        return unit
      end
      first = t[/\A[^\n]*/]
      name = first[STRING]
      form = Form.new(t, head, name, :strong, false, nil)
      case head
      when "function"
        form.linkage = function_linkage(t)
      when "global"
        bare = first.gsub(STRING, "S")
        form.linkage = :static if bare.include?(" (static)")
        form.linkage = :weak if bare.include?(" (weak)")
        form.linkage = :weakattr if bare.include?(" (weak attr)")
        form.decl = bare.include?(" (extern)")
      when "data"
        form.linkage = :static
      when "x87-thunk"
        form.extra = first[/\A\(x87-thunk ([a-z]+)/, 1]
      when "alias"
        form.extra = first.scan(STRING)[1]
        form.linkage = :weak if first.gsub(STRING, "S") =~ / weak\)\s*\z/
      when "asm-decl"
        form.name = "\"\""
        form.extra = asm_symbols(t)
        unless form.extra
          unit.why = "a file-scope asm block"
          return unit
        end
      end
      unit.forms << form
    end
    # every name the unit spells as a symbol: definitions, and the operands &"f" and @"x"
    unit.forms.each do |f|
      next if f.head == "abi-type" || f.head == "contract"
      if f.head == "asm-decl"
        f.extra.each { |n| unit.refs[n] = true }
        next
      end
      unit.refs[f.name] = true
      unit.refs[f.extra] = true if f.head == "alias"
      f.text.scan(REF) do |sigil, name|
        next if sigil.empty?
        unit.refs[name] = true
        unit.fn_refs[name] = true if sigil == "&"
      end
    end
    unit
  end

  # The definition behind an x87 entry thunk F: the long double function's own code, __nfcxx_ldr_F (scripts/pathb-x87-thunks.rb)
  def thunk_body(name)
    "\"__nfcxx_ldr_#{name[1..]}"
  end

  # The symbols of the call thunks that FORMS describe => the function F each one calls, which no reference in the IR names:
  # __nfcxx_x87c_F, and __nfcxx_x87cv_F_SHAPE for a call of a variadic F (the shape is written as scripts/pathb-x87-thunks.rb does)
  def thunk_calls(forms)
    calls = {}
    forms.each do |f|
      next unless f.head == "x87-thunk"
      bare = f.name[1...-1]
      case f.extra
      when "call", "callc" then calls["\"__nfcxx_x87c_#{bare}\""] = f.name
      when "callv", "callvc"
        rest = f.text[/\A\(x87-thunk \w+ "(?:[^"\\]|\\.)*" ([^\n]*)\)/, 1].to_s
        shape = rest =~ /\A"([^"]*)" (\S+)\z/ ? "_A#{$1}R#{$2}" : "_I%sS%sV%s" % rest.split
        calls["\"__nfcxx_x87cv_#{bare}#{shape}\""] = f.name
      end
    end
    calls
  end

  # The words of the inline asm templates of the forms TEXTS that can be a symbol, quoted as the IR quotes a name (and without a
  # Mach-O symbol's underscore): {name => true}. nil when a template may spell a name that is not a word of it: an operand
  # printed next to a letter (sym%c0), an assembler macro, or a text that is not in hex.
  def asm_words(texts)
    words = {}
    texts.each do |text|
      next unless text.include?("(asm-block ")
      text.scan(/\(asm-block ("(?:[^"\\]|\\.)*")/) do |(quoted)|
        hex = quoted[1...-1]
        return nil unless hex.match?(/\A(?:[0-9a-f]{2})*\z/)
        code = [hex].pack("H*").delete("\0")
        return nil if code.include?("\\") || code.match?(/\.(?:macro|irpc?|rept|altmacro|include)\b/)
        code = code.gsub("%%", " %")
        return nil if code.match?(/[\w.$]%[a-zA-Z]?[\d\[]|%[a-zA-Z]?(?:\d+|\[\w+\])[A-Za-z_.$]/)
        code.scan(/[A-Za-z_.$][\w.$]*/) do |w|
          words["\"#{w}\""] = true
          words["\"#{w.delete_prefix("_")}\""] = true
        end
      end
    end
    words
  end

  def internal?(form)
    form.linkage == :static && (form.head == "function" || form.head == "global" || form.head == "data")
  end

  # --device: the strong functions and objects that several units define are internal to each
  def own_duplicates(units)
    count = Hash.new(0)
    strong = ->(f) { f.linkage == :strong && !f.decl && (f.head == "function" || f.head == "global") }
    units.each { |u| u.forms.select(&strong).map(&:name).uniq.each { |n| count[n] += 1 } unless u.why }
    units.each do |u|
      next if u.why
      u.forms.each do |f|
        next unless strong.(f) && count[f.name] > 1
        made = internal_text(f)
        next unless made   # (the merge then reports two strong definitions)
        f.text = made
        f.linkage = :static
      end
    end
  end

  # Decide which units join and which internal names each renames. Returns the joined units.
  def plan(units, suffix = ".lto")
    joined = units.reject(&:why)
    loop do
      break if joined.size < 2
      first = joined[0]
      dropped = false
      abi = {}
      mentions = Hash.new(0)
      joined.each { |u| u.refs.each_key { |n| mentions[n] += 1 } }
      joined.each do |u|
        u.renames = {}
        if u.layout != first.layout
          u.why = "its layout differs from #{File.basename(first.path)}'s"
        else
          u.forms.each do |f|
            if f.head == "abi-type"
              abi[f.name] ||= f.text.strip   # (the blank line before a function belongs to the form's text)
              u.why = "its (abi-type #{f.name}) differs from another unit's" if abi[f.name] != f.text.strip
            elsif f.head == "asm-decl"
              u.why = "a file-scope asm block that names an internal symbol" if u.forms.any? { |d| internal?(d) && f.extra.include?(d.name) }
            elsif internal?(f) && mentions[f.name] > 1
              u.renames[f.name] = "#{f.name[0...-1]}#{suffix}#{u.index}\""
            end
          end
          unless u.renames.empty? || u.why
            spelled = asm_words(u.forms.map(&:text))
            objects = u.forms.any? { |f| f.head != "data" && u.renames.key?(f.name) && (spelled.nil? || spelled[f.name]) }
            u.why = "an inline asm block next to an internal name that another unit uses" if objects
            u.forms.each do |f|
              next unless f.head == "alias" || f.head == "x87-thunk"
              hit = u.renames.key?(f.name) || (f.extra && u.renames.key?(f.extra))
              u.why = "an alias or x87 thunk of an internal name that another unit uses" if hit
            end
          end
        end
        dropped = true if u.why
      end
      break unless dropped
      joined = joined.reject(&:why)
    end
    joined
  end

  RANK = { strong: 3, weakattr: 2, weak: 1 }.freeze

  def rename(text, map)
    return text if map.empty?
    text.gsub(REF) do
      sigil = Regexp.last_match(1)
      name = Regexp.last_match(2)
      to = sigil.empty? ? nil : map[name]
      to ? "#{sigil}#{to}" : "#{sigil}#{name}"
    end
  end

  # FORM, an external definition, as an internal one
  def internal_text(form)
    text = form.text
    if form.head == "function"
      return text.sub("  (weak)\n", "  (static)\n") if form.linkage == :weak
      at = text.index("\n  (params")
      eol = at && text.index("\n", at + 1)
      return nil unless eol
      return text[0..eol] + "  (static)\n" + text[(eol + 1)..]
    end
    first = text[/\A[^\n]*/]
    bare = first.gsub(STRING) { |m| "\"" + "S" * (m.bytesize - 2) + "\"" }   # same length, no parentheses from names
    return text.sub(" (weak)", " (static)") if form.linkage == :weak && bare.index(" (weak)") == first.index(" (weak)")
    at = [" (thread)", " (init", " (unsupported init"].map { |m| bare.index(m) }.compact.min
    return nil unless at && form.linkage == :strong
    text[0...at] + " (static)" + text[at..]
  end

  # The merged module's text, or nil with a message when two units define the same strong symbol.
  # NAMED: nil, or the names that must stay external (--internalize).
  def merge(joined, named = nil, device = false)
    # the definition kept for each external symbol: [unit index, rank]
    best = {}
    clash = nil
    joined.each do |u|
      u.forms.each do |f|
        next unless %w[function global alias].include?(f.head)
        next if f.decl || internal?(f)
        rank = RANK.fetch(f.linkage)
        had = best[f.name]
        if had.nil? || rank > had[1]
          best[f.name] = [u.index, rank, f.head]
        elsif rank == 3 && had[1] == 3
          clash ||= f.name
        end
      end
    end
    return [nil, "#{clash} is defined by more than one unit"] if clash

    # weak references stay weak only when every unit that refers to the symbol declares it weak
    strong_decl = {}
    weak_decl = {}
    declared = {}
    joined.each do |u|
      mine = {}
      u.forms.each do |f|
        if f.head == "global" && f.decl
          (f.linkage == :weak ? weak_decl : strong_decl)[f.name] = true
        elsif f.head == "declare"
          mine[f.name] = true
          declared[f.name] = true
        end
      end
      u.fn_refs.each_key { |n| strong_decl[n] = true unless mine[n] || u.renames.key?(n) }
    end

    # --internalize: the names that may not become internal whatever the list says
    pinned = {}
    if named
      spelled = asm_words(joined.flat_map { |u| u.forms.map(&:text) })
      if spelled then pinned.merge!(spelled)
      else named = nil
      end
      joined.each do |u|
        u.forms.each do |f|
          pinned[f.name] = true if f.head == "alias" || f.head == "x87-thunk"
          # (only the thunk names the body, and another file may name the thunk)
          pinned[PathbLtoMerge.thunk_body(f.name)] = true if f.head == "x87-thunk" && f.extra.start_with?("entry")
          pinned[f.extra] = true if f.head == "alias"
          f.extra.each { |n| pinned[n] = true } if f.head == "asm-decl"
          pinned[f.name] = true if f.head == "function" && f.text.lines.first(16).any? { |l| l.start_with?("  (used)", "  (section ") }
          pinned[f.name] = true if f.head == "global" && f.text[/\A[^\n]*/].gsub(STRING, "S") =~ / \((?:used|section)\b/
        end
      end
    end
    internalized = 0

    out = [joined[0].header.sub(/\A\(ir-module "(?:[^"\\]|\\.)*"/, '(ir-module "lto"')]
    out << "\n" unless out[0].end_with?("\n\n")
    seen = {}
    joined.each do |u|
      u.forms.each do |f|
        case f.head
        when "abi-type"
          next if seen[[:abi, f.name]]
          seen[[:abi, f.name]] = true
        when "asm-decl"
          next if seen[[:asm, f.text.strip]]
          seen[[:asm, f.text.strip]] = true
        when "x87-thunk"
          if f.extra.start_with?("entry")
            body = best[PathbLtoMerge.thunk_body(f.name)]   # (the thunk of the definition that is kept)
            next unless body && body[0] == u.index
          else
            next if seen[[:thunk, f.text.strip]]
            seen[[:thunk, f.text.strip]] = true
          end
        when "declare"
          next if best[f.name] || strong_decl[f.name] || seen[[:declare, f.name]]
          seen[[:declare, f.name]] = true
        when "global", "function", "alias"
          if f.decl
            # (an alias has no type: the declaration stays next to it, as in a unit that is compiled by itself)
            next if (best[f.name] && best[f.name][2] != "alias") || seen[[:extern, f.name]]
            next if f.linkage == :weak && strong_decl[f.name]
            seen[[:extern, f.name]] = true
          elsif !internal?(f)
            next unless best[f.name][0] == u.index
            next if seen[[:def, f.name]]   # a unit that defines a (weak) symbol twice keeps its first
            seen[[:def, f.name]] = true
          end
        end
        text = f.text
        if named && !f.decl && !internal?(f) && (f.head == "function" || f.head == "global") && f.linkage != :weakattr &&
           !pinned[f.name] && !named[f.name[1...-1]]
          made = internal_text(f)
          if made
            text = made
            internalized += 1
          end
        end
        unless u.renames.empty?
          text = rename(text, u.renames)
          if internal?(f) && u.renames.key?(f.name)
            text = text.sub(f.name) { u.renames[f.name] }
          end
        end
        out << (text.end_with?("\n") ? text : "#{text}\n")
      end
    end
    return [out.join, nil, internalized, 0] if device
    PathbLtoDevirt.layout = joined[0].layout
    direct = PathbLtoDevirt.run(out)
    PathbLtoConstParam.run(out)
    [out.join, nil, internalized, direct]
  end

  # --units: a line "UNIT<tab>NAME" for each function, UNIT a list (0,2) for an inline function that several units have
  def unit_lines(joined)
    of = {}
    joined.each do |u|
      u.forms.each do |f|
        next unless f.head == "function"
        list = (of[(u.renames[f.name] || f.name)[1...-1]] ||= [])
        list << u.index unless list.last == u.index
      end
    end
    of.map { |name, list| "#{list.join(",")}\t#{name}\n" }.join
  end

  def main(argv)
    out = nil
    named_file = nil
    units_file = nil
    renames_file = nil
    device = false
    files = []
    args = argv.dup
    until args.empty?
      a = args.shift
      case a
      when "-o" then out = args.shift
      when "--report" then nil
      when "--device" then device = true
      when /\A--renames=/ then renames_file = a.delete_prefix("--renames=")
      when /\A--internalize=/ then named_file = a.delete_prefix("--internalize=")
      when /\A--units=/ then units_file = a.delete_prefix("--units=")
      when /\A-/ then (warn("pathb-lto-merge: unknown option #{a}"); return 2)
      else files << a
      end
    end
    if out.nil? || files.empty?
      warn("usage: pathb-lto-merge.rb -o merged.ir a.ir b.ir ...")
      return 2
    end
    missing = files.reject { |f| File.file?(f) }
    unless missing.empty?
      warn("pathb-lto-merge: no such file: #{missing[0]}")
      return 2
    end
    units = files.each_with_index.map { |f, i| parse_unit(f, i) }
    own_duplicates(units) if device
    joined = device ? plan(units, "__nfcxx_lto") : plan(units)
    named = nil
    if named_file
      unless File.file?(named_file)
        warn("pathb-lto-merge: no such file: #{named_file}")
        return 2
      end
      named = {}
      File.foreach(named_file, chomp: true) { |l| named[l] = true unless l.empty? }
    end
    text, clash, count, direct = joined.size >= 2 ? merge(joined, named, device) : [nil, nil, 0]
    units.each do |u|
      if u.why then puts "left #{u.path}: #{u.why}"
      elsif text then puts "merged #{u.path}"
      else puts "left #{u.path}: #{clash || "no other unit to merge it with"}"
      end
    end
    return 3 unless text
    puts "virtual #{direct}" if direct.positive?
    puts "internal #{count}" if named
    File.binwrite(out, text)
    # --units=FILE: the unit each function came from ("UNIT<tab>NAME", the name as the merged module has it), for the
    # inliner's budgets (scripts/pathb-ir-opt.rb --unit-budgets). The first unit that has a COMDAT function owns it.
    File.binwrite(units_file, unit_lines(joined)) if units_file
    File.binwrite(renames_file, joined.flat_map { |u| u.renames.map { |a, b| "#{u.index}\t#{a[1...-1]}\t#{b[1...-1]}\n" } }.join) if renames_file
    0
  end
end

exit(PathbLtoMerge.main(ARGV)) if $PROGRAM_NAME == __FILE__
