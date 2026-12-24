# Path B link-time optimization: a virtual call with one known target (docs/notes/pathb-lto.md, "Virtual calls"). Used by
# scripts/pathb-lto-merge.rb on the text of the merged module, before the passes, and by scripts/pathb-lto-thin.rb on the
# units, with the classes of all of them, before it chooses what a unit imports.
#
# The module's vtables (_ZTV) say which function each class has in each slot, and its typeinfos (_ZTI) which class derives from
# which. Where every class of the module that the object of a virtual call can be has the same function in the call's slot, the
# call becomes
#
#     if (the function loaded from the vtable == that function) call that function; else call what was loaded
#
# and the inliner can take the direct call. The test stays: a class this link does not see (a plugin that dlopen loads, a shared
# library, a unit left out of the merge) takes the other arm, so nothing here assumes that the program is closed, and a wrong
# guess about the hierarchy costs time and not correctness.
# Left alone: a call whose target is not defined here, or is too large for the inliner to be likely to take it, and one whose
# result is not a number or a pointer (a struct returned through memory is fine: the call itself is then void).
require_relative "pathb-lto-constparam"

module PathbLtoDevirt
  module_function

  STR = /"(?:[^"\\]|\\.)*"/
  MAX_TARGET = 1500   # bytes of IR text: about what the inliner takes; a test before a call that stays a call gains nothing
  SIZES = { "bool" => 1, "char" => 1, "signed_char" => 1, "unsigned_char" => 1, "short" => 2, "unsigned_short" => 2, "int" => 4,
            "unsigned_int" => 4, "long" => 8, "unsigned_long" => 8, "long_long" => 8, "unsigned_long_long" => 8, "float" => 4,
            "double" => 8 }.freeze
  # points: offset of a base in the object => where its part of the vtable starts (the address point); words: byte offset in the
  # vtable => a function's name, or an Integer
  Vtable = Struct.new(:points, :words)
  WORD = "(?:long(?:_long)?|int)"   # the type of a vtable's words: long long on Windows, whose long has 4 bytes; int on C-SKY

  # The size of a pointer, from the LAYOUT line of the units (scripts/pathb-lto-merge.rb): 8, or 4 on a 32-bit target
  def layout=(layout)
    @word = layout.include?("(pointer 4)") ? 4 : 8
  end

  def word
    @word || 8
  end

  def vtable(text)
    v = Vtable.new({}, {})
    text.scan(/\((addr|scalar) (\d+) (?:#{WORD} (?:([&@])"((?:[^"\\]|\\.)*)" 0|\(const #{WORD} (-?\d+)\)))\)/) do |kind, at, sigil, name, number|
      at = at.to_i
      if kind == "scalar" then v.words[at] = number.to_i
      elsif sigil == "&" then v.words[at] = name
      else   # the typeinfo: the word before it is the offset to the top of the object, the functions follow
        v.points[-v.words[at - word].to_i] ||= at + word
      end
    end
    v
  end

  # The direct bases of the class whose typeinfo is TEXT: [[typeinfo name, offset, virtual], ...]
  def bases(text)
    kind = text[/__cxxabiv1\d+__(\w*class_type_info)E"/, 1].to_s
    names = text.scan(/\(addr (\d+) \S+(?: \S+)*? @"(_ZTI(?:[^"\\]|\\.)*)" 0\)/).to_h { |at, n| [at.to_i, n] }
    return names.values.map { |n| [n, 0, false] } if kind.start_with?("si_")
    names.map do |at, n|
      flags = text[/\(scalar #{at + word} #{WORD} \(const #{WORD} (-?\d+)\)\)/, 1].to_i
      [n, flags >> 8, flags & 1 == 1]
    end
  end

  # What the class T's vtable V has for each class its objects contain: yields the typeinfo name and the address point
  def subobjects(info, name, vt, offset, seen, &block)
    point = vt.points[offset]
    return if point.nil? || seen[[name, offset]]
    seen[[name, offset]] = true
    yield name, point
    (info[name] || []).each do |base, off, virt|
      if virt   # OFF is where the vtable has the base's offset
        off = vt.words[point + off]
        next unless off.is_a?(Integer)
      end
      subobjects(info, base, vt, offset + off, seen, &block)
    end
  end

  # typeinfo name => [[Vtable, address point], ...] of every class of the module that is or contains it, or false when the vtable
  # of one of them is not here
  def hierarchy(texts)
    info = {}
    tables = {}
    unseen = []
    texts.each do |t|
      if t.start_with?('(global "_ZTI') then info[t[STR][1...-1]] = bases(t)
      elsif t.start_with?('(global "_ZTV')
        name = "_ZTI#{t[STR][5...-1]}"
        first = t[/\A[^\n]*/]
        if first.include?("(extern)") then unseen << name
        else tables[name] = vtable(t)
        end
      end
    end
    all = {}
    tables.each { |name, vt| subobjects(info, name, vt, 0, {}) { |c, point| (all[c] ||= []) << [vt, point] } }
    unseen.each { |n| all[n] = false unless tables[n] }
    all
  end

  # The typeinfo's name of the struct NAME of the IR
  def typeinfo(name)
    name.start_with?("_Z") ? "_ZTI#{name[2..]}" : "_ZTI#{name.bytesize}#{name}"
  end

  # The expressions of TEXT from I to the ) that closes the form they are in, or nil
  def rest_of(text, i)
    PathbLtoConstParam.rest_of(text, i)
  end

  LET = /\(let (%\d+) (.*)/
  CALL = /\A(\s*)\((?:(let) (%\d+) |(eval) )/

  # The function that the slot K of an object of the struct STRUCT has in every class, or nil
  def target(all, struct, k)
    found = nil
    (all[typeinfo(struct)] || []).each do |vt, point|
      f = vt.words[point + word * k]
      return nil unless f.is_a?(String)
      next if f == "__cxa_pure_virtual"   # an abstract class: no object is just that, but while it is built or destroyed
      return nil if found && found != f
      found = f
    end
    found
  end

  # A function that a virtual call may be sent to: [its parameters, its result's type], or nil
  def signature(t)
    return nil unless t.start_with?("(function ") && t.bytesize <= MAX_TARGET && !t.include?("  (noinline)\n")
    ret = t[/^  \(ret (.*)\)$/, 1]
    from = t.index("\n  (params (")
    params = from && rest_of(t, from + 10)
    ret && params ? [params, ret] : nil
  end

  # TEXTS: the module's top-level forms, each a String. Changes the functions' in place; returns how many calls.
  # NFCXX_LTO_DEVIRT=0: none.
  def run(texts)
    return 0 if ENV["NFCXX_LTO_DEVIRT"] == "0"
    all = hierarchy(texts)
    return 0 if all.empty?
    defs = {}
    texts.each do |t|
      s = signature(t)
      defs[t[STR][1...-1]] = s if s
    end
    done = 0
    texts.each_with_index do |t, i|
      next unless t.start_with?("(function ") && t.include?("(index %")
      n = change(t, all, defs)
      next unless n
      texts[i] = n[0]
      done += n[1]
    end
    done
  end

  # The object a register's vtable word was loaded from, and the slot: [struct, k], or nil
  def slot_of(lets, reg)
    at = lets[reg].to_s[/\A.*\(load .* (%\d+)\)\)+\z/, 1]
    from = at && lets[at].to_s[/\(bitcast .* (%\d+)\)\)+\z/, 1]
    m = from && /\(index (%\d+) \(const int (\d+)\) #{word}\)/.match(lets[from].to_s)
    object = m && lets[m[1]].to_s[/\(load \(ptr \(const #{WORD}\)\) (%\d+)\)/, 1]
    struct = object && lets[object].to_s[/\A\(ptr (?:\(const )?\(struct "((?:[^"\\]|\\.)*)"\)/, 1]
    struct && [struct, m[2].to_i]
  end

  # The function T with its calls changed and their number, or nil when there is none
  def change(t, all, defs)
    lets = {}
    last = -1
    t.scan(LET) { |r, x| lets[r] = x }
    t.scan(/%(\d+)/) { |(n)| last = n.to_i if n.to_i > last }
    slots = []
    count = 0
    lines = t.lines
    lines.each_with_index do |line, at|
      next unless line.include?("(call ") && (m = CALL.match(line))
      text = line.chomp
      from = m.end(0)
      stop = PathbLtoConstParam.skip(text.b, from)
      if m[2]   # (let %N TYPE (call ...))
        type = text.b[from...stop]
        from = stop + 1
        stop = PathbLtoConstParam.skip(text.b, from)
      end
      call = text.b[from...stop].to_s
      next unless call.start_with?("(call ")
      parts = rest_of(call, 6)
      next unless parts && parts.size >= 3 && parts[1].match?(/\A%\d+\z/)
      struct, k = slot_of(lets, parts[1])
      name = struct && target(all, struct, k)
      params, ret = defs[name]
      next unless ret && ret.sub(/\A\(const (.*)\)\z/, '\1').b == parts[0]   # (a covariant result: another type)
      args = parts.drop(2)
      this = args.index { |a| !a.start_with?("(sret ") }
      next unless this && params.size == args.size && params[this].start_with?("(param %")
      want = rest_of(params[this].b, 7).to_a[2].to_s.sub(/\A\(const (.*)\)\z/, '\1')
      next unless want.start_with?("(ptr ") && args[this].match?(/\A%\d+\z/)
      if type
        size = type.start_with?("(ptr ") || type.match?(/\A(?:unsigned_)?long\z/) ? word : SIZES[type]
        next unless size
        slot = "$\"devirt.#{count}\""
        slots << "  (slot #{slot[1..]} #{type} #{size} #{size})\n"
      end
      same, self_, a, b = 4.times.map { |j| "%#{last + 1 + j}" }
      last += 4
      count += 1
      fn = rest_of(lets[parts[1]].b, 0)
      fn = fn ? fn[0] : lets[parts[1]].b[0...PathbLtoConstParam.skip(lets[parts[1]].b, 0)]
      direct = ["&\"#{name}\"", *args]
      direct[this + 1] = self_
      arm = lambda do |reg, callee|
        c = "(call #{parts[0]} #{callee.join(" ")})"
        type ? "(let #{reg} #{type} #{c})\n#{m[1]}    (store #{type} #{slot} #{reg})" : "(eval #{c})"
      end
      lines[at] = [
        "#{m[1]}(let #{same} bool (eq #{fn} #{parts[1]} &\"#{name}\"))\n",
        "#{m[1]}(if #{same}\n#{m[1]}  (then\n",
        "#{m[1]}    (let #{self_} #{want} (bitcast #{want} #{args[this]}))\n",
        "#{m[1]}    #{arm.(a, direct)})\n#{m[1]}  (else\n",
        "#{m[1]}    #{arm.(b, parts.drop(1))}))",
        type ? "\n#{m[1]}(let #{m[3]} #{type} (load #{type} #{slot}))" : "",
        text.b[(stop + 1)..], "\n"
      ].join.force_encoding(line.encoding)
    end
    return nil if count == 0
    first = lines.index { |l| l.start_with?("  (params") }
    first += 1 while lines[first + 1].match?(/\A  \((?:static|weak|noinline|always-inline|eh-|used|section|slot|system|user-system|unchecked|loc )/)
    lines.insert(first + 1, *slots)
    [lines.join, count]
  end
end
