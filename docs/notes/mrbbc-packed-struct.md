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

## Arrays and views

```ruby
syms = Sym.array(1000)                    # 1000 zeroed records in one buffer
syms = Sym.array_from(file, 0x40, 1000)   # copied from a String's bytes (offset 0 and all that fit by default)
syms[3].value += 1                        # an element is a view: it reads and writes the buffer
syms[4] = Sym.new(1, 2, 0, 4, 5, 6)       # copies the bytes in
syms.each { |s| ... }; syms.each_with_index { |s, i| ... }
syms.size; syms.to_a; syms.to_bytes

FILE = File.binread("a.o").freeze
hdr = Sym.view(FILE, 0x40)                # reads the String's own bytes, no copy
```

- `array[i]` is a new object of the class each time, a *view*: its members are the buffer's bytes, so a write through one view
  is seen by every other view of the record, and the buffer lives as long as the array or any view of it. A view is an
  instance in every way (`==`, `to_a`, `inspect`, pattern matching, the class's own methods, `to_bytes`). `equal?` tells two
  views of a record apart, and an instance variable or a `freeze` is the one view's.
- `dup` and `clone` of a view give an ordinary instance with bytes of its own; `dup` of an array copies the buffer.
- An index is an Integer, negative from the end. Reading out of range gives nil; writing there is IndexError. `[]=` takes an
  instance of the class or a subclass; anything else, an instance of another packed class of the same layout too, is TypeError.
- A frozen array takes no `[]=`, and the views it gives from then on are frozen. A view taken before still writes.
- The class of an array prints as `Struct::PackedArray`. It has the methods above only: no `map` (`to_a.map`), no `[]` of a
  Range, no iteration without a block (NotImplementedError), and it is no Enumerable.
- `Klass.view(string, offset = 0)` is a frozen instance. **The String must be frozen**; another is ArgumentError. A String's
  bytes move or change only in a write, every write passes `check_mutable`, which raises for a frozen String, and nothing
  unfreezes one: the view keeps the String object and needs no copy. A String that is not frozen would need a copy, which is
  what `from_bytes` is. (A slice of a long frozen String moves its buffer to a hidden owner the String then keeps: the bytes
  stay at their address.)
- Offsets need no alignment: members are read and written with `memcpy`.

## Memory that forked processes share

```ruby
Work = Struct.packed(next: :u32, done: :u32)
work = Work.shared(1)                          # as Work.array(1), in memory that children have in common with the parent
pids = 4.times.map do
  fork do
    while (i = work[0].fetch_add(:next, 1)) < 1000  # each number goes to one process
      # ...
      work[0].fetch_add(:done, 1)
    end
    exit!(0)
  end
end
```

- `Klass.shared(n)` is a packed array of `n` zeroed records whose buffer is a `mmap` of shared memory: what one process writes
  there, the processes it forks afterwards see, and it sees what they write. It has a fixed size and is otherwise an array as
  above. The mapping goes with the array and its last view, in each process on its own. `dup` gives an ordinary array with a
  copy. A host without `fork` and `mmap` raises NotImplementedError.
- Four operations on an Integer member are one step for every process. They name the member as `record[key]` does:

  | | value |
  |---|---|
  | `record.atomic_get(:m)` | the member |
  | `record.atomic_set(:m, v)` | `v` |
  | `record.fetch_add(:m, n)` | the member before `n` (negative too) was added |
  | `record.compare_and_set(:m, old, v)` | whether it was `old`, and then it is `v` now |

  They check values as `record.m = v` does. A sum outside the type's range is RangeError and leaves the member as it was: a
  counter never wraps. A Float member is TypeError. They work on every packed instance, so code need not know where a record is.
- All are sequentially consistent: what a process wrote before an `atomic_set` is there for one that has seen its value with
  `atomic_get`. The plain `record.m` and `record.m = v` promise nothing between processes. **A loop that waits for another
  process must read with `atomic_get`**: the C compiler may read a plain member once.
- `record.m += 1` and a record copied with `[]=` are several steps. There is no lock and no way to sleep until a member
  changes; a pipe does that.
- A record holds numbers only. A String or any other object made in one process is not in the others.

## Closed world

The members and their types must be literal at the call, on the constant `Struct`: the lowering makes the accessors from
them, as it does for `Struct.new(:a, :b)` (`packed_names` in `mrb_lower.cpp`, a `struct_sites` entry with its types in
`struct_packed`). Any other call of a `packed` that the program does not define is refused at build time
(`tests/mrbbc/lower/err/packed_struct_computed.rb`, `packed_struct_type.rb`). A program's own `packed`, `to_bytes` or
`from_bytes` method stays the program's, and so do its own `array`, `array_from` and `view`; `super` in a packed class's own one
reaches the builtin.

A member's accessor is an ordinary Struct accessor, and a read or write that is not made in place (below) reaches the
runtime's instance variable calls, which test the receiver. `tests/mrbbc/lower/packed_struct_mixed.rb` runs one call site
with packed instances, plain Struct instances and `attr_accessor` objects in turn, a redefined reader, a writer reached
through `public_send`, and reflection.

`array`, `shared`, `array_from`, `view` and the four atomic operations are rows of `kSendRows`: the runtime's entry tests that the receiver is a packed class (or instance) and is
NoMethodError (or `method_missing`) otherwise. The methods of an array have no rule of their own: they are cases of the entries
that serve `[]`, `[]=`, `size`, `each`, `each_with_index` and `to_a` of every receiver, after the program's own methods.
`tests/mrbbc/lower/packed_struct_array_mixed.rb` runs those sites with packed arrays, Arrays, Hashes and program objects in
turn, member sites with views and ordinary instances, members changed by `[]=` between two reads, a class only ever made
through an array, sends of computed names, and the program's own methods of the three names. `packed_atomic_mixed.rb` does the
same for `shared` and the atomic operations, with members read in place around the calls. `tests/mrbbc/host_io/shared.rb` forks.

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

The bytes are after the instance's header (`nslot` is 0) or, for a view, where its pointer says (`PkRef`). Both leave the access
to the runtime for an `f32`, for an Integer outside the small range, for a write to a frozen instance, and for a value the member does not take as it is.
`--no-ic`, `--no-ivar-direct`, `--shared-dispatch`, module mode and the other value layouts use the runtime's calls only.
`tests/mrbbc/lower/packed_direct.rb` has the static path; `packed_direct_names.rb` and `packed_direct_undef.rb` break its
assumption, and `run.sh` counts the class tests in all three.

**A record of a packed array** (PACKED_ELEM). In `array[i].member`, with nothing between the two calls, the index read leaves the
array where it is when it is a packed array of the member's class and the index a small Integer in range, and the member is read
from the record: no view is made. It needs one packed class for the name under the gates above, and no `[]` of the program on a
module, a singleton, `Object` or the top level. Any other receiver or index takes the two calls. A write (`array[i].member = x`)
a record kept in a variable, and the index written as a literal `0` (an opcode of its own) still make the view. `tests/mrbbc/lower/packed_direct_elem.rb`.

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

- A view has `nslot` 1 and `pk_ref` set, and a `PkRef` in place of the slots: `slot[0]` holds the String that owns the bytes and
  the address of the bytes follows. `pk_data` is the one place that picks the address (`nslot` 0: right after the header). The
  owner is no instance variable: `hi` stays 0 and a packed class learns no layout (`ivl_slot`), so no walk or lookup finds
  it; the mark, the reference counts and the cycle report name it (`pk_owner`).
- An array is an object of a class of the runtime's own (`pkarr_cls`) with the same `PkRef`, the class of its records and
  their number after the address. Its buffer is a String the program never sees.
- The buffer of `Klass.shared` is a foreign object that holds the mapping; its release unmaps it. The atomic operations
  (`pk_atomic`) use the compiler's `__atomic` builtins only for such an owner. A mapping starts a page and the layout is C's, so
  a member there is always aligned. Any other bytes belong to one process, whose green threads never switch inside the
  runtime, so a plain access is enough, and works at a view's odd address.
- The collector does not count a mapping's bytes. When `mmap` fails it collects and tries once more.
- The buffers are left out of the live bytes that set the next collection's threshold (`pk_live`, `auto_threshold`): views
  are short-lived, and with the buffer counted they piled up to twice its size before a collection (207 MB for the loop
  below, not 69).

## Measured

2 000 000 records of the six members above, made once, then read and written five times over by `a[i]` in a `while` loop
(x86-64, C backend; the runtime at `-O2`, the program at `-O1`; the best of three runs):

| | time | peak memory |
|---|---|---|
| Array of `Struct.new` instances | 1.86 s | 280 MB |
| Array of packed instances, `--no-recv-guards` | 1.14 s | 151 MB |
| Array of packed instances | 0.70 s | 151 MB |
| `Klass.array` | 1.29 s | 69 MB |

An array's records are the smallest and slower to walk than an Array of instances: `s = a[i]` makes a view. Three reads of
`a[i].member` a record, ten times over the same 2 000 000, make none:

| | time | peak memory |
|---|---|---|
| Array of packed instances | 0.87 s | 150 MB |
| `Klass.array` | 0.86 s | 69 MB |
| `Klass.array`, `--no-recv-guards` (a view a read) | 4.44 s | 69 MB |

One step on a `u64` member (4 cores, `-O2` runtime): `fetch_add` 41 ns in shared memory and 60 ns a step with four processes at
it; `r.n += 1` in place 17 ns. A number written to a pipe and read back takes 1.4 µs.

## Not done

- A lock, or a wait for a member to change, in shared memory.
- A record in a variable (`r = arr[i]`), a block's parameter or a write that makes no object where the view does not escape.
- `map` and the rest of Enumerable on a packed array, and iteration of one without a block.
- A byte order other than the host's, and members that are byte arrays or nested records.
- A world image of a program with a packed class is refused (NotImplementedError when the image is written): the image has
  no form for the layout or the bytes.
- Under `MRBBC_GC_MMTK` a member read that makes an object can collect while the Struct code holds unrooted values (MMTk
  starts its own collections); the default collector does not.
- A method of a packed class that names `@member` itself reads the member, as in a plain Struct class of mrbbc; in CRuby it is a
  separate instance variable.
