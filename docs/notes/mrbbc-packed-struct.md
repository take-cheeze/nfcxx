# Packed Structs: `Struct.packed`

`Struct.packed(member: :type, ...)` makes a Struct class whose instances keep their members as raw bytes of the given
types instead of as one value each. It is an extension of mrbbc (`tools/mrbbc`, `tests/mrbbc/runtime/mrbrt.c`;
`PACKED_STRUCT` in the sources). `tools/mrbbc/packed_struct.rb` defines the same method for CRuby, so a program that uses
it still runs there (`ruby -r ./tools/mrbbc/packed_struct.rb program.rb`).

```ruby
Sym = Struct.packed(name: :u32, info: :u8, other: :u8, shndx: :u16, value: :u64, size: :u64)
s = Sym.new(1, 2, 0, 4, 0x401000, 8)
s.value += 16
Sym.bytesize                    # => 24
bytes = s.to_bytes              # a binary String of 24 bytes
t = Sym.from_bytes(file, 0x40)  # an instance made from the bytes of a String at an offset
```

## What it is

- The types are `u8 i8 u16 i16 u32 i32 u64 i64 f32 f64`.
- The layout is a C struct's: the members in the order given, each at a multiple of its size, the whole a multiple of the
  largest. The bytes are in the host's byte order.
- The class is a Struct class. `new` (positional or by keyword), the readers and writers, `[]`, `[]=`, `to_a`, `to_h`,
  `members`, `each`, `==`, `eql?`, `hash`, `inspect`, `dup`, `freeze`, pattern matching, a block or a subclass with methods
  of its own: all as for `Struct.new`.
- A member starts at 0 (0.0 for a Float member), never nil.
- An Integer member takes an Integer of its range: another Integer is RangeError, another value (nil too) TypeError. A
  Float member takes a Float or an Integer (converted); an `f32` keeps single precision. A frozen instance raises
  FrozenError before the value is looked at.
- `obj.to_bytes` is a binary String of the members' bytes (padding is 0). `Klass.from_bytes(string, offset = 0)` makes an
  instance from the bytes at the offset without running `initialize`; a String too short is ArgumentError.
  `Klass.bytesize` is the size.
- A member is no instance variable: `instance_variables` does not list it and `instance_variable_get` gives nil.
  `instance_variable_set` of a member's name raises NotImplementedError. A subclass's own instance variables work as ever.

## Closed world

The members and their types must be literal at the call, on the constant `Struct`: the lowering makes the accessors from
them, as it does for `Struct.new(:a, :b)` (`packed_names` in `mrb_lower.cpp`, a `struct_sites` entry with its types in
`struct_packed`). Any other call of a `packed` that the program does not define is refused at build time
(`tests/mrbbc/lower/err/packed_struct_computed.rb`, `packed_struct_type.rb`). A program's own `packed`, `to_bytes` or
`from_bytes` method stays the program's.

No new static rule binds anything: a member's accessor is an ordinary Struct accessor, and every read and write reaches the
runtime's instance variable calls, which test the receiver. `tests/mrbbc/lower/packed_struct_mixed.rb` runs one call site
with packed instances, plain Struct instances and `attr_accessor` objects in turn, a redefined reader, a writer reached
through `public_send`, and reflection.

## How the runtime keeps it

- `mrbbc_struct_pack(cls, kind)` follows each member's `mrbbc_struct_member` and builds the class's `PkLayout`
  (`MClassX::pk`); the class and its subclasses have `is_packed`.
- `obj_new` gives an instance of a packed class no inline slot and puts the members' bytes after the `MObj` header. The
  collector has nothing to trace there. `mrbbc_new_simple` and `mrbbc_new_stack` leave such a class to the plain `new`.
- The instance variable calls (`mrbbc_getiv`, `ivar_set`, and the inline-cache forms `mrbbc_getiv_ic`, `mrbbc_setiv_ic`,
  `mrbbc_setiv_flt`, their `_give` and `_i` variants) read and write a member's bytes (`pk_get`, `pk_set`). The runtime's
  Struct code reads members through those calls, so it needed no change.
- A member has no value for an inline cache to point to, so a cell's hit is never filled for one and the lowered code's own
  hit path never sees a member. The cell's class half remembers the member's position instead (`pk_site`).
- A read that makes an object (a Float, an Integer outside the small range) allocates without collecting, as
  `ary_flt_seen` does: the Struct code holds new objects in C locals across a member read.

## Measured

2 000 000 records of the six members above, read and written five times over (x86-64, C backend, `-O1`):

| | time | peak memory |
|---|---|---|
| `Struct.new` | 5.2 s | 281 MB |
| `Struct.packed` | 5.1 s | 151 MB |

## Not done

- A direct load or store in the lowered code where the receiver's class is proven. Today every member access is a call of
  the runtime; that is what would make it faster than a plain Struct, not only smaller.
- A packed Array of records in one buffer, and a view over a String's bytes without a copy.
- A byte order other than the host's, and members that are byte arrays or nested records.
- A world image of a program with a packed class is refused (NotImplementedError when the image is written): the image has
  no form for the layout or the bytes.
- Under `MRBBC_GC_MMTK` a member read that makes an object can collect while the Struct code holds unrooted values (MMTk
  starts its own collections); the default collector does not.
