#!/usr/bin/env ruby
# Path B link-time optimization, the thin mode (-flto=thin, docs/notes/pathb-lto.md, "Thin").
#   scripts/pathb-lto-thin.rb --prefix=PATH a.ir b.ir ...
# The units are not merged. Each stays a module of its own, PATH<K>.ir, and gets copies of the small functions of the other
# units that it calls, so that the inliner of its own compile can take them. The caller (scripts/pathb-lto.rb) compiles the
# modules side by side, joins their objects with ld -r and makes the names of PATH.localize local again.
#
# An imported copy is there for the inliner. The copy of a strong definition goes after it (PATH<K>.ir.imported lists them,
# scripts/pathb-ir-opt.rb --drop-imported): a call that stayed is a call of the other unit's function, as before. The copy
# of a COMDAT function stays if something still names it, and the link merges it with the other units' copies. Until the
# passes run, a copy is a (weak) definition. For the result to be an ordinary link of ordinary objects, everything a copy
# names must exist for the unit that has the copy:
#   - an external definition (strong) of any unit, and anything no unit defines: named as before, the link resolves it;
#   - a COMDAT definition ((weak) function or object) of the copy's unit: a unit that names one defines one, so it is copied
#     too, with what it names in turn. When that does not fit the budget, the function is not imported;
#   - an internal function or object ((static)) of the copy's unit: it becomes external there under a name of its own,
#     NAME.ltoK (K: that unit), a root of its unit, and the copy names it. PATH.localize lists these names;
#   - a string ((data ...)) of the copy's unit: the importing unit gets a string of its own (two copies of a literal may
#     be distinct objects);
#   - an (abi-type) or a declaration the importing unit lacks: copied.
# Not imported: a function over IMPORT_MAX bytes of IR text, (weak attr), noinline, a constructor or destructor, one with
# an inline asm block or an x87 thunk, one whose unit has an inline asm block and would have to export a name, and
# anything of a unit whose layout or (abi-type)s differ or that has a form this script does not know.
# --internalize=FILE (the names the rest of the link uses, as for scripts/pathb-lto-merge.rb): a definition that neither
# those nor another unit names becomes internal to its unit.
# Standard output: one line per unit, "unit K: N functions imported (B bytes), E names exported, I definitions made
# internal". Exit status: 0; 2 usage.
require_relative "pathb-lto-merge"
require_relative "pathb-lto-split"
require_relative "pathb-lto-devirt"

module PathbLtoThin
  module_function

  STRING = PathbLtoMerge::STRING
  REF = PathbLtoMerge::REF
  IMPORT_MAX = 4000        # bytes of IR text of one imported function
  BUDGET_MIN = 64 * 1024   # a unit may import this much, or half its own size when that is more

  Mod = Struct.new(:unit, :defs, :decls, :names, :asm, :exports, :imports, :size, :ok, :pinned, :internal)

  # The forms of a unit by name: defs (function, global definition, data), decls (extern global, declare, abi-type)
  def index(unit)
    m = Mod.new(unit, {}, {}, {}, false, {}, [], 0, unit.why.nil?, {}, {})
    unit.forms.each do |f|
      m.size += f.text.bytesize
      m.names[f.name] = true
      case f.head
      when "function"
        m.defs[f.name] ||= f
      when "data" then m.defs[f.name] ||= f
      when "global" then (f.decl ? m.decls : m.defs)[f.name] ||= f
      when "declare", "abi-type" then m.decls[[f.head, f.name]] ||= f
      when "alias", "x87-thunk"   # these spell a name without a sigil: it cannot be renamed
        m.pinned[f.name] = true
        m.pinned[f.extra] = true if f.head == "alias"
        m.pinned[PathbLtoMerge.thunk_body(f.name)] = true if f.head == "x87-thunk" && f.extra.start_with?("entry")
      when "asm-decl" then f.extra.each { |n| m.pinned[n] = true }
      end
    end
    # an inline asm template may spell a name: its words keep theirs, or all do (asm)
    spelled = PathbLtoMerge.asm_words(unit.forms.map(&:text))
    if spelled then m.pinned.merge!(spelled)
    else m.asm = true
    end
    m
  end

  def importable?(f)
    return false unless f.head == "function" && (f.linkage == :strong || f.linkage == :weak)
    return false if f.text.bytesize > IMPORT_MAX || f.text.include?("(asm-block ") || f.text.include?("__nfcxx_x87")
    f.text.each_line.first(16).none? { |l| l.start_with?("  (noinline)", "  (constructor", "  (destructor", "  (used)", "  (section ") }
  end

  # What unit TO needs in order to hold a copy of function F of unit FROM: [forms to add, names to export from FROM, bytes],
  # or nil when it cannot. PENDING: the names already being added to TO.
  def closure(f, from, to, pending, left)
    add = []
    exports = {}
    bytes = 0
    queue = [f]
    until queue.empty?
      g = queue.shift
      next if pending[g.name]
      pending[g.name] = true
      add << g
      bytes += g.text.bytesize
      return nil if bytes > left
      g.text.scan(REF) do |sigil, name|
        next if sigil.empty? || pending[name]
        d = from.defs[name]
        internal = d && (d.head == "data" || d.linkage == :static)
        mine = to.defs[name]
        if to.names[name] && !internal
          # the same external entity, unless this unit has an internal thing of that name: the copy would name that one
          return nil if mine && (mine.head == "data" || mine.linkage == :static)
          next
        end
        if d.nil?
          decl = from.decls[name]   # an (extern) object of another unit
          if decl
            pending[name] = true
            add << decl
          end
        elsif d.head == "data"
          pending[name] = true
          add << d
        elsif d.linkage == :static
          return nil if from.asm || from.pinned[name]   # the name would change in its unit: an asm template, an alias or a thunk may spell it
          exports[name] = true
          pending[name] = true
          add << d if d.head == "global"   # (as a declaration, below)
        elsif d.linkage == :weak
          return nil if d.head == "function" && !importable?(d)
          queue << d
        elsif d.head == "global"   # an external object of the unit: declared
          pending[name] = true
          add << d
        end
      end
      # the aggregate layouts and weak declarations the text needs
      from.decls.each do |key, form|
        next unless key.is_a?(Array) && g.text.include?(form.name) && !pending[key]
        mine = to.decls[key]
        return nil if mine && key[0] == "abi-type" && mine.text.strip != form.text.strip
        next if mine
        pending[key] = true
        add << form
      end
    end
    [add, exports, bytes]
  end

  # FORM of unit FROM as it stands in unit TO
  def imported_text(form, from)
    case form.head
    when "function"
      text = form.text
      text = text.sub(/^(  \(params[^\n]*\n)/) { "#{Regexp.last_match(1)}  (weak)\n" } if form.linkage == :strong
      text
    when "global"
      return form.text if form.decl || form.linkage == :weak
      PathbLtoSplit.extern_decl(form)   # an object the copy only names: external here
    else form.text
    end
  end

  def plan(mods)
    owner = {}   # external function name => [module, form]: a strong definition, else the first COMDAT one
    mods.each do |m|
      next unless m.ok
      m.defs.each do |name, f|
        next unless f.head == "function" && (f.linkage == :strong || f.linkage == :weak)
        had = owner[name]
        owner[name] = [m, f] if had.nil? || (f.linkage == :strong && had[1].linkage != :strong)
      end
    end
    first = mods.find(&:ok)
    return unless first

    mods.each do |m|
      next unless m.ok && m.unit.layout == first.unit.layout
      left = [BUDGET_MIN, m.size / 2].max
      wanted = {}
      m.unit.forms.each do |f|
        next unless f.head == "function"
        f.text.scan(REF) { |sigil, name| wanted[name] = true if sigil == "&" && !m.names[name] }
      end
      pending = {}
      cands = wanted.keys.map { |n| owner[n] }.compact.select { |h, f| h.unit.layout == m.unit.layout && importable?(f) }
      cands.sort_by { |_, f| f.text.bytesize }.each do |home, f|
        trial = pending.dup
        got = closure(f, home, m, trial, left)
        next unless got
        add, exports, bytes = got
        pending = trial
        left -= bytes
        exports.each_key { |n| home.exports[n] = true }
        add.each { |form| m.imports << [form, home] }
      end
    end
  end

  # Virtual calls with one known target among the classes of all units (scripts/pathb-lto-devirt.rb), and then the plan. The
  # target must be there for the unit that now names it: its own function, a strong one of another unit, or an inline
  # (COMDAT) one that it imports. (In its own unit an inline function may go with the vtable that names it.) Where that
  # import does not fit, the unit's calls stay as they were and the plan is made again. Returns how many calls changed.
  def plan_with_virtual_calls(mods)
    group = mods.select(&:ok)
    group = group.select { |m| m.unit.layout == group[0].unit.layout }
    PathbLtoDevirt.layout = group[0].unit.layout if group[0]
    all = ENV["NFCXX_LTO_DEVIRT"] == "0" ? {} : PathbLtoDevirt.hierarchy(group.flat_map { |m| m.unit.forms.map(&:text) })
    if all.empty?
      plan(mods)
      return 0
    end
    shared = {}   # name => [form, signature] of a function that another unit may name
    group.each do |m|
      m.defs.each do |name, f|
        next unless importable?(f) && (shared[name].nil? || f.linkage == :strong)
        s = PathbLtoDevirt.signature(f.text)
        shared[name] = [f, s] if s
      end
    end
    before = group.to_h { |m| [m.unit.index, m.unit.forms.map(&:text)] }
    refused = {}   # unit index => { name => true }
    loop do
      count = 0
      group.each do |m|
        sigs = Hash.new do |h, name|
          q = "\"#{name}\""
          mine = m.defs[q]
          h[name] = if refused.dig(m.unit.index, q) then nil
                    elsif mine then PathbLtoDevirt.signature(mine.text)
                    else shared[q]&.last
                    end
        end
        m.unit.forms.each do |f|
          next unless f.head == "function" && f.text.include?("(index %")
          got = PathbLtoDevirt.change(f.text, all, sigs)
          next unless got
          f.text = got[0]
          count += got[1]
        end
      end
      plan(mods)
      missing = 0
      group.each do |m|
        there = m.imports.to_h { |f, _| [f.name, true] }
        calls = {}
        m.unit.forms.each { |f| f.text.scan(REF) { |sigil, q| calls[q] = true if sigil == "&" } if f.head == "function" }
        calls.each_key do |q|
          f = shared[q]&.first
          next if f.nil? || f.linkage == :strong || m.names[q] || there[q] || refused.dig(m.unit.index, q)
          (refused[m.unit.index] ||= {})[q] = true
          missing += 1
        end
      end
      return count if missing == 0
      group.each { |m| m.unit.forms.zip(before[m.unit.index]) { |f, t| f.text = t } }
      mods.each do |m|
        m.imports.clear
        m.exports.clear
      end
    end
  end

  # --internalize: an external definition that no file outside the units names (NAMED) and no other unit names either,
  # its imports counted, is internal to its unit, where the pruning and the inliner then treat it as a static function.
  # Not with a unit this script cannot read or one with an inline asm block that may spell any name.
  def internalize(mods, named)
    return if mods.any? { |m| !m.ok || m.asm }
    seen = Hash.new(0)
    pinned = {}
    mods.each do |m|
      mine = {}
      m.names.each_key { |n| mine[n] = true }
      m.pinned.each_key { |n| pinned[n] = true }
      texts = m.unit.forms.map(&:text) + m.imports.map { |f, _| f.text }
      texts.each { |t| t.scan(REF) { |sigil, name| mine[name] = true unless sigil.empty? } }
      m.imports.each { |f, _| mine[f.name] = true }
      mine.each_key { |n| seen[n] += 1 }
    end
    mods.each do |m|
      m.defs.each do |name, f|
        next if f.head == "data" || f.linkage == :static || seen[name] != 1 || named[name[1...-1]] || pinned[name]
        if f.head == "function"
          next if f.text.each_line.first(16).any? { |l| l.start_with?("  (used)", "  (section ", "  (weak ") }
        else
          next if f.text[/\A[^\n]*/].gsub(STRING, "S") =~ / \((?:used|section)\b/
        end
        m.internal[name] = true
      end
    end
  end

  def new_name(name, k)
    "#{name[0...-1]}.lto#{k}\""
  end

  # The text of module M: its unit with the exported names renamed and external, then what it imports
  def text_of(m)
    k = m.unit.index
    map = {}
    m.exports.each_key { |n| map[n] = new_name(n, k) }
    out = [m.unit.header]
    m.unit.forms.each do |f|
      t = f.text
      t = PathbLtoMerge.internal_text(f) || t if m.internal[f.name] && m.defs[f.name].equal?(f)
      unless map.empty?
        t = PathbLtoMerge.rename(t, map)
        if map.key?(f.name) && (f.head == "function" || f.head == "global")
          t = t.sub(f.name) { map[f.name] }
          t = f.head == "function" ? t.sub("  (static)\n", "") : t.sub(" (static)", "")
        end
      end
      out << (t.end_with?("\n") ? t : "#{t}\n")
    end
    m.imports.each do |form, home|
      hk = home.unit.index
      hmap = {}
      home.exports.each_key { |n| hmap[n] = new_name(n, hk) }
      # the strings of the home unit that the copies name are this unit's own, under the home unit's suffix
      m.imports.each { |d, h| hmap[d.name] = new_name(d.name, hk) if h.equal?(home) && d.head == "data" }
      t = imported_text(form, home)
      next if t.nil?
      t = PathbLtoMerge.rename(t, hmap)
      t = t.sub(form.name) { hmap[form.name] } if hmap.key?(form.name) && (form.head == "data" || form.head == "global")
      out << (t.end_with?("\n") ? t : "#{t}\n")
    end
    PathbLtoConstParam.run(out)
    out.join
  end

  def main(argv)
    prefix = nil
    named_file = nil
    files = []
    argv.each do |a|
      if a.start_with?("--prefix=") then prefix = a.delete_prefix("--prefix=")
      elsif a.start_with?("--internalize=") then named_file = a.delete_prefix("--internalize=")
      else files << a
      end
    end
    if prefix.nil? || files.empty? || files.any? { |f| !File.file?(f) }
      warn("usage: pathb-lto-thin.rb --prefix=PATH a.ir b.ir ...")
      return 2
    end
    mods = files.each_with_index.map { |f, i| index(PathbLtoMerge.parse_unit(f, i)) }
    direct = plan_with_virtual_calls(mods)
    if named_file
      named = {}
      File.foreach(named_file) { |l| named[l.chomp] = true }
      internalize(mods, named)
    end
    localize = []
    mods.each_with_index do |m, i|
      if m.ok
        File.binwrite("#{prefix}#{i}.ir", text_of(m))
        m.exports.each_key { |n| localize << new_name(n, i)[1...-1] }
      else
        File.binwrite("#{prefix}#{i}.ir", File.binread(files[i]))   # a unit this script cannot read: as it is
      end
      fns = m.imports.select { |f, _| f.head == "function" }
      # the copies of another unit's strong definitions: for the inliner only (scripts/pathb-ir-opt.rb --drop-imported)
      gone = m.ok ? fns.select { |f, _| f.linkage == :strong }.map { |f, _| "#{f.name[1...-1]}\n" } : []
      File.write("#{prefix}#{i}.ir.imported", gone.join)
      puts "unit #{i}: #{fns.size} functions imported (#{fns.sum { |f, _| f.text.bytesize }} bytes), #{m.exports.size} names exported, " \
           "#{m.internal.size} definitions made internal"
    end
    puts "virtual #{direct}" if direct.positive?
    File.write("#{prefix}.localize", localize.map { |s| "#{s}\n" }.join)
    0
  end
end

exit(PathbLtoThin.main(ARGV)) if $PROGRAM_NAME == __FILE__
