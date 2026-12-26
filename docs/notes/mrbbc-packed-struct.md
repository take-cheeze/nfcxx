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

A member's accessor is an ordinary Struct accessor, and a read or write that is not made in place (below) reaches the
runtime's instance variable calls, which test the receiver. `tests/mrbbc/lower/packed_struct_mixed.rb` runs one call site
with packed instances, plain Struct instances and `attr_accessor` objects in turn, a redefined reader, a writer reached
through `public_send`, and reflection.

## Reads and writes in place (PACKED_DIRECT)

With 8-byte values and pointers the lowered code reads and writes a member's bytes itself (`emit_packed_direct`), in two places:

- **At the call, before any lookup.** The receiver's class word is compared with the class the `Struct.packed` site made
  (`mrbbc_pkcls`, one word a site, stored by `mrbbc_struct_pack_cell` and cleared when the class is freed). A match means an
  exact instance, whose accessor is known only if nothing else can answer the name, so `packed_guard_arms` asks for all of it:
  every method of the name in the program is a Struct's accessor (no `def`, `attr_*` or singleton method anywhere), no
  visibility declaration names it, and RECV_GUARD's gates hold (no alias, `undef_method`, `prepend`, `extend`, `define_method`
  or refinement). Up to four packed classes may share a name. `--no-recv-guards` turns it off.
- **After the lookup.** The method number found is the member's accessor, so the receiver has the member at its offset whatever
  its class is; this serves subclasses and the programs the gates above refuse.

Both leave the access to the runtime when an instance's bytes do not follow its header (`nslot` is not 0), for an `f32`, for an
Integer outside the small range, for a write to a frozen instance, and for a value the member does not take as it is.
`--no-ic`, `--no-ivar-direct`, `--shared-dispatch`, module mode and the other value layouts use the runtime's calls only.
`tests/mrbbc/lower/packed_direct.rb` has the static path; `packed_direct_names.rb` and `packed_direct_undef.rb` break its
assumption, and `run.sh` counts the class tests in all three.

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
| `Struct.new` | 5.4 s | 281 MB |
| `Struct.packed`, `--no-recv-guards` | 2.8 s | 151 MB |
| `Struct.packed` | 1.8 s | 151 MB |

## Not done

- A packed Array of records in one buffer, and a view over a String's bytes without a copy.
- A byte order other than the host's, and members that are byte arrays or nested records.
- A world image of a program with a packed class is refused (NotImplementedError when the image is written): the image has
  no form for the layout or the bytes.
- Under `MRBBC_GC_MMTK` a member read that makes an object can collect while the Struct code holds unrooted values (MMTk
  starts its own collections); the default collector does not.
- A method of a packed class that names `@member` itself reads the member, as in a plain Struct class of mrbbc; in CRuby it is a
  separate instance variable.
