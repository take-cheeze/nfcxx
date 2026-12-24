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
# SUMMARIES cover containers of an element type that is a primitive scalar. Such an element holds
# no reference, so a Vec or Box of it never keeps a borrow, and its drop reads nothing but its own
# place. Pushing a reference into a Vec keeps it, which a summary cannot say: KEPT adds the stores
# of the pointers that slices, iterators and Vec<&T> keep.
module MonomirStd
  SCALARS = %w[u8 i8 u16 i16 u32 i32 u64 i64 usize isize f32 f64 bool char].freeze
  VEC = 'alloc::vec::Vec<(?<t>\w+),alloc::alloc::Global>'
  BOX = 'alloc::boxed::Box<(?<t>\w+),alloc::alloc::Global>'
  RANGE = 'core::ops::range::Range<(?<t>\w+)>'
  OPTION = 'core::option::Option<(?<t>\w+)>'

  # Each entry: [path pattern, argument effects, result]. An argument effect is :read or :write for
  # a reference argument (its referent), :value for a scalar, :byval for a struct passed by value
  # (read, and not kept). The `T` the pattern names, if any, must be a scalar. The result is :void, :scalar,
  # :init (an aggregate the callee initializes in the caller's buffer, which comes first), or
  # [:alias, ARG, :shared|:exclusive], a reference into argument ARG's referent.
  #
  # Vec's element storage is on the heap, which the checker does not track. A reference to an
  # element is modelled as one into the Vec itself, at offset 0, with the Vec's loan: that is the
  # loan rustc gives it too, and it conflicts with every later use of the Vec through `&mut`.
  SUMMARIES = [
    [/\A<#{VEC}>::new\z/, [], :init],
    [/\A<#{VEC}>::with_capacity\z/, [:value], :init],
    [/\A<#{VEC}>::push\z/, [:write, :value], :void],
    [/\A<#{VEC}>::clear\z/, [:write], :void],
    [/\A<#{VEC}>::truncate\z/, [:write, :value], :void],
    [/\A<#{VEC}>::pop\z/, [:write], :init],
    [/\A<#{VEC}>::len\z/, [:read], :scalar],
    [/\A<#{VEC}>::is_empty\z/, [:read], :scalar],
    [/\A<#{VEC}>::capacity\z/, [:read], :scalar],
    [/\A<#{VEC} as core::ops::index::Index<usize>>::index\z/, [:read, :value], [:alias, 0, :shared]],
    [/\A<#{VEC} as core::ops::index::IndexMut<usize>>::index_mut\z/, [:write, :value], [:alias, 0, :exclusive]],
    # Drop glue frees the Vec's buffer: an exclusive use of the Vec's own bytes, which conflicts
    # with any loan of it still live (a reference that outlives the Vec).
    [/\A<#{VEC}>::#drop_glue\z/, [:write], :void],
    # A Box of a scalar is modelled as holding its value in its own place (box_scalar), so
    # `&*b` is a loan of `b`, as in rustc, and dropping or moving `b` conflicts with it.
    [/\A<#{BOX}>::new\z/, [:value], :init],
    [/\A<#{BOX}>::#drop_glue\z/, [:write], :void],
    # `for i in a..b`: the Range is a struct of two scalars, and next returns an Option of one.
    [/\A<#{RANGE} as core::iter::traits::collect::IntoIterator>::into_iter\z/, [:byval], :init],
    [/\A<#{RANGE} as core::iter::traits::iterator::Iterator>::next\z/, [:write], :init],
    [/\A<#{OPTION}>::unwrap\z/, [:byval], :scalar],
    [/\A<#{OPTION}>::is_some\z/, [:read], :scalar],
    [/\A<#{OPTION}>::is_none\z/, [:read], :scalar],
    # mem::drop and mem::forget take a value of any type by value and keep nothing: the caller has
    # moved it into the call, so its drop is the callee's (or never happens).
    [/\Acore::mem::(drop|forget)<.+>\z/, [:byval], :void]
  ].freeze

  # Views and containers of references. A summary keeps no pointer, so the translator follows the call
  # with stores of the pointers the result or an argument keeps (KEPT, below). Each entry: [path
  # pattern, argument effects, result, keeps]. Effects and results are as above, plus :ref (a
  # reference argument to a scalar or a reference, read), :slice (a `&[T]` or `&str` passed by value,
  # read with what it points to: (byval-deep T)), :ret (a pointer result, the kept pointer) and
  # [:alias, ARG, MODE, OFF]. A keep is [TO, FROM] or [TO, FROM, :join]:
  #   FROM  [:arg, I, OFF]  pointer argument I moved by OFF bytes
  #         [:at, I, OFF]   the pointer stored at OFF in argument I (its referent, or its by-value
  #                         copy), read before the call, since a call that writes forgets it
  #         :null           no pointer
  #   TO    [:dest, OFF]    the result's buffer; :ret the result; [:at, I, OFF] argument I's memory.
  #         :join keeps the pointer there as well, so the place holds the union of both; :first
  #         stores before the call instead of after it.
  #
  # A slice `&[T]` or `&str` is two words, the address of its first element and its length
  # (fat_layout). Its elements are modelled by the first one, as a Vec's are by the Vec: indexing a
  # slice is the slice's own pointer, and its loans are those of the place it was made from. A slice
  # of a Vec points at the Vec, at offset 0 for scalar elements. A Vec<&T> keeps the references
  # pushed into it at offset 8 of the Vec (its buffer pointer's bytes), each push joining the new one
  # with the ones there, so every element's loans stay live while the Vec is used, as rustc's single
  # lifetime for the element type does. Writes of an element of a Vec<&T> would replace that union
  # (a strong update), so its index_mut, as_mut_slice and iter_mut have no entries.
  #
  # Slice iterators hold their position as a pointer at offsets 0 and 8, both the slice's pointer
  # here; next returns an Option<&T>, whose layout is one pointer (option_ref_layout).
  EL = '(?<t>(?:& )*\w+)'
  REF = '(?<t>(?:& )+\w+)'
  VEC_EL = "alloc::vec::Vec<#{EL},alloc::alloc::Global>"
  VEC_REF = "alloc::vec::Vec<#{REF},alloc::alloc::Global>"
  ITER = "core::slice::iter::Iter<#{EL}>"
  STRING = 'alloc::string::String'
  INTO_ITER = 'core::iter::traits::collect::IntoIterator>::into_iter'
  ITER_SLICE = [[[:dest, 0], [:at, 0, 0]], [[:dest, 8], [:at, 0, 0]]].freeze
  VEC_SLICE = [[[:dest, 0], [:arg, 0, :e]]].freeze
  VEC_ITER = [[[:dest, 0], [:arg, 0, :e]], [[:dest, 8], [:arg, 0, :e]]].freeze
  VEC_KEEP = [[[:at, 0, 8], [:at, 0, 8]]].freeze
  TOUCH = [[:touch, 0]].freeze
  KEPT = [
    [/\A<#{VEC_REF}>::new\z/, [], :init, [[[:dest, 8], :null]]],
    [/\A<#{VEC_REF}>::with_capacity\z/, [:value], :init, [[[:dest, 8], :null]]],
    [/\A<#{VEC_REF}>::push\z/, [:write, :ref], :void, TOUCH + [[[:at, 0, 8], [:arg, 1, 0], :join]]],
    [/\A<#{VEC_REF}>::pop\z/, [:write], :init, TOUCH + [[[:dest, 0], [:at, 0, 8]]] + VEC_KEEP],
    [/\A<#{VEC_REF}>::clear\z/, [:write], :void, TOUCH + VEC_KEEP],
    [/\A<#{VEC_REF}>::truncate\z/, [:write, :value], :void, TOUCH + VEC_KEEP],
    [/\A<#{VEC_REF}>::(len|is_empty|capacity)\z/, [:read], :scalar, TOUCH],
    [/\A<#{VEC_REF} as core::ops::index::Index<usize>>::index\z/, [:read, :value], [:alias, 0, :shared, 8], TOUCH],
    # Vec's Drop is #[may_dangle]: dropping it does not use the references it holds, which are gone first.
    [/\A<#{VEC_REF}>::#drop_glue\z/, [:write], :void, [[[:at, 0, 8], :null, :first]]],
    [/\A<#{VEC_EL}>::as_slice\z/, [:read], :init, VEC_SLICE],
    [/\A<#{VEC_EL} as core::ops::deref::Deref>::deref\z/, [:read], :init, VEC_SLICE],
    [/\A<#{VEC}>::as_mut_slice\z/, [:write], :init, VEC_SLICE],
    [/\A<#{VEC} as core::ops::deref::DerefMut>::deref_mut\z/, [:write], :init, VEC_SLICE],
    [/\A<& #{VEC_EL} as #{INTO_ITER}\z/, [:read], :init, VEC_ITER],
    [/\A<\[#{EL}\]>::(len|is_empty)\z/, [:slice], :scalar, []],
    [/\A<\[#{EL}\]>::iter\z/, [:slice], :init, ITER_SLICE],
    [/\A<& \[#{EL}\] as #{INTO_ITER}\z/, [:slice], :init, ITER_SLICE],
    [/\A<\[#{EL}\]>::(first|last)\z/, [:slice], :init, [[[:dest, 0], [:at, 0, 0]]]],
    [/\A<#{ITER} as #{INTO_ITER}\z/, [:byval], :init, [[[:dest, 0], [:at, 0, 0]], [[:dest, 8], [:at, 0, 8]]]],
    [/\A<#{ITER} as core::iter::traits::iterator::Iterator>::next\z/, [:write], :init,
     [[[:dest, 0], [:at, 0, 0]], [[:at, 0, 0], [:at, 0, 0]], [[:at, 0, 8], [:at, 0, 8]]]],
    [/\A<core::option::Option<#{REF}>>::unwrap\z/, [:byval], :ret, [[:ret, [:at, 0, 0]]]],
    [/\A<core::option::Option<#{REF}>>::(is_some|is_none)\z/, [:read], :scalar, []],
    [/\A<#{STRING}>::new\z/, [], :init, []],
    [/\A<#{STRING}>::push_str\z/, [:write, :slice], :void, []],
    [/\A<#{STRING}>::push\z/, [:write, :value], :void, []],
    [/\A<#{STRING}>::clear\z/, [:write], :void, []],
    [/\A<#{STRING}>::(len|is_empty|capacity)\z/, [:read], :scalar, []],
    [/\A<#{STRING}>::as_str\z/, [:read], :init, [[[:dest, 0], [:arg, 0, 0]]]],
    [/\A<#{STRING} as core::ops::deref::Deref>::deref\z/, [:read], :init, [[[:dest, 0], [:arg, 0, 0]]]],
    [/\A<#{STRING} as core::clone::Clone>::clone\z/, [:read], :init, []],
    [/\A<#{STRING}>::#drop_glue\z/, [:write], :void, []],
    [/\A<#{STRING} as core::convert::From<& str>>::from\z/, [:slice], :init, []],
    [/\A<str as alloc::string::ToString>::to_string\z/, [:slice], :init, []],
    [/\A<str>::(len|is_empty)\z/, [:slice], :scalar, []]
  ].freeze

  # The element type of a slice or str reference, as a Path B type, or nil for any other type. Only
  # elements of at most a word, scalars and references, are described.
  def self.fat_elem(ty, types)
    return nil unless ty && ty.strip =~ /\A&(mut )?\s*(.*)\z/
    rest = $2.strip
    return 'unsigned_char' if rest == 'str'
    return nil unless rest.start_with?('[') && rest.end_with?(']') && !rest.include?(';')
    e = rest[1...-1].strip
    return nil unless SCALARS.include?(e) || e =~ /\A&(&|\s)*\w+\z/ && SCALARS.include?(e.delete('& '))
    rust_type_to_pathb(e, types)
  end

  def self.fat_layout(name, types)
    e = fat_elem(name, types)
    e && "(borrow-layout (struct #{name.inspect}) 16 8 (field \"ptr\" 0 (ptr #{e})) (field \"len\" 8 unsigned_long))"
  end

  # Option<&T> is one pointer, null for None.
  def self.option_ref_layout(name, types)
    t = types[name]
    return nil unless t && t[:size] == 8 && t[:fields].length == 2 && t[:fields][0][:type].strip == '()'
    some = types[t[:fields][1][:type].strip]
    return nil unless some && some[:fields].length == 1 && some[:fields][0][:off] == 0
    ref = some[:fields][0][:type].strip
    return nil unless ref =~ /\A&(&|\s)*\w+\z/ && SCALARS.include?(ref.delete('& '))
    "(borrow-layout (struct #{name.inspect}) 8 8 (field \"f0\" 0 #{rust_type_to_pathb(ref, types)}))"
  end

  # Option<T> of a scalar is an enum, which gets no layout from its type record. It holds no
  # pointer, so its bytes are described as one array: a call that initializes it defines them all.
  OPTION_TYPE = /\AZRG2cE9core0_0_06option6Option1g/

  # mrustc v2 primitive codes for SCALARS only. Vec<&T> must retain its
  # pointer field: the KEPT summaries store element loans there.
  SCALAR_VEC = /\AZRG2cF10alloc0_0_03vec3Vec2gC[a-hnouvwx]G2c_A5alloc6Global0g\z/

  def self.layout(name, types)
    return fat_layout(name, types) if name.start_with?('&')
    return option_ref_layout(name, types) if name.match?(OPTION_TYPE) && option_ref_layout(name, types)
    t = types[name]
    # These summaries model the scalar in its owner's bytes. Exposing the
    # allocator pointer here would make a deep read follow an untracked
    # heap pointer instead of checking the loan on the owner.
    if t && (box_scalar(name, types) || name.match?(SCALAR_VEC))
      return "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} (field \"bytes\" 0 (array #{t[:size]} unsigned_char)))"
    end
    return nil unless name.match?(OPTION_TYPE) && t && t[:tag] && t[:size] > 0 && t[:size] % t[:align] == 0
    plain = ->(ty) { ty == '()' || SCALARS.include?(ty) }
    ok = t[:fields].all? do |f|
      ty = f[:type].strip
      plain.call(ty) || (types[ty] && types[ty][:fields].all? { |g| plain.call(g[:type].strip) })
    end
    return nil unless ok
    "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} (field \"bytes\" 0 (array #{t[:size]} unsigned_char)))"
  end

  BOX_TYPE = /\AZRG2cF10alloc0_0_05boxed3Box2g.*G2c_A5alloc6Global0g\z/

  # The scalar type T when TY is a Box<T> of one, else nil: the Box's first fields lead through
  # Unique and NonNull to its `*const T`.
  def self.box_scalar(ty, types)
    return nil unless ty && ty.strip.match?(BOX_TYPE)
    t = ty.strip
    4.times do
      f = types[t] && types[t][:fields][0]
      return nil unless f
      t = f[:type].strip
      if t =~ /\A\*(const|mut) (\w+)\z/
        return SCALARS.include?($2) ? $2 : nil
      end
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

  # path: name => normalized path, from the dump's "/* PATH */" line before each fn.
  # sig: name => [param types, return type].
  def self.scan(src)
    @paths = {}
    @sigs = {}
    src.scan(%r{^/\* (.*) \*/\nfn (\S+?)\((.*)\): (.+?)(?: \{| = [^\n]*;)$}) do |path, name, params, ret|
      @paths[pb_sym(name)] = normalize(path)
      @sigs[pb_sym(name)] = [parse_params_str(params), ret.strip]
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

  # The (call-effects ...) form for NAME, or nil when no entry describes it.
  # The offsets of the references in a value of TY: a reference itself, the fields of a struct or a tuple, or an Option
  # of a reference (one pointer). nil when TY may hold one where no offset names it: another enum, or a container.
  def self.reference_offsets(ty, types)
    reference_fields(ty, types)&.map(&:first)
  end

  # The same with their types: [offset, type] of each.
  def self.reference_fields(ty, types, base = 0)
    ty = ty.strip
    return fat_elem(ty, types) ? nil : [[base, ty]] if ty.start_with?('&')
    return [] if SCALARS.include?(ty) || ty == '()'
    ref = niche_ref(ty, types)
    return [[base, ref]] if ref
    t = types[ty]
    return nil unless t && !ty.start_with?('[')
    program = bin_type_path(ty) || ty.start_with?('ZRTT')
    return (borrow_layout?(ty, types) && !holds_reference?(ty, types) ? [] : nil) unless program && !t[:tag]
    t[:fields].each_with_object([]) do |f, out|
      sub = reference_fields(f[:type], types, base + f[:off])
      return nil unless sub
      out.concat(sub)
    end
  end

  # Whether the mangled name of a standard library type has a reference among its parameters (B, then s or u).
  def self.holds_reference?(ty, _types)
    ty.match?(/B[su]/)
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
    offs = reference_offsets(ty, types)
    return nil unless offs
    pt = rust_type_to_pathb(ty, types)
    scalar = SCALARS.include?(ty)
    pointer = ty.start_with?('&')
    return nil unless scalar || pointer || pt.start_with?('(struct ')
    into = lambda { |k, src| offs.map { |o| "(into #{k} #{o} #{src.call(o)})" } }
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

  def self.summary(name, types)
    return uses_summary(name) if name.start_with?(USES_PREFIX)
    if SYMBOLS[name] == :print
      return "(call-effects #{name.inspect} (returns void) (nothrow) (noescape) (closed) " \
             "(args (byval-deep (struct #{ARGUMENTS.inspect}))))"
    end
    path = @paths && @paths[name]
    return nil unless path
    if (m = path.match(/\Acore::mem::(swap|replace|take)</))
      return mem_summary(name, m[1], types)
    end
    if (m = path.match(/\A<core::option::Option<.+>>::(take|as_ref|as_mut|unwrap|is_some|is_none)\z/)) && KEPT.none? { |re, *_rest| re.match?(path) }
      option = option_summary(name, m[1], types)
      return option if option
    end
    (SUMMARIES + CELL_SUMMARIES).each do |re, effects, result|
      m = re.match(path)
      next unless m
      return nil if re.source.include?('(?<t>') && !SCALARS.include?(m[:t])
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
      return "(call-effects #{name.inspect} (returns #{returns}) (nothrow) (noescape) (closed) (args #{args.join(' ')}))"
    end
    kept_summary(name, path, types)
  end

  # The KEPT entry for NAME and its element type's offset in a Vec, or nil.
  def self.kept_entry(name)
    path = @paths && @paths[name]
    return nil unless path
    KEPT.each do |entry|
      m = entry[0].match(path)
      next unless m
      t = entry[0].source.include?('(?<t>') ? m[:t].delete(' ') : nil
      return nil unless t.nil? || SCALARS.include?(t.delete('&'))
      return [entry, t && t.start_with?('&') ? 8 : 0]
    end
    nil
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

  # The (interior-mutable ...) forms for the UnsafeCell types among NAMES, the structs given layouts.
  def self.interior_forms(names)
    names.select { |n| n.match?(UNSAFE_CELL) }.map { |n| "(interior-mutable (struct #{n.inspect}))" }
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
    [/\A<core::cell::Ref<(?<t>\w+)>>::#drop_glue\z/, :drop_ref],
    [/\A<core::cell::RefMut<(?<t>\w+)>>::#drop_glue\z/, :drop_ref_mut]
  ].freeze

  # The kind of guard lowering for NAME, or nil.
  def self.guard_call(name)
    path = @paths && @paths[name]
    return nil unless path && @sigs[name]
    GUARD_CALLS.each do |re, kind|
      m = re.match(path)
      return SCALARS.include?(m[:t]) ? kind : nil if m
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
    return nil unless value && borrow
    flag = find_field(borrow[1], /\A&/, types)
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

  def self.kept_summary(name, path, types)
    entry, _ = kept_entry(name)
    return nil unless entry
    _, effects, result, = entry
    params, ret = @sigs[name]
    return nil unless params.length == effects.length
    thin = ->(pt) { pt.start_with?('(ptr ') || !pt.start_with?('(') }
    args = []
    args << "(init #{rust_type_to_pathb(ret, types)})" if result == :init
    params.each_with_index do |t, i|
      t = t.strip
      case effects[i]
      when :read, :write
        return nil unless t =~ /\A&(mut |move )?(.+)\z/
        pointee = rust_type_to_pathb($2, types)
        return nil unless pointee.start_with?('(struct ') && !pointee.start_with?('(struct "&')
        args << "(#{effects[i]} #{pointee})"
      when :ref
        return nil unless t =~ /\A&(.+)\z/ && !$1.start_with?('mut ')
        pointee = rust_type_to_pathb($1, types)
        return nil unless thin.call(pointee) && pointee != 'void'
        args << "(read #{pointee})"
      when :value
        return nil unless SCALARS.include?(t)
        args << "(value #{rust_type_to_pathb(t, types)})"
      when :byval
        pt = rust_type_to_pathb(t, types)
        return nil unless pt.start_with?('(struct ') && !pt.start_with?('(struct "&')
        args << "(byval #{pt})"
      when :slice
        return nil unless fat_elem(t, types)
        args << "(byval-deep #{rust_type_to_pathb(t, types)})"
      end
    end
    returns =
      case result
      when :void, :init, :ret then 'void'
      when :scalar
        return nil unless SCALARS.include?(ret)
        rust_type_to_pathb(ret, types)
      else
        return nil unless ret =~ /\A&(&|\s)*\w+\z/ && SCALARS.include?(ret.delete('& '))
        "#{rust_type_to_pathb(ret, types)} (from-arg #{result[1]} #{result[3]} #{result[2]})"
      end
    "(call-effects #{name.inspect} (returns #{returns}) (nothrow) (noescape) (closed) (args #{args.join(' ')}))"
  end

  # The keeps of NAME's entry, or nil when it has none.
  def self.kept(name)
    entry, = kept_entry(name)
    entry && !entry[3].empty? ? entry : nil
  end

  # Statements for a call to a KEPT entry with keeps: the call, with SRET (the result's `(sret T
  # ADDR)`, or nil), the argument operands ARGS and the result type RET (nil for none or an sret),
  # then the stores of the kept pointers. Returns [statements, the result's value, next register].
  #
  # A [:touch, I] keep reads what the Vec<&T> that argument I refers to holds, through a call of
  # USES_PREFIX + its type, whose summary is a byval-deep read of it: using the Vec uses the references
  # in it, so one whose referent is gone is an error there (E0597), as rustc's lifetime of the element
  # type is live wherever the Vec is. Its drop glue does not touch them (Vec's Drop is #[may_dangle]).
  def self.lower_kept(name, sret, args, ret, regi)
    (_, _, kind, keeps), eoff = kept_entry(name)
    ret = nil unless kind == :scalar || kind.is_a?(Array)
    out = []
    fresh = lambda do |ty, expr|
      out << "(let %#{regi} #{ty} #{expr})"
      regi += 1
      "%#{regi - 1}"
    end
    # Argument I's memory: a by-value argument's copy, or a reference argument's referent.
    mem = ->(i) { args[i] =~ /\A\(byval .* (\S+)\)\z/ ? $1 : args[i] }
    addr = lambda do |base, off|
      off = eoff if off == :e
      off == 0 ? base : fresh.call('(ptr (ptr void))', "(offset #{base} #{off})")
    end
    place = lambda do |to|
      to[0] == :dest ? addr.call(sret.split.last.chomp(')'), to[1]) : addr.call(mem.call(to[1]), to[2])
    end
    keeps.select { |to, _| to == :touch }.each do |_, i|
      ty = @sigs[name][0][i].strip.sub(/\A&(mut |move )?/, '')
      out << "(eval (call void &#{(USES_PREFIX + ty).inspect} (byval (struct #{ty.inspect}) #{mem.call(i)})))"
    end
    plan = keeps.reject { |to, _| to == :touch }.map do |to, from, join|
      v =
        case from
        when :null then '(null (ptr void))'
        else
          from[0] == :arg ? addr.call(args[from[1]], from[2]) : fresh.call('(ptr void)', "(load (ptr void) #{addr.call(mem.call(from[1]), from[2])})")
        end
      if join == :first
        out << "(store (ptr void) #{place.call(to)} #{v})"
        next
      end
      old = join ? fresh.call('(ptr void)', "(load (ptr void) #{place.call(to)})") : nil
      [to, v, old]
    end.compact
    call = "(call #{ret || 'void'} &#{name.inspect} #{[sret, *args].compact.join(' ')})"
    result = ret ? fresh.call(ret, call) : (out << "(eval #{call})"; nil)
    plan.each do |to, v, old|
      if old
        u = fresh.call('(ptr void)', old)
        out << "(if (const bool 0) (then (set #{u} #{v})))"
        v = u
      end
      if to == :ret
        result = v
      else
        out << "(store (ptr void) #{place.call(to)} #{v})"
      end
    end
    [out, result, regi]
  end

  # A DROP of a value whose drop glue has :first keeps (Vec<&T>): their stores, appended to STMTS
  # before the glue's call at ADDR. Returns the next register.
  def self.before_drop(name, addr, stmts, regi)
    entry, = kept_entry(name)
    return regi unless entry
    entry[3].each do |to, from, join|
      next unless join == :first && to[0] == :at && from == :null
      stmts << "(let %#{regi} (ptr (ptr void)) (offset #{addr} #{to[2]}))"
      stmts << "(let-go %#{regi})"
      regi += 1
    end
    regi
  end

  USES_PREFIX = 'nfcxx.uses.'

  # The summary of a USES_PREFIX function (lower_kept), or nil.
  def self.uses_summary(name)
    return nil unless name.start_with?(USES_PREFIX)
    "(call-effects #{name.inspect} (returns void) (nothrow) (noescape) (closed) " \
      "(args (byval-deep (struct #{name.delete_prefix(USES_PREFIX).inspect}))))"
  end
end
