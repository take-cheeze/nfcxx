# Integer#bit_length, which mrbbc's runtime has for small integers only (the translator's and its passes').
def int_bit_length(n)
  return 0 if n == 0
  return n.bit_length if n > 0 && n <= 0x3fffffff
  k = 0
  v = n < 0 ? -n - 1 : n
  while v > 0
    v >>= 1
    k += 1
  end
  k
end

# Summaries of the standard library functions that small Rust programs call, for
# scripts/monomir-to-pathb.rb --borrow (docs/notes/mrustc-borrowck.md, "Standard library calls").
#
# The checker refuses a call without a (call-effects ...) summary. The functions below are not
# checked; their summaries are trusted, as for scripts/pathb-libc.effects, and each says only what
# the borrow checker needs: which arguments are read or written through, and where a returned
# reference points. A function that matches no entry keeps no summary, and its caller is refused.
#
# Entries match mrustc's monomorphised path, normalized by MonomirStd.normalize (crate versions,
# lifetimes and the dump's /*S*/ markers removed), so that `T` is the instance's element type:
#   <alloc::vec::Vec<i32,alloc::alloc::Global>>::push
#   <alloc::vec::Vec<i32,alloc::alloc::Global> as core::ops::index::Index<usize>>::index
# Non-generic functions have no body in the dump, and so no path; they match by symbol.
#
# A heap container is modelled as holding its elements in its own bytes (remodel): the checker does not
# follow heap pointers, and an element lives and is borrowed exactly as its container is. The type records
# of the dump are changed to say so before anything is translated:
#
#   Vec<T>, Box<[T]>, vec::IntoIter<T>   three words, then one element that stands for all of them, or
#                                        two when T holds references (below)
#   Box<T>                               the T, then a word that stands for the allocation (SHELL)
#   an enum of which several variants    its variants one after the other, then its tag: a reference has an offset of its own
#   hold references                      in each. Building one variant says that the others hold none (other_variant_refs).
#
# A container that can hold itself (Box<List> in List) has no finite record of this kind: it keeps its own,
# and a use of its contents is refused.
#
# Where T holds references, the element stands for many values, so its references are the union of all of
# theirs, as rustc's one lifetime for T makes them. A call that stores an element joins its references with
# the ones there. A store through a `&mut` to an element would replace the union, so such a pointer may
# point to either of two elements, which the checker writes weakly. Both always hold the same union, so a
# read takes the first.
require_relative 'monomir-recursive'

module MonomirStd
  SCALARS = %w[u8 i8 u16 i16 u32 i32 u64 i64 usize isize f32 f64 bool char].freeze
  VEC_TYPE = /\AZRG(?:2cF10alloc0_0_03vec3Vec2g|3cF10alloc0_0_03vec9into_iter8IntoIter2g)/
  BOX_TYPE = /\AZRG2cF10alloc0_0_05boxed3Box2g/
  # The collections and their by-value iterators: containers of their elements like a Vec, a map's being its pairs of a key
  # and a value (PAIR). Rc and Arc hold the one value that all clones share: see shares_writes?.
  SET_TYPE = /\AZRG(?:4cD8std0_0_011collections4hash3set(?:7HashSet|8IntoIter)|(?:4cF10alloc0_0_011collections5btree3set(?:8BTreeSet|8IntoIter))|\dcF10alloc0_0_011collections(?:9vec_deque(?:8VecDeque|9into_iter8IntoIter)|11binary_heap(?:10BinaryHeap|8IntoIter)|11linked_list(?:10LinkedList|8IntoIter)))\dg/
  MAP_TYPE = /\AZRG4c(?:D8std0_0_011collections4hash3map(?:7HashMap|8IntoIter)|F10alloc0_0_011collections5btree3map(?:8BTreeMap|8IntoIter))\dg/
  RC_TYPE = /\AZRG2cF10alloc0_0_0(?:2rc(?:2Rc|4Weak)|4sync(?:3Arc|4Weak))2g/
  PAIR = 'nfcxx.pair:'
  # Their iterators by reference and a map's Entry hold raw pointers into the collection: their records become the references
  # that these stand for, k and v being the key's and the value's type, mv a `&mut` to the value.
  VIEWS = {
    /\AZRG4c(?:D8std0_0_011collections4hash|F10alloc0_0_011collections5btree)3map4Iter2g/ => %i[k v],
    /\AZRG4c(?:D8std0_0_011collections4hash|F10alloc0_0_011collections5btree)3map7IterMut2g/ => %i[k mv],
    /\AZRG4c(?:D8std0_0_011collections4hash|F10alloc0_0_011collections5btree)3map4Keys2g/ => %i[k],
    /\AZRG4c(?:D8std0_0_011collections4hash|F10alloc0_0_011collections5btree)3map6Values2g/ => %i[v],
    /\AZRG4c(?:D8std0_0_011collections4hash|F10alloc0_0_011collections5btree)3map9ValuesMut2g/ => %i[mv],
    /\AZRG4c(?:D8std0_0_011collections4hash|F10alloc0_0_011collections5btree)3set4Iter1g/ => %i[k],
    /\AZRG3cF10alloc0_0_011collections11linked_list4Iter1g/ => %i[k],
    /\AZRG(?:4cD8std0_0_011collections4hash3map5Entry2g|5cF10alloc0_0_011collections5btree3map5entry5Entry3g)/ => %i[key mv]
  }.freeze
  # A RefCell's guard for a value that is no scalar: a stand-in for the value, then the reference to the cell's flag.
  GUARD = /\AZRG2cE9core0_0_04cell(?:3Ref|6RefMut)1g/
  ARRAY_ITER = /\AZRG3cE9core0_0_05array4iter8IntoIter/
  SLICE_ITER = /\AZRG3cE9core0_0_05slice4iter(?:4Iter|7IterMut)1g/
  FORMATTER = /\AZRG2cE9core0_0_03fmt9Formatter0g\z/
  # Library types whose raw pointers are to memory they own: they hold what their parameters say. (Not a collection's
  # PeekMut, Drain or Range, which point into it, nor a scoped thread's handle.)
  OWNERS = /\AZRG(?:2cF10alloc0_0_0(?:2rc2Rc|2rc4Weak|4sync3Arc|4sync4Weak)|\dc(?:F10alloc|D8std)0_0_011collections\w*?(?:7HashMap|7HashSet|8BTreeMap|8BTreeSet|8VecDeque|10BinaryHeap|10LinkedList|8IntoIter|8IntoKeys|10IntoValues)\dg|\dcD8std0_0_0(?:2fs|6thread(?!6scoped)|4time))/
  # The allocation of a Box<T>: a Box owes its drop apart from the drop of its T, as mrustc moves T out of a Box
  # and then drops what is left of it (`DROP b SHALLOW`).
  SHELL = 'nfcxx.box'

  # The model of container TY: {kind: :vec or :box, elem: T, at: [the offsets of its elements]}, or nil.
  def self.model(ty, types)
    t = types[ty.strip]
    t && t[:model]
  end

  # The element type a container's record names, and the kind of model it gets, or nil.
  def self.contents(ty, types)
    t = types[ty]
    e = t && t[:params] && t[:params][0]
    return nil unless e
    return [:vec, e] if ty.match?(SET_TYPE)
    return [:vec, "#{PAIR}#{e}:#{t[:params][1]}"] if ty.match?(MAP_TYPE)
    if ty.match?(RC_TYPE)
      e = 'u8' if e == 'str'
      e = e[1...-1].strip if e.start_with?('[') && e.end_with?(']') && !array_of(e)
      return e.start_with?('dyn') ? nil : [:vec, e]
    end
    return [:vec, e] if ty.match?(VEC_TYPE) || ty.match?(ARRAY_ITER)
    return nil unless ty.match?(BOX_TYPE)
    return [:vec, e[1...-1].strip] if e.start_with?('[') && e.end_with?(']') && !e.include?(';')
    e == 'str' || e.start_with?('dyn') ? nil : [:box, e]
  end

  def self.array_of(ty)
    return nil unless ty.start_with?('[') && ty.include?(';')
    k = ty.rindex(';')
    [ty[1...k].strip, ty[k + 1...-1].strip.to_i]
  end

  # The types whose bytes a value of TY has in the model.
  def self.held_types(ty, types)
    return [] if ty.start_with?('&', '*')
    if (a = array_of(ty))
      return [a[0]]
    end
    c = contents(ty, types)
    return [c[1]] if c
    types[ty] ? types[ty][:fields].map { |f| f[:type].strip } : []
  end

  # Whether a value of TY, reached by several owners, could be given a reference through one that the others then hold
  # unseen: it holds references and a cell (Rc<RefCell<Vec<&T>>>). An Rc of such a value is not modelled, and is refused.
  def self.shares_writes?(ty, types)
    borrowing?(ty, types) && parts_of(ty, types).any? { |x| x.match?(UNSAFE_CELL) }
  end

  # The records of the pairs in maps, and of the views of collections (VIEWS) and guards (GUARD).
  def self.add_views(types)
    layout = lambda do |parts|
      at = 0
      fields = parts.map do |x|
        s, al = type_size_align(x, types)
        at = (at + al - 1) / al * al if al > 1
        at += s
        {off: at - s, type: x}
      end
      [fields, (at + 7) / 8 * 8]
    end
    types.keys.each do |ty|
      t = types[ty]
      next unless t[:params] && t[:params][0]
      if ty.match?(MAP_TYPE)
        k, v = t[:params]
        fields, size = layout.call([k, v])
        types["#{PAIR}#{k}:#{v}"] ||= {size: size, align: 8, fields: fields, params: [k, v], drop: nil, tag: nil, copy: false}
      elsif ty.match?(GUARD)
        e = t[:params][0]
        flag = t[:fields].find { |f| f[:type].match?(/\AZRG2cE9core0_0_04cell(?:9BorrowRef|12BorrowRefMut)0g\z/) }
        next if SCALARS.include?(e) || flag.nil? || !sized?(e, types) || borrowing?(e, types)
        fields, size = layout.call([e, flag[:type]])
        types[ty] = t.merge(size: size, align: 8, fields: fields, guard: true, was: t[:size])
      elsif ty.match?(/\AZRG\dcF10alloc0_0_011collections(?:9vec_deque4iter(?:_mut)?|11binary_heap)(?:4Iter|7IterMut|8iter_mut7IterMut)1g/)
        types[ty] = t.merge(view: true) # (made of slice iterators)
      elsif (view = VIEWS.find { |re, _| re.match?(ty) })
        k, v = t[:params]
        parts = view[1].map { |w| {k: "& #{k}", v: "& #{v}", mv: "&mut #{v}", key: k}[w] }
        fields, size = layout.call(parts)
        types[ty] = t.merge(size: size, align: 8, fields: fields, tag: nil, view: view[1], was: t[:size])
      end
    end
  end

  # Changes the records of TYPES to the model above.
  def self.remodel(types)
    add_views(types)
    kinds = {}
    types.each_key do |ty|
      kind, elem = contents(ty, types)
      next unless kind
      size, align = type_size_align(elem, types)
      next if size == 0 || size > 4096 || align > 8 || !(sized?(elem, types))
      next if ty.match?(RC_TYPE) && shares_writes?(elem, types)
      seen = {}
      work = [elem]
      until work.empty?
        x = work.pop
        next if seen[x]
        seen[x] = true
        work.concat(held_types(x, types))
      end
      kinds[ty] = [kind, elem] unless seen[ty]
    end
    split = {}
    types.each { |ty, t| split[ty] = true if t[:tag] && dataful(ty, types).nil? && !niche_ref(ty, types) && splits?(ty, t, types) }
    families = MonomirRecursive.families(types)
    return if kinds.empty? && types.none? { |_, t| t[:was] } && split.empty? && families.empty?
    done = {}
    out = {}
    relay = nil
    size_of = lambda do |ty|
      ty = ty.strip
      if (a = array_of(ty))
        s, al = size_of.call(a[0])
        next [s * a[1], al]
      end
      next type_size_align(ty, types) unless types[ty] && !ty.start_with?('&', '*')
      relay.call(ty) unless done[ty]
      r = out[ty] || types[ty]
      [r[:size], r[:align]]
    end
    up = ->(n, al) { al > 1 ? (n + al - 1) / al * al : n }
    relay = lambda do |ty|
      done[ty] = true
      t = types[ty]
      kind, elem = kinds[ty]
      if kind == :box
        s, _ = size_of.call(elem)
        at = up.call(s, 8)
        out[ty] = t.merge(size: at + 8, align: 8, model: {kind: :box, elem: elem, at: [0]},
                          fields: [{off: 0, type: elem}, {off: at, type: SHELL}])
        next
      elsif kind
        s, al = size_of.call(elem)
        step = up.call(s, al)
        at = borrowing?(elem, types) ? [24, 24 + step] : [24]
        words = [0, 8, 16].map { |o| {off: o, type: 'usize'} }
        out[ty] = t.merge(size: up.call(24 + step * at.length, 8), align: 8, model: {kind: :vec, elem: elem, at: at},
                          fields: words + at.map { |o| {off: o, type: elem} })
        next
      end
      old = t[:fields].map { |f| (w = types[f[:type].strip] && types[f[:type].strip][:was]) ? [w, 8] : type_size_align(f[:type], types) }
      new = t[:fields].map { |f| size_of.call(f[:type]) }
      next if old.each_index.all? { |i| old[i][0] == new[i][0] } && !split[ty]
      fields = t[:fields].map(&:dup)
      own = t[:tag] && t[:tag][:sub].to_s.empty? ? t[:tag][:field] : nil
      if split[ty]
        at = 0
        (fields.each_index.reject { |i| i == own } + [own].compact).each do |i|
          at = up.call(at, new[i][1])
          fields[i][:off] = at
          at += new[i][0]
        end
        out[ty] = t.merge(size: up.call(at, t[:align]), fields: fields, split: true)
        next
      end
      overlap = fields.each_index.any? do |i|
        (0...i).any? { |j| old[i][0] > 0 && old[j][0] > 0 && fields[i][:off] < fields[j][:off] + old[j][0] && fields[j][:off] < fields[i][:off] + old[i][0] }
      end
      if t[:tag] || overlap
        # Variants share their bytes: each stays where it starts, and a tag that follows them moves behind the largest.
        ends = fields.each_index.reject { |i| i == own }.map { |i| fields[i][:off] + new[i][0] }.max || 0
        if own && fields.each_index.any? { |i| i != own && old[i][0] > 0 && fields[i][:off] < fields[own][:off] }
          fields[own][:off] = up.call([ends, fields[own][:off]].max, old[own][1])
          ends = fields[own][:off] + old[own][0]
        end
        out[ty] = t.merge(size: up.call([ends, t[:size]].max, t[:align]), fields: fields)
      else
        moved = 0
        fields.each_index.sort_by { |i| [fields[i][:off], old[i][0], i] }.each do |i|
          at = up.call(fields[i][:off] + moved, new[i][1])
          moved = at + new[i][0] - fields[i][:off] - old[i][0]
          fields[i][:off] = at
        end
        out[ty] = t.merge(size: up.call(t[:size] + moved, t[:align]), fields: fields)
      end
    end
    families.each do |all|
      # (Its other parts are laid out first: they hold none of its members.)
      records = MonomirRecursive.records(all, types, size_of)
      all.each { |ty| done[ty] = true }
      out.merge!(records) if records
    end
    types.keys.each { |ty| relay.call(ty) unless done[ty] }
    # A tag in a niche is found by a path of fields: one that enters a container is its first word, or the Box's shell.
    types.each do |ty, t|
      next unless t[:tag] && !t[:tag][:sub].to_s.empty?
      path = t[:tag][:sub].split(',').map(&:strip).reject(&:empty?).map(&:to_i)
      at = t[:fields][t[:tag][:field]][:type].strip
      kept = []
      path.each do |i|
        if out[at] && out[at][:family]
          kept << out[at][:fields].length - 1
          t[:tag][:sub] = kept.join(',')
          break
        end
        if (kind, = kinds[at])
          kept.concat(kind == :box ? [1, 0] : [0])
          t[:tag][:sub] = kept.join(',')
          break
        end
        kept << i
        at = array_of(at) ? array_of(at)[0] : (types[at] && types[at][:fields][i] || {type: ''})[:type].strip
      end
    end
    types.merge!(out)
    types[SHELL] = {size: 8, align: 8, fields: [{off: 0, type: 'usize'}], drop: SHELL + '.drop', tag: nil, copy: false}
  end

  def self.sized?(ty, types)
    SCALARS.include?(ty) || ty.start_with?('&') || types.key?(ty) || (array_of(ty) && sized?(array_of(ty)[0], types)) || false
  end

  # Whether a value of TY may hold a reference, or a pointer the summaries know nothing of.
  def self.borrowing?(ty, types)
    seen = {}
    work = [ty.strip]
    until work.empty?
      x = work.pop
      next if seen[x] || SCALARS.include?(x) || %w[() ! i128 u128 str].include?(x) || x.match?(FORMATTER)
      seen[x] = true
      return true if x.start_with?('&', '*', 'dyn', 'fn', 'unsafe', 'extern') || x.include?('fn(')
      if (a = array_of(x))
        work << a[0]
      elsif x.start_with?('[')
        work << x[1...-1].strip
      elsif (c = contents(x, types))
        work << c[1]
      elsif types[x]
        # A parameter counts even where no field has its type (PhantomData<&T>). The pointers an owner is made of are its own.
        work.concat(types[x][:params] || [])
        types[x][:fields].each { |f| work << f[:type].strip } unless x.match?(OWNERS) && !types[x][:view]
      else
        return true
      end
    end
    false
  end

  # The variant of enum TY that holds references, as [offset, type], when no other one does; or the one that holds data.
  def self.dataful(ty, types)
    t = types[ty]
    return nil unless t && t[:tag]
    full = enum_variants(t).map { |i| t[:fields][i] }.select { |f| type_size_align(f[:type], types)[0] > 0 }
    # (By the fields: a variant's record repeats the parameters of its enum.)
    full = full.select { |f| ((types[f[:type].strip] || {})[:fields] || [f]).any? { |g| borrowing?(g[:type], types) } } if full.length > 1
    full.length == 1 ? [full[0][:off], full[0][:type].strip] : nil
  end

  # Whether enum TY is laid out with its variants apart: several hold references, and each is a type with a record of fields.
  def self.splits?(ty, t, types)
    return false unless enum_variants(t).all? { |i| types[t[:fields][i][:type].strip] || type_size_align(t[:fields][i][:type], types)[0] == 0 }
    enum_variants(t).count { |i| borrows_inside?(t[:fields][i][:type].strip, types) } > 1
  end

  # (By the fields: a variant's record repeats the parameters of its enum.)
  def self.borrows_inside?(ty, types)
    ((types[ty] || {})[:fields] || []).any? { |g| borrowing?(g[:type], types) }
  end

  # The variants of enum TY that its record describes, as [offset, type]: the one that holds references or data (dataful),
  # or all that hold data where they are laid out apart. nil when it has no such record.
  def self.described_variants(ty, types)
    t = types[ty]
    return enum_variants(t).map { |i| t[:fields][i] }.select { |f| type_size_align(f[:type], types)[0] > 0 }.map { |f| [f[:off], f[:type].strip] } if t[:split]
    d = dataful(ty, types)
    d && [d]
  end

  # The references in a value of TY, as [offset, type]: a slice's or a str's is its first word. nil when TY may hold
  # one that no offset names: a library type that is not described.
  def self.spots(ty, types, base = 0)
    ty = ty.strip
    if ty.start_with?('&')
      return fat_rest?(ty.sub(/\A&(mut |move )?\s*/, ''), types) && !fat_elem(ty, types) ? nil : [[base, ty]]
    end
    return [] if SCALARS.include?(ty) || ty == '()' || !borrowing?(ty, types)
    if (m = model(ty, types)) && !types[ty][:family]
      return join_spots(m[:at].map { |o| spots(m[:elem], types, base + o) })
    end
    if (a = array_of(ty))
      return nil if a[1] > 64
      step, _ = type_size_align(a[0], types)
      return join_spots(a[1].times.map { |i| spots(a[0], types, base + i * step) })
    end
    t = types[ty]
    return nil unless t
    if ty.match?(SLICE_ITER)
      e = "#{ty.include?('7IterMut1g') ? '&mut' : '&'} #{t[:params][0]}"
      return [[base, e]] # (its end is only compared with: see layout)
    end
    return join_spots(t[:family][:parts].map { |o, x| spots(x, types, base + o) }) if t[:family]
    ref = niche_ref(ty, types)
    return [[base, ref]] if ref
    if t[:tag]
      d = described_variants(ty, types)
      return d && join_spots(d.map { |o, v| spots(v, types, base + o) })
    end
    return nil if ty.match?(OWNERS) && !t[:view]
    join_spots(t[:fields].map { |f| spots(f[:type], types, base + f[:off]) })
  end

  # The references that variant K of enum TY does not hold though the enum's record has them (dataful): [offset, Path B type].
  def self.other_variant_refs(ty, k, types)
    d = described_variants(ty, types)
    return [] if d.nil? || niche_ref(ty, types) || types[ty][:fields][k].nil?
    own = types[ty][:fields][k]
    d = d.reject { |o, v| o == own[:off] && v == own[:type].strip }
    d.flat_map { |o, v| spots(v, types, o) || [] }.map { |o, t| [o, fat_elem(t, types) ? "(ptr #{fat_elem(t, types)})" : rust_type_to_pathb(t, types)] }
  end

  def self.join_spots(parts)
    out = []
    parts.each do |p|
      return nil unless p
      out.concat(p)
    end
    out
  end

  # Views. A slice `&[T]` or `&str` is two words, the address of its first element and its length (fat_layout). Its
  # elements are modelled by the first one: indexing a slice is the slice's own pointer, and its loans are those of the
  # place it was made from. Slice iterators hold their position as a pointer at offsets 0 and 8, both the slice's.

  # The element type of a slice or str reference, as a Path B type, or nil for any other type.
  def self.fat_elem(ty, types)
    return nil unless ty && ty.strip =~ /\A&(?:mut |move )?\s*(.*)\z/m
    rest = $1.strip
    return 'unsigned_char' if rest == 'str'
    return nil unless rest.start_with?('[') && rest.end_with?(']') && !(array_of(rest) && !rest.end_with?(']]'))
    e = rest[1...-1].strip
    return nil if array_of(rest) && !array_of(e)
    return nil if type_size_align(e, types)[0] == 0 || !sized?(e, types)
    pt = rust_type_to_pathb(e, types)
    return nil if pt.start_with?('(struct ') && !described?(e, types)
    pt
  end

  # Whether the checker gets a record for struct type TY.
  def self.described?(ty, types)
    ty.start_with?('&') ? !fat_layout(ty, types).nil? : borrow_layout?(ty, types)
  end

  def self.fat_layout(name, types)
    e = fat_elem(name, types)
    e ||= 'void' if name.match?(/\A&(mut )?\s*dyn/) || types[name.sub(/\A&(mut )?\s*/, '')]&.fetch(:size) == 18446744073709551615
    e && "(borrow-layout (struct #{name.inspect}) 16 8 (field \"ptr\" 0 (ptr #{e})) (field \"len\" 8 unsigned_long))"
  end

  # The records that do not follow from the dump's (or the model's) fields.
  def self.layout(name, types)
    return fat_layout(name, types) if name.start_with?('&')
    t = types[name]
    return nil unless t && t[:size] > 0 && t[:size] <= 4096 && t[:align] > 0 && t[:size] % t[:align] == 0
    return MonomirRecursive.layout(name, types) if t[:family]
    # A slice's iterator: the pointer to the next element, and the end, which nothing is reached through.
    if name.match?(SLICE_ITER) && t[:size] == 16
      return "(borrow-layout (struct #{name.inspect}) 16 8 (field \"ptr\" 0 #{rust_type_to_pathb("&#{t[:params][0].strip}", types)}) (field \"end\" 8 unsigned_long))"
    end
    # A container without a model: its bytes, and no pointer that a deep read would follow.
    return opaque_layout(name, t) if name.match?(FORMATTER) || (!t[:model] && contents(name, types) && !borrowing?(name, types))
    if t[:tag] && (d = described_variants(name, types)) && !niche_ref(name, types) && borrowing?(name, types) && spots(name, types)
      # An enum with one variant that holds data (an Option), or references: its bytes are that variant's, and the tag's.
      return nil unless d.all? { |_, v| borrow_layout?(v, types) }
      own = t[:tag][:sub].to_s.empty? ? t[:fields][t[:tag][:field]] : nil
      # (The variant's own record may have the tag too.)
      own = nil if own && d.any? { |b, v| types[v] && types[v][:fields].any? { |f| b + f[:off] <= own[:off] && own[:off] < b + f[:off] + type_size_align(f[:type], types)[0] } }
      # The bytes of the other variants are its too: like an opaque record, it has no padding. (The variant's own padding may
      # hold another's payload, so a variant with some is given by its fields.)
      parts = d.each_with_index.flat_map do |(b, v), n|
        n = '' if n == 0
        next [["\"v#{n}\"", b, type_size_align(v, types)[0], "(struct #{v.inspect})"]] if padding_bytes(v, types).empty?
        types[v][:fields].each_with_index.map { |f, i| ["\"f#{n}#{'_' unless n == ''}#{i}\"", b + f[:off], type_size_align(f[:type], types)[0], rust_type_to_pathb(f[:type], types)] }
                         .reject { |f| f[2] == 0 }
      end
      parts << ['"tag"', own[:off], type_size_align(own[:type], types)[0], rust_type_to_pathb(own[:type], types)] if own
      at = 0
      fields = (parts.sort_by { |f| f[1] } + [[nil, t[:size], 0]]).flat_map do |id, o, n, pt|
        gap = o > at ? ["(field \"b#{at}\" #{at} (array #{o - at} unsigned_char))"] : []
        at = o + n
        id ? gap << "(field #{id} #{o} #{pt})" : gap
      end
      return "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} #{fields.join(' ')})"
    end
    if !t[:tag] && !name.start_with?('ZRTT') && !bin_type_path(name) && borrowing?(name, types) && t[:fields].any? { |f| enum_inside?(f[:type], types) } && (at = spots(name, types)) && !at.empty?
      # A library type with a part that has no record of its own: the references in it are what the summaries speak of.
      fields = at.each_with_index.map { |(o, r), i| "(field \"r#{i}\" #{o} #{fat_elem(r, types) ? "(ptr #{fat_elem(r, types)})" : rust_type_to_pathb(r, types)})" }
      # (The stand-in for a guard's value is all bytes, each defined where the guard is made.)
      fields.unshift("(field \"value\" 0 (array #{at[0][0]} unsigned_char))") if t[:guard]
      return "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} #{fields.join(' ')})"
    end
    nil
  end

  # println! and print! end in std::io::_print (eprintln! in _eprint), which takes the
  # fmt::Arguments by value and reads it, and through it the formatted values. It keeps nothing.
  # A panic aborts (mrustc links panic_abort), so no summary here may throw.
  SYMBOLS = {
    'ZRG3cD8std0_0_02io5stdio7__print0g' => :print,
    'ZRG3cD8std0_0_02io5stdio8__eprint0g' => :print
  }.freeze

  ARGUMENT = 'ZRG3cE9core0_0_03fmt2rt8Argument0g'
  ARGUMENTS = 'ZRG2cE9core0_0_03fmt9Arguments0g'

  # fmt::rt::Argument and fmt::Arguments hold the references they format, so their constructors are
  # not summaries (a summary keeps no pointer) but stores: the call becomes the stores of the
  # references into the value, as the constructor's body does. The checker then tracks the borrows
  # in the value like any other stored reference, so `let a = format_args!("{}", x); x = 2; ...a`
  # is a conflict (E0506). Both types are enums inside, which get no layout of their own; these are
  # the layouts of the variant the constructors build.
  LAYOUTS = {
    ARGUMENT => "(borrow-layout (struct #{ARGUMENT.inspect}) 24 8 (field \"tag\" 0 unsigned_long) " \
                "(field \"value\" 8 (ptr void)) (field \"formatter\" 16 (ptr void)))",
    ARGUMENTS => "(borrow-layout (struct #{ARGUMENTS.inspect}) 48 8 (field \"pieces\" 0 (ptr void)) " \
                 "(field \"pieces_len\" 8 unsigned_long) (field \"fmt\" 16 (ptr void)) " \
                 "(field \"fmt_len\" 24 unsigned_long) (field \"args\" 32 (ptr void)) " \
                 "(field \"args_len\" 40 unsigned_long))"
  }.freeze

  INLINE = [
    [/\A<core::fmt::rt::Argument>::new_(display|debug|lower_hex|upper_hex|octal|binary|lower_exp|upper_exp)<.*>\z/, :argument],
    [/\A<core::fmt::Arguments>::new_v1<.*>\z/, :arguments],
    [/\A<core::fmt::Arguments>::new_const<.*>\z/, :arguments_const]
  ].freeze

  # mrustc ends the storage of format_args!'s array of Arguments with the match that builds it,
  # before the fmt::Arguments that points to it is used (rustc keeps it to the end of the statement,
  # or of the block for `let a = format_args!(...)`). The array is the compiler's own temporary, which
  # nothing else can borrow, so its storage is kept to the end of the function instead. Ending it
  # would cut the chain from the Arguments to the references the array holds.
  def self.keeps_storage?(ty)
    !ty.nil? && ty.match?(/\A\[#{ARGUMENT}; \d+\]\z/)
  end

  # "<::"alloc-0_0_0"::vec::Vec<i32,::"alloc-0_0_0"::alloc::Global/*S*/,>/*S*/ /*- <i32,>*/>::push<'#local0,>"
  # becomes "<alloc::vec::Vec<i32,alloc::alloc::Global>>::push".
  def self.normalize(path)
    s = path.gsub(%r{/\*[SEU]\*/}, '')
    s = s.gsub(%r{/\*- .*?\*/}, '')
    s = s.gsub(/'[#\w]+,?/, '')
    s = s.gsub(/::"([A-Za-z_]+)-[0-9_]+"/, '::\1')
    s = s.gsub(/(\A|[<,( ])::/, '\1')
    s = s.gsub(/\s+/, ' ').gsub(/ >/, '>')
    s = s.gsub(/<>/, '').gsub(/,>/, '>')
    s.strip
  end

  # The program's impls of a library's trait for a library's type (`impl From<Local> for Vec<i32>`), from the HIR dump:
  # [the type, the trait], without parameters. Their functions have paths as a library's own do, but are the program's.
  def self.scan_impls(hir)
    @program_impls = {}
    hir.each_line do |ln|
      next unless ln.match?(/\A\s*(?:unsafe )?impl\b/) && ln.include?(' for ')
      path = normalize(ln.strip.sub(/\A(?:unsafe )?impl/, '').strip)
      trait, type = path.split(' for ', 2)
      # (the parameters of a generic impl come first)
      trait = trait[(closing(trait, 0) + 1)..-1].strip if trait.start_with?('<')
      @program_impls[[head(type), head(trait)]] = true unless head(type).start_with?('"bin#"') || head(trait).start_with?('"bin#"')
    end
  end

  # The index of the bracket that closes the `<` at I of TEXT.
  def self.closing(text, i)
    depth = 0
    (i...text.length).each do |k|
      depth += 1 if text[k] == '<'
      depth -= 1 if text[k] == '>' && text[k - 1] != '-'
      return k if depth == 0
    end
    text.length - 1
  end

  def self.head(type)
    type.sub(/\A(?:& ?(?:mut )?)+/, '').sub(/<.*/m, '').strip
  end

  # Whether PATH (normalized) names a function of such an impl. Its trait has a type of the program among its parameters. A library's
  # own impl for the same type and trait may have one too (`<Vec<Local> as Extend<Local>>`): it is taken for the program's if the program has
  # an impl of the two, which at worst refuses it.
  def self.program_impl?(path)
    return false if @program_impls.nil? || @program_impls.empty? || !path.start_with?('<')
    self_and_trait = path[1...closing(path, 0)]
    depth = 0
    at = nil
    self_and_trait.each_char.with_index do |c, i|
      depth += 1 if c == '<'
      depth -= 1 if c == '>' && self_and_trait[i - 1] != '-'
      at = i if depth == 0 && self_and_trait[i, 4] == ' as '
      break if at
    end
    return false unless at
    trait = self_and_trait[(at + 4)..-1]
    trait.include?('"bin#"') && !!@program_impls[[head(self_and_trait[0...at]), head(trait)]]
  end

  # path: name => normalized path, from the dump's "/* PATH */" line before each fn.
  # sig: name => [param types, return type].
  # CALLEES: [NAME(PARAMS): RET, PATH] of each function called (CALLEE facts), for those that nothing in the dump declares.
  def self.scan(src, callees)
    @paths = {}
    @sigs = {}
    src.scan(%r{^/\* (.*) \*/\nfn (\S+?)\((.*)\): (.+?)(?: \{| = [^\n]*;)$}) do |path, name, params, ret|
      normal = normalize(path)
      @paths[pb_sym(name)] = normal unless program_impl?(normal)
      @sigs[pb_sym(name)] = [parse_params_str(params), ret.strip]
    end
    callees.each do |sig, path|
      m = sig.match(/\A(\S+?)\((.*)\): (.+)\z/)
      next if m.nil? || @paths.key?(pb_sym(m[1]))
      @paths[pb_sym(m[1])] = normalize(path)
      @sigs[pb_sym(m[1])] = [parse_params_str(m[2]), m[3].strip]
    end
  end

  # The lowering of a call to a constructor that keeps references, or nil.
  def self.inline(name)
    path = @paths && @paths[name]
    return nil unless path
    INLINE.each { |re, kind| return kind if re.match?(path) }
    nil
  end

  # Statements for an inline constructor's call: DEST is the address of the result, ARGS the
  # argument values. Returns [statements, next register].
  def self.lower(kind, dest, args, regi)
    out = []
    field = lambda do |off, ty, val|
      if off == 0
        out << "(store #{ty} #{dest} #{val})"
      else
        out << "(let %#{regi} (ptr #{ty}) (offset #{dest} #{off}))"
        out << "(store #{ty} %#{regi} #{val})"
        regi += 1
      end
    end
    case kind
    when :argument
      field.call(0, 'unsigned_long', '(const unsigned_long 0)')
      field.call(8, '(ptr void)', args[0])
      field.call(16, '(ptr void)', '(null (ptr void))')
    when :arguments, :arguments_const
      field.call(0, '(ptr void)', args[0])
      field.call(8, 'unsigned_long', '(const unsigned_long 0)')
      field.call(16, '(ptr void)', '(null (ptr void))')
      field.call(24, 'unsigned_long', '(const unsigned_long 0)')
      field.call(32, '(ptr void)', kind == :arguments ? args[1] : '(null (ptr void))')
      field.call(40, 'unsigned_long', '(const unsigned_long 0)')
    end
    [out, regi]
  end

  # The offsets of the references in a value of TY: a reference itself, the fields of a struct or a tuple, or an Option
  # of a reference (one pointer). nil when TY may hold one where no offset names it: another enum, or a container.
  def self.reference_offsets(ty, types)
    reference_fields(ty, types)&.map(&:first)
  end

  # The same with their types: [offset, type] of each. (spots, but for a slice's or a str's.)
  def self.reference_fields(ty, types)
    refs = spots(ty, types)
    refs && refs.none? { |_, r| fat_elem(r, types) } ? refs : nil
  end

  # Whether the mangled name of a standard library type has a reference among its parameters (B, then s or u).
  def self.holds_reference?(ty, _types)
    ty.match?(/B[su]|\$|__DOLLAR__/)
  end

  # The type of the one reference that an enum of one pointer's size holds (an Option<&T>, or a program's enum of the same
  # shape), whose other variants hold nothing: it is that reference, or null. nil for any other type.
  def self.niche_ref(ty, types)
    t = types[ty.strip]
    return nil unless t && t[:tag] && t[:size] == 8
    held = t[:fields].map { |f| f[:type].strip }.reject { |f| f == '()' || (types[f] && types[f][:size] == 0) }
    v = held.length == 1 ? types[held[0]] : nil
    return nil unless v && !v[:tag]
    refs = v[:fields].reject { |f| type_size_align(f[:type], types)[0] == 0 }
    return nil unless refs.length == 1 && refs[0][:off] == 0
    ref = refs[0][:type].strip
    ref.start_with?('&') && !fat_elem(ref, types) ? ref : nil
  end

  # mem::swap, mem::replace and mem::take of a value of any type whose references have offsets (reference_offsets): the
  # bytes move whole, and each reference with them, so the summary says where each comes from.
  # Methods of an Option that is a reference or null (niche_ref), and Option::take of any type mem::take is described for.
  # as_ref and as_mut give a reference to the payload, which is the Option's own place; unwrap gives the reference held.
  def self.option_summary(name, what, types)
    params, ret = @sigs[name]
    return mem_summary(name, 'take', types) if what == 'take'
    ty = params[0].strip.sub(/\A&(mut |move )?/, '')
    ref = niche_ref(ty, types)
    return nil unless ref
    pt = rust_type_to_pathb(ty, types)
    head = "(call-effects #{name.inspect} "
    tail = "(nothrow) (noescape) (closed)"
    case what
    when 'is_some', 'is_none'
      "#{head}(returns bool) #{tail} (args (read #{pt})))"
    when 'unwrap'
      "#{head}(returns #{rust_type_to_pathb(ref, types)} (loaded 0 0 exact)) #{tail} (args (byval #{pt})))"
    else
      return nil unless niche_ref(ret, types)
      mode, kind = what == 'as_mut' ? %w[write exclusive] : %w[read shared]
      kept = what == 'as_mut' ? ' (intact 1 0)' : ''
      "#{head}(returns void (into 0 0 (from-arg 1 0 #{kind}))#{kept}) #{tail} (args (init #{rust_type_to_pathb(ret, types)}) (#{mode} #{pt})))"
    end
  end

  def self.mem_summary(name, what, types)
    params, ret = @sigs[name]
    return nil unless params[0].strip =~ /\A&(?:mut|move) (.+)\z/m
    ty = $1.strip
    # (The place may be a part of a larger value of its family, whose other nodes keep their references.)
    kept = types[ty] && types[ty][:family]
    offs = reference_offsets(ty, types)
    return nil unless offs
    pt = rust_type_to_pathb(ty, types)
    scalar = SCALARS.include?(ty)
    pointer = ty.start_with?('&')
    return nil unless scalar || pointer || pt.start_with?('(struct ')
    into = lambda do |k, src|
      offs.flat_map do |o|
        from = src.call(o)
        stay = kept && k >= (what == 'swap' ? 0 : 1) ? ["(intact #{k} #{o})"] : []
        stay + (from == '(null)' && !stay.empty? ? [] : ["(into #{k} #{o} #{from})"])
      end
    end
    returns = 'void'
    args = ["(write #{pt})"]
    case what
    when 'swap'
      clauses = into.call(0, ->(o) { "(loaded 1 #{o} exact)" }) + into.call(1, ->(o) { "(loaded 0 #{o} exact)" })
      args << "(write #{pt})"
    when 'replace'
      if scalar
        returns = pt
        clauses = []
        args << "(value #{pt})"
      elsif pointer
        returns = pt
        mode = ty.match?(/\A&(mut|move) /) ? 'exclusive' : 'shared'
        clauses = ['(loaded 0 0 exact)', "(into 0 0 (from-arg 1 0 #{mode}))"]
        args << "(#{mode == 'exclusive' ? 'write' : 'read'} #{pt[/\A\(ptr (.*)\)\z/, 1]})"
      else
        clauses = into.call(0, ->(o) { "(loaded 1 #{o} exact)" }) + into.call(1, ->(o) { "(loaded 2 #{o} exact)" })
        args = ["(init #{pt})"] + args + ["(byval #{pt})"]
      end
    else
      return nil if pointer
      returns = pt if scalar
      clauses = scalar ? [] : into.call(0, ->(o) { "(loaded 1 #{o} exact)" }) + into.call(1, ->(_o) { '(null)' })
      args = ["(init #{pt})"] + args unless scalar
    end
    "(call-effects #{name.inspect} (returns #{([returns] + clauses).join(' ')}) (nothrow) (noescape) (closed) (args #{args.join(' ')}))"
  end

  # What a call does with references, by the path of the function. Every reference argument is read, or written if it is a
  # `&mut`, and what a `&mut` container holds stays there. On top of that:
  #   :project  the references of the result point into the elements of argument 0 (index, iter, next, as_ref)
  #   :take     the references of the result are those that argument 0 holds (pop, unwrap, into_iter, clone, Box::new)
  #   :store    argument 0 now also holds the references of the arguments after it (push, insert)
  #   :wrap     the references of the result are argument 0 itself, or what it holds (Box::new, a builder's methods)
  #   :copy     argument 0 takes what the elements of the slice argument 1 hold (extend_from_slice)
  #   :make     the result holds no reference yet (new)
  #   :keep     nothing more (clear, sort)
  # A method that is not here and whose result or `&mut` arguments may hold references has no summary.
  VEC = 'alloc::vec::Vec<.+>'
  SEQ = "(?:#{VEC}|\\[.+\\]|alloc::boxed::Box<\\[.+\\],.+>)"
  MAP = '(?:std::collections::hash::map::HashMap|alloc::collections::btree::map::BTreeMap)<.+>'
  SET = '(?:std::collections::hash::set::HashSet|alloc::collections::(?:btree::set::BTreeSet|vec_deque::VecDeque|binary_heap::BinaryHeap|linked_list::LinkedList))<.+>'
  COLLECTION = "(?:#{MAP}|#{SET})"
  COLLECTION_ITER = '(?:std|alloc)::collections::[\w:]+::(?:Iter|IterMut|IntoIter|Keys|Values|ValuesMut)<.+>'
  RC = 'alloc::(?:rc::(?:Rc|Weak)|sync::(?:Arc|Weak))<.+>'
  ITER = '(?:core::slice::iter::Iter(?:Mut)?|alloc::vec::into_iter::IntoIter|core::array::iter::IntoIter)<.+>'
  FLOWS = [
    [/\A<#{VEC}>::(new|with_capacity)\z/, :make],
    [/\A<#{VEC} as core::default::Default>::default\z/, :make],
    [/\A<#{VEC}>::(push|insert)\z/, :store],
    [/\A<#{VEC}>::(pop|remove|swap_remove)\z/, :take],
    [/\A<#{VEC}>::(clear|truncate|reserve|shrink_to_fit)\z/, :keep],
    [/\A<\[.+\]>::(swap|reverse|sort|sort_unstable)\z/, :keep],
    [/\A<#{SEQ}>::(as_slice|as_mut_slice|iter|iter_mut|first|first_mut|last|last_mut|split_at|split_at_mut)\z/, :project],
    [/\A<\[.+\]>::(get|get_mut)<(usize|core::ops::range::Range.*)>\z/, :project],
    [/\A<#{SEQ} as core::ops::index::Index(Mut)?<(usize|core::ops::range::Range.*)>>::index(_mut)?\z/, :project],
    [/\A<#{VEC} as core::ops::deref::Deref(Mut)?>::deref(_mut)?\z/, :project],
    [/\A<& (mut )?#{SEQ} as core::iter::traits::collect::IntoIterator>::into_iter\z/, :project],
    [/\A<#{VEC} as core::iter::traits::collect::IntoIterator>::into_iter\z/, :take],
    [/\A<\[.+; ?\d+[^\]]*\] as core::iter::traits::collect::IntoIterator>::into_iter\z/, :take],
    [/\A<& (mut )?\[.+\] as core::iter::traits::collect::IntoIterator>::into_iter\z/, :project],
    [/\A<core::slice::iter::Iter(Mut)?<.+>>::new\z/, :project],
    [/\A<#{ITER} as core::iter::traits::collect::IntoIterator>::into_iter\z/, :take],
    [/\A<#{ITER} as core::iter::traits::iterator::Iterator>::next\z/, :take],
    [/\A<#{ITER} as core::iter::traits::double_ended::DoubleEndedIterator>::next_back\z/, :take],
    [/\A<#{VEC} as core::clone::Clone>::clone\z/, :take],
    [/\A<\[.+\]>::into_vec<.+>\z/, :take],
    [/\A<#{VEC}>::into_boxed_slice\z/, :take],
    [/\A<#{VEC}>::extend_from_slice\z/, :copy],
    [/\A<alloc::boxed::Box<.+>>::new\z/, :wrap],
    [/\Acore::mem::drop</, :keep],
    [/\A<#{COLLECTION}>::(new|with_capacity|with_hasher|with_capacity_and_hasher)\z/, :make],
    [/\A<#{COLLECTION} as core::default::Default>::default\z/, :make],
    [/\A<#{MAP}>::insert\z/, :exchange],
    [/\A<#{SET}>::(insert|push|push_back|push_front)\z/, :store],
    [/\A<#{MAP}>::(get|get_mut|first_value|last_value)(<.+>)?\z/, %i[project v]],
    [/\A<#{MAP} as core::ops::index::Index<.+>>::index\z/, %i[project v]],
    [/\A<#{MAP}>::(get_key_value|first_key_value|last_key_value)(<.+>)?\z/, %i[project k v]],
    [/\A<#{MAP}>::(iter|iter_mut)\z/, %i[project k v]],
    [/\A<& (mut )?#{MAP} as core::iter::traits::collect::IntoIterator>::into_iter\z/, %i[project k v]],
    [/\A<#{MAP}>::keys\z/, %i[project k]],
    [/\A<#{MAP}>::(values|values_mut)\z/, %i[project v]],
    [/\A<#{MAP}>::remove(<.+>)?\z/, %i[take v]],
    [/\A<#{MAP}>::(remove_entry|pop_first|pop_last)(<.+>)?\z/, %i[take k v]],
    [/\A<#{MAP}>::entry\z/, :entry],
    [/\A<(std|alloc)::collections::(hash::map|btree::map::entry)::Entry<.+>>::(or_insert|or_default)\z/, :fill],
    [/\A<#{SET}>::(iter|iter_mut|front|front_mut|back|back_mut|peek|first|last|as_slice|as_mut_slices|as_slices|get|get_mut)(<.+>)?\z/, :project],
    [/\A<#{SET} as core::ops::index::Index(Mut)?<.+>>::index(_mut)?\z/, :project],
    [/\A<& (mut )?#{SET} as core::iter::traits::collect::IntoIterator>::into_iter\z/, :project],
    [/\A<#{SET}>::(pop|pop_front|pop_back|pop_first|pop_last|remove|take|replace|into_vec|into_sorted_vec)(<.+>)?\z/, :take],
    [/\A<#{COLLECTION}>::(clear|reserve|shrink_to_fit|truncate|rotate_left|rotate_right|swap)\z/, :keep],
    [/\A<#{COLLECTION} as core::iter::traits::collect::IntoIterator>::into_iter\z/, :take],
    [/\A<#{COLLECTION} as core::clone::Clone>::clone\z/, :take],
    [/\A<(#{COLLECTION}|#{VEC}) as core::convert::From<\[.+;.+\]>>::from\z/, :take],
    [/\A<#{COLLECTION_ITER} as core::iter::traits::iterator::Iterator>::next\z/, :take],
    [/\A<#{COLLECTION_ITER} as core::iter::traits::double_ended::DoubleEndedIterator>::next_back\z/, :take],
    [/\A<#{RC}>::new\z/, :wrap],
    [/\A<#{RC}>::(downgrade|upgrade)\z/, :take],
    [/\A<#{RC} as core::clone::Clone>::clone\z/, :take],
    [/\A<#{RC} as core::ops::deref::Deref>::deref\z/, :project],
    [/\A<#{RC} as core::(convert::AsRef|borrow::Borrow)<.+>>::(as_ref|borrow)\z/, :project],
    [/\A<#{RC}>::(get_mut|make_mut)\z/, :project],
    [/\A<#{RC}>::(into_inner|unwrap_or_clone)\z/, :take],
    [/\A<core::cell::RefCell<.+>>::(borrow|borrow_mut)\z/, :guard],
    [/\A<core::cell::(Ref|RefMut)<.+> as core::ops::deref::Deref(Mut)?>::deref(_mut)?\z/, :project],
    [/\A<core::cell::(RefCell|Cell)<.+>>::get_mut\z/, :project],
    # A Cell of references (CELL_SUMMARIES has those of scalars). Writing one through a shared loan is not a write to the
    # checker: what `set` stores is left in the cell by a may-hold (cell_effects), and what leaves the cell takes it along.
    # The parts that monomir-iter.rb's bodies are made of.
    [/\Anfcxx::(item|clone)\z/, :take],
    [/\A<core::cell::Cell<.+>>::new\z/, :wrap],
    [/\A<core::cell::Cell<.+>>::(get|into_inner|replace|take)\z/, :take],
    [/\A<core::cell::Cell<.+>>::set\z/, :keep],
    [/\A<core::fmt::Formatter>::debug_\w+\z/, :wrap],
    [/\A<core::fmt::builders::Debug\w+>::(field|entry|key|value|entries)\z/, :wrap],
    [/\A<core::fmt::builders::Debug\w+>::(finish|finish_non_exhaustive)\z/, :keep],
    [/\A<core::option::Option<.+>>::(unwrap|expect|cloned|copied)\z/, :take],
    [/\A<core::option::Option<.+>>::(as_ref|as_mut|as_deref|as_deref_mut)\z/, :project],
    [/\A<core::(option::Option|result::Result)<.+> as core::ops::try_trait::Try>::branch\z/, :take],
    [/\A<core::(option::Option|result::Result)<.+> as core::ops::try_trait::FromResidual<.+>>::from_residual\z/, :take],
    [/\A<core::result::Result<.+>>::(unwrap|expect|unwrap_err|ok|err)\z/, :take],
    [/\A<alloc::string::String>::(as_str|as_mut_str)\z/, :project],
    [/\A<alloc::string::String as core::ops::deref::Deref(Mut)?>::deref(_mut)?\z/, :project],
    [/\A<(alloc::string::String|str) as core::ops::index::Index(Mut)?<core::ops::range::Range.*>>::index(_mut)?\z/, :project],
    [/\A<str>::(trim|trim_start|trim_end|as_bytes|chars|bytes|char_indices)\z/, :project],
    # The pieces of a str are parts of it. What is searched for is only read, except that an iterator keeps it (split_pattern).
    [/\A<str>::r?(split|splitn|matches|match_indices)<.+>\z/m, :split],
    [/\A<str>::(split_terminator|split_inclusive|split_once|rsplit_once|strip_prefix|strip_suffix|trim_matches|trim_start_matches|trim_end_matches)<.+>\z/m, :split],
    [/\A<str>::(lines|split_whitespace|split_ascii_whitespace|split_at)\z/, :project],
    [/\A<core::str::iter::R?(Split|SplitN|SplitTerminator|SplitInclusive|Lines|SplitWhitespace|SplitAsciiWhitespace|Matches|MatchIndices|CharIndices)(<.+>)? as core::iter::traits::(iterator::Iterator|double_ended::DoubleEndedIterator)>::(next|next_back)\z/m, :take],
    [/\A<core::str::iter::(Chars|Bytes|CharIndices) as core::iter::traits::iterator::Iterator>::(next|count)\z/, :keep]
  ].freeze

  # The offsets of the references inside the cells of the value that a `&` of type REF refers to.
  def self.cell_spots(ref, types)
    ty = ref.strip.sub(/\A&\s*/, '')
    return [] if ty.start_with?('mut ', 'move ')
    out = []
    work = [[ty, 0]]
    until work.empty?
      x, at = work.pop
      if x.match?(UNSAFE_CELL)
        out.concat((spots(x, types, at) || []).map(&:first))
      elsif (m = model(x, types))
        m[:at].each { |o| work << [m[:elem], at + o] }
      elsif (a = array_of(x))
        step, _ = type_size_align(a[0], types)
        [a[1], 64].min.times { |i| work << [a[0], at + i * step] }
      elsif types[x]
        types[x][:fields].each { |f| work << [f[:type].strip, at + f[:off]] }
      end
    end
    out.uniq
  end

  CELL_OF_REFS = /\A<core::cell::Cell<.+>>::(get|into_inner|replace|take|set)\z/

  # What a call of a Cell's method does with references that its summary cannot say, as may-hold statements to go before
  # the call and after it: ARGS and DEST are the MIR's operands. nil when they are no locals, and the call is refused;
  # [] for any other function.
  def self.cell_effects(name, args, dest, types)
    path = @paths && @paths[name]
    what = path && path[CELL_OF_REFS, 1]
    return [] unless what
    cell = @sigs[name][0][0].strip
    return [] unless borrowing?(cell.sub(/\A&\s*/, ''), types)
    slots = (args + (what == 'set' ? [] : [dest])).map { |a| a.to_s == 'RETURN' ? 'retval' : a.to_s[/\A(?:var|arg)\d+\z/] }
    return nil if slots.any?(&:nil?)
    into = []
    if %w[set replace].include?(what)
      held = spots(cell.sub(/\A&\s*/, ''), types)
      new = spots(@sigs[name][0][1], types)
      return nil unless held && new && held.length == new.length
      into = held.each_index.map { |i| "(may-hold (behind #{slots[0].inspect} #{held[i][0]}) (at #{slots[1].inspect} #{new[i][0]}))" }
    end
    out = what == 'set' ? [] : ["(may-hold (at #{slots[-1].inspect}) (#{what == 'into_inner' ? 'at' : 'behind'} #{slots[0].inspect} all))"]
    [into, out]
  end

  # The (call-effects ...) form for NAME, or nil when nothing here describes it.
  def self.summary(name, types)
    sym = SYMBOLS[name]
    if sym == :print
      return "(call-effects #{name.inspect} (returns void) (nothrow) (noescape) (closed) " \
             "(args (byval-deep (struct #{ARGUMENTS.inspect}))))"
    end
    path = @paths && @paths[name]
    return nil unless path
    if (m = path.match(/\Acore::mem::(swap|replace|take)</))
      return mem_summary(name, m[1], types)
    end
    if (m = path.match(/\A<core::option::Option<.+>>::(take|as_ref|as_mut|unwrap|is_some|is_none)\z/))
      option = option_summary(name, m[1], types)
      return option if option
    end
    cell_summary(name, path, types) || flow_summary(name, path, types) || free_summary(name, path, types)
  end

  # The summary of a function with a cell: CELL_SUMMARIES' entry for it.
  def self.cell_summary(name, path, types)
    CELL_SUMMARIES.each do |re, effects, result|
      m = re.match(path)
      next unless m
      return nil unless SCALARS.include?(m[:t])
      params, ret = @sigs[name]
      return nil unless params.length == effects.length
      args = []
      args << "(init #{rust_type_to_pathb(ret, types)})" if result == :init
      params.each_with_index do |t, i|
        t = t.strip
        case effects[i]
        when :read, :write, :addr
          return nil unless t =~ /\A&(mut |move )?(.+)\z/
          pointee = rust_type_to_pathb($2, types)
          return nil unless pointee.start_with?('(struct ') && !pointee.start_with?('(struct "&')
          args << "(#{effects[i]} #{pointee})"
        when :value
          return nil unless SCALARS.include?(t)
          args << "(value #{rust_type_to_pathb(t, types)})"
        when :byval
          pt = rust_type_to_pathb(t, types)
          return nil unless pt.start_with?('(struct ') && !pt.start_with?('(struct "&')
          args << "(byval #{pt})"
        end
      end
      returns =
        case result
        when :void, :init then 'void'
        when :scalar
          return nil unless SCALARS.include?(ret)
          rust_type_to_pathb(ret, types)
        else
          return nil unless ret =~ /\A&(mut )?(\w+)\z/ && SCALARS.include?($2)
          "#{rust_type_to_pathb(ret, types)} (from-arg #{result[1]} 0 #{result[2]})"
        end
      return form(name, returns, [], args)
    end
    nil
  end

  def self.form(name, returns, clauses, args)
    "(call-effects #{name.inspect} (returns #{([returns] + clauses).join(' ')}) (nothrow) (noescape) (closed) (args #{args.join(' ')}))"
  end

  # Whether TY is a type the checker has bytes for: a scalar, a pointer to one of these, a struct with a record, an array.
  def self.bytes_known?(ty, types)
    ty = ty.strip
    return true if SCALARS.include?(ty)
    return described?(ty, types) if ty.start_with?('&') && fat_rest?(ty.sub(/\A&(mut |move )?\s*/, ''), types)
    return bytes_known?(ty.sub(/\A&(mut |move )?\s*/, ''), types) if ty.start_with?('&')
    if (a = array_of(ty))
      return a[1] > 0 && bytes_known?(a[0], types)
    end
    types.key?(ty) && borrow_layout?(ty, types)
  end

  # How argument K, a value of type T, is passed: [its form, clauses]. STORED: the callee keeps it, so its references are
  # sources and not just used. nil when T is not described.
  def self.arg_form(t, k, types, stored: false, dropped: false)
    t = t.strip
    return ["(value #{rust_type_to_pathb(t, types)})", []] if SCALARS.include?(t)
    return ['(value unsigned_char)', []] if type_size_align(t, types)[0] == 0 # (passed as a byte)
    return nil unless bytes_known?(t, types)
    pt = rust_type_to_pathb(t, types)
    unless t.start_with?('&')
      refs = spots(t, types)
      return nil unless refs
      return ["(byval #{pt})", refs.map { |o, _| "(uses #{k} #{o})" }]
    end
    x = t.sub(/\A&(mut |move )?\s*/, '')
    unique = t.match?(/\A&(mut|move) /)
    if fat_rest?(x, types)
      return ["(byval#{'-deep' unless unique} #{pt})", []] if stored || !unique
      e = x == 'str' ? [] : spots(x[1...-1], types)
      return nil unless e
      return ["(byval #{pt})", ["(held #{k} 0 write)"] + e.map { |o, _| "(intact #{k} 0 #{o})" }]
    end
    pointee = pt[/\A\(ptr (.*)\)\z/m, 1]
    return nil if pointee.nil? || pointee == 'void'
    return ["(#{unique ? 'addr' : 'read'} #{pointee})", []] if stored
    refs = spots(x, types)
    return nil unless refs
    # (Drop glue lets go of the references first: before_drop.)
    uses = refs.map { |o, _| "(uses #{k} #{o})" }
    return ["(write #{pointee})", dropped ? [] : uses + refs.map { |o, _| "(intact #{k} #{o})" }] if unique
    ["(read #{pointee})", uses]
  end

  # The references a value of type T passed as argument K holds, each as a source.
  def self.sources_in(t, k, types)
    t = t.strip
    return ["(loaded #{k} 0 exact)"] if t.start_with?('&') && fat_rest?(t.sub(/\A&(mut |move )?\s*/, ''), types)
    return ["(from-arg #{k} 0 #{t.match?(/\A&(mut|move) /) ? 'exclusive' : 'shared'})"] if t.start_with?('&')
    refs = spots(t, types)
    refs && refs.map { |o, _| "(loaded #{k} #{o} exact)" }
  end

  # The sources of a pointer to an element of argument K, of type T: a container or a view of one. PART: a pair's :k or :v.
  def self.elements_of(t, k, types, part = nil)
    t = t.strip
    return ["(loaded #{k} 0 exact)"] if t.match?(SLICE_ITER)
    return nil unless t =~ /\A&(mut |move )?\s*(.*)\z/m
    x = $2.strip
    kind = $1 ? 'exclusive' : 'shared'
    return ["(loaded #{k} 0 exact)"] if fat_rest?(x, types)
    at = 0
    if x.match?(/\AZRG2cF10alloc0_0_06string6String0g\z/)
      at = types[x][:fields][0][:off]
      x = types[x][:fields][0][:type].strip
    end
    if (m = model(x, types))
      offs = kind == 'exclusive' ? m[:at] : m[:at].take(1)
      if part
        inside = types[m[:elem]][:fields][part == :k ? 0 : 1][:off]
        offs = offs.map { |o| o + inside }
      end
      return offs.map { |o| "(from-arg #{k} #{at + o} #{kind})" }
    end
    # A guard's stand-in for the value, or the value in a cell that is borrowed whole.
    return ["(from-arg #{k} 0 #{kind})"] if types[x] && types[x][:guard]
    if x.match?(/\AZRG2cE9core0_0_04cell(?:7RefCell|4Cell)1g/) && kind == 'exclusive'
      cell = find_field(x, UNSAFE_CELL, types)
      return cell && !borrowing?(x, types) ? ["(from-arg #{k} #{cell[0]} #{kind})"] : nil
    end
    if (a = array_of(x))
      return ["(from-arg #{k} 0 #{kind})"] unless borrowing?(a[0], types)
      return nil if a[1] > 64
      step, _ = type_size_align(a[0], types)
      return a[1].times.map { |i| "(from-arg #{k} #{i * step} #{kind})" }
    end
    d = dataful(x, types)
    d && x.include?('6option6Option1g') ? ["(from-arg #{k} #{d[0]} #{kind})"] : nil
  end

  # Whether dropping a TY runs only a library's code on values that hold references: a program's `impl Drop` may use them.
  def self.library_glue?(ty, types)
    # (The values of a recursive type run none: MonomirRecursive.)
    !!model(ty, types) || parts_of(ty, types).none? { |x| bin_type_path(x) && !(types[x] && types[x][:family]) }
  end

  # Library types whose drop may use the references in them: a guard writes its cell's flag, and these iterators' `impl Drop`
  # has no #[may_dangle].
  STRICT_DROPS = /\AZRG(?:2cE9core0_0_04cell(?:3Ref|6RefMut)1g|3cE9core0_0_05array4iter8IntoIter|\dcF10alloc0_0_011collections5btree3...8IntoIter)/

  # Whether the drop of a TY needs the references in it to be valid: it runs the program's code or that of STRICT_DROPS.
  def self.drop_uses?(ty, types)
    parts_of(ty, types).any? { |x| ($drop_impls || []).include?(bin_type_path(x)) || (x.match?(STRICT_DROPS) && borrowing?(x, types)) }
  end

  # TY and the types of what it owns, through fields, arrays and the parameters of library types.
  def self.parts_of(ty, types)
    seen = {}
    work = [ty.strip]
    until work.empty?
      x = work.pop
      next if seen[x] || x.start_with?('&', '*')
      seen[x] = true
      if (a = array_of(x))
        work << a[0]
      elsif x.start_with?('[')
        work << x[1...-1].strip
      elsif (t = types[x])
        work.concat(t[:params] || [])
        t[:fields].each { |f| work << f[:type].strip }
      end
    end
    seen.keys
  end

  # Whether a parameter of type TY leads to a `Cell<&T>` through a reference that is itself behind the parameter: in a struct, in what
  # a closure captured, in another reference. A store there is in no summary: a caller only learns of one through its own
  # argument, by the signature (`fn put<'a>(c: &Cell<&'a T>, x: &'a T)`), so a function that makes one is refused.
  def self.nested_cell?(ty, types)
    reached = lambda do |x, seen|
      next false if seen[x]
      seen[x] = true
      parts_of(x, types).any? do |part|
        inner = [part] + (types[part] ? (types[part][:params] || []) + types[part][:fields].map { |f| f[:type] } : [])
        inner.any? do |f|
          f = f.strip
          next false unless f.start_with?('&')
          to = f.sub(/\A&(?:mut |move )?\s*/, '')
          shares_writes?(to, types) || reached.call(to, seen)
        end
      end
    end
    to = ty.strip.sub(/\A&(?:mut |move )?\s*/, '')
    return shares_writes?(to[/\A(?:&(?:mut |move )?\s*)+(.*)/m, 1], types) || reached.call(to[/\A(?:&(?:mut |move )?\s*)+(.*)/m, 1], {}) if to.start_with?('&')
    reached.call(to, {})
  end

  # Whether a store into a cell that the function NAME got through a parameter may be unknown to its caller: see nested_cell?. So is
  # any if the function has no signature fact SIG (a generic one, a closure).
  def self.hidden_cell?(name, params, sig, types)
    params.any? { |t| nested_cell?(t, types) } || (sig.nil? && takes_cell?(name, types))
  end

  # Whether the function NAME, of the program, takes a reference to a cell of references, in which it may store one.
  def self.takes_cell?(name, types)
    params, = @sigs[name]
    (params || []).any? { |t| t.strip.start_with?('&') && shares_writes?(t.strip.sub(/\A&(?:mut |move )?\s*/, ''), types) }
  end

  def self.flow_summary(name, path, types)
    glue = path.end_with?('::#drop_glue')
    _, flow = FLOWS.find { |re, _| re.match?(path) }
    params, ret = @sigs[name]
    ret = ret.strip
    flow = :keep if glue && library_glue?(params[0].sub(/\A&(mut |move )?\s*/, ''), types)
    return unsize_summary(name, types) if path == UNSIZE
    return MonomirRecursive.summary(name, path, params, ret, types) if MonomirRecursive::HELPERS.any? { |h| path.start_with?(h) }
    flow = :project if [WHOLE, SLICE_OF].include?(path)
    sliced = path == SLICE_OF || params[0].to_s.match?(/\A&(mut )?\[.*;/)
    # An iterator is its own IntoIterator.
    flow ||= :take if path.end_with?(' as core::iter::traits::collect::IntoIterator>::into_iter') && params[0].to_s.strip == ret && !path.start_with?('<"bin#"')
    return nil unless flow
    flow, *part = flow
    return entry_summary(name, flow, types) if %i[exchange entry fill guard].include?(flow)
    needle = nil
    if flow == :split
      flow = :project
      if borrowing?(params[-1], types)
        # Another str. An iterator keeps it, as the second of its references (StrSearcher). A closure that captured something is refused.
        return nil unless params[-1].strip == '&str'
        needle = params.length - 1 if ret.include?('3str4iter')
      end
    end
    scalar = SCALARS.include?(ret)
    pointer = ret.start_with?('&') && !fat_rest?(ret.sub(/\A&(mut |move )?\s*/, ''), types)
    empty = ret == '()'
    return nil unless empty || bytes_known?(ret, types)
    base = scalar || pointer || empty ? 0 : 1
    args = base == 1 ? ["(init #{rust_type_to_pathb(ret, types)})"] : []
    clauses = []
    params.each_with_index do |t, i|
      stored = flow == :store ? i > 0 : flow == :take || flow == :project ? i == 0 && !(t.match?(/\A&/) && !fat_rest?(t.sub(/\A&(mut |move )?\s*/, ''), types)) : false
      stored = true if (flow == :wrap || sliced) && i == 0
      form, more = arg_form(t, i + base, types, stored: stored, dropped: glue)
      return nil unless form
      args << form
      clauses.concat(more)
    end
    if %i[store copy].include?(flow)
      held = spots(params[0].sub(/\A&(mut |move )?\s*/, ''), types)
      new = []
      if flow == :copy
        inner = spots(params[1].strip.sub(/\A&\s*\[(.*)\]\z/m, '\\1'), types)
        return nil unless inner
        clauses << '(held 1 0 read)' unless inner.empty?
        new = inner.map { |o, _| "(loaded 1 0 #{o} exact)" }
      else
        params.each_with_index { |t, i| new.concat(sources_in(t, i, types) || (return nil)) if i > 0 }
      end
      unless held.empty?
        n = new.length
        return nil if n == 0 || held.length % n != 0
        held.each_with_index { |(o, _), j| clauses << "(into 0 #{o} #{new[j % n]})" }
      end
    end
    refs = empty ? [] : spots(ret, types)
    return nil unless refs
    from = case flow
           when :project
             part.length > 1 ? part.map { |p| elements_of(params[0], base, types, p) } : elements_of(params[0], base, types, part[0])
           when :wrap then sources_in(params[0], base, types)
           when :take
             # What a reference argument holds, or a value argument.
             t = params[0].strip
             x = t.sub(/\A&(mut |move )?\s*/, '')
             if !part.empty?
               at = part.flat_map { |p| part_spots(x, types, p) || (return nil) }
               at.map { |o| "(loaded #{base} #{o} exact)" }
             elsif t.start_with?('&') && !fat_rest?(x, types)
               spots(x, types)&.map { |o, _| "(loaded #{base} #{o} exact)" }
             else
               sources_in(t, base, types)
             end
           end
    returned = []
    if !refs.empty? && %i[project take wrap].include?(flow)
      return nil if from.nil? || from.any?(&:nil?)
      if part.length > 1 && flow == :project
        # A key's reference, then a value's.
        return nil unless refs.length == part.length
        refs.each_with_index { |(o, _), j| from[j].each { |src| clauses << "(into 0 #{o} #{src})" } }
      elsif from.empty?
        # (The argument is known to hold none: the residual of a Result<&T, E> is its error.)
        return nil if flow == :project || pointer
        refs.each { |o, _| clauses << "(into 0 #{o} (null))" }
      elsif pointer
        returned = flow == :project ? from : [from[0]]
      elsif needle
        return nil unless refs.length == 2
        clauses << "(into 0 #{refs[0][0]} #{from[0]})" << "(into 0 #{refs[1][0]} (loaded #{needle + base} 0 exact))"
      elsif flow == :project
        refs.each { |o, _| from.each { |src| clauses << "(into 0 #{o} #{src})" } }
      else
        if (a = array_of(params[0].to_s)) && a[1] > 1
          # Any of the array's elements may be what an element of the result is.
          per = from.length / a[1]
          refs.each_with_index { |(o, _), j| a[1].times { |i| clauses << "(into 0 #{o} #{from[i * per + j % per]})" } }
          return form(name, 'void', clauses, args)
        end
        n = [from.length, refs.length].min
        n = 1 if params[0].match?(SLICE_ITER) || refs.length % n != 0
        refs.each_with_index { |(o, _), j| clauses << "(into 0 #{o} #{from[j % n]})" }
      end
    elsif base == 1
      refs.each { |o, _| clauses << "(into 0 #{o} (null))" }
    end
    returns = scalar || pointer ? rust_type_to_pathb(ret, types) : 'void'
    form(name, returns, returned + clauses, args)
  end

  # The offsets of the references in the keys (PART :k) or the values (:v) of map type TY: of the pair that stands for all.
  def self.part_spots(ty, types, part, at = nil)
    m = model(ty, types)
    return nil unless m
    f = types[m[:elem]][:fields][part == :k ? 0 : 1]
    spots(f[:type], types, (at || m[:at][0]) + f[:off])&.map(&:first)
  end

  # HashMap::insert, which may give the old value back (:exchange), `entry` (:entry: the result holds the key and a `&mut` to
  # the value), Entry's or_insert and or_default (:fill), and RefCell's borrow and borrow_mut (:guard).
  def self.entry_summary(name, flow, types)
    params, ret = @sigs[name]
    ret = ret.strip
    x = params[0].strip.sub(/\A&(mut |move )?\s*/, '')
    pointer = ret.start_with?('&')
    return nil if pointer ? fat_rest?(ret.sub(/\A&(mut )?\s*/, ''), types) : !bytes_known?(ret, types)
    return nil if pointer && !bytes_known?(ret, types)
    base = pointer ? 0 : 1
    args = pointer ? [] : ["(init #{rust_type_to_pathb(ret, types)})"]
    clauses = []
    params.each_with_index do |t, i|
      form, more = arg_form(t, i + base, types, stored: i > 0)
      return nil unless form
      args << form
      clauses.concat(more)
    end
    refs = spots(ret, types)
    return nil unless refs
    if flow == :guard
      cell = types[x]
      flag = cell && !borrowing?(x, types) && find_field(x, /\AZRG2cE9core0_0_04cell4Cell1g/, types)
      return nil unless flag && types[ret][:guard] && refs.length == 1
      clauses << "(into 0 #{refs[0][0]} (from-arg 1 #{flag[0]} shared))"
      return form(name, 'void', clauses, args)
    end
    if flow == :fill
      at = types[x][:view] && types[x][:fields][1][:off]
      return nil unless at && pointer
      if params.length > 1
        held = spots(params[1], types)
        new = sources_in(params[1], 1, types)
        return nil unless held && new
        inner = spots(ret.sub(/\A&mut\s*/, ''), types)
        return nil unless inner && inner.length == new.length
        unless inner.empty?
          clauses << "(held 0 #{at} write)"
          inner.each_with_index { |(o, _), j| clauses << "(intact 0 #{at} #{o})" << "(into 0 #{at} #{o} #{new[j]})" }
        end
      end
      return form(name, rust_type_to_pathb(ret, types), ["(loaded 0 #{at} exact)"] + clauses, args)
    end
    m = model(x, types)
    return nil unless m
    kinds = flow == :entry ? [:k] : %i[k v]
    new = []
    kinds.each_with_index { |_p, i| new.concat(sources_in(params[i + 1], i + 1 + base, types) || (return nil)) }
    m[:at].each do |o|
      at = kinds.flat_map { |p| part_spots(x, types, p, o) || (return nil) }
      return nil unless at.length == new.length
      at.each_with_index { |a, j| clauses << "(into #{base} #{a} #{new[j]})" }
    end
    if flow == :entry
      key = sources_in(params[1], 1 + base, types)
      ref = types[ret][:view] && types[ret][:fields][1][:off]
      return nil unless ref && refs.length == key.length + 1
      key.each_with_index { |src, j| clauses << "(into 0 #{refs[j][0]} #{src})" }
      elements_of(params[0], base, types, :v).each { |src| clauses << "(into 0 #{ref} #{src})" }
    else
      old = part_spots(x, types, :v)
      return nil unless old && refs.length == old.length
      refs.each_with_index { |(o, _), j| clauses << "(into 0 #{o} (loaded #{base} #{old[j]} exact))" }
    end
    form(name, 'void', clauses, args)
  end

  # Any other function of the standard library whose signature leaves it no place to keep a reference: its result holds
  # none, no `&mut` argument is to a value that could, and none is passed inside a by-value argument (which a `T: 'static`
  # bound could send elsewhere: thread::spawn). It then only reads what its `&` arguments refer to and writes what its
  # `&mut` ones do. One with a raw pointer or an UnsafeCell in its signature is left out: that can reach more than it says.
  def self.free_summary(name, path, types)
    return nil if path.start_with?('"bin#"') || path.match?(/\A<?"bin#"[^ ]*>?::[^ ]*\z/)
    params, ret = @sigs[name]
    ret = ret.strip
    return nil if ret == '!' || borrowing?(ret, types)
    scalar = SCALARS.include?(ret)
    empty = ret == '()' || type_size_align(ret, types)[0] == 0
    return nil unless empty || bytes_known?(ret, types)
    base = scalar || empty ? 0 : 1
    args = base == 1 ? ["(init #{rust_type_to_pathb(ret, types)})"] : []
    clauses = []
    params.each_with_index do |t, i|
      t = t.strip
      x = t.sub(/\A&(mut |move )?\s*/, '')
      # (A cell of values without references may be written through a `&`: nothing the checker follows changes.)
      return nil if holds_unsafe_cell?(x, types) && borrowing?(x, types)
      if t.start_with?('&') && !t.match?(/\A&(mut|move) /)
        return nil if x.start_with?('*') || (borrowing?(x, types) && !x.start_with?('dyn') && spots(x, types).nil?)
      elsif t.match?(ARGUMENTS_TYPE)
        # What format_args! made: read with what it refers to, as _print does.
        args << "(byval-deep #{rust_type_to_pathb(t, types)})"
        next
      elsif borrowing?(x, types)
        return nil
      end
      form, more = arg_form(t, i + base, types)
      return nil unless form
      args << form
      clauses.concat(more)
    end
    form(name, scalar ? rust_type_to_pathb(ret, types) : 'void', clauses, args)
  end

  ARGUMENTS_TYPE = /\AZRG2cE9core0_0_03fmt9Arguments0g\z/

  # Box<[T; N]> as Box<[T]>, which mrustc writes as the construction of a Box from the parts of another (unsize_boxes): each
  # element of the result holds what any of the array's did.
  UNSIZE = 'nfcxx::unsize'

  def self.unsize_summary(name, types)
    params, ret = @sigs[name]
    from = model(params[0], types)
    to = model(ret, types)
    return nil unless from && to && bytes_known?(ret, types) && bytes_known?(params[0], types)
    elem, n = array_of(from[:elem])
    refs = spots(elem, types)
    return nil unless refs
    step, _ = type_size_align(elem, types)
    clauses = to[:at].flat_map { |at| refs.flat_map { |o, _| n.times.map { |i| "(into 0 #{at + o} (loaded 1 #{i * step + o} exact))" } } }
    form(name, 'void', clauses, ["(init #{rust_type_to_pathb(ret, types)})", "(byval #{rust_type_to_pathb(params[0], types)})"])
  end

  # Whether drop glue NAME is a container's whose elements hold references. Vec's Drop is #[may_dangle]: dropping it does
  # not use them, unless the drop of an element does.
  def self.lets_go?(name, types)
    !let_go(name, types).empty?
  end

  # The offsets of the references that the container drop glue NAME drops lets go of: those not inside a program type with
  # an `impl Drop`, whose body may use them.
  def self.let_go(name, types)
    path = @paths && @paths[name]
    return [] unless path && path.end_with?('::#drop_glue')
    x = @sigs[name][0][0].strip.sub(/\A&(mut |move )?\s*/, '')
    m = model(x, types)
    return [] if x.match?(STRICT_DROPS)
    return undropped(x, types, 0) if !m && types[x] && parts_of(x, types).any? { |y| types[y] && types[y][:family] } && !drop_uses?(x, types)
    return [] unless m && m[:kind] == :vec && spots(x, types)
    m[:at].flat_map { |o| undropped(m[:elem], types, o) }
  end

  def self.undropped(ty, types, base)
    ty = ty.strip
    return [base] if ty.start_with?('&')
    return [] if ty.match?(STRICT_DROPS)
    path = bin_type_path(ty)
    return [] if path && ($drop_impls || []).include?(path)
    return (spots(ty, types, base) || []).map(&:first) if types[ty] && types[ty][:family]
    if (m = model(ty, types))
      return m[:at].flat_map { |o| undropped(m[:elem], types, base + o) }
    end
    t = types[ty]
    return (spots(ty, types, base) || []).map(&:first) unless drop_uses?(ty, types)
    if t && t[:tag]
      return (described_variants(ty, types) || []).flat_map { |o, v| undropped(v, types, base + o) }
    end
    return [] unless t
    t[:fields].flat_map { |f| undropped(f[:type], types, base + f[:off]) }
  end

  # A DROP of a value whose drop glue lets go of its references first (let_go), appended to STMTS before the glue's call at
  # ADDR. Returns the next register.
  def self.before_drop(name, addr, stmts, regi, types)
    let_go(name, types).each do |off|
      stmts << "(let %#{regi} (ptr (ptr void)) (offset #{addr} #{off}))"
      stmts << "(let-go %#{regi})"
      regi += 1
    end
    regi
  end

  # mrustc's text for a Box, as the model has it. BODY is a function's MIR, LOCALS and PARAMS its types.
  #   (*b.0 .0 .0)   what a Box points to, through its Unique and NonNull: field 0 of the model's record
  #   vec![a, b]     an allocation, a store of the array through it and a transmute to a Box: Box::new of the array
  #   {{{MAKEDST b.0 .0 .0, n}}, b.1}   Box<[T; N]> as Box<[T]>: a call of UNSIZE
  # Returns the body and whether it still says what the program computes: a Box of a sized value does, as that value;
  # a boxed slice or a recursive type is a model.
  def self.rewrite_boxes(body, types, locals, params)
    body = allocated_boxes(body, types, locals)
    sized = body
    body = unsize_boxes(body, types, locals)
    body = slice_places(body, types, locals, params)
    exact = body == sized
    body = body.each_line.map { |ln| ln.include?('.0 .0)') ? box_places(ln, types, locals, params) : ln }.join if body.include?('.0 .0)')
    rewritten = MonomirRecursive.rewrite(body, types, locals, params)
    [rewritten, exact && rewritten == body]
  end

  # The innermost `(*P.0 .0 .0)` of LINE with P a modelled Box becomes `P.0`, until none is left.
  def self.box_places(line, types, locals, params)
    done = 0
    while (at = line.index('.0 .0)', done))
      stop = at + 5
      depth = 0
      start = stop
      until start < 0
        depth += 1 if line[start] == ')'
        depth -= 1 if line[start] == '('
        break if depth == 0
        start -= 1
      end
      return line if start < 0
      done = at + 1
      inner = line[start..stop]
      next unless inner =~ /\A\(\*(.*?) ?\.0 \.0 \.0\)\z/m || inner =~ /\A\(\*(.*)\.0 \.0 \.0\)\z/m
      place = $1.rstrip
      ty = place_type(place, types, locals, params)
      m = ty && model(ty, types)
      next unless m && m[:kind] == :box
      to = place + (place.match?(/\.\d+\z/) ? ' .0' : '.0')
      rest = line[stop + 1..]
      line = line[0...start] + to + (rest.start_with?('.') ? ' ' : '') + rest
      done = 0
    end
    line
  end

  def self.paths
    @paths
  end

  def self.sigs
    @sigs
  end

  def self.synthetic(path, params, ret)
    name = "ZRIGnfcxx#{@synthetic = (@synthetic || 0) + 1}"
    @paths[name] = path
    @sigs[name] = [params, ret]
    name
  end

  def self.allocated_boxes(body, types, locals)
    return body unless body.include?('exchange_malloc0g(')
    body.scan(/^\s*CALL (var\d+) = \S*exchange_malloc0g\([^\n]*\) goto (\d+)/).each do |raw, _|
      cast = body[/^\s*ASSIGN (var\d+) = CAST #{raw} as \*mut [^\n]+;\n/, 1]
      next unless cast
      make = body.match(/^(\s*)CALL (var\d+) = "transmute"<(\S+?),[^\n]*>\(#{cast}, \) goto (\d+) else (\d+)/)
      next unless make && (m = model(locals[make[2]].to_s, types)) && m[:kind] == :box
      store = body.match(/^\s*ASSIGN \(\*#{cast}\) = =(\S.*?);\n/)
      next unless store && body.gsub(/^\s*SCOPEEND [^\n]*/, '').scan(/\b#{cast}\b/).length == 4 # its let, the cast, the store and the transmute
      new = synthetic("<alloc::boxed::Box<#{m[:elem]},alloc::alloc::Global>>::new", [m[:elem]], locals[make[2]])
      body = body.sub(store[0], '').sub(/^\s*ASSIGN #{cast} = CAST #{raw} as [^\n]+;\n/, '')
      body = body.sub(make[0], "#{make[1]}CALL #{make[2]} = #{new}(#{store[1]}, ) goto #{make[4]} else #{make[5]}")
      body = body.sub(/^(\s*)CALL #{raw} = \S*exchange_malloc0g\([^\n]*\) goto (\d+)[^\n]*/, '\1GOTO \2')
    end
    body
  end

  def self.unsize_boxes(body, types, locals)
    return body unless body.include?('MAKEDST')
    n = 90_000
    body.scan(/^\s*ASSIGN (var\d+) = MAKEDST (\S.*?) ?\.0 \.0 \.0, [^\n]+;\n/).each do |raw, from|
      ty = place_type(from, types, locals, [])
      m = ty && model(ty, types)
      next unless m && m[:kind] == :box && array_of(m[:elem])
      ptr = body[/^\s*ASSIGN (var\d+) = \{ #{raw}, \}: [^\n]+;\n/, 1]
      uniq = ptr && body[/^\s*ASSIGN (var\d+) = \{ #{ptr}, (?:var\d+, )?\}: [^\n]+;\n/, 1]
      last = uniq && body.match(/^(\s*)ASSIGN (\S.*?) = \{ #{uniq}, #{Regexp.escape(from)} ?\.1, \}: (\S+);\n/)
      next unless last && model(last[3], types)
      call = synthetic(UNSIZE, [ty], last[3])
      indent = last[1].delete("\n")
      n += 1
      body = body.sub(last[0], "#{indent}CALL #{last[2]} = #{call}(#{from}, ) goto #{n} else #{n}\n\t}\n\t#{n}: {\n")
      [raw, ptr, uniq].each { |v| body = body.sub(/^\s*ASSIGN #{v} = [^\n]*;\n/, '') }
    end
    body
  end

  # Places that are elements of a container or an array for all of them, as calls of the methods that give one:
  #   MAKEDST a, n             a slice of an array of references: it may point to any of them (SLICE_OF)
  #   (*b.0 .0 .0)[i]          an element of a Box<[T]>, as `index` gives; and the slice itself, as `deref` does
  SLICE_OF = 'nfcxx::slice_of'
  WHOLE = 'nfcxx::whole'

  def self.slice_places(body, types, locals, params)
    return body unless body.include?('MAKEDST') || body.include?('.0 .0)')
    n = 91_000
    lets = []
    call = lambda do |dest, name, arg|
      n += 1
      "\t\tCALL #{dest} = #{name}(#{arg}, ) goto #{n} else #{n}\n\t}\n\t#{n}: {\n"
    end
    temp = lambda do |ty|
      n += 1
      lets << "\tlet var#{n}: #{ty};\n"
      "var#{n}"
    end
    out = body.each_line.map do |ln|
      if (m = ln.match(/^\s*ASSIGN (var\d+) = MAKEDST (var\d+), \d+ usize;$/))
        from = locals[m[2]].to_s.strip
        to = locals[m[1]].to_s.strip
        a = from.start_with?('&') && to.start_with?('&') && array_of(from.sub(/\A&(mut )?\s*/, ''))
        next ln unless a && a[1].between?(1, 64) && borrowing?(a[0], types) && spots(a[0], types)
        next call.call(m[1], synthetic(SLICE_OF, [from], to), m[2])
      end
      next ln unless ln.include?('.0 .0)') && ln.match?(/^\s*ASSIGN /)
      before = +''
      while (m = ln.match(/(&mut |&)?\(\*(\(\*\w+\)(?: ?\.\d+)*|\w+(?: ?\.\d+)*) ?\.0 \.0 \.0\)(\[\w+\])?/))
        ty = place_type(m[2], types, locals, params)
        c = ty && ty.match?(BOX_TYPE) && model(ty, types)
        break unless c && c[:kind] == :vec
        store = ln.match?(/^\s*ASSIGN #{Regexp.escape(m[0])}/)
        whole = m[3].nil?
        # A read of an element; a borrow with nothing after it is of the element (or the slice), any other of a part.
        last = m.post_match.match?(/\A;$/)
        break if whole && !(m[1] && last)
        unique = store || m[1] == '&mut '
        ref = temp.call("&#{'mut ' if unique}#{ty}")
        before << "\t\tASSIGN #{ref} = &#{'mut ' if unique}#{m[2]};\n"
        elem = "&#{'mut ' if unique}#{whole ? "[#{c[:elem]}]" : c[:elem]}"
        to = temp.call(elem)
        before << call.call(to, synthetic(WHOLE, ["&#{'mut ' if unique}#{ty}"], elem), ref)
        ln = m.pre_match + (m[1] ? "#{m[1]}(*#{to})" : "(*#{to})") + m.post_match
      end
      before + ln
    end
    lets.join + out.join
  end

  # Interior mutability (docs/notes/mrustc-borrowck.md, "Interior mutability"). The bytes of an
  # UnsafeCell<T> may be written through a shared reference. The translator marks each UnsafeCell type
  # with an (interior-mutable ...) form, and the checker accepts a write through a shared loan into those
  # bytes when it leaves the checker's state unchanged: a scalar over initialized bytes holding no pointer.
  # So, as for containers, only a cell of a scalar is covered. Cell never hands out a reference into
  # itself (get_mut takes &mut self); RefCell's guards do, and their dynamic check is the runtime's.
  UNSAFE_CELL = /\AZRG2cE9core0_0_04cell10UnsafeCell/
  CELL = 'core::cell::Cell<(?<t>\w+)>'
  REFCELL = 'core::cell::RefCell<(?<t>\w+)>'

  # Cell::set, replace and take write the cell through `&self`: a write argument the checker accepts
  # through a shared loan, as above. RefCell::replace panics if the cell is borrowed (runtime-checked).
  CELL_SUMMARIES = [
    [/\A<#{CELL}>::new\z/, [:value], :init],
    [/\A<#{CELL}>::get\z/, [:read], :scalar],
    [/\A<#{CELL}>::set\z/, [:write, :value], :void],
    [/\A<#{CELL}>::replace\z/, [:write, :value], :scalar],
    [/\A<#{CELL}>::take\z/, [:write], :scalar],
    [/\A<#{CELL}>::into_inner\z/, [:byval], :scalar],
    [/\A<#{CELL}>::get_mut\z/, [:write], [:alias, 0, :exclusive]],
    [/\A<#{REFCELL}>::new\z/, [:value], :init],
    [/\A<#{REFCELL}>::replace\z/, [:write, :value], :scalar],
    # Scalar guard reborrows use the guard's first word as a proxy for T.
    # An addr effect preserves the flag pointer while returning an exclusive
    # alias. Writes through the alias affect only the proxy, never the flag.
    [/\A<core::cell::Ref<(?<t>\w+)> as core::ops::deref::Deref>::deref\z/, [:read], [:alias, 0, :shared]],
    [/\A<core::cell::RefMut<(?<t>\w+)> as core::ops::deref::DerefMut>::deref_mut\z/, [:addr], [:alias, 0, :exclusive]],
    [/\A<core::cell::RefMut<(?<t>\w+)> as core::ops::deref::Deref>::deref\z/, [:read], [:alias, 0, :shared]]
  ].freeze

  # The (interior-mutable ...) forms for the UnsafeCell types among LAID, the structs given layouts (name => record). An
  # opaque record (an enum is inside) names no fields, so the form gives the bytes of the cells at fixed places in it.
  def self.interior_forms(laid, types)
    laid.filter_map do |n, record|
      next "(interior-mutable (struct #{n.inspect}))" if n.match?(UNSAFE_CELL)
      next unless record.include?('(field "<bytes>" ')
      cells = cell_bytes(n, types)
      next if cells.empty?
      "(interior-mutable (struct #{n.inspect}) #{cells.map { |off, size| "(bytes #{off} #{size})" }.join(' ')})"
    end
  end

  # The [offset, size] of each UnsafeCell in a value of TY that no enum holds.
  def self.cell_bytes(ty, types, base = 0)
    ty = ty.strip
    t = types[ty]
    return [] if t.nil? || t[:tag] || ty.start_with?('&', '*')
    return t[:size] > 0 ? [[base, t[:size]]] : [] if ty.match?(UNSAFE_CELL)
    t[:fields].flat_map { |f| cell_bytes(f[:type], types, base + f[:off]) }
  end

  # Whether a value of TY holds an UnsafeCell. Such a type is never Copy (UnsafeCell is not), so a use of
  # it is a move, though the standard library's Cell and RefCell have no drop glue.
  def self.holds_unsafe_cell?(ty, types, depth = 0)
    ty = ty.strip
    return true if ty.match?(UNSAFE_CELL)
    ty = ty[1...-1].split(";", 2)[0].strip if ty.start_with?("[") && ty.include?(";")
    t = types[ty]
    return false unless t && depth < 16
    t[:fields].any? { |f| holds_unsafe_cell?(f[:type], types, depth + 1) }
  end

  # Scalar guards use the first word as the deref summaries' scalar place.
  # The second word keeps the loan on the cell alive through the last
  # access to its borrow flag, including the update in drop glue.
  GUARD_CALLS = [
    [/\A<#{REFCELL}>::borrow\z/, :borrow],
    [/\A<#{REFCELL}>::borrow_mut\z/, :borrow_mut],
    [/\A<core::cell::Ref<(?<t>.+)>>::#drop_glue\z/, :drop_ref],
    [/\A<core::cell::RefMut<(?<t>.+)>>::#drop_glue\z/, :drop_ref_mut]
  ].freeze

  # The kind of guard lowering for NAME, or nil.
  def self.guard_call(name)
    path = @paths && @paths[name]
    return nil unless path && @sigs[name]
    GUARD_CALLS.each do |re, kind|
      m = re.match(path)
      return SCALARS.include?(m[:t]) || %i[drop_ref drop_ref_mut].include?(kind) ? kind : nil if m
    end
    nil
  end

  # [offset, type] of the field of struct TY whose type matches RE, or nil.
  def self.find_field(ty, re, types)
    t = types[ty.strip]
    f = t && t[:fields].find { |g| g[:type].strip.match?(re) }
    f ? [f[:off], f[:type].strip] : nil
  end

  # A guard's layout: [offset of its NonNull (the value's reference), offset of its flag reference, the
  # flag reference's Path B type], or nil.
  def self.guard_fields(guard, types)
    value = find_field(guard, /\AZRG3cE9core0_0_03ptr8non_null7NonNull/, types)
    borrow = find_field(guard, /\AZRG2cE9core0_0_04cell(9BorrowRef|12BorrowRefMut)0g\z/, types)
    flag = borrow && find_field(borrow[1], /\A&/, types)
    return [0, borrow[0] + flag[0], rust_type_to_pathb(flag[1], types)] if flag && types[guard][:guard]
    return nil unless value && borrow
    return nil unless flag && types[value[1]] && types[value[1]][:fields][0]
    return nil unless types[value[1]][:fields][0][:off] == 0 && flag[0] == 0
    [value[0], borrow[0] + flag[0], rust_type_to_pathb(flag[1], types)]
  end

  # Statements for a guard call to NAME of KIND: DEST is the guard's address for borrow and borrow_mut,
  # ARGS the argument values. Returns [statements, next register, result value or nil], or nil when the
  # types are not the ones expected.
  def self.lower_guard(kind, name, dest, args, regi, types)
    params, ret = @sigs[name]
    out = []
    reg = lambda do |ty, expr|
      out << "(let %#{regi} #{ty} #{expr})"
      regi += 1
      "%#{regi - 1}"
    end
    at = ->(ty, base, off) { off == 0 ? base : reg.call(ty, "(offset #{base} #{off})") }
    # The flag is the isize at the start of the cell's Cell<isize>: read it and write it back, changed.
    update_flag = lambda do |flag, op|
      old = reg.call('long', "(load long #{flag})")
      out << "(store long #{flag} (#{op} long #{old} (const long 1)))"
    end
    case kind
    when :borrow, :borrow_mut
      return nil unless dest && params.length == 1 && params[0].strip =~ /\A&(.+)\z/
      cell = $1.strip
      value = find_field(cell, UNSAFE_CELL, types)
      flag = find_field(cell, /\AZRG2cE9core0_0_04cell4Cell1g/, types)
      fields = guard_fields(ret, types)
      return nil unless value && flag && fields
      # Deref summaries alias offset zero. Reserve that word for the scalar.
      return nil unless fields[0] == 0 && fields[1] >= 8
      fp = at.call(fields[2], args[0], flag[0])
      update_flag.call(fp, kind == :borrow ? 'wadd' : 'wsub')
      out << "(store unsigned_long #{dest} (const unsigned_long 0))"
      out << "(store #{fields[2]} #{at.call("(ptr #{fields[2]})", dest, fields[1])} #{fp})"
      [out, regi, nil]
    when :drop_ref, :drop_ref_mut
      return nil unless params.length == 1 && params[0].strip =~ /\A&move (.+)\z/
      fields = guard_fields($1.strip, types)
      return nil unless fields
      fp = reg.call(fields[2], "(load #{fields[2]} #{at.call("(ptr #{fields[2]})", args[0], fields[1])})")
      update_flag.call(fp, kind == :drop_ref ? 'wsub' : 'wadd')
      [out, regi, nil]
    end
  end
end
