# frozen_string_literal: true
#
# The mrbbc lowering's two dispatchers on csky: mrbbc_user_call_kw and mrbbc_user_yield are one compare and one call per
# method or block, which pathb-c-emit writes as a table of function pointers. Without it each entry costs a compare, a
# branch and a call sequence, a tenth of the engine's code. The forms are matched exactly; anything else is left to the
# emitter.
module PathbCskyDispatch
  module_function

  # [name, QBE IL] for a dispatcher's IR form, or nil. SYM maps a quoted IR name to its QBE symbol (without the sigil).
  def il(form, sym)
    name = form[1].raw.delete('"')
    stmts = form.drop(2).select { |s| s.is_a?(Array) && %w[let if eval return].include?(s[0]) }
    case name
    when "mrbbc_user_call_kw" then call_kw(name, stmts, sym)
    when "mrbbc_user_yield" then yield_(name, stmts, sym)
    end
  end

  # the callee's symbol and the arguments of (eval (call void &"f" args...)), or nil
  def call_of(s, sym)
    return unless s.is_a?(Array) && s[0] == "eval" && (c = s[1]).is_a?(Array) && c[0] == "call" && c[2].respond_to?(:sigil) &&
                  c[2].sigil == "&"

    [sym.call(c[2].raw), c.drop(3)]
  end

  # the pairs (let %b bool (eq TYPE %x (const TYPE k))) (if %b (then ... (return))), k from 0: each arm's calls
  def arms(stmts, x, sym)
    stmts.each_slice(2).with_index.map do |(l, i), k|
      return unless l.is_a?(Array) && l[0] == "let" && (e = l[3]).is_a?(Array) && e[0] == "eq" && e[2] == x &&
                    e[3].is_a?(Array) && e[3][0] == "const" && e[3][2] == k.to_s &&
                    i.is_a?(Array) && i.length == 3 && i[0] == "if" && i[1] == l[1] &&
                    (t = i[2]).is_a?(Array) && t[0] == "then" && t[-1] == ["return"]

      calls = t[1...-1].map { |s| call_of(s, sym) }
      return unless calls.all?

      calls
    end
  end

  def table(label, items)
    "section \".rodata\" data $#{label} = align 4 { #{items.join(", ")} }\n"
  end

  def bits(n)
    bytes = Array.new((n + 7) / 8, 0)
    n.times { |k| bytes[k >> 3] |= 1 << (k & 7) if yield(k) }
    bytes.map { |b| "b #{b}" }
  end

  # %bit: bit %k of $label
  def test_bit(label, k)
    "\t%o =w shr #{k}, 3\n\t%a =w add $#{label}, %o\n\t%b =w loadub %a\n\t%s =w and #{k}, 7\n\t%t =w shr %b, %s\n" \
      "\t%bit =w and %t, 1\n"
  end

  def call_kw(name, stmts, sym)
    args = %w[%1 %2 %3 %4 %5]
    return unless call_of(stmts[-2], sym)&.last == ["%0", *args]

    # an older lowering packs the positional and keyword counts into one argument first:
    # (let %6 long (wshl long %4 (const int 2))) (let %7 long (or long %6 %5)), the arms then pass %1 %2 %3 %7
    pre = +""
    value = args.to_h { |a| [a, "%p#{a[1..]}"] }
    body = stmts[0...-2]
    while (l = body.first).is_a?(Array) && l[0] == "let" && (e = l[3]).is_a?(Array) && %w[wshl or].include?(e[0])
      x, y = e.drop(2).map { |v| v.is_a?(Array) && v[0] == "const" ? v[2] : value[v] }
      return unless x && y

      value[l[1]] = "%c#{l[1][1..]}"
      pre << "\t#{value[l[1]]} =w #{e[0] == "or" ? "or" : "shl"} #{x}, #{y}\n"
      body = body.drop(1)
    end
    return unless body.length >= 32 && body.length.even?

    list = arms(body, "%0", sym)
    return unless list

    passed = nil

    # an entry calls its method with the dispatcher's arguments, or mrbbc_no_method with a name
    pruned = []
    entries = list.map.with_index do |calls, k|
      return unless calls.length == 1

      f, a = calls[0]
      if f != "mrbbc_no_method" && a.all? { |v| value.key?(v) } && (passed ||= a) == a
        "w $#{f}"
      elsif f == "mrbbc_no_method" && a.length == 2 && a[0] == "%2" && a[1].respond_to?(:sigil) && a[1].sigil == "@"
        pruned[k] = true
        "w $#{sym.call(a[1].raw)}"
      end
    end
    return unless entries.all? && passed

    n = entries.length
    native = call_of(stmts[-2], sym)[0]
    ps = (0..5).map { |i| "w %p#{i}" }.join(", ")
    [name, table("#{name}.tbl", entries) + table("#{name}.pruned", bits(n) { |k| pruned[k] }) +
      "export function $#{name}(#{ps}) {\n@start\n\t%in =w cultw %p0, #{n}\n\tjnz %in, @in, @out\n@in\n" +
      test_bit("#{name}.pruned", "%p0") +
      pre + "\t%x =w mul %p0, 4\n\t%e =w add $#{name}.tbl, %x\n\t%f =w loadw %e\n\tjnz %bit, @none, @call\n" \
      "@none\n\tcall $mrbbc_no_method(w %p2, w %f)\n\tret\n" \
      "@call\n\tcall %f(#{passed.map { |v| "w #{value[v]}" }.join(", ")})\n\tret\n" \
      "@out\n\tcall $#{native}(#{ps})\n\tret\n}\n"]
  end

  def yield_(name, stmts, sym)
    head = stmts.take(4)
    return unless stmts.length >= 37 && stmts.length.odd? && stmts[-1] == ["return"]

    getters = head.map do |l|
      next unless l[0] == "let" && (c = l[3]).is_a?(Array) && c[0] == "call" && c[2].respond_to?(:sigil) && c[3..] == ["%1"]

      sym.call(c[2].raw)
    end
    return unless getters.all? && head.map { |l| l[1] } == %w[%4 %5 %6 %7]

    list = arms(stmts[4...-1], "%4", sym)
    return unless list

    args = %w[%0 %2 %3 %5 %6 %7]
    enter = []
    entries = list.map.with_index do |calls, k|
      if calls.length == 2 && calls[0] == ["mrbbc_blk_enter", ["%1"]]
        enter[k] = true
        calls = calls.drop(1)
      end
      return unless calls.length == 1 && calls[0][1] == args

      "w $#{calls[0][0]}"
    end
    n = entries.length
    il = table("#{name}.tbl", entries)
    il << table("#{name}.enter", bits(n) { |k| enter[k] }) if enter.any?
    il << "export function $#{name}(w %p0, w %p1, w %p2, w %p3) {\n@start\n\t%id =w call $#{getters[0]}(w %p1)\n" \
          "\t%in =w cultw %id, #{n}\n\tjnz %in, @in, @out\n@in\n"
    if enter.any?
      il << test_bit("#{name}.enter", "%id") << "\tjnz %bit, @enter, @call\n@enter\n\tcall $mrbbc_blk_enter(w %p1)\n@call\n"
    end
    il << "\t%fr =w call $#{getters[1]}(w %p1)\n\t%hm =w call $#{getters[2]}(w %p1)\n\t%dp =w call $#{getters[3]}(w %p1)\n" \
          "\t%x =w mul %id, 4\n\t%e =w add $#{name}.tbl, %x\n\t%f =w loadw %e\n" \
          "\tcall %f(w %p0, w %p2, w %p3, w %fr, w %hm, w %dp)\n@out\n\tret\n}\n"
    [name, il]
  end
end
