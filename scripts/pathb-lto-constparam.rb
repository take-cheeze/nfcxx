# Path B link-time optimization: a parameter that every call passes the same constant for (docs/notes/pathb-lto.md, "Constant
# parameters"). Used by scripts/pathb-lto-merge.rb and scripts/pathb-lto-thin.rb on the text of a module, before the passes.
#
# An internal function that nothing names but its direct calls is called from nowhere else. Where all these calls pass the
# same constant for a parameter, the store that puts the parameter in its slot at the function's entry stores that constant.
# The calls and the signature stay as they are; the back end folds what follows from the constant.
# Left alone: a function that is not (static), one whose name stands anywhere but as the callee of a (call ...), (used),
# (section), constructors and destructors, a variadic one, and a parameter with any use but the one store to its slot or with
# a constant whose type is not the parameter's own.
module PathbLtoConstParam
  module_function

  STR = /"(?:[^"\\]|\\.)*"/
  KEEP = ["  (used)", "  (section ", "  (constructor", "  (destructor", "  (weak"].freeze

  # The end of the expression that starts at I of TEXT, or nil
  def skip(text, i)
    unless text.getbyte(i) == 40   # (
      if text.getbyte(i) == 34 || text.getbyte(i + 1) == 34   # a string, or a name with its sigil
        m = STR.match(text, text.getbyte(i) == 34 ? i : i + 1)
        return m && m.end(0)
      end
      at = i
      at += 1 until [32, 41, 10, nil].include?(text.getbyte(at))
      return at > i ? at : nil
    end
    depth = 0
    while (at = text.index(/[()"]/, i))
      case text.getbyte(at)
      when 40 then depth += 1
      when 41
        depth -= 1
        return at + 1 if depth == 0
      else
        m = STR.match(text, at)
        return nil unless m && m.begin(0) == at
        i = m.end(0)
        next
      end
      i = at + 1
    end
    nil
  end

  # The expressions of TEXT from I to the ) that closes the form they are in, or nil
  def rest_of(text, i)
    out = []
    loop do
      i += 1 while [32, 10].include?(text.getbyte(i))
      return out if text.getbyte(i) == 41
      j = skip(text, i)
      return nil unless j
      out << text[i...j]
      i = j
    end
  end

  # TEXTS: the module's top-level forms, each a String. Changes the functions' in place; returns how many parameters.
  # NFCXX_LTO_CONST_PARAMS=0: none.
  def run(texts)
    return 0 if ENV["NFCXX_LTO_CONST_PARAMS"] == "0" || texts.any? { |t| t.include?("(asm-block ") }
    cands = {}   # name with its quotes => index in texts
    texts.each_with_index do |t, i|
      next unless t.start_with?("(function ")
      head = t.each_line.first(16)
      next unless head.include?("  (static)\n") && head.none? { |l| l.start_with?(*KEEP) }
      cands[t[STR].b] = i
    end
    return 0 if cands.empty?
    mentions = Hash.new(0)
    calls = Hash.new(0)
    args = {}   # name => the arguments every call so far agrees on (nil where they differ), or false
    texts.each do |orig|
      # (byte offsets: a UTF-8 string would be walked from its start for each)
      t = orig.b
      # (the name anywhere, with a sigil or not: an alias, a thunk or a form this script does not know may use it. A slot or
      # a string of the same spelling counts too, which only leaves the function alone.)
      t.scan(STR) { |n| mentions[n] += 1 if cands.key?(n) }
      at = 0
      while (at = t.index("(call ", at))
        at += 6
        j = skip(t, at)
        next unless j && t.getbyte(j + 1) == 38   # &
        name = t[(j + 2)...(skip(t, j + 1) || next)]
        next unless cands.key?(name)
        calls[name] += 1
        got = rest_of(t, j + 2 + name.bytesize)
        had = args[name]
        args[name] =
          if got.nil? || had == false || (had && had.size != got.size) then false
          elsif had.nil? then got.map { |a| a.start_with?("(const ", "(null ") ? a : nil }
          else had.each_with_index.map { |a, k| a == got[k] ? a : nil }
          end
      end
    end
    done = 0
    cands.each do |name, i|
      list = args[name]
      next unless list && list.any? && mentions[name] == calls[name] + 1   # (its definition)
      t = texts[i].b
      from = t.index("\n  (params")
      next unless from
      upto = skip(t, from + 3)
      params = upto && rest_of(t, from + 10)
      next unless params && params.size == list.size && params.all? { |p| p.start_with?("(param %") }
      sig = t[0...upto]
      body = t[upto..]
      changed = false
      params.each_with_index do |p, k|
        value = list[k]
        next unless value
        parts = rest_of(p, 7)   # %N "NAME" TYPE
        next unless parts && parts.size == 3
        reg, slot, type = parts
        next unless rest_of(value, value.start_with?("(const ") ? 7 : 6).to_a[0] == type
        store = "(store #{type} $#{slot} #{reg})"
        uses = body.gsub(STR, "\"\"").scan(/#{reg}(?![0-9A-Za-z_.])/).size
        next unless uses == 1 && body.scan(store).size == 1
        body = body.sub(store) { "(store #{type} $#{slot} #{value})" }
        changed = true
        done += 1
      end
      texts[i] = (sig + body).force_encoding(texts[i].encoding) if changed
    end
    done
  end
end
