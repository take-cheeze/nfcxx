# Borrow-checking Rust through mrustc's MIR

mrustc compiles Rust without checking borrows. This route borrow-checks a program's own functions
with nfcxx's Path B checker ([pathb-borrowck.md](pathb-borrowck.md)), reading the MIR that mrustc's
monomir backend dumps ([mrustc-monomir.md](mrustc-monomir.md)):

```sh
scripts/mrustc-borrowck.rb prog.rs          # exit 0 accepted, 1 error, 3 refused, 4 tool failure
MRUSTC_BORROWCK_KEEP=out scripts/mrustc-borrowck.rb prog.rs   # keeps out/prog.mir and out/prog.ir
tests/mrustc-borrow/run.sh
```

The pipeline is:

1. **mrustc** with `MRUSTC_MMIR_SCOPE_END=1`, `MRUSTC_MMIR_BORROW_FACTS=1` and `-Z disable-mir-opt`,
   writing the monomir dump. The second variable adds what the monomorphised MIR has lost and a
   borrow checker needs ("What the dump carries", below).
   The pinned mrustc (`scripts/setup-mrustc.sh`, rebased from `nfcxx/borrowck-scope-end`) has two changes
   for it. The MIR builder emits `ScopeEnd` statements again (their emission was disabled), and the
   dump prints them as `SCOPEEND var3 var4;`: the points where locals' storage ends. And
   `-Z disable-mir-opt` also turns off the inlining and optimisation after monomorphisation, which
   ran regardless and could delete a borrow whose result is unused. Without the variable and the
   flag, mrustc's output is unchanged. `-Z dump-hir` also writes the crate's HIR, for its
   `impl Copy` items, and `-Z dump-ast` the expanded AST, for its explicit `&mut` arguments (below).
2. **`scripts/monomir-to-pathb.rb --borrow`**, which writes checker input instead of code:
   - Only the program's own functions (`bin#` paths) get bodies. Standard library functions stay
     external. Those in `scripts/monomir-std.rb` get trusted summaries (below); a call to any other
     has no summary, and the caller is refused.
   - Locals are not zero-filled, so reads before initialization stay visible. Zero-sized locals get
     no slot.
   - `SCOPEEND` becomes `(scope-end $"varN")`. MIR has no statement for the start of storage, so a
     dataflow over the blocks puts a `(decl $"varN" val|ref)` before the first write to a local that
     no path into that point has started. A loop body's locals start again on each iteration. mrustc
     ends a condition temporary's storage just before the `IF` or `SWITCH` that reads it, so those
     ends are emitted after the read. mrustc also drops all of a scope's locals before it ends any storage; the translator
     ends a local that was declared later first, as Rust does (`mir_scope_order`), so a drop cannot use one that is gone.
   - `&place` and `&mut place` of a local place reached without a deref (fields and enum variants
     included) become `(borrow (ptr T) "Ln" shared|exclusive PLACE)`.
   - `&(*r).f` and `&mut (*r).f`, a borrow through the reference `r` (fields and enum variants after
     the deref), become `(reborrow (ptr T) "ID" shared|exclusive|two-phase "PARENT" ADDR)`: a loan of the place
     that is a child of the loan `r` holds (pathb-borrowck.md, "Parent/child reborrows" and
     "Reborrows through a pointer parameter"). The parent is known in two cases. A reference
     parameter that the body never assigns, and whose own address it never takes mutably, holds its
     argument's loan throughout: the region `"*%N"`. A reference local with one assignment in the
     function, a borrow, holds that borrow's loan, which is named `"V<n>"` after the local. So two
     `&mut s.x` through one `&mut S` conflict (E0499), a write to `s.x` while `&s.x` is live is
     E0506, and `g(s)` (mrustc's `&mut (*arg0)`) conflicts with a live reborrow of a field. A shared
     reborrow through a `&T` cannot conflict with anything the `&T` allows and stays a plain address,
     carrying the loans of the pointer it derefs.
   - A borrow through any other reference local or parameter names several parents,
     `(parents "*%0" "V3.1" ...)`: the loans the reference may hold (pathb-borrowck.md, "Reborrows with
     several parents"). They are the parameter's region, the loan of each borrow assigned to it (`"V<n>.<k>"`, or
     `"A<n>.<k>"` for a parameter), those of a reference copied to it, and those of the reference arguments of a
     call that it is the result of. The checker takes the one the reference holds at that point. The list
     ends with `any`: the checker adds the loans it finds the reference to hold.
   - A borrow through a reference in memory (`&mut (*(*arg0).0).0`, `w.r.x` for a field `r: &mut S`) is a reborrow
     with `(parents any)` of the pointer loaded from there.
   - Every function gets `(infer-intact)`: summaries say which references in a `&mut` argument the function leaves alone, and
     borrows are deep (pathb-borrowck.md, "Members a callee leaves alone, and deep borrows"). So a method can call other methods
     on `self`, and the caller still knows what `self.r` refers to.
   - A program function's reference result is a reborrow too, `"R<n>"`, that keeps the loans of the arguments the
     signature lets it borrow from (`(keeps "V4")`; pathb-borrowck.md, "Call results").
   - A `&mut` of a local place is `two-phase` instead of `exclusive` when the dump marks it as an
     autoref (`TWOPHASE varN;`: a method call's receiver, an overloaded `+=`'s left side, or the
     implicit reborrow of a `&mut` call argument, the three borrows rustc makes two-phase), its
     local is assigned only there, and its one other mention is as the first argument of a `CALL` to
     a path. The checker treats it as shared until the call and exclusive from there
     (pathb-borrowck.md, "Two-phase loans"). An explicit `&mut x` first argument or receiver has the
     same shape in the MIR and is not marked, so it stays exclusive, in any function. On a dump
     without the facts the translator falls back to matching expanded AST statements (`--ast`) to
     MIR calls, which works for straight-line calls in a uniquely named top-level function and
     otherwise excludes every call of a callee that some call passes an explicit `&mut`.
   - For `v[v.len() - 1] = 7`, mrustc evaluates the index before borrowing the receiver. For
     borrow checking, the translator follows index temporaries back through straight-line blocks
     in the same temporary scope and places the exclusive `IndexMut` borrow before them. A read
     in a separate `let` statement finishes before the receiver is borrowed.
   - A move of a local place of a non-Copy type (a use, an aggregate's operand, or a call argument)
     is marked after the statement that reads it (pathb-borrowck.md, "Explicit value moves and
     copies"). The `copy` that an ASSIGN reads an aggregate with becomes `(move N DST SRC)`, which
     moves its bytes and its drop obligations to DST; a call's by-value argument is followed by
     `(move N SRC)`; a scalar (a `&mut`) by `(eval (move-value T PLACE))`. The checker then rejects
     a move with a live loan of the place (E0505). The dump prints a move and a copy alike, and says
     in each type's record whether the type is Copy (`COPY;`), for the program's types, the standard
     library's and tuples alike; a `&mut` moves and an array follows its elements. On a dump without
     the facts the translator decides itself: a type moves if it has drop glue, is a `&mut`, holds an
     `UnsafeCell`, or is one of the program's types with no `impl Copy` in the HIR (`--hir`), and
     other types count as Copy, which misses the move of a standard library type that is neither
     Copy nor droppable (a `Range`). Enums move as bytes,
     tag and payload, and a move out of a variant (`m@0 .0`) as the payload's bytes. Fat pointers
     get no marks. A move through a deref is not marked: Rust allows one only out of a Box, and a
     Box of a non-scalar is refused (below), while a Box of a scalar holds a Copy value.
   - A local or by-value parameter whose type has drop glue gets `(drop-obligation ID T PLACE)`
     facts (pathb-borrowck.md, "Explicit drop-state contracts"): one for a standard library type
     with drop glue or a program type with an `impl Drop` (the HIR's), and for a program struct or a
     tuple without one, one per field with drop glue (`var0.1`), since mrustc moves and drops those
     separately. A program type with an `impl Drop` is `deep`: its drop may use the references the
     value holds (rustc's E0597 for a Drop type that outlives a borrowed local). The value is
     registered (`drop-live`) after the ASSIGN or CALL that writes it whole, and a by-value
     parameter at entry. mrustc elaborates drops itself: a moved value has no DROP, and one moved on
     some paths is dropped under a drop flag (`DROP var0 IF df0`). `DROP` of a place holding
     obligations becomes `drop-state` for each. Under a flag it
     is `(if %R (then (drop-state ID)))` with `%R` the flag's value: the checker follows such a flag
     (pathb-borrowck.md, "Drop flags"), so the value must be live wherever mrustc left the flag set
     and gone wherever it cleared it. A flag copied from another (`SETFLAG df1 = !df0`) becomes a test of `df0` that
     stores a constant to `df1` in each arm, which the checker follows too. The checker then rejects a use after the drop, a drop after a move,
     a drop with a live loan of the value, and a return or storage end that leaves one owed. Before lowering a field
     move to a byte copy, the translator reports E0509 if the enclosing obligation has a user
     destructor. Reading a Copy field remains valid.
   - An enum owes the drops of the values inside its variants: one obligation for each field with
     drop glue of each variant, `varN@K.I`, marked `(variant "varN" K)` (pathb-borrowck.md, "Enum
     variants"). The obligations of different variants share bytes. `ASSIGN e = ENUM T K {...}` makes
     variant K's obligations live and says that the others are of another variant, and any other write of the whole enum (a
     move, a call's result, a by-value parameter, a `&mut` borrow of it) leaves each of them possibly live. Each arm of a
     `SWITCH` on a local enum says which variant it is (`variant-is`), so a payload dropped twice or not at all is an error, as for
     a struct's field. A `DROP` of the enum drops the values of whichever variant it holds. What a match arm leaves of an enum it
     moved a payload out of is dropped by code that `scripts/mrustc-drops.patch` adds (below), a `SWITCH` whose arms only drop parts
     of the enum: its read of the tag is a `tag-of`, not a use of the value (`drop_switch?`). An enum with an `impl Drop` is one
     deep obligation, and moving a payload out of it is E0509. An enum of another crate but `Option` and `Result` gets no obligation. The
     drop glue of an enum is checked like a function of the program.
   - An enum without references has an opaque layout record: its size, and untyped bytes (one with references: "Enums" below). A function that returns one
     (through a result buffer) or takes one by value therefore gets a summary, where it had none. A struct with an enum field has the same kind of record.
     Building a variant defines every byte of the enum in the checker's input (a `zero-fill` before
     the variant's stores), since a unit-like variant writes only its tag.
   - A `&T` parameter gets `(readonly %N)`, which keeps summary inference to read-only modes. The
     signature's `&` against `&mut` is the information the checker would otherwise not have.
   - A function with a reference result gets `(result-sources %N...)` from its `SIG` fact: the
     references whose own lifetime is one of the result's type, one that outlives it by a declared
     bound (`'b: 'a`, transitively), or `'static` (not a lifetime further inside a parameter's type: that of
     `w: &R<'a>` is of what `w` holds). Summary inference makes each a source of the
     result and reports a body that returns a borrow of any other parameter (pathb-borrowck.md,
     "Declared result sources"). A generic signature has no `SIG`, and a result whose lifetime the
     signature does not bind gets no fact; such a function's summary is inferred from its body alone.
   - The same `SIG` says what a call may leave borrowed beyond that (`sig_call_effects`), with the struct definitions of the HIR
     dump to tell which fields have which lifetime. For `fn pick<'a>(w: &R<'a>, o: &'a i32) -> &'a i32`, the result keeps what `w.r`
     refers to. For `fn put<'a>(w: &mut R<'a>, t: &'a i32)`, `w` may hold `t` from the call on, stored or not. These are
     `keeps` sources and `may-hold` statements at the call (pathb-borrowck.md, "Members a callee may set").
   - `(borrow-layout ...)` records for the structs the functions use come from the dump's `type`
     records. Enums (overlapping variants) get none. Each `UnsafeCell<T>` with a record also gets
     `(interior-mutable (struct ...))` (below, "Interior mutability").
3. **`scripts/pathb-borrowck.rb --infer-loan-ends --infer-summaries`**. Loans end at their last use
   (NLL's rule), and each function gets a summary inferred from its body, which its callers are
   checked against.

## What the dump carries

mrustc's MIR is monomorphised and typed for code generation, and some things a borrow checker needs
are gone from it. `MRUSTC_MMIR_BORROW_FACTS=1` (`scripts/mrustc-borrow-facts.patch`, part of the
pinned tree) makes the monomir dump print them. Without the variable the dump is unchanged.

| Lost | Fact in the dump | Used for |
| --- | --- | --- |
| Lifetimes of a signature, and their bounds | `SIG (ARGS) -> RET [where 'x: 'y, ...]` before the function: the signature as written, elided lifetimes named (`'M0`), impl-level ones too (`'I0`). Not for a signature with a generic type in it. | `(result-sources ...)`: what a result may borrow from |
| Whether a use moves or copies | `COPY;` in the record of a type that is Copy | move marks (E0505, E0382) |
| Which `&mut` is an autoref | `TWOPHASE varN;` before the `ASSIGN varN = &mut ...` of a method call's receiver, an overloaded compound assignment's left side, or the implicit reborrow of a `&mut` call argument | two-phase loans |
| The parameters of a type | `PARAM TYPE;` lines in a struct's or an enum's record | the element type of a container; whether a library type may hold a reference (`PhantomData<&T>`) |
| Which function a call names | `CALLEE NAME(ARGS): RET /* PATH */;` before the first call of a function: its path and the types it is called with | library functions compiled into a library object (`String::clone`, `Formatter::write_str`), which the dump does not declare |
| Which variant of an enum a value is in | already there: `ENUM T K {...}`, `@K` downcasts and the variants' records | variant drop obligations, the enum's record |

The autoref flag is set where mrustc's type checker, operator expansion and reborrow pass make the
borrow, and carried on the MIR's borrow. It is not written to crate metadata, so another crate's MIR has none;
only the program's own functions are checked. The translator reads the facts and takes them out of
the text before parsing, so the rest of it reads a dump with them as one without.

Still erased: lifetimes inside the body (a local's type has none), the lifetimes of generic
functions (checked as their instances), and the lifetime parameters of types (`W<'a>` in a
signature is matched with the fields by the struct's definition in the HIR dump).

A second patch, `scripts/mrustc-drops.patch`, changes the code mrustc generates. What is left of an enum after a `match` arm
moved part of it was never dropped (a leak); it is now, by a switch on the variant at the end of the enum's scope. If
the enum may never have been set at all, nothing is dropped, as before. The patch also accepts `r = &mut *r`, which mrustc's MIR
validation rejected as a use of a moved value. With the borrow facts on, it also keeps a block's local in its block when the
block's value borrows it (`let p = { let t = 5; &t };`, E0597): mrustc extends such a local's storage to the enclosing scope,
which hid the error. (Only `super let`, in `pin!`, needs that extension, and mrustc does not parse it.) `tests/mrustc/partial_enum_drop.rs` compares the drops with rustc's.

The patch also fixes two double drops in compiled programs. A function with drop flags that is inlined into a loop
has the flags set to their initial values each time (before, a flag kept its value from the last iteration, whose value was
dropped again): `tests/mrustc/loop_drop_flags.rs`. And `DROP b SHALLOW`, what is left of a `Box` whose contents were moved
out, names the function that frees the box, which the translator calls in place of the drop glue: `tests/mrustc/box_move.rs`.

## Standard library calls

`scripts/monomir-std.rb` is a table of trusted summaries keyed by mrustc's monomorphised path
(`<alloc::vec::Vec<i32,alloc::alloc::Global>>::push`, after normalising away crate versions and
lifetimes). The translator emits a `call-effects` form for each called function that matches. A
summary says what the borrow checker needs, and a panic aborts (mrustc links `panic_abort`), so none
may throw:

- **`Vec<T>`, `Box<[T]>` and `vec::IntoIter<T>`** are modelled with their elements inside (`MonomirStd.remodel` changes the type's
  record before the translation): three words, then one element, or two when `T` holds references. An element's place
  stands for all of them. A reference to an element is one into the container itself, with the container's
  loan, which is the loan rustc gives it. Storing an element joins its references with those there. A `&mut` to an element
  may point to either of the two, so a write through it is a weak update, and the other elements' references stay.
- **`Box<T>`** is its value, then a word that owes the allocation's release: mrustc's `*b.0 .0 .0` is the value's place, so
  `&*b` is a loan of `b`, a part can be moved out of it, and `DROP b SHALLOW` releases what is left.
  A type that owns values of its own kind through these is under "Recursive types" below.
- **Maps, sets, `VecDeque`, `BinaryHeap` and `LinkedList`** are modelled as a Vec is, by value iterators included. A map's element
  is the pair of its key and its value (`nfcxx.pair:K:V`), so what is borrowed is told apart by offset. Their iterators by
  reference (`Iter`, `Keys`, `ValuesMut`) and a map's `Entry` hold raw pointers into the collection; their records become the
  references that these stand for (`VIEWS`). `PeekMut`, `Drain`, `Range` and a match on an `Entry` are refused.
- **`Rc<T>`, `Arc<T>` and their `Weak`** hold the shared value. Each clone holds the references that the value had when it
  was cloned, which is sound only if no other clone can store one later. So a `T` that holds references and an
  `UnsafeCell` (`Rc<RefCell<Vec<&T>>>`, `Rc<Cell<&T>>`) has no model and is refused (`shares_writes?`). Without references in it
  (`Rc<RefCell<Vec<i32>>>`) nothing the checker follows can change, and it is accepted.
- **Drops that use references.** The guards of a RefCell write its flag, and the by-value iterators of an array and a BTreeMap have no
  `#[may_dangle]` (`STRICT_DROPS`): a value that holds one is a deep obligation, like one with a program's `impl Drop`.
- **`vec![a, b]`** allocates a `Box<[T; N]>` by hand and makes a `Box<[T]>` of it. The translator turns the first into a `Box::new`
  and the second into a call whose summary joins the elements.
- **`Range<T>`** `into_iter` and `next`, and **`Option<T>`** `unwrap`, `is_some`, `is_none` (`for i in
  0..n`). An Option of a scalar holds no pointer; it gets a layout of one byte array.
- **`mem::drop` and `mem::forget`** of a struct take it by value and keep nothing. The value is
  moved into the call, so the caller owes no drop of it.
- **Formatting**. `fmt::rt::Argument::new_display` (and `new_debug`, `new_lower_hex` and the other
  specs) and `fmt::Arguments::new_v1` and `new_const` keep the references they are given, which a
  summary cannot say. The translator replaces each call with the stores of those references into the
  result, as the constructor's body does, and the checker tracks them like other stored references.
  `_print` and `_eprint` take the Arguments with `(byval-deep T)`, which also reads what the value's
  pointers reach ([pathb-borrowck.md](pathb-borrowck.md)), so a reference that dangles or is mutably
  borrowed when it is printed is an error, and the loans the Arguments holds stay live until then.
  mrustc ends the storage of format_args!'s array of `Argument`s before the Arguments that points to
  it is used; the translator keeps that array's storage to the end of the function.

What a function does with references is one of a few *flows* (`FLOWS` in monomir-std.rb), from which the summary
follows for any type whose references have known offsets (`MonomirStd.spots`):

| Flow | Meaning | Functions |
| --- | --- | --- |
| `project` | the result points into argument 0 | `iter`, `iter_mut`, `first`, `last`, `get`, `split_at`, `split_at_mut`, `Index`, `IndexMut` and `Deref` of a Vec, a slice or a String, by an index or a range, `as_ref`, `as_mut`, `as_str`, `trim`, `chars`, `bytes`; `get`, `front`, `peek`, `keys` and the other views of a collection; `Rc::deref`, `get_mut`, `make_mut`; the `deref` of a RefCell's guard |
| `take` | the result holds what argument 0 holds | `pop`, `remove`, `next`, `next_back`, `into_iter` by value, `clone`, `unwrap`, `into_boxed_slice`, the `Try` and `FromResidual` of `?`, `Cell::get`, `pop_front`, a map's `remove`, `Rc::clone`, `try_unwrap`, `downgrade`, `upgrade` |
| `wrap` | the result holds argument 0 itself, or what it holds | `Box::new`, `Rc::new`, `Cell::new`, `Formatter::debug_struct` and the builders' `field` |
| `store` | argument 0 keeps the others | `push`, `insert`, `push_back` |
| `exchange`, `entry`, `fill`, `guard` | a map keeps the key and value, and the result what was there; the key is kept, and the result refers to the value; the entry's value keeps the argument; the result refers to the cell | a map's `insert`; `entry`; `or_insert`, `or_default`; `RefCell::borrow`, `borrow_mut` |
| `copy` | argument 0 keeps what a slice's elements hold | `extend_from_slice` |
| `make` | a new value without references | `new`, `with_capacity`, `default` |
| `keep` | argument 0 keeps what it holds | `clear`, `truncate`, `sort`, `swap`, `reverse`, `mem::drop`, drop glue |

A library function that is in no table has a summary all the same when its result, its `&mut` arguments and its by-value
arguments can hold no reference: it reads what its `&` arguments refer to and writes its `&mut` ones (`free_summary`;
`String::push_str`, `Vec<i32>::extend_from_slice`, `Formatter::write_str`). `borrowing?` decides that. It answers yes for anything it cannot see
through: a raw pointer in a type that is no known owner, a `dyn`, a function pointer.

- **Slices and `&str`** are two words, the address of the first element and the length, with a
  layout of a pointer and an `unsigned_long`. The pointer carries the loans; the length is a scalar.
  The elements are modelled by the first, as a Vec's are by the Vec: indexing a slice is the
  slice's own pointer. A slice of a Vec points at the Vec, of an array at the array, with the loan of
  the `&` it is made from. A program function's slice parameter is passed as its two words, so its
  pointer is a parameter that summary inference describes (`(read int) (value unsigned_long)`), and a
  function returning a slice returns its pointer, inferred as a returned alias. A slice made from an array
  of references goes through a call (`nfcxx::slice_of`) whose result may point to any element, so that a store
  through it is a weak update; `b[i]` of a `Box<[T]>` does the same (`nfcxx::whole`).
- **Slice iterators** hold their position as the slice's pointer, so they keep the slice's loans, and so does each item.
- **Containers of references** (`Vec<&T>`, `Vec<&mut T>`, a Vec of structs with references) keep every element's loans live while the
  container is used, as rustc's one lifetime for the element type does. Their drop does not use them: Vec's Drop is
  `#[may_dangle]`, so the references are let go first, except those inside a value of a program type with an `impl Drop`, also
  within an enum. The container's drop then runs that code, and uses them.
- **Enums.** An enum of which one variant holds references has that variant's record, and the bytes of the others are
  plain. The other variants say that no reference is there. One with references in several variants gets a record with its variants
  one after another, then the tag, so every reference has a place of its own. Building a variant sets the references of the others
  to null.
- **`String`** is a `Vec<u8>`. A string literal's bytes are static: passing them to a program
  function reads external memory, which the checker allows as it allows a load through an external
  pointer (pathb-borrowck.md, "Closed call-effect contracts").

Refused, for lack of a model or a summary: the iterators and closures that "Closures" below lists as refused,
`Rc` and `Arc` of a value that references can be stored in through a `&` or of a recursive type, a map's `range` and `append`, and a match on an `Entry`.
A program function given a `&Vec<&T>` can read its length without using the references in it, so a dangling element
is found only by the caller's own uses of the Vec.

### Closures

A summary cannot say what `for_each(f)` does: it calls the program's code, with what the iterator yields and what the closure
captured. So `scripts/monomir-iter.rb` writes a small MIR body for each such library function that the program calls, and the
checker checks it like a program function, with the closure's own inferred summary at its call. The body does what
the function may do, any number of times: a loop takes some item (`nfcxx::item`, a trusted summary: the item holds what the
iterator holds), and calls the closure on it. An unknown bool (`nfcxx::any`) decides whether it goes on. For a chain of adaptors, each has a
function that gives one item, which asks the one inside it.

- **Covered**: `map`, `filter`, `filter_map`, `enumerate`, `zip`, `chain`, `rev`, `take`, `skip`, `take_while`, `skip_while`, `map_while`,
  `inspect`, `step_by`, `cloned` and `copied`, over the iterators of slices, Vecs, ranges, strs, maps, sets, `VecDeque` and `LinkedList`; `next`, `find`, `find_map`, `nth`, `last`,
  `min`, `max` and their `_by` and `_by_key` forms, `for_each`, `any`, `all`, `position`, `count`, `sum`, `product`, `fold`; `collect` and `extend` into a Vec, and
  `collect` into what holds no reference (a String); `sort_by`, `sort_by_key`, `binary_search_by`, `retain`. `Option`'s and `Result`'s closure
  methods (`map`, `and_then`, `unwrap_or_else`) are safe code, so their own bodies are checked.
- **Captures** are the fields of the closure, and the closure is a field of the adaptor, so what it borrows stays borrowed while the adaptor
  is used. What the closure stores through a captured `&mut` (`v.iter().for_each(|x| out.push(x))`) is in its summary, as a pointer that the item held.
- **`str::split`** and its variants, `lines`, `split_whitespace`, `split_once` and `split_at` give pieces that borrow the str. The iterator also keeps a
  `&str` pattern.
- **Refused**: a `VecDeque`'s `iter_mut` given a closure, a map's or a set's `retain`, `flat_map`, `flatten`, `peekable`, `by_ref`, `windows`, `chunks`, `partition`, `collect` into an Option, a Result, a map with references or a type of the
  program, `cloned` of a program type that holds references, a closure that stores into a `Cell` or a `RefCell` of references, one that writes an element of a
  captured array or Vec, and one whose summary inference finds no form for.

### Recursive types

`struct Node<'a> { v: &'a i32, next: Option<Box<Node<'a>>> }`, `enum List { Cons(i32, Box<List>), Nil }` and a tree with a
`Vec` of children own values of their own kind, which has no finite record with the contents inside. `scripts/monomir-recursive.rb`
takes the types of such a cycle (`Node`, `Option<Box<Node>>`, its `Some`, `Box<Node>`) as a family and gives them all one record:
each field that a member has outside the family once, and a tag. A field that is a member is the whole record, at offset 0. So `n`,
`n.next` and `*n.next` are one place, which stands for every value that the root owns:

- Nodes are made by a synthetic call that joins the references of the parts. A store into a part, or through a reference, joins
  what is stored with what was there. Only a whole local is written over. rustc has one lifetime for the field in all
  nodes too, so this loses little.
- A loan of a part covers all of the value, where rustc knows that `t.left` and `t.right` are apart. The translator marks the
  statements that use a part, or a reference to a member, with `(approximate 1)`. An error the checker finds there makes the function
  refused, not wrong. A conflict with the use of a whole local (its assignment, move or end) stays an error.
- A part moved out is followed by its path in the MIR (`MonomirRecursive::Moves`), since its bytes are those of the whole. A later use is
  reported as `uninitialized`.
- The value has no drop obligation and its drops are left out: they run no code of the program and use no reference. A cycle
  with an `impl Drop` in it, a cell or an array of members has no such record, and its uses are refused as before.

Still refused: both children borrowed at once; a link borrowed while another field is used; a `&mut` to a field of a node that is or
holds a reference; and an iterator that moves its own reference along the list (`self.cur = n.next.as_deref()`), which is refused for
any type, as inference has no summary for it.

### Moving values: `mem::swap`, `mem::replace`, `mem::take` and `Option`

These take a value of any type whose references have fixed places: a reference, a struct or tuple of them, or an
`Option<&T>`, a Vec. The bytes move whole, so the summary says where each reference comes from (`MonomirStd.mem_summary`): a swap
is `(into 0 OFF (loaded 1 OFF exact))` and the reverse. The place may be a part of a recursive value, whose other nodes keep
their references, so there the summary also says `(intact 0 OFF)`.

An `Option<&T>`, or a program's enum with one reference and no other data, is one pointer that may be null
(`MonomirStd.niche_ref`). Its layout says so, so a match on such a field follows the reference, and `None` is a null store,
which borrows nothing. `take`, `as_ref`, `as_mut`, `unwrap`, `is_some` and `is_none` have entries.

### Interior mutability

The bytes of an `UnsafeCell<T>` may be written through a shared reference. The translator marks each
`UnsafeCell` type `(interior-mutable ...)`, and the checker accepts a write through a shared loan into
those bytes only when it leaves the checker's state unchanged: a scalar written over initialized bytes
that hold no pointer (pathb-borrowck.md, "Interior mutability"). Everything the checker concluded from
the loan being shared therefore still holds, including a `read` summary of a `&T` parameter, so
`(readonly %N)` needs no exception for the cell's bytes. A record without fields (an enum is inside) gives the
cells' bytes in the form. The summaries:

- **`Cell<T>`**: `new`, `get`, `into_inner`; `set`, `replace`, `take`, whose `&self` argument is a
  `write` the checker accepts through a shared loan; `get_mut`, a returned exclusive alias of `&mut self`.
  Cell hands out no other reference into itself, so nothing can point at the value it overwrites. For a `Cell` of a
  reference, `set`, `replace` and `take` change what is known: the call is followed by a `may-hold` that adds the new reference to those
  the cell may hold, whoever reaches it, and none is ever taken away (`MonomirStd.cell_effects`).
  A caller learns of a store by a function it calls from the function's signature. Where that cannot say it, the store is refused
  (`hidden_cell?`): the cell is reached through a reference inside a struct or a closure's captures, or the function is generic, a closure or a
  trait's method called through a generic one, which have no signature facts.
- **`RefCell<T>`**: `new`, and `replace` (a `write`). `borrow` and `borrow_mut` initialize the
  guard's scalar storage and keep a reference to the borrow flag. The dynamic check reads and writes
  the flag through the shared reference. Drop glue also uses that reference, keeping the RefCell
  borrowed through the guard's drop. A guard that outlives its RefCell is an error (E0597), and
  moving the RefCell while a guard is live is E0505. RefCell checks simultaneous guards at runtime.
  A function or closure that writes a cell through a member of its argument (`h.c.borrow_mut()`) gets a summary that says it reads the
  member's object, if its body verifies with that (`held_narrow`): for the caller such a write is a read, as above.
- **`Ref::deref`**, **`RefMut::deref`** and **`RefMut::deref_mut`** return references tied to
  the guard. The checker models the value as the first part of the guard: a scalar's word, or a stand-in for a value of another
  type without references (`GUARD`). The exclusive alias
  returned by `deref_mut` permits writes to that part while leaving the flag reference intact.
  Using the alias after the guard drops is an error even if the RefCell is still alive.

`try_borrow`, `Ref::map`, `Ref::clone`, a Mutex's guard, and a `RefCell` of anything that holds references have
no summaries and are refused.

mrustc also rejects some programs itself, and the driver reports those as errors (exit 1):

- `mrustc-mir-validation:`, from mrustc's MIR validation. It tracks which locals hold a value, so it
  rejects a use after a move (E0382) and a read of a possibly uninitialized local (E0381). mrustc stops
  with an internal error there, not a diagnostic.
- `mrustc-lifetime:`, from mrustc's lifetime inference, which rejects a returned reference to a local
  (E0515).

## Results

`tests/mrustc-borrow/cases` has one program per rule, each with rustc 1.99's verdict. The suite
checks this pipeline's verdict, and compares rustc's when one is installed. Of the 417 cases, 407 agree with rustc. Five are refused for what a cell may hold (references shared
through an `Rc` of a cell, stores into a `Cell` that no signature tells of), and `err_refcell_tail_temporary` is accepted: mrustc drops the temporaries of a block's last
expression before its locals, as rustc does from the 2024 edition on, where the program is valid. Four use recursive
types and are refused ("Recursive types").

| Verdict | Cases |
| --- | --- |
| Accepted, as by rustc | scoped `&mut` then `&`, NLL last use, repeated `&mut` calls, disjoint field borrows, loop-body locals, returned field reference, conditional return of a borrow, two-phase receiver (`c.set(c.get() + 1)`, `v.push(v.len())`) and overloaded `+=` (`c += c.get()`), move after the borrow's last use, Copy value passed while borrowed, a result borrowing from either of two arguments, NLL problem case 3 (either of two fields), a write through a reference to either of two locals, println!/eprintln! with format specs, Vec push/pop/len/index/index_mut over a range loop, Box reads and writes; with drops, a Vec moved on one branch (a drop flag), a field of a struct moved on one branch, a struct with a Drop impl and a write to its field, the same struct holding a dangling reference without the impl, reassigning a live Vec, `mem::forget` and `mem::drop`, a Vec moved into and out of an enum variant; with cells, Cell set/get through two shared references, `&self` and `&Cell` functions that write a Cell, RefCell borrow_mut and borrow through `&self` methods, a Ref and a RefMut at once (runtime-checked); slices of a Vec and of an array (`iter`, `for x in &v`, `for x in s`, indexing, `first`, `as_mut_slice`, functions taking and returning `&[i32]`), a `Vec<&i32>` pushed, indexed, iterated and popped, then its referent assigned after its last use, `String` and `&str` (literals, `push_str`, `as_str`, a function taking `&str`); with reborrows, `&mut s.x` and `&mut s.y` through one `&mut S`, one after the other, returned, made in a loop, and through a local reference; with enums, one with a Vec payload read through a reference and dropped at its scope end, one returned by a function and taken apart by a match, one moved on one branch only, an `Option<Vec>` matched by value; with signatures, a result that borrows from the first of two lifetimes while the second argument is written; two-phase receivers in a function with branches beside an explicit `&mut` call of the same method |
| Rejected, as by rustc | E0499 two `&mut`, E0499 a borrow kept across loop iterations, E0502 (twice), E0505 move while borrowed, E0506 (three times: a plain borrow, and a write to the second argument or the second field of a two-source result), E0597 dangling (twice, once through a two-source result), E0381 and E0382 (mrustc), E0515 (mrustc); with a two-phase receiver, a write to its place (E0506) or another `&mut` receiver (E0499) in the arguments, and a shared borrow live at the call (E0502, also for `+=`); E0502 for an explicit `&mut c` first argument, receiver, or `AddAssign::add_assign(&mut c, ..)`, which are not two-phase; with std calls, E0502 push while an element is borrowed, `&mut v[0]` while `&v[1]` is live, println! while `&mut x` is live, E0506 a write through a borrowed Box and a held `format_args!`, E0597 an element reference that outlives its Vec; with drops, E0597 a reference into a dropped Box and a struct with a Drop impl that outlives a borrowed local, E0505 a conditional move and a `drop(v)` while borrowed, a whole-enum move and a move out of a variant while borrowed; with cells, E0505 a Cell moved and a RefCell moved while borrowed, E0506 a Cell assigned while borrowed, E0502 Cell::get_mut while borrowed, E0597 a Ref or RefMut guard that outlives its RefCell and a Ref's `&T` that outlives the guard; with slices and containers of references, E0502 a push while iterating the Vec, while a slice returned by a function is live, and to a String while its `as_str` is live, E0506 an assignment to a referent held by a `Vec<&i32>` (pushed first of two) and inside a loop over it, E0597 a slice that outlives its Vec and a `Vec<&i32>` used after a referent's scope; with reborrows through a `&mut S` parameter, E0499 two `&mut s.x` and `g(s)` while `&mut s.x` is live, E0502 `&mut s.x` with `&s.x`, E0506 a write to `s.x` while `&s.x` is live, and E0499 two `&mut r.x` through a local reference; with enums, E0597 a reference into a payload that outlives the enum and E0505 an enum moved into a call while its payload is borrowed; with signatures, E0506 a write to an argument that the signature lets the result borrow from though the body does not return it, by one lifetime and by a bound `'b: 'a`; E0505 a `Range` (not Copy, no drop glue) moved while borrowed; E0502 an explicit `&mut c` argument in a function with branches |

The tests include both call styles for the same method, index evaluation before and during
assignment, scalar reborrows from a RefMut guard and moves versus copies from a type with Drop.

With lifetimes erased, the translator cannot say that `pick<'a>(a: &'a i32, b: &'a i32) -> &'a i32`
returns a borrow of either argument. Summary inference finds it instead: a summary may list several
sources (pathb-borrowck.md, "Several sources"), and inference tries the set of argument ranges the body
returns when no single one verifies. A caller keeps every source borrowed while the result is live,
which is what the shared lifetime `'a` says. The signature's lifetimes now reach the checker too
(`(result-sources ...)`): an argument that shares the result's lifetime is a source even when the
body does not return it, as rustc treats it. The same covers NLL's problem case 3, whose result
borrows one of two fields of its `&mut` argument. A write through a reference to either of two places
is a weak update of both. In `err_loop_store` the checker rejects the next iteration's `&mut x`, as
rustc does: `keep = r` is a reborrow of `r`'s loan and keeps it live.

A drop of a value whose glue the checker must see still has that effect before the obligation is
consumed: a RefCell guard updates its flag through the reference it keeps, and a `Vec<&T>` lets go of
its references first (Vec's Drop is `#[may_dangle]`).

Generic functions are checked only as the instances the program uses, after monomorphisation.
Standard library calls outside the tables above are refused for lack of summaries.

One known difference: rustc takes the drop of an enum as a use of the references in every variant, whichever it holds. The
checker follows the variant, so it accepts a write to what a variant that cannot be there would have borrowed.

Another: an argument that only the signature lets a result borrow from (the body never returns it) stays borrowed for a returned reference,
but not always for a reference in a returned `Option`, when it points inside what it borrows (an element of a slice).

The time grows about as fast as the size of a function: states share the entries of the locals that did not change (see "The
representation of a state" in `pathb-borrowck.md`). A `main` of 24 statements that build containers, structs and enums takes about
1.2 s of CPU in the native checker, one of 96 about 6 s and one of 400 about 33 s.

## How this compares with other implementations

As of October 2026:

- **rustc** checks borrows on its own MIR, before optimisation and on generic bodies, with NLL. Its
  next checker, Polonius alpha (location-sensitive), was enabled on nightly in August 2026. Full
  Polonius remains future work. This route follows the same model as NLL on a lower level IR:
  storage ends, loans, and liveness-based loan ends. Its input is monomorphised; the signature's
  lifetimes, the Copy types and the autoref marker come back as facts in the dump ("What the dump
  carries"), and lifetimes inside bodies stay inferred from liveness.
- **gccrs** lowers to its own borrow-checker IR (BIR), generates Polonius facts from it, and runs the
  Polonius library. That is the same arrangement as here: a frontend's IR, then a separate checker.
  It reached GCC 15 in 2025.
- **mrustc** has no borrow checker; `src/mir/borrow_check.cpp` is a skeleton. Its MIR validation
  and lifetime inference catch moves, uninitialized reads and some returned references, as above.
- **Clang's lifetime safety analysis** (`-fexperimental-lifetime-safety`) is an intra-procedural,
  Polonius-inspired analysis of loans over Clang's CFG for C++ pointers. It is designed for finding
  bugs, with warnings, not as a verifier. This checker refuses what it cannot prove instead.

## Next steps

- The iterators that make iterators (`flat_map`, `peekable`), and `collect` into an Option, a Result or a map.
- References in an `Rc<RefCell<T>>`: a store through one clone would have to reach all the others.
- Recursive types: loans of two parts of one value told apart by their paths, and a summary for a function that moves a reference
  along what it refers to (a list's iterator).
