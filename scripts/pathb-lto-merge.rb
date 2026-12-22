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
# A unit is left out when: its layout line differs from the first unit's; it has a top-level form this script does not know;
# an (abi-type) of its own differs from a merged unit's of the same name; it needs a rename and has an inline asm block (the
# template may spell the name), or the name belongs to an alias or an x87 thunk.

module PathbLtoMerge
  module_function

  STRING = /"(?:[^"\\]|\\.)*"/
  REF = /([&@]?)("(?:[^"\\]|\\.)*")/
  KNOWN = %w[function global data declare abi-type x87-thunk alias contract].freeze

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
        # the linkage marker is one of the header lines, before the slots and statements
        t.each_line.first(16).each do |l|
          case l
          when "  (static)\n" then form.linkage = :static
          when "  (weak)\n" then form.linkage = :weak
          when "  (weak attr)\n" then form.linkage = :weakattr
          end
        end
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
      end
      unit.forms << form
    end
    # every name the unit spells as a symbol: definitions, and the operands &"f" and @"x"
    unit.forms.each do |f|
      next if f.head == "abi-type" || f.head == "contract"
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

  def internal?(form)
    form.linkage == :static && (form.head == "function" || form.head == "global" || form.head == "data")
  end

  # Decide which units join and which internal names each renames. Returns the joined units.
  def plan(units)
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
              abi[f.name] ||= f.text
              u.why = "its (abi-type #{f.name}) differs from another unit's" if abi[f.name] != f.text
            elsif internal?(f) && mentions[f.name] > 1
              u.renames[f.name] = "#{f.name[0...-1]}.lto#{u.index}\""
            end
          end
          unless u.renames.empty? || u.why
            asm = u.forms.any? { |f| f.head == "function" && f.text.include?("(asm-block ") }
            objects = u.forms.any? { |f| f.head != "data" && u.renames.key?(f.name) }
            u.why = "an inline asm block next to an internal name that another unit uses" if asm && objects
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

  # The merged module's text, or nil with a message when two units define the same strong symbol.
  def merge(joined)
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

    out = [joined[0].header.sub(/\A\(ir-module "(?:[^"\\]|\\.)*"/, '(ir-module "lto"')]
    out << "\n" unless out[0].end_with?("\n\n")
    seen = {}
    joined.each do |u|
      u.forms.each do |f|
        case f.head
        when "abi-type"
          next if seen[[:abi, f.name]]
          seen[[:abi, f.name]] = true
        when "x87-thunk"
          if f.extra.start_with?("entry")
            next unless best[f.name] && best[f.name][0] == u.index
          else
            next if seen[[:thunk, f.text]]
            seen[[:thunk, f.text]] = true
          end
        when "declare"
          next if best[f.name] || strong_decl[f.name] || seen[[:declare, f.name]]
          seen[[:declare, f.name]] = true
        when "global", "function", "alias"
          if f.decl
            next if best[f.name] || seen[[:extern, f.name]]
            next if f.linkage == :weak && strong_decl[f.name]
            seen[[:extern, f.name]] = true
          elsif !internal?(f)
            next unless best[f.name][0] == u.index
            next if seen[[:def, f.name]]   # a unit that defines a (weak) symbol twice keeps its first
            seen[[:def, f.name]] = true
          end
        end
        text = f.text
        unless u.renames.empty?
          text = rename(text, u.renames)
          if internal?(f) && u.renames.key?(f.name)
            text = text.sub(f.name) { u.renames[f.name] }
          end
        end
        out << text
        out << "\n" unless text.end_with?("\n")
      end
    end
    [out.join, nil]
  end

  def main(argv)
    out = nil
    files = []
    args = argv.dup
    until args.empty?
      a = args.shift
      case a
      when "-o" then out = args.shift
      when "--report" then nil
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
    joined = plan(units)
    text, clash = joined.size >= 2 ? merge(joined) : [nil, nil]
    units.each do |u|
      if u.why then puts "left #{u.path}: #{u.why}"
      elsif text then puts "merged #{u.path}"
      else puts "left #{u.path}: #{clash || "no other unit to merge it with"}"
      end
    end
    return 3 unless text
    File.binwrite(out, text)
    0
  end
end

exit(PathbLtoMerge.main(ARGV)) if $PROGRAM_NAME == __FILE__
