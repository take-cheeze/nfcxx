# Bodies for the standard library's iterator adaptors and other functions that call closures, for
# scripts/monomir-to-pathb.rb --borrow (docs/notes/mrustc-borrowck.md, "Closures").
#
# A summary cannot say what `for_each(f)` does: it calls the program's code, with what the iterator yields and what
# the closure captured. So each such function that the program calls gets a small MIR body here, in place of the
# library's own (which is written with unsafe code, or in terms of other library functions), and is checked like a
# program function: the closure's inferred summary says what a call of it reads, writes, keeps and returns.
#
# A body does what the function may do, in every order it may do it in: a loop that takes some item, any number
# of times, and calls the closure on it. How many items there are, and what a predicate said, is not known: such a
# branch tests an unknown bool. What item a chain of adaptors yields is a function of its own for each adaptor
# (`item`), with the adaptor as its `&mut` argument, which asks the inner iterator's:
#
#   item(m: &mut Map<I, F>) -> B { let x = item(&mut m.iter); (m.f)(x) }
#
# The innermost iterators (a slice's, a Vec's, a range, a str's) hold their items in the model of monomir-std.rb,
# and a trusted summary takes one out.
#
# A function whose iterator, closure or result is of a kind not known here gets no body, and its caller is refused.
module MonomirIter
  Unsupported = Class.new(StandardError)

  ADAPTOR = /\AZRG4cE9core0_0_04iter8adapters\w*?\d(Map|Filter|FilterMap|Enumerate|Zip|Rev|Cloned|Copied|Take|Skip|Chain|TakeWhile|SkipWhile|MapWhile|Inspect|StepBy|Fuse)\dg/
  # Methods of the generic Iterator trait that build an adaptor from their arguments.
  BUILDERS = %w[map filter filter_map enumerate zip rev cloned copied take skip chain take_while skip_while map_while inspect step_by].freeze
  # Those that take items and give one back, or none.
  PICKS = %w[next next_back last nth min max find min_by_key max_by_key min_by max_by find_map].freeze
  SCANS = %w[for_each any all position rposition count sum product].freeze
  SORTS = %w[sort_by sort_by_key sort_by_cached_key sort_unstable_by sort_unstable_by_key binary_search_by binary_search_by_key].freeze
  # Safe code of the library that only matches on its argument and calls the closure: its own body is checked.
  OWN = /\A<core::(?:option::Option|result::Result)<.*>>::(?:map|and_then|unwrap_or_else|unwrap_or|or_else|ok_or|ok_or_else|map_or|map_or_else|filter|is_some_and|is_none_or|is_ok_and|is_err_and|map_err)(?:<.*>)?\z|\A<& ?(?:mut )?"bin#"::\S*closure#.* as core::ops::function::Fn(?:Mut|Once)?<.*>>::call\w*\z/m

  # A body under construction.
  class Body
    attr_reader :vars

    def initialize
      @lets = []
      @blocks = [[]]
      @vars = {}
    end

    def let(type)
      name = "var#{@lets.length}"
      @lets << "\tlet #{name}: #{type};\n"
      @vars[name] = type
      name
    end

    def add(line)
      @blocks[-1] << "\t\t#{line}\n"
    end

    def assign(type, rhs)
      v = let(type)
      add("ASSIGN #{v} = #{rhs};")
      v
    end

    # The label of a block to come, for a branch to it; `start` begins it.
    def label
      @labels = (@labels || 0) + 1
      "@L#{@labels}@"
    end

    def start(label)
      @blocks << []
      (@at ||= {})[label] = @blocks.length - 1
    end

    def call(dest, name, args)
      after = label
      add("CALL #{dest} = #{name}(#{args.map { |a| "#{a}, " }.join}) goto #{after} else #{after}")
      start(after)
    end

    def text
      code = @blocks.each_with_index.map { |lines, i| "\t#{i}: {\n#{lines.join}\t}" }.join("\n")
      (@at || {}).each { |label, i| code = code.gsub(label, i.to_s) }
      "#{@lets.join}#{code}"
    end
  end

  module_function

  # Adds to FUNCTIONS (entries {header:, body:}) the bodies for the library functions that the program's functions call,
  # and returns the names of those to check. PATHS and SIGS are MonomirStd's (name => path, name => [params, ret]).
  def expand(functions, types, paths, sigs, program, summary)
    @types = types
    @paths = paths
    @sigs = sigs
    @items = {}
    @tuples = {}
    @closures = nil
    @made = 0
    by_name = {}
    functions.each { |fn| by_name[pb_sym(fn[:header][/\A[^\s(]+/])] = fn if fn[:body] }
    checked = {}
    seen = {}
    work = by_name.keys.select { |n| program.call(n) }
    until work.empty?
      fn = by_name[work.pop]
      fn[:body].scan(/^\s*CALL .+? = ([^\s("]+)\(/).flatten.uniq.each do |raw|
        name = pb_sym(raw)
        next if seen[name]
        seen[name] = true
        path = @paths[name]
        next if path.nil? || program.call(name)
        @pending = []
        params, ret = @sigs[name]
        body = nil
        if path.match?(OWN)
          body = by_name[name] && by_name[name][:body] unless summary.call(name)
        else
          kept = @items.dup
          begin
            body = write(path, params.map(&:strip), ret.strip) unless summary.call(name)
          rescue Unsupported
            @items = kept
            body = nil
          end
        end
        next unless body
        (@pending + [[raw, params, ret, body]]).each do |n, ps, r, text|
          entry = by_name[pb_sym(n)]
          functions << (by_name[pb_sym(n)] = entry = {}) unless entry
          entry[:header] = "#{n}(#{ps.join(', ')}): #{r}"
          entry[:body] = text
          checked[pb_sym(n)] = true
          work << pb_sym(n)
        end
      end
    end
    checked
  end

  # Whether PATH is a program closure's own function.
  def closure_call?(path)
    !path.nil? && path.match?(/\A<"bin#"::\S*closure#\S*.* as core::ops::function::Fn(?:Mut|Once)?<.*>>::call\w*\z/m)
  end

  def refuse
    raise Unsupported
  end

  def fresh(params, ret)
    @made += 1
    name = "ZRnfcxxiter#{@made}"
    @sigs[name] = [params, ret]
    name
  end

  # The body for the library function of PATH, or nil when it is none of these.
  def write(path, params, ret)
    if (m = path.match(/\A<(?:.*) as core::iter::traits::(?:iterator::Iterator|double_ended::DoubleEndedIterator)>::(\w+)(?:<.*>)?\z/m))
      what = m[1]
      return builder(params, ret) if BUILDERS.include?(what)
      return nil unless PICKS.include?(what) || SCANS.include?(what) || %w[fold collect].include?(what)
      return pick(what, params, ret) if PICKS.include?(what)
      return scan(params, ret) if SCANS.include?(what)
      return fold(params, ret) if what == 'fold'
      return collect(params, ret)
    end
    return into_iter(params, ret) if path.match?(/\A<(?:core::(?:iter::adapters|str::iter|slice::iter)|(?:std|alloc)::collections::(?!.*(?:Hash|BTree)(?:Map|Set)<))::.* as core::iter::traits::collect::IntoIterator>::into_iter\z/m)
    return collect(params, ret) if path.match?(/ as core::iter::traits::collect::FromIterator<.*>>::from_iter<.*>\z/m)
    return extend(params) if path.match?(/\A<alloc::vec::Vec<.*> as core::iter::traits::collect::Extend<.*>>::extend<.*>\z/m)
    return elements(params, ret) if (m = path.match(/\A<\[.*\]>::(\w+)<.*>\z/m)) && SORTS.include?(m[1])
    return elements(params, ret) if path.match?(/\A<alloc::vec::Vec<.*>>::(?:retain|retain_mut|dedup_by_key)<.*>\z/m)
    nil
  end

  def drop(b, place, type)
    t = @types[type]
    b.add("DROP #{place};") if t && t[:drop]
  end

  # An unknown bool, tested: the block that follows is where it is true. Returns the label of the other.
  def maybe(b)
    c = b.let('bool')
    b.call(c, MonomirStd.synthetic('nfcxx::any', [], 'bool'), [])
    yes = b.label
    no = b.label
    b.add("IF #{c} goto #{yes} else #{no}")
    b.start(yes)
    no
  end

  # A loop over the items of the iterator at PLACE, of type ITER, any number of them: yields the local that holds one.
  def each_item(b, place, iter)
    head = b.label
    b.add("GOTO #{head}")
    b.start(head)
    over = maybe(b)
    x, type = take(b, place, iter)
    yield x, type
    b.add("GOTO #{head}")
    b.start(over)
  end

  def take(b, place, iter)
    if iter.match?(/\A&mut /)
      place = "(*#{place})"
      iter = iter.sub(/\A&mut /, '')
    end
    name, type = item(iter)
    p = b.assign("&mut #{iter}", "&mut #{place}")
    x = b.let(type)
    b.call(x, name, [p])
    [x, type]
  end

  def scalar?(type)
    MonomirStd::SCALARS.include?(type)
  end

  # Whether TYPE names a type of the program.
  def program?(type)
    type.include?('D3bin')
  end

  # Sets RETURN to a value of TYPE of which nothing is known but that it holds no reference.
  def unknown(b, dest, type)
    return b.add("ASSIGN #{dest} = ( );") if type == '()'
    refuse if MonomirStd.borrowing?(type, @types)
    b.call(dest, MonomirStd.synthetic('nfcxx::any', [], type), [])
  end

  def variants(type)
    type.match?(/\AZRG2cE9core0_0_0(?:6option6Option1|6result6Result2)g/) && @types[type] ? @types[type][:fields] : refuse
  end

  # The T of an Option<T>.
  def some(type)
    refuse unless type.match?(/\AZRG2cE9core0_0_06option6Option1g/) && @types[type] && @types[type][:params]
    @types[type][:params][0].strip
  end

  def field(type, wanted)
    i = @types[type][:fields].index { |f| f[:type].strip == wanted }
    i || refuse
  end

  # `at` a field I of the place PLACE: the dump separates the fields after the first by a space.
  def at(place, i)
    place.match?(/(?:\A|[^\d.])(?:\w+)\.\d+(?: \.\d+)*\z/) || place.match?(/\)\.\d+(?: \.\d+)*\z/) ? "#{place} .#{i}" : "#{place}.#{i}"
  end

  # The program function that is the body of closure type F, as [how, name]: the least that rustc made of it.
  def closure(f)
    unless @closures
      @closures = {}
      @paths.each do |name, path|
        how = path[/ as core::ops::function::Fn(?:Mut|Once)?<.*>>::(call|call_mut|call_once)\z/m, 1]
        next unless how && @sigs[name]
        self_type = @sigs[name][0][0].to_s.strip.sub(/\A&(mut |move )?\s*/, '')
        (@closures[self_type] ||= {})[how] = name
      end
    end
    found = @closures[f] || refuse
    how = %w[call call_mut call_once].find { |h| found[h] }
    [how, found[how]]
  end

  # Calls the closure at PLACE, of type F, with the locals ARGS. Returns the local that holds the result, and its type.
  def invoke(b, place, f, args)
    if (m = f.match(/\A&(?:mut )?(.*)\z/m))
      return invoke(b, "(*#{place})", m[1].strip, args)
    end
    if f.start_with?('fn ') && !f.include?('(')
      name = pb_sym(f.sub('fn ', '').strip)
      refuse unless @sigs[name] && @sigs[name][0].length == args.length
      ret = @sigs[name][1].strip
      return [result(b, f.sub('fn ', '').strip, args, ret), ret]
    end
    how, name = closure(f)
    params, ret = @sigs[name]
    ret = ret.strip
    tuple = params[1].strip
    t = b.assign(tuple, "( #{args.map { |a| "#{a}, " }.join})")
    raw = name.gsub('__DOLLAR__', '$')
    env = how == 'call_once' ? place : b.assign("&#{'mut ' if how == 'call_mut'}#{f}", "&#{'mut ' if how == 'call_mut'}#{place}")
    [result(b, raw, [env, t], ret), ret]
  end

  def result(b, name, args, ret)
    refuse if ret == '!'
    v = b.let(ret)
    b.call(v, name, args)
    v
  end

  def tuple(parts)
    key = parts.join(', ')
    return @tuples[key] if @tuples[key]
    found = @types.keys.find { |n| n.start_with?('ZRTT') && @types[n][:fields].map { |f| f[:type].strip } == parts }
    unless found
      off = 0
      align = 1
      fields = parts.map do |p|
        s, a = type_size_align(p, @types)
        off = (off + a - 1) / a * a
        align = a if a > align
        f = {off: off, type: p}
        off += s
        f
      end
      found = "ZRTTnfcxx#{@tuples.length}"
      # (Its drop, if a part has one, would need glue that the dump does not have.)
      refuse if parts.any? { |p| @types[p] && @types[p][:drop] }
      @types[found] = {size: (off + align - 1) / align * align, align: align, fields: fields, drop: nil, tag: nil, copy: false}
    end
    @tuples[key] = found
  end

  # The function that gives an item of an iterator of type ITER, passed by `&mut`, and the item's type.
  def item(iter)
    @items[iter] ||= make_item(iter)
  end

  def make_item(iter)
    t = @types[iter] || refuse
    kind = iter[ADAPTOR, 1]
    return base_item(iter, t) unless kind
    b = Body.new
    fields = t[:fields].map { |f| f[:type].strip }
    params = (t[:params] || []).map(&:strip)
    refuse if params.empty?
    if kind == 'Chain'
      parts = fields.each_index.map { |i| [i, some(fields[i])] }
      other = maybe(b)
      x, type = take(b, "(*arg0).#{parts[0][0]}@1 .0", parts[0][1])
      b.add("ASSIGN RETURN = =#{x};")
      b.add('RETURN')
      b.start(other)
      y, second = take(b, "(*arg0).#{parts[1][0]}@1 .0", parts[1][1])
      refuse unless second == type
      b.add("ASSIGN RETURN = =#{y};")
      b.add('RETURN')
      return finish(b, iter, type)
    end
    if kind == 'Fuse'
      x, type = take(b, "(*arg0).0@1 .0", some(fields[0]))
      b.add("ASSIGN RETURN = =#{x};")
      b.add('RETURN')
      return finish(b, iter, type)
    end
    x, type = take(b, "(*arg0).#{field(iter, params[0])}", params[0])
    rhs = "=#{x}"
    case kind
    when 'Map'
      y, type = invoke(b, "(*arg0).#{field(iter, params[1])}", params[1], [x])
      rhs = "=#{y}"
    when 'FilterMap', 'MapWhile'
      f = params[1]
      y, opt = invoke(b, "(*arg0).#{field(iter, f)}", f, [x])
      type = some(opt)
      # (A None is another item's turn: only a Some comes out.)
      yes = b.label
      no = b.label
      b.add("SWITCH #{y} { #{no}, #{yes} }")
      b.start(no)
      b.add('DIVERGE')
      b.start(yes)
      rhs = "=#{y}@1 .0"
    when 'Filter', 'TakeWhile', 'SkipWhile', 'Inspect'
      r = b.assign("&#{type}", "&#{x}")
      y, out = invoke(b, "(*arg0).#{field(iter, params[1])}", params[1], [r])
      drop(b, y, out)
    when 'Enumerate'
      n = b.let('usize')
      unknown(b, n, 'usize')
      type = tuple(['usize', type])
      rhs = "( #{n}, #{x}, )"
    when 'Zip'
      i = field(iter, params[1])
      i = fields.each_index.find { |j| fields[j] == params[1] && j != field(iter, params[0]) } || refuse if params[0] == params[1]
      y, second = take(b, "(*arg0).#{i}", params[1])
      type = tuple([type, second])
      rhs = "( #{x}, #{y}, )"
    when 'Cloned', 'Copied'
      refuse unless type.match?(/\A&(?!mut |move )/)
      inner = type.sub(/\A&\s*/, '')
      refuse if MonomirStd.holds_unsafe_cell?(inner, @types)
      # (A program's Clone may put the references anywhere.)
      refuse if kind == 'Cloned' && program?(inner) && MonomirStd.borrowing?(inner, @types)
      y = b.let(inner)
      b.call(y, MonomirStd.synthetic('nfcxx::clone', [type], inner), [x])
      type = inner
      rhs = "=#{y}"
    end
    b.add("ASSIGN RETURN = #{rhs};")
    b.add('RETURN')
    finish(b, iter, type)
  end

  def finish(b, iter, type)
    params = ["&mut #{iter}"]
    name = fresh(params, type)
    @pending << [name, params, type, b.text]
    [name, type]
  end

  # An iterator that is no adaptor: what it yields is in its own bytes.
  def base_item(iter, t)
    param = t[:params] && t[:params][0] && t[:params][0].strip
    type = if iter.match?(MonomirStd::SLICE_ITER)
             "#{iter.include?('7IterMut1g') ? '&mut ' : '&'}#{param}"
           elsif iter.match?(/\AZRG3cF10alloc0_0_03vec9into_iter8IntoIter2g/)
             refuse unless MonomirStd.model(iter, @types)
             param
           elsif iter.match?(/\AZRG3cE9core0_0_03str4iter\d+(?:R?Split|SplitN|RSplitN|SplitTerminator|SplitInclusive|Lines|SplitWhitespace|SplitAsciiWhitespace|Matches)\d/)
             '&str'
           elsif iter.match?(/\AZRG3cE9core0_0_03str4iter5Chars0g/)
             'char'
           elsif iter.match?(/\AZRG3cE9core0_0_03str4iter5Bytes0g/)
             'u8'
           elsif iter.match?(/\AZRG3cE9core0_0_03str4iter11CharIndices0g/)
             tuple(%w[usize char])
           elsif iter.match?(/\AZRG3cE9core0_0_03ops5range\d+(?:Range|RangeInclusive|RangeFrom)1g/) && scalar?(param)
             param
           else
             collection_item(iter, t) || refuse
           end
    [MonomirStd.synthetic('nfcxx::item', ["&mut #{iter}"], type), type]
  end

  # What an iterator of a map, a set, a VecDeque or a LinkedList yields, or nil. (Not a VecDeque's IterMut: its two halves are
  # two exclusive references into one place to the checker.)
  def collection_item(iter, t)
    k, v = (t[:params] || []).map(&:strip)
    return nil unless k
    _, parts = MonomirStd::VIEWS.find { |re, _| re.match?(iter) }
    if parts
      return nil if parts.include?(:key) || (parts - [:k]).any? && v.nil?
      types = parts.map { |p| {k: "&#{k}", v: "&#{v}", mv: "&mut #{v}"}[p] }
      return types.length == 1 ? types[0] : tuple(types)
    end
    return "&#{k}" if iter.match?(/\AZRG\dcF10alloc0_0_011collections\w*?(?:9vec_deque4iter|11binary_heap)4Iter1g/)
    nil
  end

  # `map(self, f)` and the like: the adaptor's fields are the arguments, and counters.
  def builder(params, ret)
    t = @types[ret] || refuse
    refuse unless ret.match?(ADAPTOR)
    b = Body.new
    left = params.each_index.to_a
    parts = t[:fields].map do |f|
      type = f[:type].strip
      i = left.find { |k| params[k] == type }
      if i
        left.delete(i)
        next "arg#{i}"
      end
      next zero(type) if scalar?(type)
      if type.match?(/\AZRG2cE9core0_0_06option6Option1g/) && (i = left.find { |k| k > 0 || ret[ADAPTOR, 1] == 'Chain' || ret[ADAPTOR, 1] == 'Fuse' })
        left.delete(i)
        part = iterator(b, "arg#{i}", params[i], some(type))
        next b.assign(type, "ENUM #{type} 1 { #{part}, }")
      end
      i = left.find { |k| k > 0 } || refuse
      left.delete(i)
      iterator(b, "arg#{i}", params[i], type)
    end
    refuse if left.any? { |i| !scalar?(params[i]) }
    b.add("ASSIGN RETURN = { #{parts.map { |p| "#{p}, " }.join}}: #{ret};")
    b.add('RETURN')
    b.text
  end

  def zero(type)
    return 'false' if type == 'bool'
    "#{'+' if type.start_with?('i')}0 #{type}"
  end

  # PLACE, of type FROM, as the iterator WANTED that its into_iter gives.
  def iterator(b, place, from, wanted)
    return place if from == wanted
    refuse unless wanted.match?(MonomirStd::SLICE_ITER) || wanted.match?(MonomirStd::VEC_TYPE)
    seq = from.sub(/\A&(mut )?\s*/, '')
    text = seq.match?(/\AZRG2cF10alloc0_0_03vec3Vec2g/) ? 'alloc::vec::Vec<x>' : nil
    text = '[x]' if from.start_with?('&') && (seq.start_with?('[') || seq == 'str')
    refuse unless text && seq != 'str'
    kind = from[/\A&(mut )?/]
    path = "<#{kind}#{' ' if kind == '&'}#{text} as core::iter::traits::collect::IntoIterator>::into_iter"
    v = b.let(wanted)
    b.call(v, MonomirStd.synthetic(path, [from], wanted), [place])
    v
  end

  def into_iter(params, ret)
    refuse unless params[0] == ret
    "\t0: {\n\t\tASSIGN RETURN = =arg0;\n\t\tRETURN\n\t}"
  end

  # next, find, max...: one of the items, or none. A closure sees a reference to an item; find_map's gives the result.
  def pick(what, params, ret)
    some(ret)
    b = Body.new
    by_value = !params[0].start_with?('&')
    unless %w[next next_back].include?(what)
      each_item(b, 'arg0', params[0]) do |x, type|
        if what == 'find_map'
          y, out = invoke(b, 'arg1', params[1], [x])
          refuse unless out == ret
          other = maybe(b)
          b.add("ASSIGN RETURN = =#{y};")
          leave(b, params, by_value)
          b.start(other)
          drop(b, y, out)
        else
          if params[1] && !scalar?(params[1])
            r = b.assign("&#{type}", "&#{x}")
            refs = [r]
            refs << b.assign("&#{type}", "&#{x}") if what.end_with?('_by')
            y, out = invoke(b, 'arg1', params[1], refs)
            drop(b, y, out)
          end
          other = maybe(b)
          b.add("ASSIGN RETURN = ENUM #{ret} 1 { #{x}, };")
          leave(b, params, by_value)
          b.start(other)
          drop(b, x, type)
        end
      end
    else
      other = maybe(b)
      x, = take(b, 'arg0', params[0])
      b.add("ASSIGN RETURN = ENUM #{ret} 1 { #{x}, };")
      b.add('RETURN')
      b.start(other)
    end
    b.add("ASSIGN RETURN = ENUM #{ret} 0 { };")
    leave(b, params, by_value)
    b.text
  end

  def leave(b, params, by_value = true)
    params.each_with_index { |t, i| drop(b, "arg#{i}", t) if i > 0 || by_value }
    b.add('RETURN')
  end

  # for_each, any, sum...: the closure, if any, gets each item, and the result holds none of them.
  def scan(params, ret)
    refuse if MonomirStd.borrowing?(ret, @types) || program?(ret)
    b = Body.new
    each_item(b, 'arg0', params[0]) do |x, type|
      if params[1]
        y, out = invoke(b, 'arg1', params[1], [x])
        drop(b, y, out)
      else
        drop(b, x, type)
      end
    end
    unknown(b, 'RETURN', ret)
    leave(b, params)
    b.text
  end

  def fold(params, ret)
    b = Body.new
    acc = b.assign(params[1], '=arg1')
    each_item(b, 'arg0', params[0]) do |x, _type|
      y, out = invoke(b, 'arg2', params[2], [acc, x])
      refuse unless out == params[1]
      b.add("ASSIGN #{acc} = =#{y};")
    end
    b.add("ASSIGN RETURN = =#{acc};")
    drop(b, 'arg0', params[0])
    drop(b, 'arg2', params[2])
    b.add('RETURN')
    refuse unless ret == params[1]
    b.text
  end

  # Into a Vec: its elements are the items. Into anything that holds no reference, nothing is kept.
  def collect(params, ret)
    b = Body.new
    from = params[0]
    src = 'arg0'
    unless ret.match?(/\AZRG2cF10alloc0_0_03vec3Vec2g/) && MonomirStd.model(ret, @types)
      refuse if ret.match?(/\AZRG2cE9core/) || program?(ret) # (a program's own from_iter is its code)
      each_item(b, src, from) { |x, type| drop(b, x, type) }
      unknown(b, 'RETURN', ret)
      leave(b, params)
      return b.text
    end
    elem = MonomirStd.model(ret, @types)[:elem]
    v = b.let(ret)
    b.call(v, MonomirStd.synthetic('<alloc::vec::Vec<x>>::new', [], ret), [])
    each_item(b, src, from) do |x, type|
      refuse unless type == elem
      push(b, b.assign("&mut #{ret}", "&mut #{v}"), ret, x, elem)
    end
    b.add("ASSIGN RETURN = =#{v};")
    leave(b, params)
    b.text
  end

  def push(b, vec, type, x, elem)
    b.call(b.let('()'), MonomirStd.synthetic('<alloc::vec::Vec<x>>::push', ["&mut #{type}", elem], '()'), [vec, x])
  end

  def extend(params)
    type = params[0].sub(/\A&mut /, '')
    elem = (MonomirStd.model(type, @types) || refuse)[:elem]
    b = Body.new
    from = params[1]
    unless from.match?(ADAPTOR)
      refuse unless @types[from] || from.start_with?('&')
    end
    each_item(b, 'arg1', from) do |x, got|
      if got == elem
        push(b, b.assign(params[0], '&mut (*arg0)'), type, x, elem)
      else
        # Extend<&T>, of a Copy type.
        refuse unless got == "&#{elem}" && !MonomirStd.borrowing?(elem, @types)
      end
    end
    b.add('ASSIGN RETURN = ( );')
    leave(b, params, false)
    b.text
  end

  # sort_by, retain...: the closure sees references to the elements.
  def elements(params, ret)
    refuse unless params[0] =~ /\A&(mut )?\s*(.*)\z/m
    seq = $2.strip
    unique = !$1.nil?
    elem = seq.start_with?('[') ? seq[1...-1].strip : (MonomirStd.model(seq, @types) || refuse)[:elem]
    f = params[-1]
    how = f.start_with?('fn ') ? nil : closure(f.sub(/\A&(mut )?/, ''))
    wants = how ? @types[@sigs[how[1]][0][1].strip] : nil
    count = wants ? wants[:fields].length : (@sigs[pb_sym(f.sub('fn ', '').strip)] || refuse)[0].length
    changes = wants && wants[:fields].any? { |g| g[:type].strip.start_with?('&mut ') }
    refuse if changes && !unique
    kind = changes ? '&mut ' : '&'
    b = Body.new
    head = b.label
    b.add("GOTO #{head}")
    b.start(head)
    over = maybe(b)
    refs = count.times.map do
      s = b.assign("#{kind}#{seq}", "#{kind}(*arg0)")
      n = b.let('usize')
      unknown(b, n, 'usize')
      text = seq.start_with?('[') ? '[x]' : 'alloc::vec::Vec<x>'
      path = "<#{text} as core::ops::index::Index#{'Mut' if changes}<usize>>::index#{'_mut' if changes}"
      p = b.let("#{kind}#{elem}")
      b.call(p, MonomirStd.synthetic(path, ["#{kind}#{seq}", 'usize'], "#{kind}#{elem}"), [s, n])
      p
    end
    y, out = invoke(b, "arg#{params.length - 1}", f, refs)
    drop(b, y, out)
    b.add("GOTO #{head}")
    b.start(over)
    unknown(b, 'RETURN', ret)
    leave(b, params, false)
    b.text
  end
end
