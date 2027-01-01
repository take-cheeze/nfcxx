# Local lifetime checking on Path B IR

`scripts/pathb-borrowck.rb` implements the first part of the
[borrow-checker plan](borrowck-plan.md). It checks annotated Path B IR independently of code generation.
The existing C++ frontend emits the required facts with `NFCXX_PATHB_BORROW=1`:

```sh
NFCXX_PATHB_BORROW=1 scripts/pathb-dump --ir example.cpp > example.ir
scripts/mrb.rb scripts/pathb-borrowck.rb example.ir
```

This command explicitly opts the supplied module into analysis. It checks every function, without
changing how the regular compiler builds the program. A successful result means only that the
implemented local checks passed on the supported subset, not full Rust or C++ memory safety.

## Shared facts and analysis

The initial fact vocabulary is already accepted by the QBE emitter as metadata:

```text
(decl $"x" val)          local storage starts, initially uninitialized
(decl $"r" ref)          reference storage starts; pointers retain the same provenance tracking
(decl %0 ref)           reference parameter; caller-owned storage
(decl $"tmp" temp)       a compiler temporary's storage starts, initially uninitialized
(scope-end $"x")         local storage lifetime ends
(rref-arg $"x")          C++ rvalue-reference argument; a plain reference argument, not a move
```

The C++ frontend also prints facts for storage that no declaration names:

- Temporaries made by EDG's lowering, plus the printer's own aggregate temporaries. A temporary
  used in exactly one full expression gets `(decl $"tmp" temp)` before that expression and
  `(scope-end $"tmp")` after its value is used. A pointer to it therefore cannot outlive the
  full expression unnoticed.
- Temporaries that carry a value across statements, such as a returned aggregate or a range-based
  for's range and iterators. These get one `decl` at function entry and a `scope-end` at each
  exit. This is decided at the end of each function, because the printer cannot know earlier
  how many full expressions use a temporary.
- A named local that no declaration statement introduces, such as a range-based for's variable,
  which the lowering initializes by assignment. It is declared at its first use and ends with
  that block.
- The variable of an `if` or `switch` init-statement. EDG's lowering initializes it in a block of its
  own that has no scope, so it ends with the enclosing block instead: it stays live through the
  condition and every branch, and ends with the statement.
- A variable-length array. EDG's lowering makes it an ordinary local pointer to storage from
  `__vla_alloc`, so it gets the facts of any local. Calls to `__vla_alloc` have no summary, so the
  function is still refused.
- An unnamed parameter. Unnamed parameters all print as `"tmp"` while their slots are `tmp`,
  `tmp.1`, and so on. The checker pairs a parameter with the slot of its name, so a slot of another
  name gets `(decl $"tmp.1" val)` before the parameter is stored into it.

Exception-handling bookkeeping temporaries get the same treatment, which is conservative: a value
or address carried to a later statement reads as uninitialized or out of scope, never as valid.
Label depths for jumps count only declaration statements, so a jump can end a first-use local
early. That is also conservative. With the flag unset, output is byte-identical.

### EDG's exception-handling stack

EDG lowers C++ exception handling to a linked stack of frames. Each frame is a local temporary.
A function pushes a frame by saving the global `@"__curr_eh_stack_entry"` in it and storing the
frame's address in the global. It pops the frame by storing the saved value back. The scalar
global `@"__eh_curr_region"` is saved and restored the same way.

The runtime reads frames only while unwinding. A call of a `may-throw` callee can start an unwind
while a frame is pushed. The unwind is not a path the checker follows (see "Throwing calls" below),
so the stack top is still tracked as a value on the normal paths:

- A load of `@"__curr_eh_stack_entry"` yields what was last stored there, initially the caller's
  frames.
- A store of a frame address replaces it. A store of unknown provenance is refused.
- At every `return` and function exit the top must be the caller's frames again. A frame still
  pushed, or one whose scope ended while pushed, reports `eh-frame-not-popped`.

A pointer of external memory converted to an integer, `(p2i unsigned_long %p)` (a hash or ordering of a GC object's address:
`reinterpret_cast<std::uintptr_t>(v.o)` through an external field, `std::less<T *>`), gives a scalar with no provenance. A
pointer to a local, a pointer parameter and one of unknown provenance are still refused (`expression p2i`): an integer that
carries a local's address is what the scalar rule keeps out of the state, and no `i2p` is accepted, so no integer becomes a
pointer again. Fixtures: `members/p2i_external_ok.cpp`, `p2i_param_refused.cpp`, `variadic/int_cast.cpp`.

Stores into other external memory, such as globals, are allowed when the stored value is a
scalar or an external pointer. Only a local address can escape that way, and that is still
refused. A verified summary still reports any such access as `contract-not-closed`. Writes to
`@"__eh_curr_region"`, the region counter that tells the runtime which objects are alive, are
bookkeeping, not program memory, and are accepted as scalar stores and loads.

Slot names identify storage, `%N` values hold scalar values or address provenance, and
`$"x"` produces the address of local storage. The checker tracks provenance through pointer
stores, loads, and pointer casts. It does not infer reference exclusivity from `ref`.

A CFG builder handles structured blocks, if/else, loops with steps, break/continue, labels,
goto, return, and unreachable. A forward worklist computes possible initialization and lifetime
states at each reachable node, joining all incoming paths. Diagnostics are emitted after convergence.
Pointer origins are unioned at joins. Scope end invalidates existing pointer origins, including
register copies, so redeclaring a slot cannot revive a pointer to its previous lifetime.

Implemented checks:

- Reading a local that may be uninitialized.
- Reading or writing storage after its scope ends, including indirect accesses.
- Returning an address derived from local storage, including mixed local/parameter paths.
- Initialization through a pointer with one known local destination.

Scalar parameters start initialized at entry; their local slots become initialized through the
frontend's parameter stores. Pointer parameters refer to external storage under caller obligations.
The checker does not validate those obligations across calls yet. It assumes well-typed Path B IR
from the frontend; it is not an independent IR type verifier.

## Explicit shared and exclusive loans

The follow-up loan layer introduces two forms:

```text
(let %0 (ptr int) (borrow (ptr int) "L" shared $"x"))
(loan-end "L")
```

`exclusive` is the other borrow kind. Borrowing requires an initialized, live direct local
place or constant-offset field range and creates a loan whose ID is unique within the function.
Pointer copies, stores, loads,
and pointer casts preserve that identity. The QBE emitter evaluates `borrow` as its address
operand and emits no code for `loan-end`; both the emitter and its oracle validate their shape.

A shared loan permits reads and prevents writes to overlapping storage. An exclusive loan prevents
other accesses, while reads and writes through its own pointer remain permitted. Creating a
conflicting loan, writing through a shared loan, or ending storage with an active loan is an
error. Access through an ended loan is an error even through an older pointer copy. Possible
active loans are unioned at CFG joins, so a loan ended on only one incoming path still constrains
accesses at the join. A pointer carries a loan only on paths where that loan is active, because ending a
loan, its inferred expiry, and the end of its storage all rewrite every pointer that carries it. So an
access through a pointer needs its loans possibly active, not active on every path. After
`p = c ? &a : &b`, each loan is active only on its own branch, and `*p` is still allowed. A pointer
copy kept from an ended loan reads as ended and is an error. Local names and internal provenance tokens
occupy distinct namespaces.

By default, loan ends are **explicit**. The opt-in inference mode below can shorten them.
IDs may execute repeatedly in a loop
if each iteration ends the loan before the next creation; old pointer copies remain expired.
Field-sensitive overlap and loans on external storage are still refused. Ordinary C++ references
do not automatically acquire shared or exclusive loan semantics. Neither frontend emits these
new forms yet.

## Parent/child reborrows

A reborrow names both its own loan and the parent loan whose pointer it uses:

```text
(let %0 (ptr int) (borrow (ptr int) "parent" exclusive $"x"))
(let %1 (ptr int) (reborrow (ptr int) "child" shared "parent" %0))
(let %2 int (load int %1))
(loan-end "child")
(store int %0 (const int 7))
(loan-end "parent")
```

The child inherits its parent's local referent. The source pointer must preserve exactly the
declared parent identity, including through copies and pointer slots; a raw address cannot forge
that relationship. Unknown parents, cycles, and duplicate IDs are malformed IR. Ambiguous or
mismatched source provenance is refused.

An exclusive parent permits shared or exclusive children; a shared parent permits only shared
children. Access through a child requires its entire ancestor chain to be active. Ancestor loans
authorize child access instead of conflicting with it; siblings still undergo ordinary conflict
checks. An exclusive child blocks parent reads and writes. Shared children permit parent reads
but prevent parent writes. Ending a child restores access through the parent, subject to any other
active children.

Ending a parent with a possibly active descendant is an error. It also expires descendant pointer
copies so neither reactivating the parent nor reusing a static loan ID in a loop revives them.
The default mode requires explicit loan ends. The QBE emitter and its oracle erase `reborrow`
to the source pointer, preserving runtime code generation.

### Reborrows through a pointer parameter

A parent may be the region of a pointer parameter, `"*%N"` (the loan a summary gives the argument,
"Verified callee summaries"): `(reborrow (ptr int) "A" exclusive "*%0" (offset %0 4))` is a loan of
the parameter's bytes 4 to 8, a child of the argument's own loan. Two exclusive children of one range are
siblings and conflict, so two `&mut s.x` made through one `&mut S` are an error, where the plain
address `(offset %0 4)` carries only the argument's loan and both would pass. The mrustc route emits
these for borrows through a reference ([mrustc-borrowck.md](mrustc-borrowck.md)).

A function has the region only while it is checked against a summary that makes one (`read`, `init`
or `write`). Without it (no summary, or an `external` argument) such a reborrow is the plain address:
no loan is made, the pointer keeps the provenance it has, and reborrows through it are plain too.
Nothing is assumed about it there; the function is only checked less.

### Reborrows with several parents

A pointer assigned on several paths may hold one of several loans.
`(reborrow (ptr int) "A" exclusive (parents "*%0" "*%1") %3)` lists them. Each listed loan gets a child of its
own, named `A<*%0` and `A<*%1`, and where the reborrow is evaluated, only the children of the loans the pointer
may hold at that point are made. After `r = s; a = &mut r.x; r = t; b = &mut r.x`, `a` and `b` are loans of
different places. The list only has to be useful, not complete: a loan the pointer holds that is not listed, or that
the range does not fit, leaves the pointer as it is for that source, with no loan made. A listed name that is
no loan is ignored. A reborrow that lists itself, directly or through others (`r = &mut *r` in a loop), or that has
more than 16 parents, makes no loan, and a reborrow through it has its parents instead. The children have no
`loan-end` of their own, so their ends come from last-use inference. A reborrow that names one such loan as
its parent has several parents too.

The loans one pointer may hold are alternatives: an access through it does not conflict with the others, nor
with their ancestors (`r = if c { &mut s.x } else { &mut s.x }` makes two loans of one place, and `*r` uses one of them).
This is sound because of the check where a loan is made: if both could be live on one path, making the second
was a conflict there. The access still conflicts with every loan the pointer does not hold.
`tests/pathb-borrow/summaries/reborrow_parents_*.ir` are the cases.

**Pointers from memory.** `any` in the list, `(parents any)` or `(parents "V3" any)`, is for a pointer whose loans the
producer cannot name: one loaded from a struct member, or a call's result. The analysis finds them. Where the pointer
holds a loan that is not listed, the loan joins the list, and the analysis runs again until none does. Two
`&mut w.r.x` for a member `r: &mut S` of an argument are then children of the held region `*%0@8` and conflict. A child of
an address-only region (a loaded source's object) can be made, since that takes an address only; an access
through it is still `contract-address-only`.

**Call results.** `(reborrow T "R" KIND (parents any) %r (keeps "V" ...))` also keeps the loans `V` needed while a loan of `R`
is. A callee's signature may say that its result borrows from an argument though the pointer is not into it:
a function that returns `&mut w.r.x` from `w: &mut W` returns a pointer into what `w.r` refers to, and `*w` stays borrowed as
long. Kept loans count as alternatives like ancestors do. They matter to last-use inference only: an explicit `loan-end` ends
them as before. `tests/pathb-borrow/summaries/reborrow_any_*.ir` are the cases.

### Two-phase reborrows

A reborrow may also be `two-phase` ("Two-phase loans"): shared until its first use, exclusive from there. It is
the implicit reborrow of a method receiver or call argument that is itself a `&mut`, and a result that
borrows from the call keeps it live.

Summary inference blames an argument's mode for the diagnostics that name its region, and moves to
the next mode. A conflict that names a reborrow's loan is not the mode's doing: a candidate whose
diagnostics are all such conflicts is taken as the summary, and the check of the function against it
reports them. Otherwise the search would end at `external`, which has no region, and the conflict
would never be seen. An exclusive reborrow under a shared region (`read`) names the region, so the
search moves on to `write`.

## Two-phase loans

`two-phase` is a third borrow kind, Rust's two-phase borrow of an autoref'd method receiver
(`c.set(c.get() + 1)`) or an overloaded compound assignment's left side (`c += c.get()`):

```text
(let %0 (ptr int) (borrow (ptr int) "a" two-phase $"x"))
(let %1 (ptr int) (borrow (ptr int) "b" shared $"x"))
(let %2 int (load int %1))
(loan-end "b")
(store int %0 %2)
(loan-end "a")
```

The loan is created *reserved*, and while reserved it is a shared loan: reads of the place and shared
loans of it are allowed, writes and exclusive loans conflict. Its first use *activates* it: an access
through its pointer or a child's, or a call argument that is the pointer or memory holding it. Copying,
storing and loading the pointer do not. At activation every other active loan overlapping its range is
a `loan-conflict`, as for an exclusive loan created there, and from then on it is exclusive. The phase
is a per-path state: after a join where only one side activated the loan it counts as exclusive, and a
later use re-checks activation. Each creation reserves it again. With `--infer-loan-ends`, a shared
loan whose last use comes before the activation has expired by then, which is the Rust case. The QBE
emitter erases it like the other kinds.

## Interior mutability

```text
(borrow-layout (struct "UnsafeCell") 4 4 (field "value" 0 int))
(borrow-layout (struct "Cell") 4 4 (field "value" 0 (struct "UnsafeCell")))
(interior-mutable (struct "UnsafeCell"))
```

`(interior-mutable (struct "N"))` says that the bytes of every `N` object, at any depth of a slot's or
argument region's layout, may be written through a shared loan: Rust's `UnsafeCell<T>`. `N` needs a
semantic layout. For an `N` with an opaque record, `(bytes OFF SIZE)...` after it says which of its bytes. A store, or a call's `write` argument, through a pointer whose own loan is shared is
then accepted when its range lies in such bytes and the write leaves the checker's state unchanged.
That is a scalar written over bytes that are initialized on every path and hold no pointer, outside any
drop obligation (in Rust's IR, inside a larger one is allowed too: an `Rc<Cell<i32>>`'s). The checker performs the write on a copy of the state and compares. The access is then
checked as a read: the storage must be live and the loan chain active, and an exclusive loan of the bytes
conflicts with it, but other shared loans do not. Any other write through a shared loan is
`write-through-shared-loan` as before, and a direct write to the place still conflicts with its loans.

So nothing the checker concluded from a loan being shared stops holding. It tracks no scalar values, only
initialization, pointer provenance, loans and drop states, and an accepted interior write changes none of
them. A `read` summary verified against a body that writes a cell's bytes is therefore still exact for
its callers, and `(readonly %N)` needs no exception. Only the mrustc translator emits the form
([mrustc-borrowck.md](mrustc-borrowck.md), "Interior mutability"); the QBE emitters never see it.

## Inferred loan ends (opt-in)

```sh
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends example.ir
```

This mode shortens local loan lifetimes to their last possible use, without changing the input IR
or generated code. For example, this is accepted with inference and rejected in explicit mode:

```text
(let %0 (ptr int) (borrow (ptr int) "L" exclusive $"x"))
(let %1 int (load int %0))
(store int $"x" (const int 2))
```

If a later statement uses `%0`, the direct store remains a conflict. Copies and pointer-slot
loads retain the original loan's demand. A live child keeps all its ancestors live, and finishing
a child can restore parent access while the parent is still needed later.

The checker first solves forward provenance without shortening loans. It then records loan uses
and definitions from those converged states and solves backward demand on the CFG. Loan creation
kills demand for the previous instance of its static ID; explicit ends and storage ends are also
boundaries. The final forward pass expires active loans separately on each edge where the successor
has no demand. Expiry invalidates pointer copies, preventing old loop-iteration pointers from being
revived by another creation of the same ID.

Branch successors can therefore release different loans, while joins and backedges preserve loans
that might still be used. The demand set includes reference copies, even when their destination is
unused. Joined provenance and the per-loan demand model are conservative: this is not path-sensitive
reference-carrier liveness, dead-code elimination, or a complete implementation of Rust NLL.

Explicit `loan-end` remains a hard boundary. An end after an inferred expiry is accepted, but an
explicit early end still invalidates later uses, and ending twice is still an error. Inference cannot
bypass uninitialized borrows, permission checks, local-address returns, or unsupported-operation
refusals. A dangling use can be diagnosed as an inactive loan after inferred expiry rather than as
use-after-scope. Language-level region contracts remain future work.

## Explicit value moves and copies

```text
(let %0 int (copy-value int $"x"))
(let %1 int (move-value int $"x"))
(store int $"x" (const int 3))
```

`copy-value` reads the value and preserves initialization. `move-value` reads the value and marks
its source as moved. Later reads, copies, borrows, or moves of that source are errors until a store
reinitializes it. A move conflicts with every overlapping live loan of the source, including shared loans.
Copying has normal read permissions. These rules apply in both loan modes; inferred expiry can
permit a move after the loan's last use.

Initialization states join across all CFG paths, including backedges: a move on one path prevents
an unconditional later read. Reinitializing on every incoming path restores reads. A store through
a known single-local alias can also reinitialize storage, and moving a value back into its own
source is modeled in evaluation order. Scope end remains separate from move state.

For pointer values, transfers preserve referent and loan provenance. Moving a pointer slot makes
that slot unreadable but leaves the transferred pointer usable under the original loan's
permissions and ancestor lifetimes. Physical bytes are not cleared. Both value-transfer forms
lower to ordinary typed loads, with initialization policy enforced by the separate checker.

This is an **explicit IR ownership contract**, not trait inference. The frontend must select copy
versus move from the source language's rules, including Rust's `Copy` trait; the checker does not
prove that a type is copyable. Scalar representations in tests can model consuming handles and
are not claims that moving a Rust integer makes it unusable. Transfers currently require
scalar/pointer values in direct locals or constant-offset fields.
An aggregate moves as bytes:

```text
(move 24 $"w" $"v")   ; v's bytes and pointers go to w, as for copy; v's become moved
(move 24 $"t")        ; t's bytes moved out to storage the function does not see (a by-value argument)
```

The source must be a local place reached without a loan. Like `move-value`, the move conflicts with
every live loan of it, and later reads fail until a store reinitializes it. Uninitialized bytes
(padding, an enum's other variant) are carried as `copy` carries them. Drop obligations inside the
source become vacant, and one the range covers only in part is refused. The destination's are written:
overwriting a live one is an error, and each needs a new `drop-live`. Moves through arbitrary aliases
and ownership effects of calls remain unsupported. The mrustc route emits `move` for Rust moves of
aggregates and `move-value` for scalars ([mrustc-borrowck.md](mrustc-borrowck.md)); the C++ frontend
emits neither form.

C++ `rref-arg` is accepted as a plain reference argument: an rvalue-reference argument alone does not
authorize treating the source as dead. Ordinary C++ moved-from objects remain usable and are still
destroyed (see "C++ destructors"); a consuming transfer would need its own contract.

## Field ranges and partial moves

The checker now accepts bounded aggregate slots and the IR's existing constant byte offsets:

```text
(slot "s" (struct "Pair") 8 4)
(decl $"s" val)
(store int (offset $"s" 0) (const int 1))
(store int (offset $"s" 4) (const int 2))
(let %0 int (move-value int (offset $"s" 0)))
(let %1 int (load int (offset $"s" 4)))
```

Moving the first four bytes leaves the second field usable. Reading the moved field fails until
all its bytes are reinitialized. Partial writes restore only the bytes they cover; repairing half
an integer does not restore that integer. Per-byte state joins preserve these distinctions across
branches and loops. Diagnostics show half-open byte ranges, for example `s[4..8]`.

Typed loads, stores, and value transfers determine access widths. Slot size and constant offsets
bound every access. Disjoint field loans can coexist, while overlapping ranges conflict, including
cross-width accesses and overlapping union storage. This does not check union active-member rules,
type punning legality, or source-language rules prohibiting partial moves from destructor types.

A reborrow may narrow its parent's range:

```text
(let %0 (ptr (struct "Pair")) (borrow (ptr (struct "Pair")) "parent" exclusive $"s"))
(let %1 (ptr int) (reborrow (ptr int) "child" exclusive "parent" (offset %0 4)))
```

The child must fit entirely inside its parent. Its explicit source offset must match the actual
pointer provenance. Offsets hidden in earlier register assignments are refused if they cannot be
matched to the declared range. Ancestor authorization and sibling conflicts apply only where ranges
overlap; using a parent on a disjoint field can remain valid while another child is live.

Projected pointers preserve their original loan identity for last-use inference, and expire with
their enclosing storage or loan. Redeclaring a slot cannot revive an old projected pointer. Pointer
fields retain provenance for an exact byte range; a write overlapping that range makes the pointer
value unknown. Writes to disjoint fields preserve it. `zero-fill` initializes the specified bytes,
but does not establish usable pointer provenance.

This initial model supports LP64 widths and slots of 1–4096 bytes. It refuses other supplied data
layouts, dynamic offsets outside local arrays (see [Array indexing](#array-indexing)), out-of-bounds
constant accesses, projections of pointers of unknown provenance, and accesses outside a loan's range. A constant
offset or a dynamic index from an external pointer is external memory: C++ pointer arithmetic stays inside the
object it started in, which is not this frame's (no local address is ever stored into external memory), and
accesses to external memory are not tracked (`index/external_*.ir`). Aggregate value loads and moves remain refused; aggregate copies are described below. Without semantic metadata,
whole-object loan widths come from the matching root slot. With the metadata below, nested aggregate
widths come from validated descriptors. Unknown nested widths are refused. Constant offset forms are accepted as address operands by both QBE emitters as well as in ordinary
three-address IR, and explicit projected moves/copies lower to the same typed loads.

## Aggregate copies

`(copy N DST SRC)` copies byte states. Each destination byte takes the state of its source
byte, so copying a struct with uninitialized padding or fields is not an error. A later read of
the uninitialized part still is. Pointer values that lie wholly inside the copied range keep their
provenance at the new offset; other pointer values in the destination range become unknown.

- The source must be alive and unmoved, and an exclusive loan over it conflicts.
- The destination is checked as a write: alive, and no live loan overlaps it.
- External memory reads as initialized bytes holding no known pointers. Copying a local address
  into external memory is refused. Copying one into argument memory under a verified summary is
  `contract-escape`.
- Unknown or aliased places, dynamic indices, and drop-obligated storage other than a C++ object are refused.

A `byval` parameter's register is the address of the callee's own copy of the argument. The
checker models that copy as a synthetic local slot `*%N`: initialized, alive until
`(scope-end %N)`, and holding pointers of unknown provenance. Returning its address is
`return-local-address`. Its size comes from the slot's semantic layout or from the module's
`(abi-type "N" SIZE ...)` record.

The argument effect `(byval T)` describes such a parameter in a call summary, and the call passes
`(byval T PLACE)`. The caller's object is read: its fields must be initialized (padding is exempt
when `T` has a layout), and nothing is retained. Verifying the callee checks its own copy, the
synthetic slot. Summary inference gives a `byval` parameter `(byval T)` when `T` has a semantic
layout, so `long double` and `__int128` by-value parameters, which have none, get no summary yet.
All three validators accept the effect.

`(byval-deep T)` is `byval` for a callee that also reads what the value's pointers reach, as Rust's
`std::io::_print` reads the values a `fmt::Arguments` refers to. At the call, each pointer stored in
the argument is followed, transitively: its referent (the range of its loan, or the rest of its slot)
is read as a copy reads, carrying byte states, and its loans count as used there. A pointer to ended
storage or through an ended loan is an error, and one of unknown provenance is refused. The callee
still writes nothing and keeps nothing. Summary inference never chooses it; the mrustc translator
emits it ([mrustc-borrowck.md](mrustc-borrowck.md)).

## Source locations

With `NFCXX_IR_LOC=1` the frontend prints `(loc "FILE" LINE)` statements, and each diagnostic names the
location of the statement it concerns: `main: uninitialized: x at FILE:6`. A statement takes the most
recent `loc` above it in the text. Without `loc` statements the messages are unchanged.

## Array indexing

`(index P I SIZE)` with a constant `I` is the constant offset `I * SIZE`. With a dynamic `I`, the
result is a *ranged* pointer: it points somewhere inside the array that `P` names. That is the
whole slot when `P` is derived from a local slot of `(array N T)` type, or the loan's range when `P`
is derived from a loan of such a slot. Ranged pointers have these rules (a `const` array, such as a range-for's `const T parts[N]`, is an array here too):

- A read through one requires every byte of that range to be initialized, unmoved, and alive.
- A write is a *weak update*. It must be allowed on every byte, and live loans over any part of the
  range conflict with it, but it initializes nothing. So `for (int &x : a) x = 0;` does not make
  `a` initialized. Initializing an array element by element needs constant indices, or a counted
  loop (below).
- A pointer store through one, a borrow or reborrow from one, and a store into drop-obligated
  storage other than a C++ object are refused. A non-pointer store through one makes pointer values held in the range unknown.
- At a CFG join, different offsets from one array base widen to that base's ranged pointer. A
  pointer advanced in a loop, such as the iterators of a range-based `for`, therefore converges.

**Counted loops.** `for (int i = 0; i < N; i++) a[i] = ...;` fills the first `N` elements: where the loop's own test
ends it, rounds 0 to `N-1` have all run and each stored its element, so those bytes are initialized on that exit
(`counted_fill`, an `array-filled` node on the edge of the test's `break`; any other way out of the loop keeps the weak
updates' state). The shape is read off the text, and each part of it is needed:

- `(store T $i 0)` is the statement before the loop, the body starts with the test `i < N` (a constant `N`, `lt.s` or
  `lt.u`, the else arm a `break`), and the step is `i = i + 1`. Nothing else in the function stores to `i` inside the loop
  or takes its address, so `i` counts the rounds.
- The store `a[i] = V` is a statement of the body itself (or of a block of it), and nothing before it in the body has a
  `break`, `continue`, `goto` or label; the loop has no label or `goto` at all. So every round that reaches the step has
  stored its element. A round that leaves by a `return`, a throw, or a `break` after the store does not take the test's
  exit, and a loop with such a `break` of its own is not taken as one.
- The loop names the array nowhere else (but for the end of its scope on a `return`), and the registers of the store's
  address have no other use. The elements are scalars that are not pointers.

Only bytes that are stored or not yet set become initialized: one that ended, was moved or dropped stays as it is.
`members/fill_loop_ok.cpp` is accepted; the eleven `members/fill_loop_*.cpp` beside it are each one part missing (a
`break`, a `continue` before the store, a store in an `if`, a shorter count, a changed counter, its address taken,
another index, a start at 1, a step of 2, a `goto` into the body, a throw caught in the function) and stay `uninitialized`.

A pointer loaded through a dynamic index from a local array of pointers is one of the pointers stored in the array: the
union of every element's. Every element must hold a pointer the checker knows (one stored as a pointer and not made
unknown since), else the result stays of unknown provenance. A table of string literals indexed at run time, passed to
`strlen` or `operator+`, is then accepted, and one element pointing into storage that has ended is a `use-after-scope`
at the call (`members/ranged_pointer_table_ok.cpp`, `ranged_pointer_table_dangling.cpp`).

Comparing pointers (`eq`, `ne`, `lt.u`, `le.u`, `gt.u`, `ge.u`) is allowed and yields no provenance, and so is
their element distance (`pdiff A B SIZE`), which reads no memory either (`tests/pathb-borrow/emitted/pdiff_*.cpp`).
`(bounds IDX N)` evaluates its operands. The checker assumes a dynamic index stays inside its
array: it proves temporal safety, not bounds. Path B's runtime `bounds` checks cover subscripts of
arrays of known length, but not pointers advanced by other arithmetic. Pointer arithmetic on
anything other than a local array or external memory is refused. That includes argument regions, so a callee
that indexes its pointer argument gets no inferred summary.

The underlying model tracks **physical byte initialization**. Without semantic metadata,
whole-object loans conservatively require all bytes initialized, including padding. Ordinary field
accesses do not require padding initialization. The C++ integration tests cover field initialization,
references to padded structs, uninitialized fields, and dangling field pointers.

## Semantic struct layouts

Optional module-level metadata separates value fields from physical padding:

```text
(borrow-layout (struct "Pad") 8 4
  (field "a" 0 char)
  (field "b" 4 int))
```

The size and alignment are 8 and 4 bytes. Field names are unique, offsets are absolute within the
struct, and field types determine widths and alignment. Scalars, pointers, other declared struct
layouts, and arrays `(array N T)` of these (1 to 4096 bytes, aligned like `T`) are supported, including
as struct fields. The
same types describe call-effect arguments, such as `(read (array 16 unsigned_char))`. Pointers do not recursively embed their pointee, so self-referential pointer
types are valid. By-value cycles, missing nested layouts, duplicate fields/layouts, and out-of-bounds
fields are errors. Overlapping or unaligned fields, empty arrays, and union descriptors are refused.
This excludes packed layouts and overlapping empty subobjects for now. The one overlap that is described is a base
whose tail padding a later field reuses ("Tail padding of a base" below).

A union is a field type of its own, `(union-of SIZE ALIGN ALT...)`: its alternatives overlap at the
union's offset (an alternative larger than the union is an error). No byte of it is required, so a
whole-object borrow treats the union's bytes as padding, since the active member is not known
statically. The exception is a union whose alternatives are all scalars or pointers that fill it, as
`nfcast::Value`'s `int64_t`, `double` and pointer do: whichever member is active holds every byte, so
its bytes are required as a scalar field's are (`union_of_scalar*.ir`). If the frontend left a member
out (below), the rule sees only the listed ones. Each alternative's struct subobjects are declared at the union's offset, so a borrow of
one of them matches, and requires that alternative's own fields
(`tests/pathb-borrow/layouts/union_of_*.ir`). The list may be empty: the C++ frontend leaves out a
member it does not describe (a bit-field, a `_Float16`, a struct without a record), so a borrow of
that member there is refused (`union_of_omitted.ir`).

**Union objects.** A union that a slot holds or points to (a parameter `std::_Any_data &`, a local `union Cell`) has a record
too: `(borrow-layout (union "N") SIZE ALIGN (field "<union0>" 0 (union-of ...)))`, one field that is the `(union-of ...)` a union
member of a struct is, with the marks of its pointer members. The checker reads `(union "N")` of such a name as `(struct "N")`
wherever the module says it (`union_objects`, before the forms are read), so the object is a struct of one field and every rule
above holds as it is: no byte is required unless the alternatives are scalars or pointers that fill it. Before, a function with
such a parameter had no summary (`no layout of (union "_ZSt9_Any_data")`, the most frequent reason in the census: 1744 of 26913).
A record with `(union "N")` of any other shape is refused as before (`layouts/union_layout.ir`), and so is a `(union "U")` field
type. A template's `addr` argument still names a union object as `void` (the contracts of `_Any_data::_M_access` and
`_M_get_pointer` say only whose address the result is). `tests/pathb-borrow/members/union_object_*.cpp`. What it does not give:
a read of a member through the reference needs the bytes, so with an array or a struct among the alternatives the argument can
only be external memory, as for a union member of a struct.

**Sixteen-byte scalar members.** A member of type `__int128`, `unsigned __int128`, `long double` (the x87 format) or `_Float128` is
the field `(array 16 unsigned_char)`: the IR holds such a value as an object of 16 bytes (`docs/notes/pathb-int128.md`,
`pathb-longdouble.md`), every slot and copy of one has that type, and the validators accept the field as it is (no new primitive).
The 16 bytes are required when the struct is borrowed whole. That is what the IR writes: a store of one is a 16-byte copy, and the
runtime helpers write all 16 bytes of their result (a `long double`'s six bytes of padding as zero, see `scripts/pathb-runtime.effects`).
No pointer field lies in them, as in a `long`. A union member of such a type is now an alternative of its `(union-of ...)` (an
array, so the union's bytes stay unrequired). In the census this was the reason behind 24 of the 31 structs refused for a field's
type (14 with an `__int128` member, 10 that hold one of those by value: `std::pair<std::string, GlobalRec>`), 187 functions.
`_Float16` and `std::bfloat16_t` members are still refused (their IR type is no primitive of the layout validators; no first-party
struct has one). `tests/pathb-borrow/members/int128_field_*.cpp`, `longdouble_field_*.cpp`.

The IR reads and writes such a member by copies (`a.total += v` is a copy out, a helper call, a copy back), which summary
inference did not handle: with the argument tried as `init`, the copy out takes unset bytes without a diagnostic, and the use of
the copy is reported under the local's name (`uninitialized: tmp.1`), which blames no argument, so the search ended there. The
checker now records the argument regions a copy took unset bytes out of (`LocalLifetime#uninit_copied`), and the search moves
such an `init` argument on to its next mode (`write`). The same holds for a struct member copied out and back
(`P t = a.sum; ...; a.sum = t;`). The candidate is verified like any other. `members/copy_update_ok.cpp`, `copy_update_uninit.cpp`.

**Flexible array members.** A last member `T v[];` (or `T v[0]`) has no byte in the object, so the record lists the members
before it and nothing for the array: `struct Str { size_t len; char c[]; }` is `(borrow-layout (struct "Str") 8 8 (field "len" 0
unsigned_long))`. What the checker knows of the struct is its `sizeof` bytes. An element lies outside them: a constant index is
`local access is outside its storage range` and a computed one `pointer arithmetic requires a local array object`, both refusals,
so a function that touches an element still has no summary and only those that keep to the header get one (four structs of
`lib/ast/nix`, 59 functions named them). `members/flexible_array_header_ok.cpp`, `flexible_array_ret_local.cpp`,
`flexible_array_element_refused.cpp`.

**Bit-fields.** A named bit-field is a field of type `(bits BIT WIDTH)`: `WIDTH` bits (1 to 64) from bit `BIT` (0 to 7, the least
significant first) of the byte at the field's offset, so `unsigned cap : 31; unsigned inside : 1;` at byte 12 are
`(field "cap" 12 (bits 0 31)) (field "inside" 15 (bits 7 1))`. The record names the bits of the member, not the storage unit an
access goes through: `(bfstore T UNIT PTR BOFF WIDTH V)` reads and writes `UNIT` bytes, which may hold other bit-fields, padding,
or an ordinary member (`struct { unsigned kind : 8; char tag; }` on x86-64), and writes all of them back as they were but its own
bits. So bit-fields may share a byte but no bit, no other field lies in a byte that holds a bit of one (both are refused,
`overlapping semantic fields`), and a byte with a bit of a bit-field is one a whole-object borrow requires; its other bits are
padding. An unnamed bit-field is padding and is not listed (a zero-width one only ends the unit). A record with a bit-field is
the same in the three validators (`BorrowLayouts` in `scripts/pathb-borrowck.rb`, in `scripts/pathb-qbe-emit.rb` and in
`tests/mruby/oracle/pathb-qbe-emit.rb`).

The checker keeps a state for each byte, and a byte of a bit-field's has one more: `bits:M`, some of its bits set (the mask `M`)
and the others not. A `bfstore` on a local or an argument sets its own bits: the byte goes from `uninitialized` to `bits:M`, from
`bits:M` to the union, and to `initialized` once every bit of it that the layout gives to a bit-field is set. A `bfload` requires
its own bits (an `initialized` byte, or a `bits:M` that holds them), and any other read of the byte (a load of the unit, a borrow
of the struct) takes `bits:M` as uninitialized. A copy of the struct carries each byte's state over, `bits:M` too, and a join
keeps both states, as for any byte. This is
the precise rule, not "a `bfstore` needs its unit initialized" (the unit is read by the machine code, not by the program:
`Bits() : cap(0), inside(0) {}` would be a false `uninitialized`) and not "a `bfstore` initializes its unit" (a read of
`inside` after a store to `cap` alone would be missed: `members/bit_field_unset.cpp` reports it). It is sound for initialization
because a bit is taken as set only after a store of the bytes or a `bfstore` whose range holds it, on every path. No pointer
lies in a bit-field, so no provenance is involved: the value stored must be a scalar, and the bytes hold no pointer field.
The loans of the object are asked about the bytes that hold the access's bits, not about the unit, so `char *t = &m.tag;
m.kind = 1; *t = 'y';` is no conflict. With `--lenient-init` a `bfload` is an error only where a byte's bits are unset on every
path, as other reads are. What stays refused: a bit-field access to a local without a record or to bits its record does not give
to a bit-field (a bit-field member of a union, which `(union-of ...)` leaves out; `layouts/bits_field_undescribed.ir`), a
`bfload` through a dynamic index (`a[i].flag` of a local array; the store is taken as a store at a dynamic index is, and a local
array of such structs has no record of its own so far), a derived class whose bit-field lies in its base's tail padding
("Tail padding of a base" below is for other members), the volatile forms, and in the frontend a bit-field wider than 64 bits or of a 128-bit type (they are not read with `bfload`) and one
that EDG lays out where `ir_bf_layout` finds no unit. Before, a struct with a bit-field had no record: `nfcast::js::PropList` and
`nfcast::js::Object` (`lib/ast/js/nfcast_js_impl.hpp`) kept every function with such a parameter without a summary.
`tests/pathb-borrow/members/bit_field_*.cpp`, `tests/pathb-borrow/layouts/bits_field*.ir`.

**Tail padding of a base.** The Itanium ABI places a derived class's member in the tail padding of a non-POD base:
`struct Expr { virtual ~Expr(); uint32_t pos; }` has size 16 and 12 bytes of data, and `struct ExprVar : Expr { uint32_t name; }`
has `name` at offset 12, inside the 16 bytes of its `Expr`. Such a base is a field of five elements,
`(field "<base0>" 0 (struct "Expr") 12)`: the base's own type, of which this object holds the first 12 bytes (its data size, the
size of EDG's `__b_N` copy of the base). The front end writes it only where a later field does start inside the base's size, and
only for a base (a `[[no_unique_address]]` member's padding stays refused). The validator (the same in the checker and both
emitters) accepts the form for a struct type whose values all end within the data size (every scalar, pointer, array and union of
the base, at any depth; a wrong size is malformed IR), counts the field as that many bytes, and refuses every other overlap as before
(`layouts/overlap.ir`, `layouts/tail_base*.ir`). So the bytes cut off are padding of the base and nothing else, and they belong to the
later fields.
What changes is what a base object *is*. A class that is cut somewhere in the module, and every base of it that ends where
it ends, has an **extent** (`BorrowLayouts#extent`, the least data size it is cut to), and wherever such a type is reached by its
type it is its extent, not its size: a parameter's region `*%N` is 12 bytes, so is a loan of `(struct "Expr")`, a `read`, `write`
or `init` argument of a call, a returned alias of the whole argument, and the receiver of a virtual call's join. A slot of the type
keeps its 16 bytes; the other 4 are padding no typed access reaches. This is the object model of C++ itself (a base subobject
is potentially overlapping, and `*a = *b` through `Expr *` is lowered to a `memcpy` of 12 bytes), and it is what keeps both
directions right: the base constructor's `init` leaves `name` unset and a derived constructor's store sets it
(`members/tail_padding_uninit.cpp`: a read of it before is still `uninitialized`), a reference to `name` may be held across a call of a
base method (`members/tail_padding_ok.cpp`, `tail_padding_virtual_ok.cpp`), while a reference to a member of the base still
conflicts with it (`tail_padding_conflict.cpp`) and a pointer into an ended object is still reported
(`tail_padding_dangling.cpp`). It is sound for the callee because its region is 12 bytes: a body that touches the bytes after
them through a pointer to the base (`memset(this, 0, sizeof *this)`, a cast down to the derived class) is outside its storage
range, so a summary of the base's bytes is never given to it and never claims less than it does (a cast down has the summary of the derived class since "A summary of the
class a body casts its argument down to": `tail_padding_downcast_ok.cpp`, `tail_padding_downcast_conflict.cpp`). Two copies do pass the data size, because the front end
copies `sizeof` bytes out of an lvalue (`Expr t = *p;`) and into a return slot (`return t;`): the first reads the region's 12
bytes and leaves the 4 it puts in `t`'s padding unset, the second writes the region's 12 bytes, and a call whose return slot is
not a complete object (a later field of its root has a value in those 4 bytes) is refused (`result written into a base whose
tail padding is reused`; EDG itself builds such a base in a temporary and copies its data size). A copy reads no more than it
writes, and a copy of `sizeof` bytes into a whole object of such a class (`Expr t = v;`, an `ExprVar` sliced) reads the class's
own bytes only: the rest lands in `t`'s padding and is left unset, so a live reference to `v.name` is no conflict
(`members/tail_padding_copy_ok.cpp`). Where the destination is not a described local (`new Expr(v)`: heap memory), the IR does
not tell that slice from a copy of the whole `ExprVar`, so with a live exclusive loan of nothing but `v.name` the copy is refused
(`copy of a class or of its base, whose tail padding holds a borrowed member`, `tail_padding_slice_heap_refused.cpp`), not
reported as a conflict that may be false. A counted argument (`(counted T K)`) of such a class is refused, since array elements
are whole objects at their size apart. Extents are per module: a
class no record of the module cuts is its whole size, as before, so a module without such a class is checked exactly as it was.

**Arguments without a record (large and undefined classes).** A struct has no record when the front end does not describe it: a
class that is only declared in the file (`sizeof` 0: a pimpl's `nfcpoly::detail::Impl`, `sqlite3`, `MV`), a class of
over 4096 bytes (`nfcast::js::StateImpl`, 11904 bytes with `int_atoms[1024]`; `nfcast::nix::Heap`, 10928), or one with a member
that is not described. Before, summary inference gave a function with a pointer or reference to one no summary at all
(`no layout of (struct "N")`, 285 functions of the census, 13 structs). Of those 13, 10 are only declared where the function is and
2 are over 4096 bytes; `NFCXX_LAYOUT_DEBUG=1` now prints `layout-size (struct "N") size S align A` beside the `layout-reject` line of
the size check, so the two are told apart. Such an argument is now the one thing it can be, **external memory**: the search gives
it the single mode `(external T)` (`SummaryInference#search_plain`, the slot kind `outside` that `--assume-calls` already tries
for it in `search_outside`), and the candidate is verified as any other. It is sound by the rules `external` has everywhere
("Open summaries", "Helpers that reach external memory only"): in the body the pointer is external memory, as it is to a body
checked without a summary, so reads and writes through it are not followed and make the summary `(open)`; a caller may pass
external memory only (the heap, a global, what an external pointer reaches, null), and a local's address under that type is
`external-only call argument may name local storage`, a refusal; a caller that has a summary itself passes its own argument on
only as external memory in turn; and a pointer stored there must be external (the escape rule), so a function that stores its
pointer argument into such an object has no summary and the caller whose local would dangle there is refused. A function with a
by-value parameter or a result slot of such a type has no summary, and a local of one is refused, as before.

The limit of 4096 bytes itself stays, for records as for locals (`MAX_SLOT`). What it protects is the cost of the state: the
checker keeps one entry for each byte of every local and of every argument region (`SlotKeys#storage`, a hash of the object's
size), copies it when a byte changes, and asks every required byte at each return (`check_contract_exit`). Raising the limit of
records, arrays and unions to 65536 while locals stay at 4096 was measured on the 12 files with such a struct: on top of the
external rule one function gained a summary (the destructor of a nested class) and three lost theirs (the modes are `read`/`write` and the summaries `(closed)` instead of
`external` and `(open)`, which changes nothing for a caller, since a local of the type is refused either way),
and the checker took 44 s instead of 24 s (`nfcast_nix_gc.cpp` 1.6 s to 12.6 s, 56 MB to 113 MB, half of it in
`check_contract_exit` and the byte keys past `MAX_SLOT`). So a large struct is described by no record, and what a function does
to one is not followed, as for a global. In the census (267 files, gate view): inferred 27813 to 27895, checked 31801 to 31835,
refused 20031 to 19997, no error, no file worse; the checker's time on the 34 files that named such a struct 95.1 s to 97.9 s.
`tests/pathb-borrow/members/no_record_arg_ok.cpp`, `no_record_arg_local.cpp`, `big_record_arg_ok.cpp`,
`big_record_local_refused.cpp`, `big_record_store_local.cpp`.

**A derived object passed by value to a parameter of its base.** `int k(B b); D d; k(d);` copies the `B` of `d`. When `B` is at
offset 0 and as large as the whole `D` (the member `D` adds is in `B`'s tail padding), the front end does not cast the lvalue to the
base, it adjusts it (`eok_lvalue_adjust`, the node that otherwise changes qualifiers only), and `be/nfcxx_ir.c` gave the operand's
type on: the temporary was `(slot "tmp" (struct "D"))` and the argument `(byval (struct "D") $"tmp")` for a parameter
`(byval (struct "B"))`. The checker compares the two types and stopped the whole module (`by-value call argument disagrees with
its effect contract`, exit 2), which is right for IR that disagrees with itself: the IR was wrong, and not only for the checker.
The code generators classify a by-value argument by its type, so `struct C { double d; }; struct E : C { float f; };
struct F : E { int y; };` passed an `F` (second eightbyte: a float and an int, an integer register) where the callee reads an `E`
(a float, an SSE register), and `ke(f)` returned another value (`tests/cases/byval_base_slice.cpp`). The adjusted lvalue of a class
is now of the adjusted type when the class differs (`ir_adjusted_agg`), so the temporary is a `B` built by the copy of `sizeof(B)`
bytes described above, and the call is checked as any by-value call: `members/byval_base_ok.cpp` (a reference to `d.y` is held
across the call), `members/byval_base_dangling.cpp` (a `D` whose scope ended is `use-after-scope` at the copy).

**A summary of a base of the argument.** `int f(D &r) { return k(r); }` with `k(B)` uses nothing of `*r` but its `B`, yet the
summary of `f` was `(read (struct "D"))`: a mode names the whole argument, so a caller whose `d.y` was unset got a false
`uninitialized: d`, and a reference to `d.y` held across a function that writes the base only was a false `loan-conflict`. The copy
itself was already right (it reads the `B`'s bytes, see "Tail padding of a base"); the over-read was the search, which had no
candidate smaller than the parameter's type. It now first tries each pointer argument as the largest base class at its offset 0
(the layout's `<baseN>` fields, at any depth; a first member is not tried) that
is less than the whole object and that the body names (`SummaryInference#base_views`: a cast to it, a temporary or by-value
argument of it, or a function of the module that takes a pointer to it, since a derived object is passed to a base's function
without a cast): `(read (struct "B"))` for a parameter `D &`. Only the plain search and its members run with that view, never the
external one. It is sound because the candidate is verified like any other, with the region `*%N` the `B`'s bytes (its extent):
a body that reaches a byte of the derived class is `outside its storage range`, the view gives no summary, and the search goes on
with the whole type as before; and a caller checks `(read (struct "B"))` as for a callee that takes a `B *`, so the base's bytes
are still required, borrowed and alive (`members/base_view_ok.cpp`; `base_view_uninit.cpp`: a body that also reads `d.y` keeps
the whole `D`; `base_view_base_uninit.cpp`, `base_view_dangling.cpp`, `base_view_conflict.cpp`). The variants: a base whose tail
padding holds the member, a base smaller than the object, a base without a virtual function, the base of a base, and a base
passed on by reference (`k(const B &)`). Not covered: a base at another offset than 0 (the pointer would have to move), and a
virtual base. The view's summary is taken only where it says that the body reads, writes or initializes the base
(`base_view_form?`): an argument that is only addressed, or that is external memory, keeps the summary of its whole type (a
getter of a member's address needs no byte of either), and so does a result that is memory the argument `owned`, since a pointer
just past the base's bytes is not checked against an owned source and names the
rest of the caller's object, which only the whole type can name by its offset. Constructors and destructors are not tried
(`SPECIAL_MEMBERS`): they make or end the whole object whatever their body touches. So the summaries that change are those of
ordinary functions that read or write a base only (`std::__detail::_Scanner<char>::_M_get_token() const` reads its
`_ScannerBase`; 1 of 1058 summaries in two first-party files), and the search costs one more pass for a function whose body names
such a base, which ends at the first access past it (`tests/borrowck/run.sh` bounds the runs of three searches, whose
arguments have no base: unchanged).

**A summary of the class a body casts its argument down to.** `std::_Rb_tree<...>::_S_key(const _Rb_tree_node_base *)` casts
its argument to `_Rb_tree_node<T>`, a CRTP base (an empty class: one byte, no record of its own in the derived class's layout)
casts `this` to the class that derives from it, and a first-party base's method may `static_cast<Derived *>(this)`. The body
reaches past the bytes of the parameter's type, so it had no summary (`local access is outside its storage range`; 62 lines of
the census for `_S_key`).
When the plain search gives nothing, the search now tries each such argument as the largest struct that the body casts a
pointer to, where the parameter's type is an empty class or lies at offset 0 of that struct (`SummaryInference#search_derived`,
`derived_views`), before any external candidate: `(read (struct "Leaf"))` for a parameter `const Node *`. The cast is **not
trusted**. The summary is the one the function would have with the parameter declared `Leaf *`, and both sides are checked
against it as against any summary: the body with the region `*%N` the `Leaf`'s bytes, and each caller as for a callee that takes
a `Leaf *` (which is what a caller that wrote the cast itself would be checked as). So a caller whose object is the base alone
is `outside its storage range` (`members/derived_view_base_refused.cpp`, `derived_view_empty_refused.cpp`,
`derived_view_addr_refused.cpp`: a function that only returns a reference into the derived class), a base inside an object of
another class is `semantic aggregate borrow does not match a declared subobject` (`derived_view_other_refused.cpp`), and a
function that has only a `Node &` itself and passes it on has no summary, since its own region is the `Node`'s bytes
(`derived_view_relay_refused.cpp`). All three are refusals. A caller that does have the derived object is checked for it:
`derived_view_ok.cpp`, `derived_view_uninit.cpp` (the member the callee reads is unset), `derived_view_dangling.cpp` (the
returned reference outlives the object). `members/tail_padding_downcast_refused.cpp` became `tail_padding_downcast_ok.cpp`: the
base's `clear()` that writes the derived member is a write of the `D`, and a borrow of that member live across the call is a
`loan-conflict` (`tail_padding_downcast_conflict.cpp`). A class that holds a union whose active member is not known is never
the view (`derived_views`, `desc[:unions]`): no byte of such a union is required or followed, so the pointer into it that the
summary returned would read as set a value that nobody stored. That is `std::optional`: `_Optional_base_impl<T, D>::_M_get`
(89 lines of the census) is this cast, and with a summary for it `*o` of an empty optional passed, which
`library4/optional_disengaged_deref_refused.cpp` and `functions/optional_refused.cpp` keep refused until the engaged flag is a
fact the check follows (`members/derived_view_union_refused.cpp` is the shape without the library). A root without a record of its own (an array of the base, raw bytes) is untyped,
as for any typed argument: `a[0].key()` on `Node a[2]` reads initialized, live bytes of `a[1]` as the `Leaf`'s member, a wrong
cast in C++ but no lifetime error. Not done: a `void *` parameter cast to a struct (a callback's context; the same argument
would hold), a node pointer that is loaded from a member rather than passed (`_Hashtable::begin`), and a flexible array member
(`nfcast::nix::StrData::sv`), which stays refused. What else has the reason `local access is outside its storage range` in the
census (1037 lines, 532 functions): loops over a pointer range (`std::__copy_move`, `__do_uninit_copy`, the sorts and heaps: 246
functions, a pointer moved past the one element its region is), a range `for` over a reference to an array, and virtual calls
that the module cannot resolve (the load of the table's slot is past the 8 bytes a vtable pointer's object is known to have:
`nfcpoly::detail::handle_unref`, `Callable::min_arity`); these stay refused. Census with the two views and the call
operator's rule below (267 files, 249 dumped, the gate view): inferred 28504 to 28627, checked 32638 to 32665, refused 18855 to
18828, errors 0 and 0; no file has more refusals, and no function that had a summary is without one. Lines with this reason go
from 1037 to 1117 although none of `_S_key`'s 62 remain: `_Rb_tree::_M_get_insert_hint_unique_pos`, `_M_insert_node` and the
others that stopped at the call of `_S_key` now get as far as their own access past a node base.

A slot using a known layout must match its size and provide sufficient alignment. Known aggregate
borrows must identify the root object or a declared nested subobject of the requested type at the
correct offset. An arbitrary same-size byte range cannot claim a different struct's initialization
mask. A root slot without a layout of its own (a Rust enum, whose variants overlap) has only untyped
bytes, so a known aggregate may be borrowed at any offset inside it: a variant's payload. An empty class
(a record with no field, such as an allocator) holds no state, so a borrow of it requires no byte and
may be at any offset: EDG lays an empty base out at no offset of its own, and the frontend's record
omits it (`empty_base_borrow.ir`). Layout validation runs before analysis and before code-generation pruning, including for
unused descriptors.

Whole-aggregate borrow and reborrow creation checks only declared field bytes, recursively ignoring
padding. Every field must still be initialized and unmoved. Empty structs with positive physical
size have no field initialization requirements, but their storage must still be alive. Slot storage
size zero remains unsupported. Loan conflicts and bounds continue to cover physical ranges;
semantic padding does not authorize an overlapping write through a live loan.

These facts **do not initialize padding**. Ordinary typed loads, copies, moves, and zero-fill retain
physical-byte behavior. A raw integer read spanning uninitialized padding still fails after a valid
semantic aggregate borrow. Missing metadata retains the conservative physical-byte fallback.

Both QBE emitters validate the descriptor graph and emit no code for it. Removing metadata produces
identical QBE and native behavior. Layout records are trusted frontend contracts: validation checks
internal consistency, not correspondence with Rust or C++ source or completeness against a source
type. Source-language drop, active-member, and trait rules remain separate work.

With `NFCXX_PATHB_BORROW=1` the C++ frontend prints a record, once per module, for each struct
that a slot holds or points to, and for the structs nested in those. The records go after the
module header. A struct gets a record only if every non-static data member is a named scalar
(`bool`, the `char` and integer types, `float` or `double`; an enum prints as its underlying
type), a pointer, an array of these, or a struct that itself gets a record, and is naturally aligned
within its object. A direct non-virtual base is such a member: it is listed as `<baseN>` at its
offset, with its own record, as the record of the struct that derives from it. An empty member or base
takes no bytes and is not listed. A union member is a `(union-of ...)` field of its members' types,
named `<unionN>` when the union is anonymous; this is how `std::string`'s inline buffer and
`std::vector<T>::_Temporary_value`'s storage for a `T` are described. A bit-field is a `(bits BIT WIDTH)`
field ("Bit-fields" above). A struct with a virtual base, a `_Float16` member, an unnamed member other than a union, or two members of one name
(a lambda's captured pack) gets none, and the checker keeps
requiring all of its bytes. A class from a system header with a virtual base, directly or through a
base (`std::ostream`, `std::ostringstream`), gets an opaque record instead: one field `<bytes>`, an
`unsigned_char` array over the whole object. The checker treats such a record as it treats a struct
without one (its bytes are untyped, so its `std::ostream` base may be borrowed at offset 0 as its own
type), but the struct now has a size, so a contract may name it (`scripts/pathb-stdio.effects`, "C++
output streams"). A first-party class with a virtual base still gets no record. A non-POD
base (one with a user-provided constructor or destructor, such as `std::_Optional_payload_base<T>`) is stored by EDG as a
field of a copy of the base "without its tail padding" (`__b_N`), a type of its own and smaller than the base. When no
member of the derived class reuses that padding, the base's real object fits in its place, so the record lists the real
base type at that offset (`<baseN>`); if a member does reuse it, the base's field says how many bytes are the base's
(`(field "<base0>" 0 (struct "B") 12)`, see "Tail padding of a base" above; `tests/pathb-ir/borrow/optional_layout.cpp`, `Reuse`). This is what gives `std::optional<T>`, its bases
`_Optional_base` and `_Optional_payload`, and any struct that holds one a record: `_Optional_payload_base<T>` is
`(field "_M_payload" 0 (union-of ...)) (field "_M_engaged" N bool)`. The union's alternatives are an empty struct and `T`, so
it is never the scalar-only union whose bytes are required: the payload is padding to a whole-object borrow, and the
engaged flag is the only required byte. The layout therefore never claims an optional's value is initialized. Reading it
(`operator*`, `value()`, `value_or`) still needs a contract, and there are none: those calls are refused
(`functions/optional_refused.cpp`; the build gate has contracts for them, see "Spans, optionals and erased iterators"). Constructing, destroying, copying or moving an optional member also still ends in
refusal, because the inferred summaries of its members take the object as an external argument, which a local
cannot pass (`external-only call argument may name local storage`); a contract for `std::optional` is separate work.
What the layout buys is that every contract naming a struct that holds an optional can be stated, so a
`std::vector<S>`'s construction, destruction, `operator[]` and `resize` check. `NFCXX_LAYOUT_DEBUG=1` prints, on standard
error, the source line of `ir_layout_record` that rejected each struct (`layout-reject (struct "N") line L`), and for a field whose
type is not described the field and the type (`layout-field (struct "N") field "F" size S type T`). Distinct types that
print under one name, such as a local struct in each instance of a function template, share a
record when their records agree. Otherwise neither gets one, and neither does any struct that
holds one. A record the frontend prints therefore never makes the checker refuse. Before bases and
unions were described, checker results on the 93 corpus programs that got records were the same with
the records removed; `tests/borrowck/cases/layout_base.cpp` covers an unset base member.
The frontend also records the three by-value pseudo-structs of its floating and wide integer types,
which are passed as `(byval (struct "__nfcxx_ld"))` and its siblings: a `long double` has 10
significant bytes, and `_Float128` and `__int128` have 16. Records are not printed for them without
the flag, and `(abi-type ...)` is unchanged. A value of such a type is a byte array in the IR
(`(array 16 unsigned_char)`), so a byte array of the struct's exact size at offset 0 is accepted as
holding that struct, with the struct's significant bytes required.
Neither frontend emits ownership loan/transfer forms yet.

### Throwing calls

A callee's summary may say `(may-throw)` instead of `(nothrow)`. Such a call can leave the function by
an exception, so the checker handles it like this:

- The normal return is checked as for any call.
- The exceptional edge is not followed. The runtime unwinds: it runs the destructors that the frames
  pushed by this function, and by its callers, register, and it leaves every frame of this function
  popped. Every local of this function then dies, and the checker's exit contracts apply only to
  normal returns, since a caller never sees the outputs of a call that threw.
- A destructor run by the unwind is the one the normal path checks at the object's scope end, on an
  object that is initialized, since the runtime registers an object only after its construction. Its
  summary is closed, so it writes only that object. The unwind therefore needs no state of its own. This
  is the one assumption the model rests on, and the summaries it relies on are the trusted ones.
- A call is refused while a drop obligation is `live`, because the unwind would have to discharge it,
  and no frame does so for an explicit obligation. A C++ object obligation is the exception: EDG's frames
  destroy it (see "C++ destructors").
- Summary inference verifies each candidate as `may-throw`, so a throwing body is not a contract
  violation, and then writes `(nothrow)` for a body that calls no throwing callee. Self-recursion does
  not make a function throw. A function that calls a `may-throw` callee is inferred `may-throw`.

The `throws` fixtures and `contracts/throws.cpp` cover the normal-path rules above.

### try and catch

EDG lowers a try block to a frame of kind 5 and `if (_setjmp(frame.buffer) == 0) BODY else HANDLER`
(`docs/notes/pathb-stage3.md`, "C++ exceptions"). The checker recognizes that `if`: its condition is
`(eq R 0)` with `R` the result of `_setjmp` on a pointer into a local slot, the frame. `_setjmp` returns 0
first, so the handler has no edge from the `if`. It is entered by exceptional edges from the throw points
of the body: calls of `__throw`, `__rethrow`, or a `may-throw` callee.

- A throw point reaches the handler of every enclosing try block of the function, because the
  exception's type is not known statically, except that a handler that catches everything ends the
  search. A handler catches everything when it has no dispatch on `__catch_clause_number` (a lone
  `catch (...)`), or when its dispatch chain ends in a final `else` (a last `catch (...)`). A typed chain
  has no such `else`: the runtime longjmps only into a try whose catch table matches. For the same reason,
  the "no clause matched" fall-through of a typed chain is not a path. EDG's lowering leaves dead code
  there, such as `main`'s implicit `return 0` without its frame pop.
- A throw inside a handler goes to the enclosing try blocks, not to the handler's own.
- The state at the handler's entry joins the states before and after the throwing call, since the callee
  may have applied any part of its effects. Every slot declared inside the try body is ended, because
  unwinding destroyed it (with the destructors the normal path checks), and pointers to it dangle. The
  exception-stack top is the try's frame, as the runtime's longjmp leaves it.
- `__throw` and `__rethrow` do not return.

The exception object is the runtime's storage, with provenance `eh`. `__throw_setup` and its variants
return it (their arguments may not hold a local address), and a load of `@"__caught_object_address"`
yields it. Reads and writes through it are not tracked and are not `contract-not-closed`, since it is not
the caller's memory. A local address stored into it is refused, because the exception may outlive the frame. That refusal is
conservative: `int v; try { throw &v; } catch (int *p) { ... }` is valid C++ when the same function
catches it, but the exception object's contents are not tracked, so the checker cannot tell.
A call may take it as an argument, such as the exception's constructor, and the call's effects on it are
not tracked. `__destroy_exception_object` ends it: a pointer to the caught object used after its handler
is `use-after-scope: exception object`. Returning its address is refused. `@"__catch_clause_number"` is
scalar bookkeeping, and `__exception_caught` is a no-op.

Summary inference does not use catch clauses to prove a function `nothrow`: a function with a throw
point is `may-throw` even when its own handler catches the exception. `contracts/try_catch.cpp` checks
a typed clause with a `catch (...)` after it and a rethrow, and runs natively.
`contracts/try_catch_errors.cpp` has one function per handler-path rule: an initialization after the
throwing call, a pointer to a body local, the caught object after its handler, an outer handler reached
directly past a typed inner one, and the two correct counterparts (initialization before the try, and an
outer handler reached only through the rethrow of an inner `catch (...)`).

## Explicit drop-state contracts

Drop-state forms describe an ownership protocol for declared local values. They are **checking
facts**, not destructor instructions: the producer must supply any real cleanup and runtime guard
code separately. The mrustc route emits them for Rust values with drop glue
([mrustc-borrowck.md](mrustc-borrowck.md)). The bounded call contracts below can
code separately. The C++ frontend emits them, with an `object` obligation, for objects with a destructor
(see "C++ destructors" below); the mrustc route does not yet. The bounded call contracts below can
connect actual calls to checking effects; they do not prove general destructor, deallocation, or
unwind behavior.

```text
(drop-obligation "x" int $"x")
(decl $"x" val)
(store int $"x" (const int 7))
(drop-live "x")
(drop-state "x")
(scope-end $"x")
```

`drop-obligation` is function-level metadata with a unique nonempty ID, value type, and direct
local or constant-offset field place. Scalar/pointer values and aggregates with known semantic
layouts are supported. Obligations cannot overlap, except the alternatives of an enum's variants
("Enum variants" below); nested destructor/field cleanup requires a
future hierarchical contract. These annotations assert a non-bitwise-copyable owner policy;
integer examples model consuming handles rather than Rust integer types implementing `Drop`.
`(drop-obligation "x" T PLACE deep)` is a value whose cleanup may use what its pointers reach (a
Rust `Drop` impl): consuming it also reads through them, as a `byval-deep` argument is read, so a
pointer into ended storage is an error there and the loans it holds stay live until the cleanup.

The protocol tracks five states:

| State | Meaning |
| --- | --- |
| dead | Target storage has not started or has ended. |
| vacant | Live storage has no registered value, including after a move. |
| building | Writes started constructing/reconstructing a value, but it has not been registered. |
| live | Construction completed and cleanup is owed. |
| dropped | The registered value was consumed by a cleanup fact. |

Writes to vacant or dropped storage mark construction in progress. `drop-live` registers completed
construction and requires every semantic field byte initialized; padding is excluded. Empty structs
can be registered without field writes, while still requiring live storage. Repeatedly registering
a live value is an error. Reinitialization after a move or cleanup requires a new registration.

A whole-value overwrite of a live owner is an error until its prior value is consumed. Field
mutation preserves the enclosing live obligation, including a typed store whose type is not the
obligation's (the field of a one-field struct). Exact typed moves and `move`s of a range holding it
clear the source obligation;
partial or reinterpreted moves of that owner are refused. Explicit bitwise copies of a live owner
require a copy contract and are refused. A non-owning aggregate can instead declare separate,
disjoint field obligations, allowing one field to move while siblings still require cleanup.
Tracking the destination or result of a move is the producer's responsibility; this is not a proof
of leak freedom or a replacement for source-language move/copy policy.

`drop-state` requires the value live on every incoming path. `drop-state-if-live` consumes only live
paths and skips vacant or already-dropped paths, allowing cleanup after conditional construction or
moves. Construction-in-progress is never silently skipped: missing registration remains an error
after guarded cleanup. Guarded facts still require live storage; they cannot extend declaration
lifetimes. Flags preserve the correlation between a live value and its initialized field bytes.
Loan conflicts remain conservative at joins rather than using full relational path reasoning.

Both forms check overlapping live loans as a consuming access. Last-use inference can release a
loan before cleanup. Known pointer-field loan identities are conservatively kept needed through
consumption; no pointee access or free is proved. Cleanup marks bytes logically dropped without
clearing physical memory. Later reads, borrows, and moves fail until reinitialization. A second
unconditional consumption is an error; repeated guarded cleanup can legitimately do nothing.

Normal returns, fallthrough, storage end, and redeclaration reject live obligations or unfinished
construction. Explicit `unreachable`/abort paths do not require cleanup; exception cleanup edges
remain unsupported. The marker asserts that the matching real cleanup or runtime guard exists;
the checker does not generate or verify that code. The QBE emitter and oracle accept these facts
as validated no-ops, and a native integer test verifies marker erasure preserves generated code.

### Drop flags

A cleanup under a runtime flag can be checked against the flag instead of skipping what is not live.
A `bool` slot that is stored only the constants 0 and 1 and read only by tests is a guard flag (the
same mechanism as the `int` flags of C++ conditional temporaries, `guard_flags_setup`), and

```text
(let %1 bool (load bool $"df"))
(if %1 (then (drop-state "s")))
```

consumes `s` in the arm where the flag is 1. The checker keeps, at a join of paths where the flag
differs, the obligation's state over the paths of each value, and gives each arm of the test the
state of its value. So the value must be live wherever the flag is set (`drop-not-live` otherwise:
a flag left set on a path that moved the value, a double drop at run time) and consumed wherever it
is not (`missing-drop`: a flag cleared on a path that kept the value, a leak). `drop-state-if-live`
accepts both mistakes, since it trusts whoever set the flag. The mrustc route emits the tested form for
its drop flags. A flag copied from another is written as a test of it with a constant store in each arm, and in a
Rust function a flag so copied keeps the state of the copy's values too. There the state kept for a flag is that of the values
its tests drop, not of the whole slots they are in, so two flags for two fields of one struct are independent.
`tests/pathb-borrow/drops/flag_{drop,copied}*.ir` are the cases.

### Enum variants

The values inside the variants of an enum share bytes, and only the built variant's hold values.
`(drop-obligation "e@0.0" T PLACE (variant "e" 0))` is an obligation inside variant 0 of the enum
value `"e"`; one inside nested enums has a `(variant ...)` for each. Two obligations that differ in
the variant of a common enum are alternatives and may overlap; any other overlap is refused as before.

The producer says what it knows of the variant where the enum is written whole, and in each arm of a switch on
its tag:

| Event | Where | State |
| --- | --- | --- |
| `(drop-live ID)` | the obligation's variant was built here | live |
| `(drop-vacant ID "e")` | another variant of the enum `"e"` was built here | other |
| `(drop-maybe ID)` | the value came from elsewhere (a call's result, a move of the whole enum), or a `&mut` to the enum was made | live or other |
| `(variant-is "e" K)` | the arm for variant K of a switch | an obligation of another variant is other; one of K is not |

`other` is not `vacant`: the enum holds another variant, so a drop of this one does nothing, where a drop of a vacant value
(moved out) is a double drop. So in the arm for K, a payload of K that is not dropped, moved or left to a flag is `missing-drop`,
and one dropped after it moved is `drop-not-live`. The arm also refines what guard flags keep. A switch through a reference refines
nothing. `(drop-vacant ID)` without the enum is the plain vacant state. These events are for these obligations only
(malformed IR on any other). A write
to the shared bytes does not start construction of the alternatives (no `building` state), and
a move out of the bytes of one alternative leaves the others without a value unless one is known live. A
drop is an exclusive access wherever the obligation may be live, so a loan into the enum that is still live at its drop
conflicts and a later read through one is use-after-drop. `tests/pathb-borrow/drops/variant_*.ir` are the cases.

`(tag-of T ADDR)` reads the tag for such a switch in the compiler's own cleanup of a partly moved enum. It is no use of the
value: the tag may be a niche in the part that moved.

An enum's own record is opaque (one `<bytes>` field over the whole object): its bytes are untyped, a
variant's field is a described value at its offset, and a call that writes the enum defines every byte.

## C++ destructors

With `NFCXX_PATHB_BORROW=1` the C++ frontend gives each local or temporary whose complete-object
destructor EDG's lowering calls an obligation of type `object`, which takes the whole slot:

```text
(drop-obligation "tmp.2" object $"tmp.2")
(drop-live "tmp.2")
(eval (call void &"_ZN1SC1Ei" $"tmp.2" (const int 5)))
...
(eval (call void &"_ZN1SD1Ev" $"tmp.2"))
(drop-state "tmp.2")
```

- `(drop-state ID)` follows every call of the object's complete-object destructor (`D1`) whose `this`
  is the whole local: the calls the lowering makes at a block end, `return`, `break`, `continue` and
  `goto`, at the end of a temporary's full expression, and an explicit `s.~S()`.
- `(drop-live ID)` registers the object. A declared local, and a range-based `for`'s variable, is
  registered right after its `(decl)`. A temporary is registered right before the call that makes it: its
  complete-object constructor, or a function that returns a class through a first parameter (the
  lowering's form for a class with a non-trivial destructor). Whether a slot gets a destructor call is
  known only at the end of the function, so the frontend keeps a registration only for slots that do. An object
  that no call makes (a temporary whose constructor emits no code, such as the empty `allocator()` of a default
  argument) is registered before its first use after each of its destructions, in the order of the text, so once
  per loop iteration that destroys it. A use in a landing pad registers nothing: the pads only destroy live objects.

The checker treats an object obligation as a C++ object's lifetime, not as Rust ownership:

- A `const` temporary's constructor and destructor get its address through a cast that takes the `const` off;
  `ir_obj_arg_uncast` leaves it out, so that both name the slot, as the landing pads do.
- `c ? T{} : f()` can make the temporary by a copy of a constant image in one arm and a call in the other: `ir_implicit_regs` registers
  it at the copy too.
- Registration and the object's state are independent of its bytes. A member may stay uninitialized,
  no semantic layout is needed, and writes, aggregate copies, weak stores and dynamic-index stores into a
  live object do not change its state. Registering a live object is refused.
- `drop-state` ends the object as an exclusive access, so a loan of it still live there is
  `loan-conflict`. A destructor that may run on a never-registered object is refused. A second
  destructor is `double-drop`.
- A temporary made on one branch of `?:`, or in the right operand of `&&` or `||`, is destroyed after the
  full expression only if it was made. EDG guards the destructor with an `int` flag: it stores 0 before the
  expression, stores 1 in the arm that makes the temporary, and tests `(ne int (load int $F) 0)` around the
  destructor. An `int` slot stored only with the constants 0 and 1, and named elsewhere only by loads, its
  declaration and its scope end, is a guard flag. The checker tracks its value, and each arm of a test of it
  knows that value. The flag's objects are the local slots named in the then arm of such a test. Where paths
  with different values join, the checker keeps the objects' joined state and, beside it, their join over the
  paths where the flag is 0 and over those where it is 1. The arm where the flag is v gets back the state of
  the v paths. A statement or an unwind that changes the objects' state drops the two copies, and the arms
  then see the joined state. The choice of objects affects only precision. The kept state is always that of
  the paths with that value, so the destructor runs on an object made on every path where the flag is 1.
  Setting the flag in an arm that makes nothing, setting it to 1 before the expression, or testing anything
  but the flag is still refused.
- A conditional temporary whose initializer is all zero (`std::vector<int64_t>{}` in `a ? a->ints : std::vector<int64_t>{}`) has
  no constructor call: EDG declares it zero-initialized and the lowering zero-fills it before the expression, outside
  the arms. That zero-fill is not its construction (`ir_decl_zero` and a constant `stmk_init` of a class object mark
  their lines, and `ir_implicit_regs` skips them), so `drop-live` goes to the arm's first real use, as for an empty
  `allocator()`. The checker was right to report `missing-drop` for an object registered before the flag test, and
  the bug was the registration: the other arm made nothing yet held a live object. `conditional_zero_temporary.cpp`
  is accepted; with the destructor removed, or the object registered at the zero-fill, it is `missing-drop`.
- After the destructor, the bytes read as dropped until the storage ends: a read through any pointer to
  the object is `use-after-drop`. A write is refused, because placement new could make a new object there
  and the checker cannot tell that from a store. A temporary made again in a loop reuses its storage: the
  new registration invalidates pointers to the previous object as a scope end does.
- A storage end or return with the object still live is `missing-drop`.
- A C++ move is not an ownership transfer. `rref-arg` is accepted as a plain reference argument: the
  callee's summary says what it does to the source, which stays live and is still destroyed. A
  `move-value` of an object obligation is refused.
- A throwing call with a live object is accepted: EDG's region table holds the object while it is
  live, and the unwind runs its destructor. At a throw into a handler of the same function, a temporary
  whose storage spans the function (its `decl` is not in the try body) is refused while it is live, since
  the checker cannot tell whether the unwind destroyed it.

The point of the facts is storage that outlives its object. EDG gives many temporaries function-wide
storage, so `const int *q = S(5).p(); return *q;` read initialized live bytes and was accepted before;
it is now `use-after-drop`. A destructor whose summary only reads (`~S() {}`) no longer hides it.
Destructor calls are checked through their summaries as before, so a class without a semantic layout
still has no inferred destructor summary and stays refused. Arrays of objects (`__vec_delete`),
base and member subobjects, and objects reached through pointers get no obligation.

## Closed call-effect contracts

Actual direct calls can now use an explicitly trusted module-level summary:

```text
(call-effects "finish" (returns void)
  (nothrow) (noescape) (closed)
  (args (consume int)))
```

The argument list is complete and ordered. Every call must match its contract's arity and return
type. Known scalar argument ABI classes must match; memory arguments must use pointer-width
representations with known local provenance. This is not full C/C++ prototype verification.
Contracts are validated before pruning, including unused declarations.

| Argument effect | Required behavior and analysis |
| --- | --- |
| `value TYPE` | A nonpointer scalar value; carries no tracked address provenance. |
| `addr TYPE` | Takes the address only (`std::addressof`): no byte is accessed, so none need be initialized, but the place must be live and its loans active. It has no footprint for the overlap check. `TYPE` may be `void` (placement new's pointer), and a null pointer qualifies. |
| `read TYPE` | Reads an initialized value through the argument without changing it. |
| `write TYPE` | Reads/mutates an existing initialized value, preserving its ownership identity. |
| `init TYPE` | Definitely initializes the value's required bytes without reading the old value. |
| `consume TYPE` | Consumes a matching live drop obligation on normal return. |

`nothrow` excludes exceptional continuations. `may-throw` is the same contract with an exceptional
continuation, which the checker handles as described under "Throwing calls". `noescape` promises that argument addresses are not
retained beyond the call, except for an explicitly declared returned alias. `closed` promises no access to globals, hidden pointees, or other externally
visible memory outside the declared argument regions; private callee-local storage is permitted.
These are trusted imports at call sites, not facts inferred from names. For an external callee the
producer must ensure the real implementation satisfies the summary. A function defined in the same
module is checked against its own summary (see below).

Read effects may have several possible known local targets, all of which are checked. So may mutation,
as a weak update of each (see "Refusals and limits"). Initialization and consumption require one known
place. An argument that points only into external memory (a global, or a pointer parameter of a function
checked without a summary, or a Rust string literal's static bytes) is accepted for `read`, `write` and `init`, as a load or store through it would be:
that memory is not tracked and is not the caller's storage, so it overlaps no local argument, and `noescape`
keeps argument pointers out of it. A returned alias into it is external memory. Under a verified summary it is
`contract-not-closed`. A pointer loaded from external memory is external memory too (`stderr`, an entry of a global
table, a pointer held where a pointer parameter points; `tests/pathb-borrow/calls/external_load_ok.ir`). This rests on
the escape rule: checked code never stores a local's address into external memory (a store or copy of one is refused,
`external_load_escape.ir`), and the contracts it calls are `noescape`. So the trust is the one external memory already
carries: memory that unchecked code fills (libc's `stderr`, a caller's structure behind a parameter) holds no address of
a checked frame's storage. A pointer loaded from local memory, an argument region or owned memory is not affected. `consume` and an argument that may be external or local are still refused
(`calls/external_*.ir`). Read/read aliases are allowed; arguments
whose ranges overlap and include mutation are refused before applying postconditions. Summaries do
not prescribe ordering inside a callee, so an initializer cannot silently make a same-call reader
safe. More permissive alias/ordering contracts remain future work.

Effects respect loan permissions and ranges. Shared loans cannot authorize mutation or
initialization. Stored pointer identities are counted as possible uses when a call reads them,
so last-use inference cannot end those loans before the call. Mutation and initialization forget
resulting pointer provenance. Unknown returned/outgoing pointer relationships are never guessed.

Typed aggregate initialization establishes only declared field bytes. Mutation preserves existing
field initialization. Both forget padding initialization, even if the caller previously zeroed the
object: the summary does not promise defined padding on return. Read effects do not erase padding.
`init` starts construction for intersecting drop obligations; a following `drop-live` registers the
completed owner. Reinitializing an already-live owner without consuming it remains an error.

A consuming call must target an unborrowed owned place with an exact matching obligation and live
flag. Its normal-return postcondition performs the same logical consumption as `drop-state`, so a
separate marker is unnecessary. Unlike a marker, the **call itself remains executable code**. A
consume call does not implicitly drop a possibly absent value; guard correlation and unwind cleanup
remain unsupported. Passing an exclusive loan alone does not establish ownership for consumption.

This stage supports direct symbols, void/scalar results or the returned aliases below, and bounded local argument effects.
Indirect calls, variadic calls without a variadic contract (see "Variadic calls"), uncontracted pointer/reference or aggregate returns, unknown external targets, retained
borrows, heap/deallocation effects, hidden globals/pointees, and potentially throwing calls remain
refused. A native test links small C helpers and observes actual initialization/read/mutation/
consumption results. It demonstrates call execution and state propagation, not general destructor
or resource-release verification. Removing the summaries leaves identical QBE while the checker
correctly returns to refusing those calls.


### Runtime helper summaries (`--effects`)

`--effects FILE` loads trusted `call-effects` forms for functions the module does not describe.
The option can be repeated. Lines starting with `;` are comments, and any other form is
malformed. A summary in the module itself takes precedence over a file's summary of the same
name.

`scripts/pathb-libc.effects` describes the few C library functions whose effects a closed summary can
state exactly: scalar arguments and results, no memory access, no throw (`sched_yield`, `getpid`, `abs`,
`labs`, `llabs`, `fabs`, `floor`, `ceil`, `trunc`) and glibc's pure floating predicates
(`__issignalingf`, `__issignaling`, `__issignalingl`, `__iscanonicalf`, `__iscanonical`, `__iscanonicall`). The C23
quiet comparisons `__iseqsig*` raise FE_INVALID on NaN, a global status the model does not track, so they have no
summary.

A summary in an `--effects` file that the module cannot state, such as one over a `long double` in a module that
never uses that type, is dropped. A call the module makes to such a function is refused at the call, as it would be
with no file; a malformed file is still an error. A function that keeps a pointer (`pthread_create`), or takes one the
contract forms cannot bound (`strtol`'s end pointer), has no summary. `fread` and `fwrite` count `size * n` bytes
with `(counted-write T K M)` and `(counted T K M)` (see "Counted writes"). `time` writes
through its argument unless it is null, so its argument is `(external long)`: a global or null is accepted, a local's
address is not. A null pointer constant passes the memory-argument ABI check as a pointer. `exit` runs atexit
handlers and static destructors, which reach only globals, so its summary is open. The guards of a function-local
static (`__cxa_guard_acquire`, `__cxa_guard_release`, `__cxa_guard_abort`) take the guard, a global. `__cxa_atexit`
registers a static object's destructor: the function, the object and the module handle must be external memory (a
local's address is refused), and the summary is open, as the destructor runs at exit on globals. In the dynamic
loader, `dlopen`, `dlsym`, `dlerror` and `dlclose` are open (`dlopen` runs the library's constructors), and their
handles, symbol addresses and messages are external memory. `pathb-libc.effects` also describes scalar process and descriptor calls (`kill`, `getuid`, `close`, `dup2`),
the `<ctype.h>` classifications and case mappings (which read the locale's constant tables, external memory),
`clock_gettime` (an `init` of its `timespec`), the
process and loader calls above, and `__errno_location` and `strerror`, whose results are external memory
(`(external)`, as `operator new`'s: errno's thread-local slot and libc's message table hold no local address). `sqrt`
and the conversions are left out because they set `errno`, which the checker does not model as a result of the call.
Variadic functions (`printf`) have summaries in `pathb-stdio.effects` (see "Variadic calls"). `strlen`, `strcmp`, `strspn`, `strcspn`, `memcmp` and libstdc++'s
throw helpers that take a `const char*` or no argument (`__throw_bad_array_new_length`, `__throw_bad_function_call`,
`__throw_bad_cast`) have summaries in `scripts/pathb-string.effects`, under "String and counted reads" below. The
driver's gate loads it with the runtime and libc files.

Scalar floating operations (`fadd` and its siblings, the comparisons `lt.f` and so on) and the conversions
`cf2i`, `i2f`, `u2f` and `fconv` are value operations on scalars, and they are checked like the integer ones.
A checked conversion traps on NaN or an out-of-range value, which is not a memory access, so the checker
does not model the trap.

`scripts/pathb-runtime.effects` describes the Path B runtime helpers of `be/nfcxx_ldrt.c` that
implement `long double`, `__int128`, and `_Float128` operations, 106 in all. Each value is a
16-byte object. A helper writes all 16 bytes of its first pointer argument (`init`), reads its
`const` pointer arguments (`read`), and touches no other memory. Helpers for bit-fields, `va_list`,
and the UBSan report are not described. Like every summary, these are trusted, not verified. The
file is generated from the helper signatures, and each writer was checked to store all 16 bytes.

### String and counted reads (`scripts/pathb-string.effects`)

Two argument effects describe a read through a pointer whose extent its type does not give:

| Argument effect | Reads, through the pointer argument |
| --- | --- |
| `(cstr T)` | a NUL-terminated string of `T`, a one-byte character type (`char`, `signed_char`, `unsigned_char`): the bytes up to and including its first zero byte. |
| `(counted T K)` | `n` elements of `T`, where `n` is the value of argument `K` (the zero-based index of an integer `value` argument of the same call). |

```text
(call-effects "strlen" (returns unsigned_long) (nothrow) (noescape) (closed) (args (cstr char)))
(call-effects "memcmp" (returns int) (nothrow) (noescape) (closed)
  (args (counted unsigned_char 2) (counted unsigned_char 2) (value unsigned_long)))
```

These are trusted, not verified, like every summary, and they are trusted with a bound: the callee stops at a terminator, or reads
its count, within the object the pointer names. The checker does not verify that bound, just as it does not verify a call's other
preconditions. What it checks is every byte the read may touch:

- A local place (a slot, or the range of a loan) is read as the rest of that object from the pointer, since the position of
  the terminator is unknown. Every byte of that rest must be initialized. A byte that is not is a refusal (exit 3,
  `may read bytes not known to be initialized`), not an `uninitialized` error: the callee may stop before reaching it, so the
  program may be correct. Storage that has ended is still reported as `use-after-scope`. The rest is conflict-checked as any
  read of that range, so an active exclusive loan of it is `loan-conflict`.
- A `counted` argument with a constant count reads exactly `n * sizeof(T)` bytes from the pointer, and is checked as any read
  of that width: its bounds and initialization are exact, and a count past the object is refused.
- External memory (a global, a string literal, a pointer parameter of a function checked without a summary) is accepted as
  `read` is: the checker tracks none of it, and `noescape` keeps the argument pointers out of it.
- A pointer of unknown provenance, a null pointer, a pointer into a dynamically indexed array (a ranged view), and a pointer that
  may be external or local are refused.
- Several local places are each read. Reads may overlap one another, as for `read`; a mutation may not overlap them.

A `(cstr ...)` or `(counted ...)` contract is trusted at calls only. A module's own definition of the function is refused against
it, since the body is not known to stop at a terminator; file summaries still apply only to functions the module does not define.
The forms are validated, with the same rules, by the borrowck, the emitter (`scripts/pathb-qbe-emit.rb`) and its oracle.

The whole rest of the object is the price of an unknown extent. A zero-terminated buffer that is only written up to its terminator,
such as `char buf[64]` filled as far as a short string, is refused until every byte of the rest is written. A root with padding
inside its rest is refused for the same reason, because padding is never initialized. The checker does not guess where a string
ends, so it takes the whole rest; a constant `counted` count avoids that cost.

`pathb-string.effects` also describes the nine libstdc++ helpers that throw a `std::` exception from a `const char*`
(`_ZSt20__throw_out_of_rangePKc`, `_ZSt20__throw_domain_errorPKc`, and so on). They are `may-throw` and `noescape`. The
summary's `closed` is trusted for the state of the C++ runtime that they touch (their exception and its heap copy of the string).
Their argument is read as a string, and the exception keeps only a copy of it. This trust is the same as the trust in the
`__cxa_*` calls the checker already recognizes, not a new kind.

`pathb-string.effects` also describes `strncmp` and `memchr` (counted reads: every byte of the count must be initialized,
though the callee may stop early), the searches `strchr`, `strrchr` and `strstr` (whose result is `(unknown)`, below),
`atoi`, `atol`, `getenv` (an external result), and the system calls that read a path (`access`, `unlink`, `mkdir`,
`open`), `read` and `write`. Byte copies and fills (`memcpy`, `memmove`, `memset`) are counted writes, below.

Not covered: `strcpy`, `strcat` and other writes whose extent is not an argument, and a string read from a
pointer the checker cannot name (a value returned by an uncontracted call). Those remain refused.

#### Spans (`(span T)`)

A loop over a pointer and a length, `for (i < n) h ^= s[i]`, or one that walks to a terminator, reads some prefix of the
rest of the object the pointer names, and the checker tracks no scalar, so it cannot prove `i < n`. `(span T)` states what
is true without that bound: the callee reads elements of scalar type `T` anywhere from the pointer to the end of the object
the pointer names, reads only, and keeps nothing.

```text
(call-effects "hash_bytes" (returns unsigned_int) (nothrow) (noescape) (closed) (args (span char) (value unsigned_long)))
```

- *At a call*, a `span` argument is a `cstr` argument without a terminator: a local place is read as the rest of its object
  or loan from the pointer, every byte of which must be initialized (else the call is refused, `string or counted argument
  may read bytes not known to be initialized`, as for a string), and the rest is conflict-checked as any read. Unlike `cstr`,
  a string window (`counted-write-str`) does not bound it: the callee is not known to stop at a terminator. External and owned
  memory are accepted as for `read`. The callee's own moved pointer (`memcmp(s + i, ...)`, `strlen(s + 1)`) may be passed on to
  a `cstr`, `counted` or `span` argument, which only reads: it points into the rest that the callee's caller checked, so it is
  read as the body's own reads through the view are (the span's loan must be live; no byte is checked again). To an argument
  that writes (`memset(s + i, ...)`), and for a ranged view of anything else, it is refused (`string or counted argument of
  unknown extent`; `members/span_pass_on_*.cpp`). The count does not enter the call: a count too large for a
  buffer is not reported, and neither is a buffer whose tail is uninitialized: the first is the callee's own bound, the second
  a refusal.
- *In a body* checked against `(span T)`, the argument is the usual `read` region (a shared loan that lasts the call) and its
  pointer may also be moved, by a dynamic index or by any offset (`s[i]`, `s + 1`, `*s++` in a loop). The moved pointer is a
  ranged view of the region: a read through it is allowed, with no bound and no initialization check, since the caller
  checked the whole rest; a write through it is `write-through-shared-loan` or a refusal; a returned view matches no source
  (`contract-return-mismatch`); and the view is the argument's own pointer, so it cannot reach another object. Stores of the
  pointer into argument memory remain `contract-escape`, as for a `read` argument.
- *Inference* tries `span` for a scalar pointer argument when its `read` candidate is refused for pointer arithmetic on that
  argument (the `pointer arithmetic requires a local array object` and `local access is outside its storage range` refusals
  name the argument's region). The summary is then verified like any other. A function that writes through such a pointer,
  or returns it moved, gets no summary.

The parameter is trusted for the one fact the checker cannot verify, the one every pointer parameter relies on: the callee's
reads stay inside the object the caller's pointer points into. Fixtures: `tests/pathb-borrow/members/span_*.cpp`. The
checker, the QBE emitter and its oracle parse the form alike (`pathb-qbe-emit.rb`, `tests/mruby/oracle/pathb-qbe-emit.rb`).

### System functions

With `NFCXX_PATHB_BORROW=1` the C++ frontend marks a function declared in a system header (libstdc++, libc) with a
`(system)` head. Such a function with a declared contract, the module's or an `--effects` file's, is trusted to
keep it, as a callee without a body is: its body is not checked against the contract, no summary is inferred for
it, and with `--emitted-only` the walk of emitted code does not enter it, so what only its body reaches is not
checked either. A `(system)` function without a declared contract is inferred and checked as any other, and
without `--emitted-only` every function is checked. First-party code never carries the head, so a contract never
exempts its body (`tests/pathb-borrow/emitted/system_*.ir`).

The point is libstdc++. Its bodies keep a pointer to the object's own inline buffer, walk external pointers and read
pointers back from memory, which the checker does not model, so no summary can be verified for `std::string`'s
constructors. What a program relies on is their contracts. `scripts/pathb-string.effects` states them for
`std::string` (`__cxx11::basic_string<char>`): its constructors (and `operator+`, `substr` and `to_string`, which
build their result through a leading pointer) initialize the whole object, the destructor and the mutators take it
exclusively, the observers read it, `operator[]`, `c_str` and `data` return memory the object owns (an owned source),
and `operator=`, `+=` and `append` return the object itself. A `std::string` program is then checked in full, and
a `c_str()` pointer used after its string ends is `inactive-loan` (`tests/borrowck/cases/std_string*.cpp`). The
trust is the contract's: a wrong contract of a system function is not detected.

A class template's member has a symbol per `T`, so an `--effects` file may also hold templates:

```text
(system-effects "_ZNKSt6vectorI" "EixEm" (returns (owned 0 shared)) (nothrow) (args read value))
```

is the contract of every `(system)` function of the module whose name starts with the prefix and has the infix
after it, with one mode per parameter and the function's own types: its result, a value parameter's type, a pointer
parameter's pointee. An instance is a declared contract, trusted as any in the file is. A pointer argument after the
first may be a copy the function keeps (a pushed element), so it must point to a scalar that is not a pointer, or be
`external`; otherwise the function gets no contract from the template. `scripts/pathb-containers.effects` describes
`std::vector<T>` (constructors, destructor, `size`, `empty`, `capacity`, `clear`, `reserve`, `resize`, `pop_back`,
`push_back` of a scalar, and `operator[]`, `at`, `front`, `back` and `data`, which return memory the vector owns) and
`std::unique_ptr<T>` (its constructor from a `new` result, which must be external, its destructor, and `get`,
`operator->` and `operator*`, which return external memory: a use of the object after its `unique_ptr` ends is not
detected). An element pointer used after a `push_back`, which may move the elements, is `loan-conflict`
(`tests/borrowck/cases/vector_*.cpp`). An `external` argument may name a struct pointee: its bytes are not tracked.
Vector iterators and a range-based `for` over a vector are described under "Iterators" below.

Three template modes say more about an argument after the first:

| Mode | Instance | Meaning |
| --- | --- | --- |
| `peek` | `read`, of any pointee | The function reads the argument and keeps nothing of it: a looked-up key. |
| `copy` | `read` | The function keeps a copy of the argument's value: an inserted key, a copied container. |
| `move` | `write` | The same, leaving the argument valid but unspecified: a moved-from key or container. |

A `copy` or `move` argument is described only when the kept value holds no local address: a scalar that is not a
pointer, a `std::string` (its copy owns its characters), an object of the class itself (the first argument's type),
whose contents get in only through these contracts and through its owned pointers, neither of which lets a local's
address in, or a struct whose `(borrow-layout ...)` fields are all such values (a map's key-value pair). Any other
pointee (a pointer key, a struct that holds one) gets no contract from the template, and its call
is refused (`tests/pathb-borrow/system/template_{peek,copy_self,copy_pointer}.ir`).

`scripts/pathb-stdlib.effects` uses them for `std::map`, `std::set`, `std::unordered_map` and `std::unordered_set`:
constructors (default, copy, move), destructor, assignment, `size`, `empty`, `clear`, and `count`, `contains` and
`erase` of a key (peek); `operator[]` (its key is a copy or a move) and `at` return the mapped value, a node the
container owns (an owned source). A mapped-value pointer used after `clear` is `loan-conflict`, and after the map's
scope `inactive-loan` (`tests/borrowck/cases/map_*.cpp`). The trust has two more parts than the vector's: the
comparator, hasher and element members that these bodies run are not checked from here (libstdc++'s own on scalars and
strings touch only the elements and the key; a user comparator that keeps a pointer to its key is outside the
contract), and the tree's root node points back to the header inside the map object, which libstdc++ keeps right on a
move. `find`, `lower_bound`, `begin`, `end`, `insert` and `emplace` return an iterator (or a pair holding one) by value;
they are described under "Associative container iterators" below. The file also states `std::_Rb_tree_header`'s constructors and `_M_reset`,
`char_traits<char>::length` and `compare` (std:: and `__gnu_cxx::`, as `strlen` and `memcmp`), and the exception
classes of `<stdexcept>` (`runtime_error`, `logic_error` and their derived classes): a constructor from a `const char*`
(cstr) or a `std::string` (read) initializes the object and keeps a copy of the characters, and the destructors (D1, and
D2, which a derived class's destructor calls) release it. These live in `libstdc++.so`, so they are plain
`call-effects`.

An `--effects` file may hold several contracts of one function: the first one the module can state is used. Each
exception constructor and destructor has two. The first takes the object as `init` (or `write`) of the class, which
needs the class's layout; the frontend writes it only in a module that uses the class's members (one that derives a
class from it, say). The second takes it as `external`, which a module without the layout can state: it accepts only
memory no local reaches, which includes the exception object of a `throw` (`__cxa_allocate_exception`'s result, the
runtime's storage, into which a store of a local address is refused). A local `std::runtime_error` is then refused in
such a module (`tests/pathb-borrow/system/fallback_*.ir`).

More of `std::string` (`scripts/pathb-string.effects`, `tests/pathb-borrow/strings/`): the positional `compare` overloads,
`find_first_of`, `find_last_of`, `find_first_not_of` and `find_last_not_of` (a `const char*`, a `char` or a string),
`rfind(string)`, `back`, `front` and `at` (an owned pointer, exclusive for a non-const string), `insert`, `erase`,
`replace`, `assign` and `append(str, pos, n)` (they write the string and return it), `swap` (both strings are written),
`pop_back`, `shrink_to_fit`, `capacity`, `max_size`, `copy` (a counted write), `to_string` of a `double` or `float`, and
`std::stoi`, `stol`, `stoul`, `stoll`, `stoull`, `stod` and `stof`. These read the string and may throw (`invalid_argument`,
`out_of_range`) and set `errno`, which holds no local address. Their index out-parameter (`std::stoi(s, &pos)`) is
`external` only, since it may be null: a local `pos` is refused (`external-only call argument may name local storage`).
A pointer from `c_str`, `data`, `back` or `operator[]` used after an `insert`, `erase` or `swap` of the string is
`loan-conflict`. Refused: the `std::string_view` comparisons and searches, `begin`/`end`
and the reverse iterators, iterator overloads of `insert` and `erase`, and the (`const char*`, `n`) overloads of `insert`
and `replace`.

`std::initializer_list<T>` (`scripts/pathb-containers.effects`): `size` reads the list, `begin` and `end` return the pointer that
the list holds (`(loaded 0 0)`, as `string_view::data`). It names the backing array, not the list, so a copy of the list gives the
same pointer. The front end ends the array with the list that is declared from it (`auto l = {n, 2};`), and else with the full
expression: after `l = {n, 2};` a read of the elements is `inactive-loan`. The array behind a list that a function receives by
value is the caller's, so the function may return a pointer into it (`initlist_param_return_ok.cpp`); its summary says that the
result is what the argument holds, and a caller that passes `{n, 2}` and reads the result in a later statement gets
`inactive-loan`. The function may read the elements: a call that passes a list reads the array through it (as a `byval-deep`
argument), so passing one whose array ended is an error too.

`std::function<R(Args...)>`: the constructor from a callable (a lambda, a function pointer) and the assignment from one
have no contract, so building a `std::function` from a lambda is refused at the call. The reason is the callable's
capture: a lambda capturing a local by reference holds its address, and the object keeps it, so describing the
constructor would let a local address into memory the checker does not track (`functions/capture_refused.cpp`). With that
refused, a `std::function` that checked code reaches is empty, a copy of one, or a parameter, whose callable the caller
built and which holds no local of the callee's frame. The contracts rely on exactly that: the default, copy and move
constructors, the destructor and assignment from another `std::function` (`copy` and `move` modes, the class itself),
`operator bool`, and `operator()` (read) with arguments that are nonpointer scalars (value mode) or pointers and references
to external memory only (`external` mode). `operator()` runs the callable, so it is `may-throw` (`bad_function_call`, or what
the callable throws) and may touch external memory, which holds no local address (the escape rule); it can reach no local of
the frame, since none was ever captured. A reference argument is the part to argue: the callable is code the frame did not
build and may keep the address it is given (in its own captured state or a global). That is harmless for memory that is not a
local of this frame, which is why the call is accepted for a `const std::vector<T>&` (or any reference or pointer) that is
itself a parameter, a global or a literal, the same condition `(external T)` puts on any external callee. A local of the
frame is refused (`external-only call argument may name local storage`, `fstreams/function_local_ref_refused.cpp`), and so
is a pointer argument whose address cannot be shown external (`functions/pointer_arg_refused.cpp`). The checker then also
refuses a first-party caller that hands a local to a function whose summary takes the argument `external`. An aggregate result
(a `std::string`, a `std::vector`, a struct) comes back through a leading result buffer, the call's first argument, which
the template mode `result` states (an `init` argument that is not the object): its bytes are initialized with no pointer
provenance, since the callable can reach nothing of this frame (`fstreams/function_aggregate_ok.cpp`). The result buffer of a
local (`std::string low = reg(), odd = reg();`) reaches the call as a plain first pointer, not an `sret` parameter, and
`read external` would also fit its shape (the buffer as the object): a template without `result` therefore does not apply
when the first argument's struct is not of the template's class (the prefix without `_ZN`/`_ZNK`) and the second's is, so
only the `result` templates describe the call and the local counts as initialized (`functions/function_aggregate_local_ok.cpp`;
before, `uninitialized: low` at every such declaration). A pointer result is still refused. The trust is the one stated: no checked code hands a `std::function` that holds a local's address to a callee that may keep it. A closure that captures by reference *is* now accepted in a local that stays in its frame ("Loan-carrying closures" below), which is why the contracts that touch such an object say what they do with the addresses it holds.

`std::pair` and `std::tuple` of scalars (the fields, `std::make_pair`, `std::get`) need no contract. The strict
check refuses `std::optional`'s reads, as its engaged flag is not tracked (`functions/optional_refused.cpp`); the build gate has
contracts for it ("Spans, optionals and erased iterators"). `std::string_view` is described under "`std::string_view`" below.

A call argument that names the module's constant data directly (`(data "NAME" (const TYPE) ...)`, a string literal)
is read without an access to external memory, so a body that passes a literal to a `cstr` argument still has a
closed summary. Constant data holds no state a summary would have to describe
(`tests/pathb-borrow/summaries/rodata_closed.ir`). A writable global stays external memory.

### Counted writes

Three argument effects describe bytes written through a pointer whose extent is the value of another argument:

| Argument effect | Writes, through the pointer argument, without reading the old bytes |
| --- | --- |
| `(counted-init T K)` | exactly `n` elements of `T`, `n` being the value of argument `K` (`memcpy`, `memmove`, `memset`). |
| `(counted-write T K)` | at most `n` elements, a prefix the checker does not know (`read`). |
| `(counted-write-str T K)` | a NUL-terminated string that ends within the first `n` elements, when `n > 0` (`snprintf`); see "String windows" below. |

`T` is a one-byte character type and `K` an integer `value` argument, as for `counted`. Any of the three counted
forms may name two count arguments, `(counted T K M)`: the count is their product (`fread` writes at most `size * n`
bytes, `fwrite` reads exactly that many). It is constant when both arguments are; otherwise it is dynamic. The extent is the one a `counted`
read has: a constant count covers `n * sizeof(T)` bytes, which must lie within the object (a count past it is refused,
`counted_init_overrun_refused.ir`), and a dynamic count covers the rest of the object or loan from the pointer. Every byte
of the extent must allow a write: it must be live (`use-after-scope`), no active loan may overlap it (`loan-conflict`),
and a shared loan grants none (`write-through-shared-loan`). Then:

- A `counted-init` with a constant count initializes every byte of its width, padding included, as a store does: the
  callee writes them all.
- Any other counted write (a dynamic count, or a `counted-write`) is a weak update, as a store through a dynamic index
  is: it initializes none of the bytes, since the checker cannot tell which ones the callee reached. Bytes already
  initialized stay so. A read of one that was not is an `uninitialized` error (`counted_init_dynamic_weak.ir`,
  `counted_write_uninit_error.ir`): write the buffer first (`char buf[64] = {}`), or use a constant count.
- Either way the pointer values held in the extent become unknown: copied pointers keep no provenance.
- A write over a drop obligation other than a C++ object is refused (`counted write into drop-obligated storage`,
  `counted_init_drop_refused.ir`): it would replace or tear a value that is released later. A C++ object's bytes take
  it as they take a store (EDG zeroes a value-initialized member with `memset` before its constructor runs), and a
  write to a destroyed object is refused, as a store is. The checker does not keep a live object's invariants from raw
  byte writes (`memset` over a `std::string` member), as it does not from a store through a cast pointer.
- A destination that is a pointer into a dynamically indexed array, of unknown provenance, null, or several places is
  refused. External and owned memory are accepted, as for `init`.

The source of a copy is a `counted` read, so `memcpy` from bytes not all initialized is an `uninitialized` error
(`counted_init_uninit_error.ir`, `tests/borrowck/cases/memcpy_uninit.cpp`), padding included. A copy whose ranges overlap
is refused as any mutating call with overlapping arguments is, `memmove`'s included. When the destination is memory the
checker does not track (external, owned, the exception object) or the caller's memory (an argument region), the call
may copy what it reads there, so every pointer value held in the bytes a read argument covers must be external:
otherwise the call is refused (`counted write into untracked memory may copy a local address`,
`counted_init_escape_refused.ir`). That keeps the escape rule, on which external loads rely. A counted write is trusted
at calls only: a module's definition is refused against it, as for `cstr` (`counted_init_defined_refused.ir`).

`memcpy`, `memmove` and `memset` return their destination. The checker does not name that pointer again: an
`(unknown)` result (the result type alone, then `(unknown)`) has unknown provenance, so it can be compared and stored in
local memory, but an access through it, a store of it into external memory and a return of it are refused
(`counted_init_result_refused.ir`). The searches use it as well: `strchr`'s result points into its argument at a
position the checker does not know. Since an unknown result names no memory, only its pointer class is checked at a call,
not its pointee (C++ declares `strchr` as returning `char*` or `const char*` by overload). A body is never checked
against an `(unknown)` result. The checker, the QBE emitter and its oracle parse these forms alike
(`tests/pathb-borrow/run.sh`).

#### String windows

`(counted-write-str char K)` is a `counted-write` (a weak update: the bytes it may have reached are not known) that also
says what a string read of the buffer may rely on. C's `snprintf` with a positive size writes at most `n - 1` characters
and then a NUL, so the first `n` bytes of the buffer hold a NUL-terminated string, and byte 0 is always written (a
character, or the NUL). The contract is trusted as every contract is, and it assumes the C library's behavior of
terminating the buffer whatever the return value: glibc does, though the standard does not promise it when the call
fails on an encoding error (a `%ls` argument). With a constant count `n > 0` and one known local place (a slot or a
loan's range; not argument memory), the checker records a *string window*: a state entry `strz:SLOT:OFF` holding `n`,
and byte `OFF` becomes initialized. Then:

- A `(cstr char)` read from exactly `OFF` is accepted without the rest of the buffer being initialized. It reads at most
  the window's `n` bytes, and the bytes of the window need not be initialized, since the string ends at the NUL inside it
  (`tests/pathb-borrow/calls/str_write_ok.ir`, `strings/snprintf_string_ok.cpp`: `char b[32]; snprintf(b, sizeof b, ...);
  return b;`). The window must still be live, and within a loan's range if the pointer comes from a loan.
- The entry is a must fact. Any write that may reach a byte of the window removes it: a store, a copy or move, a call's
  `write`, `init` or counted effect, a store through a dynamic index (which initializes nothing, so it was the case a
  byte-state marker would have missed), the end of the storage and the construction or destruction of an object over it.
  A later `snprintf` replaces it. At a join the entry survives only if both sides hold it with the same count (a
  missing entry joins as `unknown`, so the value is not exact), and a guard flag's snapshot includes it.
- A count of zero, or one that is not a constant, records no window: the call is the ordinary weak update, and a string
  read of the buffer is refused as before (`str_zero_size_refused.ir`, `str_dynamic_size_refused.ir`). A string read of the
  window after a store into it (`str_store_in_window_refused.ir`), on only one branch (`str_branch_refused.ir`) or
  after a counted write over it (`str_counted_write_over_refused.ir`) is refused. A store past the window does not
  clear it (`str_store_past_window_ok.ir`).
- A read of the other bytes of the window one by one (`b[3]`, a dynamic index) is refused as
  `read of bytes a string write may not have initialized`, not an `uninitialized` error: the string may or may not
  reach them. A byte past the window is never written, so reading it stays an error (`str_beyond_window_error.ir`).
  Byte 0 reads as initialized.

`fgets`, `getcwd`, `realpath`, `read` and `strftime` stay `counted-write` or `write`: they leave the buffer unspecified
when they fail (a null result, a zero), and the result is not a condition the success forms can test, so the string
state cannot be claimed. `strncpy` writes exactly `n` bytes, which `counted-init` already states. The form is parsed
alike by the checker, the emitter and its oracle, and takes exactly one count argument.

### Success conditions

Some calls initialize their output only when they succeed: `stat` fills its struct when it returns 0, and `fread`
writes `size * n` bytes when it reads all `n` items, the count it returns. A result source says when that is,
as SAL's `_Success_` annotation does:

| Result source | The call succeeded where |
| --- | --- |
| `(success zero)` | the integer result is 0 (`stat`, `lstat`, `fstat`) |
| `(success arg K)` | the result equals integer value argument `K` (`fread`'s `n`) |
| `(success nonzero)` | the `bool` or integer result is nonzero (inferred for out-parameters, "Out-parameters written on success") |

The init and counted-init effects of such a call hold only where it succeeded. At the call, the bytes they
initialized are put back as they were before it, the failure state, and the success state is kept aside. The call's
result register then works like a guard flag (see "C++ destructors"): the flag `succ:%R` is unknown, and its two
snapshots are the states of the success and failure paths. A test of the result, `(eq|ne T %R C)`, gives each arm its
state. `C` is the constant 0 for `(success zero)`. For `(success arg K)` it is the same constant, or the same register,
as the call's argument `K`. `fread(h, 1, 4, f) == 3` is not a success test, so the fourth byte stays unwritten
(`success/fread_wrong_count.cpp`).

`&&` and `||` lower to a register set in an arm, so a register keeps the success flags it implies where it is
nonzero (`implies:%R`) and where it is zero (`impliesz:%R`). A constant 0 is never nonzero and a nonzero constant is
never zero, so each implies anything there. A value set where a success flag is 1 implies that flag either way. A join
keeps the flags both sides imply, and a side that is never so gives way. The then arm of a test of the register gets
each flag implied where it is nonzero, and the else arm each flag implied where it is zero. After
`if (stat(d, &st) != 0 || !S_ISDIR(st.st_mode)) return ...;` the struct is filled (`success/stat_or.cpp`). `fread(h, 1, n, f) == n && h[0] == 1` is checked, while the same read after `||`
(`success/fread_or.cpp`) or with the result unused (`success/fread_unchecked.cpp`) is `uninitialized`. Any change to
the snapshots' bytes drops them, as for a guard flag's object.

A register also implies what its own value tests. In `stat(a, &x) == 0 && stat(b, &y) == 0 && ...` the second call runs
in the then arm of the first test, and the `&&` register is set there to `(eq %R2 0)`, before anything tested it: that
value is nonzero only where the second call succeeded, so the register implies its flag too (`success_implies_own`).
The result of a `(success nonzero)` call is its own test, a register handed on keeps what it implied, and `(eq R 0)`
(`!ok`) has the two sets the other way round: `if (a || b || !get(v, i)) return false;` leaves `i` written. A success
call that has not run has not succeeded, so its flag starts at 0 and a path that never reaches the call joins as one
where it failed. When a call runs again, its flag is taken out of every register's sets: what a register said of the
earlier run says nothing of this one. Tests `success/stat_and_chain*.cpp`, `out_not_or*.cpp`, `stat_loop_again.cpp`.

### Out-parameters written on success

First-party code is full of `bool f(const T &in, U *out)` and `int f(..., U *out)` that write `*out` only on the path that
returns the success value: `U u; if (f(in, &u)) use(u);`. The inferred mode of `out` used to be `write` (the callee needs an
initialized object), so every caller had to initialize `u` first. A third result source says it:

| Result source | The call succeeded where |
| --- | --- |
| `(success nonzero)` | the `bool` or integer result is nonzero |

It joins `(success zero)` and `(success arg K)`, and is parsed alike by the checker, the QBE emitter and its oracle (one
operand-less form, any other `(success ...)` shape is `success contract form`; the checker refuses it on a result that is not
an `int`, `long` or `bool`). At a call, the init effects hold only where the result is nonzero, as for `stat`.

**Caller side.** Everything is the existing flag machinery (`succ:%R`, `implies:`, `impliesz:`). The test of the result for
`(success nonzero)` is the register itself (`if (f(in, &u))`), `(ne R 0)` and `(eq R 0)` (`!f(in, &u)`). `&&` and `||`
need nothing new. So:

| Shape | Result |
| --- | --- |
| `if (f(in, &u)) use(u);` | checked |
| `if (!f(in, &u)) return; use(u);` | checked (the fallthrough is the arm where the call succeeded) |
| `if (f(in, &u) && u.a > 3) ...`, `if (!f(in, &u) \|\| u.a < 0) return; use(u);` | checked |
| `f(in, &u); use(u);` (result ignored) | `uninitialized` |
| `if (f(in, &u)) {...} else use(u);` | `uninitialized` |
| `if (f(in, &u) \|\| c) use(u);`, a read after the `if` joins | `uninitialized` |
| `bool ok = f(in, &u); if (ok) use(u);` | `uninitialized`, see below |
| `int` result with `(success zero)` read under `if (f(&u))` or `!= 0` | `uninitialized` (those arms are the failure) |

A register that a `(set ...)` reassigns is no success call's result any more: the success state of its call is dropped.

**Callee side: the inference and its verification.** `search_modes` starts every pointer argument at `read` and advances the
ones a diagnostic names. When `contract-output-uninitialized` names an `init` argument (some return leaves it unwritten), the
search first tries a success condition with the argument still `init`, before moving it to `write`: `nonzero` for a `bool`
result, `nonzero` then `zero` for an integer result (`int f(...)` that returns 1 on success, or 0 on success, as in POSIX).
Each candidate is the same verification run as any: the body's states at `return` nodes. So the unconditional `init`/`write`
form is always preferred when it verifies: a function that writes `*out` on failure too keeps plain `init`, and a caller
may ignore its result (`success/out_unconditional.cpp`). If no success condition verifies, the argument moves on to `write`
as before, and the search starts over from the unconditional form for the other arguments. A success condition on a summary
that ends with no `init` argument is dropped. Several `init` out-parameters all fall under the one condition; an argument the
body writes on every path is also conditional then, which is weaker for the caller but sound.

The verification (`check_contract_exit`, `success_exit_state`): a summary with a success condition requires an `init`
argument's bytes only at the `return` statements where the result may be a success value. The CFG has one node per `return`,
and its state is the join of the paths that reach it, so the check is path-sensitive without any new analysis:

- `return` of a constant: decided by its value. `return false`/`return 0` (nonzero kind) or `return -1`/`return 2`
  (zero kind) is a failure return and requires nothing; `return true`, `return 1`, `return 0` (zero kind) requires the
  argument written.
- `return %R` where `%R` tests a success call's result, forwards one, or was set by `&&`/`||` where such tests held
  (`return inner(in, out)`, `return inner(in, out) && out->a > 2`): the state at the return is taken in the arm where `%R` is
  nonzero (zero), exactly the state `if (%R)` would give its then arm. The flags `implies:%R`/`impliesz:%R` say which calls
  succeeded there. A register that was set only to the failure constant is never a success.
- any other value (a load of a local that `ok = true` set, `return x > 5`, a call of a function with no success condition,
  `return inner(...) || c`): it may be a success value on every path, so the argument is required there as in an unconditional
  summary, which usually makes the candidate fail: **no success summary, the old `write` summary is what remains**.
- falling off the end (`function-exit`) is required unconditionally.
- exceptions: an exceptional exit is not a return. The caller's object is as the call found it, the failure state (the
  caller's handler that reads it reports `uninitialized`: `success/out_catch_reads.cpp`).

**Soundness.** The summary says: whenever the call returns normally with a success value, every byte of every `init`
argument is initialized. The verification covers every normal exit (each `return` node, each fall off the end) and, at each,
either the result is a constant failure value (nothing is claimed) or the claim is checked in a state that is a superset of
the paths where the result is a success value: a constant success value gives the node's whole state; a register's value is
only used to *narrow* the state through the same implications the checker already trusts for `if` arms (`implies:`,
`success_test`); anything else is not narrowed. A path that returns a failure value but did write is harmless: the caller's
failure state puts the bytes back as unwritten, which is never more initialized than the truth. At the call, the init effects
are reverted on the failure state exactly as for `stat`, so `f(in, &u); use(u);` and a failure arm still report. The caller
trusts the success flag only where it tests the call's own register: the register itself or a comparison of it against 0; a
comparison with another value or a copy of the result into a local gives it nothing.

**Left refused (reported as `uninitialized`, never accepted).**

- `bool ok = f(in, &u); if (ok) use(u);`: the success flag is followed through registers only. A local `ok` holds the result
  across statements, and the flag of the call would have to be tied to the local slot on every path that reaches the test (a
  loop, a store between the call and the test, a second store). Tracking it would need its own soundness argument about the
  slot's single definition and the snapshots; not implemented. The flag is also not followed through `iconv` (`f() == true`).
- `(success nonzero)` can also be written in a declared contract (and a defined function with one is verified as above);
  inference is only the way first-party code gets it.
- a function that returns a computed value whose truth implies the write (`return n > 0` after `if (n > 0) *out = ...`):
  the checker does not track the scalar, so the candidate fails.
- the success flag is per call, not per argument: a function that writes one out-parameter always and another on success
  gets both as conditional.

The shipped first-party sources: `lib/ast/nfcast_core.cpp`'s `string_to_number` (`std::int64_t i;` for `str_to_int`, whose
inferred summary is now `(returns bool (success nonzero)) ... (init long)`) and `raw_equal` (`std::int64_t k;` for
`float_to_integer`, which returns `nfcr_f2i(d, out) != 0` where `nfcr_f2i` is `(returns int (success nonzero))`) no longer
need their `= 0` initializers, and are reverted. `Builder::free_index`'s `FreeVar f{...}` is not an out-parameter case (an
implicit constructor leaves scalar members unset, a partial initialization the checker does not model), and stays.

### C++ output streams (`scripts/pathb-stdio.effects`)

`std::ostringstream` is an object the caller owns: its constructor initializes it, its destructor takes it exclusively,
and `str()` reads it into a new string through the caller's buffer. An inserter (`operator<<` of a `std::string`, a C
string, a `char` or a number) writes the stream it is given and returns it (`(from-arg 0 0 exclusive)`), so a chain
`os << a << b` writes one object under one loan; it keeps no pointer to its argument, whose bytes it copies into the
stream's buffer. A C string is read to its terminator (`cstr`) and a number is a value, so an uninitialized one is
reported at the call (`tests/pathb-borrow/streams/`).

Both classes have a virtual base, `std::basic_ios`. The front end gives such a class from a system header an opaque
layout (see "Semantic struct layouts"), so its contracts can name it, and the inserters' `std::ostream` argument is a
borrow at offset 0 of the `ostringstream`'s untyped bytes. The complete-object constructor and destructor that
lowering adds for a class with a virtual base carry the primary routine's `(system)` head, so their contracts are
trusted and the walk of emitted code does not enter the `basic_ios` and `basic_streambuf` bodies behind them, which keep
a pointer to the object's own buffer. The base-object versions (`C2`, `D2`) take a VTT argument and have no contract.

### C++ input and file streams (`scripts/pathb-stdio.effects`)

`std::ifstream`, `std::ofstream`, `std::fstream` and `std::istringstream` (char) follow the `std::ostringstream` model:
an object the caller owns, with an opaque layout, its complete-object constructors initializing it (`init`), its
destructor taking it (`write`). The constructors from a path (`const char*` as a `cstr`, or `const std::string&` read,
plus the open mode, a value) copy the path, so the stream keeps nothing of the argument; `open`, `close` and `is_open`
are contracted likewise. The operations are those of the bases at the object's start: `std::istream` (`read` and
`getline(char*, n)` write a counted buffer, a weak update, so zero the buffer first; `gcount`, `get`, `peek`, `ignore`,
`seekg`, `tellg`, and the extractions `>>` into a number, a `char` or a `std::string`, which are `write` arguments and so
must be initialized: `int n = 0; in >> n;`, as `waitpid`'s status must, because the number is stored only when the stream
is good) and `std::ostream` (`write` reads its buffer as a counted read, `flush`, `put`, `seekp`, `tellp`, and the
inserters of the preceding section). `std::getline(istream&, string&)` (with or without a delimiter) rewrites the string
(`write`), so a `c_str()` pointer taken earlier is `loan-conflict` (`fstreams/getline_conflict.cpp`). `tellg` and `tellp`
return a `std::fpos` through a result buffer, which `seekg` and `seekp` take by value. `std::cout`, `std::cerr` and
`std::clog` are external memory and take the same operators. `rdbuf()` of an `ifstream` is an exclusive borrow of the
stream (the filebuf is a member), and `operator<<(streambuf*)` of a filebuf copies from it (`fstreams/rdbuf_ok.cpp`).

The state queries (`good`, `fail`, `eof`, `bad`, `rdstate`, `operator bool`, `operator!`, `clear`, `setstate`) are
members of `std::basic_ios`, the virtual base, which the front end reaches through the object's vtable: it loads the
vtable pointer from the object's first byte, loads the base's offset from it, and adds that to the object's address. The
checker models exactly that sequence: the vtable pointer a class with an opaque record holds at offset 0 is a pointer
into external memory (constant data the library owns), and a dynamic index applied to the start of a local object with an
opaque record, which could otherwise only be a ranged view of an array, is the virtual base, modeled at the object's first
byte (`virtual_base_projection`). The approximation is sound for an opaque record: its bytes are untyped, the class's
constructor contract initializes them all together, and every access goes through a contract, so which of them a base names
changes no diagnostic; a typed call over a base of an opaque record also leaves its other bytes as they were instead of
making the padding of the base's type uninitialized (an opaque record has none). The `fstream`'s `std::ostream` base,
after its `std::istream` at offset 0, is a borrow at its own offset as before.

An iostream manipulator passed to `operator<<(ostream& (*)(ostream&))` (`std::endl`, `std::flush`) is the contract form
`(manipulator void)`, new in the three parsers (the checker, the QBE emitter and its oracle, as `(transient void)` is):
the argument must be the address of a library function, written as a function symbol right in the call (a `(system)`
function of the module). `std::endl` and `std::flush` themselves have contracts. A manipulator of the program's own, or a
pointer to one loaded from a variable, could keep the stream's address, which `noescape` cannot state, so such a call is
refused (`fstreams/manipulator_own_refused.cpp`, `manipulator_pointer_refused.cpp`).

Still refused: `std::stringstream` and its string buffer, `stringbuf` and `std::cin` reads other than the operators above,
`std::ws`, a state query (`good`, `operator bool`, `fail`) on a stream received as a `std::istream&` or `std::ostream&`
parameter (the virtual base is found through the vtable of an object the checker does not name; `read`, `seekg`, `gcount` and
`write` on such a parameter are accepted, since the base is at offset 0), wide streams, `std::getline(istream&, string&)` into a string that a
view or iterator borrows (a mutator conflict), and stream callbacks (`register_callback`, `imbue`, `rdbuf(streambuf*)`).

### `std::string_view` (`scripts/pathb-string.effects`)

A `std::string_view` is a 16-byte value, `_M_len` at 0 and `_M_str` at 8, and it keeps a pointer into the characters
it was made from, so it is modeled as an iterator is. The conversion from a `std::string` stores the string's owned buffer
pointer in the result under a shared loan of the string (`(into 0 8 (owned 1 shared))`), so a view used after the
string ends is `inactive-loan` and after the string is appended to or otherwise mutated `loan-conflict`
(`fstreams/string_view_dangle.cpp`, `string_view_stale.cpp`). The constructor from a pointer and a length stores its pointer
argument under the loan of the place it names (`(into 0 8 (from-arg 1 0 shared))`). `size`, `length` and `empty` read the
view; `data` and `operator[]` return a pointer loaded from the view, the string's own, so using it needs the loan live
(`(loaded 0 8)`); `remove_prefix` and `remove_suffix` move the pointer within the same buffer (`advance`); `substr` builds a view
of the same buffer; and `std::string`'s constructor from a view reads it through the held pointer (`(uses 1 8)`), so a view
of an ended string is reported there. A first-party function taking a view by value is checked and summarized as any
function; one that reads characters through its own view parameter is still refused (`unknown pointer provenance`: a
by-value parameter's pointer has no named place, as an iterator parameter's). Not described: the comparisons, `find` and the
other searches, `begin`/`end`, the conversion to a `std::string` other than the constructor, and wide views.

### Variadic calls (`scripts/pathb-stdio.effects`)

A variadic callee has a closed summary whose last argument is `(variadic)`, and whose fixed arguments are
described as usual:

```text
(call-effects "printf" (returns int) (nothrow) (noescape) (closed)
  (args (external char) (variadic)))
```

The call carries `(variadic N)` after its callee, N being its named arguments. N must equal the contract's
fixed count (a mismatch is malformed IR), and a variadic contract needs the marker. `(external TYPE)` is a pointer
the callee reads through whose extent the contract does not state, here printf's format. Only external memory
qualifies: the pointer's origin must be exactly external (a literal, a global address, a parameter), or the exception
object of a throw (the runtime's storage), so a local buffer, a pointer of unknown provenance, or one into an ended
scope is refused. Its `TYPE` must be a scalar.

Each tail argument (after the named ones) is checked by its IR type, which the frontend writes on the operand: a
constant's `const` type, a register's `let` type, or a symbol's address, which is a pointer. The rule:

- A **pointer** (a symbol address, a `null`, or a typed pointer operand) must name only external memory. A local
  place, a local through an ended scope, or unknown provenance is refused.
- A **scalar** (a value of a primitive ABI class) must carry no provenance. It is then a value, as in a `value`
  contract.
- Anything else (an aggregate, an `sret`/`byval` form, a register of no single type) is refused.

Why this is sound for printf. printf touches memory only through its format (read to the NUL), through a `%s`/`%ls`
tail (read), and through a `%n` tail (write). It never dereferences a `%d`, `%p` or `%f` argument. The checker
cannot see which conversion the format selects, so every pointer tail must be external, and the format must be
external. An external pointer names no checked local: a store of a local's address into external memory is
refused (the escape rule), and an integer cannot be made from a local's address in checked code (a pointer-to-
integer conversion is refused). So no tail, whatever the conversion, reaches a local place that the call's
arguments do not name. The fixtures `tests/pathb-borrow/variadic/*.cpp` cover each rule: a literal, scalars, and
external globals are accepted (`scalars.cpp`); a local `%s` tail, a local `%n` tail, a local format, a pointer
into an ended scope, and a pointer-to-integer conversion are refused; an uninitialized scalar tail is an error.

The summary is `closed` as the checker reads it: no access to local storage except through the arguments. The
literal reading is not met, since stdout's buffer is a hidden global that printf writes. That access reaches no
local for the reason above, and a function with a verified summary that calls printf still reports the external
access as `contract-not-closed`, so no closed summary is inferred for such a function.

Trust assumption: a scalar tail is taken to hold no pointer. The checker does not model type punning through
memory ("Typed loads, stores, and value transfers"), so an integer that a program reads from memory holding a
local's address would escape the rule. A format that reads a scalar as a pointer is a type confusion, which the
rule shares with every `value` contract.

The driver's gate loads `pathb-stdio.effects`. The scalar-tail assumption is the boundary every `value` contract
already has, not a new kind of trust: reaching a local through a scalar takes both a pointer punned to an integer in
memory and a format that disagrees with its argument, undefined behaviour that `-Wformat` reports for a literal format.
Every other unsoundness is still refused: a local `%s` or `%n` tail, a local format. The file describes `printf`,
`fprintf` (the stream is `(external void)`: `stderr` and `stdout` are loaded from globals, so they are external, see
"Closed call-effect contracts"), `snprintf` (a `counted-write-str` of its buffer, see "String windows"; a buffer zeroed
first stays initialized, `variadic/fprintf_stderr.cpp`, a byte past the count that was not is an `uninitialized` read,
`variadic/snprintf_uninit.cpp`, a count past the buffer is refused, `variadic/snprintf_overrun.cpp`, and the first byte
reads as initialized, `variadic/snprintf_first_byte_ok.cpp`), `puts`,
`fputs`, `putchar`, `fputc`, `fflush`, `perror`, `fopen` (an external result) and `fclose`. A use of a stream after
`fclose` is not reported, as a use after `free` is not. A pointer loaded from a global is external, so it is accepted as
a tail (`variadic/loaded_pointer.cpp`).

Still refused: a defined variadic function (an `(ellipsis)` parameter), since its body reads a `va_list` the
checker does not describe; `vsnprintf` and the other `va_list` functions; a
format held in a local buffer (the NUL-terminated extent needs the unsized-pointer contract, which is future
work); a variadic callee reached through a pointer; and a variadic contract that returns an alias. A defined
function is never checked against a variadic summary. An `external` argument of a defined function is external
memory in its body: any access through it is `contract-not-closed`, so an inferred `external` argument is one the
body only passes on, and a call to such a summary reads nothing through it. `TYPE` may be `void` (nothing is read),
and a null pointer qualifies (see "Heap allocation").

### Library contracts for libc and SQLite

`scripts/pathb-libc.effects` and `scripts/pathb-sqlite.effects` describe the calls first-party code makes that take a
pointer to write through, or return library memory. Three contract forms were added for them (the checker, the QBE
emitter and its oracle parse them alike):

- `(init-opt T)` is an `init` argument that may also be a null pointer, which is then no place and written by no one
  (`strtoul`'s end pointer, `sqlite3_prepare_v2`'s tail, `sqlite3_exec`'s error message). Any other `init` argument
  refuses a null pointer.
- `(into K OFF (external))` says the pointer the callee leaves at byte OFF of argument K points to memory no local
  storage reaches (`sqlite3_open_v2`'s connection, `sqlite3_prepare_v2`'s statement). The caller's variable then holds
  external memory, which `(external void)` arguments accept. Trusted at calls only: a module's definition is refused.
- `(transient void)` is an argument that must be the constant `SQLITE_TRANSIENT` (the pointer `-1`). `SQLITE_STATIC`
  (null) or a function would make a statement keep the caller's bound pointer, which `noescape` cannot state, so
  such a call is refused (`libc2/sqlite_static_refused.cpp`).

An `into` effect with a `from-arg` source may also name a `cstr` argument and a destination that is itself a pointer
(`(init-opt (ptr char))`): `strtol`, `strtoul`, `strtoll`, `strtoull` (and glibc's `__isoc23_` names) and `strtod`,
`strtof` read a NUL-terminated string and store a pointer into it through the end pointer, so the end pointer borrows
the string as a returned alias does. A use of it after the string's scope ends is `use-after-scope`
(`libc2/strtol_end_dangle.cpp`), after the string is changed `loan-conflict` (`libc2/strtol_end_string.cpp`), and
`*end` of a live one is checked (`strtol_ok.cpp`). A null end pointer is accepted (`strtol_ok.cpp`).

| Function | Contract |
| --- | --- |
| `waitpid` | the status is a `write int`: it must already be initialized (`int st = 0`), since the call writes it only for a reported child, which no `(success ...)` form states exactly (`libc2/waitpid_uninit.cpp`). A null status is refused. |
| `mmap`, `munmap` | the result and the unmapped address are external memory; an address hint is null or external. A local buffer to `munmap` is refused (`libc2/mmap_local.cpp`). |
| `fgets` | `counted-write` of the buffer (a weak update: zero it first) and an `(unknown)` result: the buffer or null, which can be tested but not dereferenced. A count past the buffer is refused (`libc2/fgets_overrun.cpp`). |
| `realpath` | the buffer is a `write (array 4096 char)` (`PATH_MAX`): a smaller one is refused, an uninitialized one is an error (`libc2/realpath_small.cpp`, `realpath_uninit.cpp`). The result is `(unknown)`; a null buffer (a `malloc`'d result) is refused. |
| `sqlite3_*` | a connection or statement is an external `void` pointer. `open_v2` and `prepare_v2` write theirs through `into ... (external)`; `prepare_v2`'s tail points into the SQL text. `bind_text`, `bind_blob`, `bind_blob64` read their byte count (`counted`) and need `SQLITE_TRANSIENT`; a length of -1 is not described. `errmsg` and `column_*` return external memory, whose lifetime (until the next call on the statement) is not tracked, as a use after `free` is not. `exec`'s callback and context are external or null. |

`scripts/pathb-libc.effects` also holds the sleep, path and process calls (`tests/pathb-borrow/fstreams/libc_*.cpp`):
`nanosleep` (its remainder is null or external memory only, since it is stored only when the sleep is interrupted: a local
`rem` is refused), `usleep`, `sleep`, `chdir`, `rmdir`, `rename` (paths are `cstr`), `lseek`, `dup`, `fork`, `_exit`,
`setenv` and `unsetenv` (the name and value are copied, nothing is kept), `getcwd` (a `counted-write` of the buffer, an
`(unknown)` result: the buffer or null, to be tested and not dereferenced) and `pipe` (`(success zero)`: both descriptors
are initialized only on the zero result, `fds[0]` read without the test is `uninitialized`). With `getenv`, `access`, `mkdir`,
`unlink`, `open`, `close`, `read`, `write`, `dup2`, `kill`, `getpid` and `clock_gettime` (already described), the process and
file-descriptor calls of first-party code are covered. Left refused, and why: `execvp` (its `argv` is an array of pointers
read to a null element, an extent no form states, and its strings are read through them); `qsort` and `bsearch` (the
comparison callback is code the contract cannot see, called with pointers into the array, which it may keep in a global:
a local array's address would escape); `setenv`'s relatives `putenv` (it keeps the pointer it is given) and `popen`/`system`
(they run arbitrary programs, whose effects on this process's files the checker does not model, though they touch no local).

Still refused: `waitpid` with a null status, `realpath` with a null buffer, `sqlite3_bind_text` with `SQLITE_STATIC`, and
any caller whose other calls have no contract. `lib/sqlcache/sqlcache.cpp` is still refused as a whole,
by `return with unknown pointer provenance` in its libstdc++ instantiations, not by a SQLite call.

First-party code: a `data()` call on a local non-const `std::vector` or `std::string` is an exclusive loan, so
`fwrite(v.data(), 1, v.size(), f)` is `loan-conflict` (the later `size()` reads the object). Binding the size first
(`const size_t n = v.size();`), or a `const` reference, ends the conflict without changing behaviour; `tools/bundle`,
`tools/mrbbc`, `tools/mpy`, `tools/squirrelbc` and `tools/pathb-ptx-emit` were changed so. A parameter or a member reached
through a pointer is not reported. `tests/pathb-borrow/libc2/*.cpp` cover the contracts: `// EXIT:` and `// DIAG:`.

### Library contracts, third batch (`tests/pathb-borrow/library3/`)

The census of first-party code (`FNREFUSED` lines) named these callees without a contract. Each has a positive test and, where
the call can go wrong, a negative one (`// EXIT:` and `// DIAG:`).

**Two template forms** (the checker only; the QBE emitter never sees `system-effects`):

- `(byval "PREFIX")` is a `system-effects` mode for a struct passed by value whose name starts with `PREFIX` (a vector's or string's
  `__normal_iterator`, an `istreambuf_iterator`). It yields the plain `(byval T)` argument. The call-effects validators (the checker,
  the QBE emitter, its oracle) now also accept a `byval` argument as the holder of a `loaded` or `uses` pointer (`(uses 1 0)`,
  `(into 0 0 (loaded 1 0))`): at the call the by-value copy is a read of the caller's object, and the pointer it holds is used
  (`inactive-loan` for a stale one) or moved within its object.
- `cstr` on a reference to a character array (`const T &` with `T = char[N]`, a string literal) reads the string to its NUL, as a
  `const char *` argument does (`std::filesystem::path("lit")`, `path /= "x"`).

**std::unique_ptr<T, D>** (`pathb-containers.effects`), for any deleter: `operator bool`, `reset(p)` (the pointer must be external or
null: `reset(&local)` is `external-only call argument may name local storage`, `unique_ptr_reset_local_refused.cpp`), `release()`
(external result), the move constructor and `operator=(&&)` (the class itself; a converting move is another class and gets no
contract), and the constructor from a pointer and a deleter, which takes the pointer as external and keeps a copy of the deleter
(`copy` mode: a function address or an empty functor is accepted, a deleter that holds a pointer to a local is refused,
`unique_ptr_deleter_local_refused.cpp`). `unique_ptr<void, void (*)(void *)>` works. The deleter runs only on the managed pointer,
which is external memory.

**std::istreambuf_iterator<char>** (`pathb-stdio.effects`, `pathb-string.effects`): the constructor from an `std::istream&` stores the
stream's buffer pointer under an exclusive loan of the stream, so reading the stream while the iterator is still used is
`loan-conflict` (`istreambuf_iterator_conflict.cpp`); the default constructor (the end iterator) holds no pointer, a copy keeps the
pointer, `operator*` and the comparisons use it, `operator++` advances it, and `std::string(first, last)` uses both. The postfix `++` is
refused. Caveat: assigning one iterator to another is a `memcpy` of 12 bytes, which drops the destination's provenance, so a
dereference after the stream's scope is only reported for an iterator that was constructed in place.

**std::string constructors** (`pathb-string.effects`): `(str, pos, n)` (`out_of_range` is may-throw), `(const char *, n)` (a counted read), `(n, c)`, and
`(first, last)` over two `__normal_iterator`s of a string or a vector (`string_ranges_ok.cpp`; pushing to the vector while the iterators
are still used is `loan-conflict`, `string_range_stale.cpp`). A range of raw pointers (`std::string(p, p + n)`) stays refused: the
extent is a pointer difference no form names.

**Vector comparisons** (`pathb-containers.effects`): `operator==`, `!=` and `<=>` (so `<`, `<=`, `>`, `>=`) of two vectors read both vectors
(a live non-const `begin()` iterator is `loan-conflict`, `vector_compare_conflict.cpp`). The `<=>` result is a one-byte
`std::strong_ordering` through the caller's buffer. The elements' own `operator==` and `operator<` are trusted to keep no pointer to
their arguments. `std::pair` and `std::string` comparisons needed no contract.

**Algorithms** (`pathb-containers.effects`): `std::sort`, `reverse`, `fill`, `find`, `accumulate` and `copy` over `__normal_iterator`
ranges, without a callback. The iterators are by-value arguments whose pointers are `uses` at the call; the elements are memory the
vector owns. `find` and `copy` return an iterator moved within the same elements (`loaded`). `sort` through `begin()`'s exclusive
loan is `loan-conflict` against a reference to an element that is still used (`algorithms_sort_ref_conflict.cpp`). Still refused: every
overload that takes a comparator or predicate (`sort(f, l, comp)`, `find_if`, `count_if`, `transform`, `for_each`: a lambda capturing a
local by reference writes through it where the checker cannot see, and the call would not take that loan), ranges of raw pointers, and
deque or reverse iterators.

**std::filesystem::path** (`pathb-stdlib.effects`, `filesystem_path_ok.cpp`): the 40-byte object (the pathname string at offset 0, the
component list at 32) is initialized by its constructors (default, copy, move, from a `std::string` and from a literal), taken
exclusively by the destructor, assignment, `/=` and `clear`, and read by the observers. `string()`, `generic_string()`, `parent_path()`,
`filename()`, `extension()`, `stem()`, `root_*`, `relative_path()` and `operator/` build their result through the caller's buffer;
`c_str()` is an owned pointer and `native()` an alias of the path, so a pointer used after `p /= "x"` or after the path ends is reported
(`filesystem_path_cstr_conflict.cpp`). The filesystem calls `exists`, `is_directory`, `is_regular_file`, `is_symlink`, `is_empty`,
`remove`, `remove_all`, `create_directory`, `create_directories`, `file_size`, `rename`, `copy_file` and `current_path` read their paths
and keep nothing (may-throw: `filesystem_error`). Not described: the `std::error_code&` overloads, `std::string_view` and wide
conversions, `begin()`/`end()` over the components, the directory iterators, `status` and `file_status`.

**libc** (`pathb-libc.effects`, `pathb-stdio.effects`, `libc_process_ok.cpp`): `setpgid`, `getpgid`, `setsid`, `getppid`, `getgid`,
`geteuid`, `getegid`, `getpgrp`, `tcgetpgrp`, `tcsetpgrp`, `isatty`, `fsync`, `fdatasync`, `ftruncate`, `alarm`, `raise`, `umask`, and the
stream calls `fgetc`, `getc`, `getchar`, `ungetc`, `feof`, `ferror`, `clearerr`, `fseek`, `ftell`, `rewind`, `fileno` (the `FILE` is external memory, as
for `fputc`). Left refused, and why: `ioctl` and `fcntl` (variadic, the third argument is an int or a pointer by request, and no
fixed contract says which), `poll` and `select` (the kernel writes an array of structs whose extent is a count argument), and `signal`
and `sigaction` (they keep a handler function and a `sigaction` struct: a handler is code that runs later with the program's
globals, which no `noescape` contract can state).

**`std::string_view` parameters of first-party functions.** The "Refusals on first-party code" table blamed the by-value struct. Checked
again: a function that takes a `std::string_view` and passes it to `std::string(v)`, `v.size()` or `v.empty()` is already summarised and
accepted (`nfcast::State::str`'s own refusal is its call to `hash_bytes(const char *, size_t)`). What stays refused is a function that
reads characters through the view's pointer itself (`v[0]`, or a loop over `(const char *s, size_t n)`): the by-value parameter's
pointer has no named place, and the checker has no summary form for "reads at most n bytes of the caller's buffer through a loop
bound". `(byval-deep T)` would check the caller's side only (the pointers a value holds are read at the call); summary inference does
not choose it, and choosing it for a view would need the body to be proven to stay within the view's length, which is the same missing
analysis. Not changed: a `byval-deep` view argument would report a stale view at the call but accept a body that reads past the length.

### Library contracts, fourth batch (`tests/pathb-borrow/library4/`)

The broad census (21.5k refusals, 20k "calls require lifetime/effect contracts") named the libstdc++ internals below as the callees
most often without a contract. Each is a function of a system header, so a declared contract is trusted and its body is neither
checked nor walked: what only it reaches leaves the census too (the refused count of a file drops with it). Every contract has a
positive test and a must-reject mutation in `tests/pathb-borrow/library4/` (`// EXIT:`/`// DIAG:` in the `.cpp` files, `NAME.expect`
for the toy `.ir` modules, whose `(system)` functions take the real contracts from the effects files).

**Two template modes and one relaxed range rule** (the checker only: `system-effects` is never seen by the QBE emitter):

- `addr` names its pointee `void` when the parameter points to a union (`std::_Any_data`) or to a struct the module has no layout for
  (an empty CRTP base): it needs no `(borrow-layout ...)`. A struct with a layout keeps its type, as before (`vector::begin()`'s
  `(owned 1 ...)` source needs it). The function takes the object's address only.
- `heap` is the argument of `operator delete` for any pointee: external memory, or memory a place owns under an exclusive loan (a
  vector's element, a node), or null; a local is refused (`external-only call argument may name local storage`). It is what
  `std::destroy_at`, `std::_Destroy`, construction into raw storage, the vector's storage functions and the shared control block's
  count operations take. A reference to an element that is live while the element is destroyed is `loan-conflict`
  (`destroy_element_conflict.cpp`).
- `ccopy` and `cmove` (after a `heap` argument) are `copy` and `move` for a constructor's argument: it is accepted only when it is a
  value of the type being built (the pointee of the `heap` argument: a scalar, a `std::string`, a plain struct, or a pointer that is
  external or null). A scalar argument is *not* accepted whatever is built from it: a `const int &` argument lowered as a pointer to
  `int` can be kept by a built `std::reference_wrapper<int>` (`reference_wrapper_construct_refused.cpp`). A `std::string_view` built from a
  `std::string` keeps its address, so the template gives it no contract: the call is refused.
- `(returns (from-arg K 0 KIND))` over an `(addr void)` source (an opaque object) no longer needs the result's pointee to have a
  layout or to fit in the source: the source has no extent. The three parsers (the checker, `scripts/pathb-qbe-emit.rb`, its oracle)
  were changed alike. The result is a pointer into the object's own bytes, which are untracked.

**std::function's storage** (`pathb-containers.effects`): `_Any_data::_M_access()` and `_M_access<T>()` (const and not) return the
address of the storage inside the object (`from-arg 0 0`, so a use after the `std::function` ends is `use-after-scope`,
`any_data_dangle.ir`); a store of a pointer that is not external into it is refused, so no local address gets in (the argument the
`std::function` contracts rest on). `_Base_manager<F>::_M_get_pointer` returns the functor the same way, `~_Function_base` takes the
object exclusively (an uninitialized one is an error, `function_base_uninit.ir`), and `type_info::name()`/`operator==` read constant,
external objects. The constructor from a callable is described only for plain closures ("std::function from a lambda" below).

**Destroy and construct** (`std::destroy_at`, `std::_Destroy` in its one, two and allocator forms, `_Destroy_aux<false>::__destroy`,
`allocator_traits::construct`, `std::_Construct`): `heap` for the object or range, `addr` for the end of a range and the empty
allocator, `ccopy`/`cmove`/nothing for what is built. A local object is refused. `std::construct_at` is not described: its result
type is `decltype(...)` and it is only reached from constexpr paths.

**Vector storage** (`_Vector_base`): the destructor takes the object, `_M_allocate` returns external memory (or null),
`_M_deallocate` takes a pointer to storage the vector owns (`heap`), and the relocation functions (`vector::_S_relocate`,
`std::__relocate_a`, `__relocate_a_1`, `__relocate_object_a`) move the elements of a range into raw storage and destroy the sources
(`heap addr heap addr`, result external). Relocation is sound for any element type, since nothing enters the vector that was not in it
(`storage_ok.ir`; a destination that is a local is refused, `relocate_local_refused.ir`).

**Raw node storage and std::optional** (`pathb-containers.effects`): `__aligned_membuf<T>`/`__aligned_buffer<T>::_M_addr()` and
`_M_ptr()`, `_Rb_tree_node<V>::_M_valptr()` and `_Rb_tree::_S_key(node)` return the address of the value inside the object
(`from-arg 0 0`, and `0 32` for the tree node, whose value follows the 32-byte `_Rb_tree_node_base`, so the range must fit the node's
layout; a use after the node ended is `inactive-loan`, `node_valptr_dangle.ir`). `_Optional_base_impl::_M_is_engaged()` reads the flag
through the empty CRTP base (address only: a pointer to an optional that ended is `use-after-scope`, `optional_dead_flag.cpp`),
`_M_get()` of the base and of `_Optional_payload_base` is the address of the payload, and the payload's default constructor
initializes the struct. Not described: the payload's `_M_construct`, `_M_reset` and `_M_destroy` and the destructor chain, which
destroy a value that may hold a local address; a local `std::optional<std::string>` is therefore still refused where it ends
(its destructor reaches `std::destroy_at` of a field of the object, which `heap` refuses).

**std::shared_ptr** (`pathb-containers.effects`, `shared_ptr_ok.cpp`): `__shared_count` (default, copy and move constructors, copy
assignment, destructor, and the one from a pointer, whose pointer must be external: `shared_ptr<int> p(&local)` is refused,
`shared_ptr_local_refused.cpp`), `_Sp_counted_base::_M_release`, `_M_add_ref_copy`, `_M_release_last_use(_cold)`, `_M_destroy` (the
control block is `heap`), `_Sp_counted_ptr` and `_Sp_counted_ptr_inplace` disposal, and `__shared_ptr`/`__shared_ptr_access`
`get`, `operator->`, `operator*`, `operator bool`, `use_count`, `reset` and the constructor from a pointer. The aliasing constructors
(`shared_ptr<T>(const shared_ptr<Y> &, T *)`, copy and move owner) store their pointer as is and `get`, `operator*` and `operator->`
return it as external memory, so the pointer is `external` (a member of the owner's managed object, a global); a local's address is
refused (`shared_ptr_alias_get_local_refused.cpp`, `shared_ptr_alias_deref_local_refused.cpp`; `shared_ptr_alias_ok.cpp`). The managed object is
external memory, as for `unique_ptr::get`: a use after the last owner ends is only detected by `--heap-use`, for a sole owner. A pointer to a `shared_ptr` that ended is
`use-after-scope` at `reset()` (`shared_ptr_dead_conflict.cpp`). `std::make_shared` is described in "std::function from a lambda, and
std::make_shared" below.

**Known limitations of this batch** (not regressions; each has a test of the current behaviour, `known_*.cpp`):

- `std::destroy_at` / `_Destroy` of a heap element (`heap`) do not record that the element is destroyed, so a second destroy of the
  same element is accepted (`known_double_destroy_accepted.cpp`).
- External memory is not lifetime tracked: `delete p; *p`, `shared_ptr<int>(&global)` (the deleter would delete a global) and
  `shared_ptr(v.data())` are accepted, as `unique_ptr` is on main (`known_external_untracked_accepted.cpp`).
- `_Rb_tree_node::_M_valptr()` and `_S_key()` assume the value starts 32 bytes into the node, which holds for
  `alignof(value_type) <= 32`. The contract language cannot test `alignof`, so an over-aligned value type is accepted unchecked
  (`known_overaligned_node_accepted.cpp`).
- The optional payload's default constructor marks the whole union initialized. Reading a disengaged `optional` is not accepted
  through it only because `operator*` / `value()` have no contract and the call is refused (`optional_disengaged_deref_refused.cpp`);
  a contract for them in the strict check must test the engaged flag (the build gate's, `scripts/pathb-optional.effects`, does not, and
  is not used there).

**Atomics** (`pathb-libc.effects`, `atomic_counter_ok.cpp`): `__atomic_fetch_add_4/8`, `__atomic_fetch_sub_4`, `__atomic_load_4/8`,
`__atomic_store_4` and libstdc++'s `__exchange_and_add`, `__atomic_add` and their `_dispatch` forms take the counter as `(external
void)`: external memory (a global, a heap object) or memory a place owns, exclusively, so a stale pointer into a vector's elements is
`loan-conflict` (`atomic_stale_element.cpp`) and a local atomic is refused (`atomic_local_refused.cpp`). The dispatch forms read the
global thread flag, so they are open.

**Streams** (`pathb-stdio.effects`, `stringstream_ok.cpp`): the sub-objects every stream is built from (`std::locale`, `ios_base`,
`basic_ios<char>`, `basic_streambuf<char>`: constructors initialize, destructors take the object) and `std::stringstream` (constructors,
destructor, `str()`, `str(s)`), as `ostringstream` and `istringstream` have. A stringstream that ended is `use-after-scope` at `str()`
(`stringstream_dead.cpp`).

**Not added, and why.** `_M_realloc_insert`, `_M_range_initialize`, `__uninitialized_copy_a`, `std::uninitialized_copy` and
`__do_uninit_copy`: they copy values from the arguments into the vector, so a contract is sound only when the kept values hold no local
address, which the template can state for scalars, strings and plain structs (the entry points `push_back`, `emplace_back` and
`insert` already do) but not for the element types that remain (a struct with a `std::vector` or a pointer member, a `std::variant`):
the same refusal would just move down one level. The ranges of the iterator constructors (`vector(first, last)`) also need the source's
element type to be the destination's (a `std::string_view` built from a `std::string` keeps its address). `std::make_shared`,
`_M_init_functor`/`_M_create`/`_M_manager` (above), `std::forward<T>` of a struct with no layout (no range to name), and the string
internals (`_M_mutate`, `_S_copy`, `char_traits::copy/move`, `_M_check`) are left.

Census (`scripts/pathb-borrowck-census.sh`, the gate view with the eight effects files, `-t 900`): 43 first-party files, 25 chosen for
using `std::function`, `std::optional`, `std::shared_ptr`, `std::map`, string streams or `std::vector` of non-trivial elements and
18 more taken from the smaller files. Refused functions: 1763 -> 1011 and 1253 -> 995 (3016 -> 2006 in all; the largest drops are
`tools/gc7000/check.cpp` 37 -> 2, `etna.cpp` 37 -> 2, `tools/phpfe/nfcast/nfcast_php_main.cpp` 37 -> 2, `tools/gc7000/main.cpp` 47 -> 8,
`lib/ast/rb/nfcast_rb_main.cpp` 48 -> 13, `tools/cpython/cpy_marshal.cpp` 86 -> 33). The checked count falls too (4894 -> 3647) because
the functions with a contract are no longer walked; no file gained a refusal. 0 errors, every file exits 3 (a refusal), no exit 2 and
no crash, before and after. The 20k "calls require contracts" refusals of the whole tree are dominated by the callers of the
callees left above (a vector of a struct with a pointer or `std::variant` member, `emplace` into a map, `make_shared`, a lambda
stored in a `std::function`), so the contracts here remove the library internals from the count but not those entry points.

### Library contracts, fifth batch (`tests/pathb-borrow/library5/`)

The census was run again with a temporary patch (not committed) that names the callee in `calls require lifetime/effect contracts`, over
42 first-party files (the biggest users of `std::string` and `std::vector` of `lib/` and `tools/`, all eight effects files, the gate
options). The callees most often without a contract that are sound to describe, and what was added (all `pathb-containers.effects`
except the exception count in `pathb-stdlib.effects`; the tests are `tests/pathb-borrow/library5/*.cpp` in `run.sh`, `// EXIT:`/`// DIAG:`):

**Ranges copied into a vector** (`ilist_range_ok.cpp`): `vector(initializer_list<T>, alloc)` (C1/C2), `vector(first, last, alloc)` over raw
pointers and `vector::_M_range_initialize` (forward iterators), which copy elements from the source into the vector's own new
allocation. Template modes (the checker only: `system-effects` is never seen by the QBE emitter, so the three parsers are unchanged):

- `crange` is a pointer to the first element of a range the callee copies. The vector must be `std::vector<T, std::allocator<T>>` (a
  stateful allocator is copied into the vector and may hold a local address: `allocator_*_refused.cpp`), and the element must be the
  vector's own type T, a scalar that is not a pointer (a `span`), a `std::string`, a plain struct or a `std::vector` of those. A pointer
  element, a `std::string_view`, and a source of another type (a `reference_wrapper<const long>` built from a `const long *`) get no
  contract (`vector_ptr_range_refused.cpp`, `vector_string_view_range_refused.cpp`,
  `vector_refwrapper_range_refused.cpp`; a pointer element of an initializer list is taken as `push_back` takes one since
  "Locales, hashing and the smaller library callees", and `vector_ptr_ilist_refused.cpp`, a list with the address of a local, is
  refused at the call). A struct is plain when its members are, **and** no copy or move constructor or assignment
  defined in the module does more than copy members (`SYSTEM_EFFECTS_BAD_COPIERS`, for any constructor or assignment of the module that takes the struct itself first, by reference or by value, with any further parameters: `S(const S &, int = 0)`, `S(S &&, int = 0)`, `operator=(S)`; `copyctor_defarg_refused.cpp`, `copyctor_defarg_n_refused.cpp`, `movector_defarg_refused.cpp`, `assign_byval_refused.cpp`; the harmless `copyctor_defarg_ok.cpp` stays accepted: a body that refers to global data, or calls a
  function that is not a copy/move/assignment/destructor that is itself such, makes the struct non-plain), since the library copies
  through it unseen (`copyctor_leak_refused.cpp`, `copyctor_ilist_refused.cpp`, and `copyctor_pushback_refused.cpp`, which `push_back`
  on main accepted too: the same rule fixes it).
- `rend` (checker-internal `(rend T K)`, mapped to `addr`) is the end of the range that argument K begins. At the call both must name
  one *local* object and the end must not be before the beginning, else `range end is not tied to its begin`: a range over two
  objects, a reversed one, an end computed from a vector's `data()` or a parameter (unknown extent) is refused
  (`range_different_objects_refused.cpp`, `range_reversed_refused.cpp`, `range_end_past_heap_refused.cpp`, `range_params_refused.cpp`).
  So `vector(p, p + n)` over a vector's buffer or two pointer parameters is refused too.
- `ilist` is a by-value `std::initializer_list` whose element type (from its layout) is the vector's and satisfies the same rule.

The free-standing `std::uninitialized_copy`, `__uninitialized_copy_a`, `__do_uninit_copy` and `__uninit_copy` have **no** contract (an
earlier version of this batch described them with a `heap` destination): the destination's extent and liveness cannot be stated, so a
1-element block written with 3 elements or a freed block was accepted (`uninit_copy_heap_refused.cpp`; `memcpy` has the same blindness
on main). Only the vector constructors, whose destination is the vector's own allocation, are described.

A reference or pointer into the built vector keeps its loan: `ilist_stale_ref.cpp` (`loan-conflict` after `push_back`) and
`vector_range_dangle.cpp` (`inactive-loan` after the vector ended). The end of a range one past the end of a *local array* (`a + 3` for
`long a[3]`) is refused by the checker's local-access range check; `a + 2` is accepted. A `std::vector<std::string>` built from an
initializer list also needs `__cxa_vec_dtor`, which has no contract.

**A vector of plain vectors**: `system_effects_plain` (the rule for `copy`, `move`, `ccopy`, `cmove` elements) now counts a `std::vector<T>`
as plain when it is `vector<T, std::allocator<T>>` and `T` is a scalar that is not a pointer, a `std::string`, a plain struct or such a vector: its elements are heap memory it
owns, so a deep copy or a move of the buffer holds no local address. `push_back(vector&&)` and `push_back(const vector &)` of a
`std::vector<std::vector<unsigned>>` are accepted (`vector_of_vector_ok.cpp`), a stale reference to an inner vector is `loan-conflict`
(`vector_of_vector_stale.cpp`), and a vector of pointers is still refused (`vector_of_ptr_vector_refused.cpp`, `a pointer kept by a
call may hold a local address`); a vector with a stateful allocator is not plain (`allocator_vecvec_refused.cpp`).

**std::exception_ptr** (`pathb-stdlib.effects`): `_M_addref()` and `_M_release()` (libsupc++) read the exception_ptr (the pointer is not
changed or kept) and change the count of the heap exception object; the copy constructor and the destructor are inline and are checked
with them (`exception_ptr_ok.cpp`; copying one that ended is `use-after-scope`, `exception_ptr_dead.cpp`). They may run the exception's
destructor, which sees no local of the caller (the exception was copied to the heap when it was thrown).

Checker changes, for the record: the two template modes and the plain-vector rule above (`system_effects_instance`,
`system_effects_plain`, two small helpers), all in the effects-template code; nothing else in `scripts/pathb-borrowck.rb` changed.
An attempt to name `void` the pointee of an empty class that has a layout (so `optional<std::string>::operator->` would fit its
`_M_get`) was dropped: it also made `optional<int>::operator*` pass, which `functions/optional_refused.cpp` keeps refused until a contract
can test the engaged flag.

Census (`scripts/pathb-borrowck-census.sh`, the gate view with the eight effects files; 42 files, 37 dumped), after the soundness fixes
above (the first version of this batch also described the free-standing uninitialized copies and tied no range end): refused functions
before and after, for the files that changed: `lib/ast/nfcast_jitprof.cpp` 244 -> 241, `lib/ffi/nfcffi_poly.cpp` 133 -> 128,
`lib/poly/nfcpoly_ast.cpp` 112 -> 107, `lib/poly/nfcpoly_astro.cpp` 67 -> 65, `lib/poly/nfcpoly_c.cpp` 163 -> 160,
`lib/poly/nfcpoly_cmake.cpp` 129 -> 122, `lib/uop/nfcuop_axera.cpp` 142 -> 125, `lib/uop/nfcuop_onnx_import.cpp` 72 -> 30,
`lib/uop/nfcuop_onnxgrad.cpp` 45 -> 27, `lib/uop/nfcuop_opencl.cpp` 73 -> 70, `lib/uop/nfcuop_ort.cpp` 25 -> 20,
`lib/uop/nfcuop_shaping.cpp` 120 -> 92, `lib/uop/nfcuop_ut.cpp` 285 -> 280, `lib/uop/nfcuop_wgsl.cpp` 29 -> 21, `tools/gc7000/interp.cpp` 140 -> 133,
`tools/mrbbc/mrbbc_lower_main.cpp` 41 -> 38, `tools/pathb-ptx-emit/embed.cpp` 44 -> 36, `tools/pathb-ptx-emit/emit_module.cpp` 238 -> 226,
`tools/pathb-ptx-emit/lower_types.cpp` 73 -> 68, `tools/pathb-spirv-emit/spv.cpp` 112 -> 56; the other files are unchanged (3203 -> 2961 over
the 35 files that finished in both runs). No file gained a refusal, 0 errors, every file exits 3, no exit 2 and no crash.

**Not added, and why.**

- `vector::_M_realloc_insert`, `emplace_back` and the `push_back` of a first-party struct (`nfcpoly::detail::Var`, `TypeDesc`, `Node`,
  `SymExpr`): the element has a pointer, a lambda or a non-plain member, so the copy may keep a local address; for the element types the
  template accepts, `emplace_back`, `push_back` and `insert` already have contracts and `_M_realloc_insert` is only reached through
  them, so a contract for it would change nothing.
- The free-standing `uninitialized_copy` family (above), and `copy` over `std::move_iterator` or `__normal_iterator` ranges (passed as structs), `std::copy` and
  `__copy_move*` to a destination that is not `heap`: the destination's extent and the source's cannot be stated (no count), and the
  vector iterator forms from batch 3 already cover the vector-to-vector copies.
- `std::forward<T>` and `std::move<T>` of a struct (`ByteInit`, `ArrInit`, `pair<n,n>`, the rec structs, lambdas): the result is the same
  address, but a contract needs the type's layout to name its range, and these have none (inference fails for the same reason). A
  `forward<const T &>` and a `forward<T>` would also need different alias kinds (shared, exclusive) the name pattern cannot tell apart.
- `_Rb_tree` internals that appeared (`_M_erase`, `_S_key(node_base*)`, `begin`, `_M_insert_node`, `_M_emplace_hint_unique`,
  `_M_create_node`, `_Rb_tree_rebalance_for_erase`, only for a `std::set<long>` and a `std::map<std::vector<std::string>, long>` and
  two to four times each): `_M_insert_node` and the rebalance functions link heap nodes to the header that lives inside the map (a
  local, possibly), so a contract would have to state an escape of the map's own address into heap memory, which the language cannot;
  the others build a key from a `piecewise_construct` tuple of references or walk the tree, and are too rare to justify an untested
  contract. Left.
- `std::sqrt(float)` (`_ZSt4sqrtf`): sets `errno` on a domain error, which `pathb-libc.effects` leaves out of its `closed` math summaries on
  purpose.
- `std::vector<bool>` (`_Bit_iterator` `_M_incr`, `operator+`, `operator[]`): iterators hold a pointer into the bit storage and return
  `_Bit_reference` structs by value; the aliases cannot be stated.
- The string internals named as candidates (`_M_mutate`, `_S_copy`, `char_traits::copy/move/length/compare/assign`, `_M_check`,
  `_M_construct`, `__throw_out_of_range_fmt`, `less<const char *>`) did not appear as the callee of a refusal in this census (the
  `std::string` members that call them have contracts, so their bodies are not walked), so no contract was added for them.
- `optional<std::string>` construction and assignment (`_Optional_payload` `_M_construct`, `emplace`, `operator=`), `std::make_shared`, a
  `std::function` from a lambda, `__cxa_vec_dtor` (the array of temporaries of an `initializer_list<std::string>`): still refused, as in
  batch 4.
- The census's top callees are first-party functions (`nfcpoly::detail::Var`'s constructors, `TypeDesc::operator=`, `Context::impl`,
  `from_var`, `arg_from`): they are checked code whose bodies are refused further down (a `std::function` or `std::variant` member, a
  `void *` provenance), not library contracts.

### std::function from a lambda, and std::make_shared (`tests/pathb-borrow/function_lambda/`)

The fourth batch left the constructor of a `std::function` from a callable (and its assignment, `_M_init_functor`, `_M_create`,
`_M_manager`) and `std::make_shared` without contracts, because the object keeps what it is built from: a lambda that captures a local
by reference, or a struct that keeps a pointer or `std::string_view` of an argument, would hold a local's address. The rule is now
that the object is safe **iff everything the callable (or the built `T`) keeps cannot hold a local address**, decided from the
`(borrow-layout ...)` forms of the module. Two new template modes (checker only; `system-effects` is never read by the QBE emitter, so
the three parsers of the effects forms are unchanged):

- `functor` (an argument after the object): the argument is a pointer to the callable's closure struct, accepted when
  `system_effects_closure` holds: every field is a scalar that is not a data pointer, a
  `std::string`, a `std::vector<E>` or `std::function` of such (a vector's element type is the pointee of the first pointer of its
  layout), or a struct of those (depth 4). A lambda without captures has a layout without fields. A `[&]`/`[&x]` capture is
  lowered as a pointer field, so it is not plain, and neither are a captured pointer, `this`, a `std::string_view`, a `std::span`, a
  `std::shared_ptr` or a struct holding one. The call is then refused as before (`calls require lifetime/effect contracts`). Used by
  `function(F &&)` (`EC1I`, `EC2I`) and `operator=(F &&)` (`EaSI`). The function object's own contracts rely on "no local address
  ever gets in", and this is the only way a callable enters, so they stay sound.
- `forward` (after a `result` buffer that is a `std::shared_ptr<T>`): the arguments `std::make_shared<T>(args...)` forwards by
  reference to `T`'s constructor (up to four). `T` is read from the first pointer of the result's layout (`_M_ptr`) and must itself be
  closure-plain, so it keeps no address whatever its constructor does with an argument (a struct with a pointer, reference or
  `std::string_view` member is refused, which is what makes `make_shared<H>(&local)` and `make_shared<R>(x)` with a `const int &`
  member refused); each argument must be a scalar, a string literal (`cstr`) or a plain value of the closure kind. A pointer
  argument (a `const char *` for a `std::string`) is refused.

The program's own code that only these trusted functions reach (the lambda's `operator()`, `T`'s constructors, the closure's
copy constructor) used to leave the checked set with them. The functions with a `functor` or `forward` contract (`SYSTEM_ENTER`)
are now scanned through the bodies of the system functions below them (not checked themselves) for the program's own functions, which
are live and checked: a lifetime error in a lambda body is an error (`lambda_body_error.cpp`), and a body the checker cannot yet
handle (an indirect call through a captured function pointer, `contracted calls require direct function symbols`) is refused instead of
silently accepted.

**Soundness argument.** The `std::function`/`shared_ptr` object holds a copy of the callable. A copy of a closure-plain closure
holds no address of anything (scalars, code addresses, strings and vectors that own their characters, nested function objects whose
contents came in only through these contracts), so no local's address is in the object, whatever the program does with it afterwards
(returning it, moving it, assigning it, calling it). A callable that is not plain gets no contract, so a call that would keep a
reference is refused, never accepted. The same holds for `make_shared` since a `T` that is plain cannot keep an argument's address.

**Review fixes (three holes).** (1) A function-pointer field is no longer plain: a cast can put a data address in one
(`reinterpret_cast<int(*)()>(&x)`), and the layout does not show where it came from (`fnptr_cast_refused.cpp`,
`fnptr_via_voidptr_refused.cpp`, `make_shared_fnptr_member_refused.cpp`). A lambda that captures a function pointer is refused.
(2) `forward` has no escape effect, so a user type's constructor could store the address of a forwarded argument (`int &`, `const int &`,
a struct) in a global (`make_shared_ctor_leaks_*_refused.cpp`). `make_shared<T>(args)` with arguments is therefore described only when
`T` is a scalar, a `std::string`, a `std::vector` or a `std::function` (library code, no such constructor); a user type is described
with no arguments only. (3) The control block's vtable reaches `~T` and `T`'s constructors through `_M_dispose`, which no
body-walk saw. The scan for program code below a `functor`/`forward` contract now also passes through globals (the vtable), so
`~T` is checked (`make_shared_dtor_error.cpp`); the constructor from a raw pointer, `shared_ptr<T>(new T)`, has the same
scan (`shared_ptr_new_dtor_error.cpp`; its unchecked destructor was already so on main before this branch, the contract being the
fourth batch's). The constructor from a pointer to a type whose destructor leaks remains unchecked in every other path
(`unique_ptr` and the deleter forms are not covered).

**Not added, and why.**

- Carrying the loan. (Done in "Loan-carrying closures" below: a `[&x]` lambda in a `std::function` that stays inside the frame is
  accepted, and the same capture returned is still refused, `lambda_ref_return_refused.cpp`.)
- A callable passed as a function pointer or a `std::reference_wrapper`/`std::ref`/`std::bind` with references: a `reference_wrapper` is
  a pointer field, so it is refused; `std::bind` of plain values has a closure of plain `_Tuple_impl` structs and would pass if its
  own contracts existed (no census file uses `std::bind`, so none were added). `std::allocate_shared` and `std::make_unique`
  appear in none of the census files and are not described.
- A `std::function` captured by value is accepted by its name (its contents came in only through these contracts); a captured
  `std::shared_ptr`/`std::unique_ptr` is refused.
- `make_shared` with a user type whose constructor leaks the address of an argument through a global or an out parameter
  (`G(const int &x) { gp = &x; }`): the constructor is checked as program code now, but the call's `(noescape)` claim is not tested
  against its summary. `vector::emplace_back` of the same type is accepted the same way (`known` gap of the earlier batches).
- Indirect calls in a lambda body (`p(2)` through a captured function pointer) make the lambda body, now checked, refused.

**Census** (`scripts/pathb-borrowck-census.sh`, the gate view with the eight effects files, `-j 2 -t 900`, the 29 first-party files
under 100 kB that mention `std::function` or `make_shared`; the callee-naming patch, `calls require lifetime/effect contracts: CALLEE`,
was applied locally and not committed). Refused functions before -> after: `lib/ast/cmake/nfcast_cmake_vm.cpp` 421 -> 391,
`tools/cpython/cpy_marshal.cpp` 33 -> 21, `tools/phpfe/php_tree.cpp` 24 -> 18, `lib/poly/nfcpoly_cmake.cpp` 129 -> 122,
`lib/ast/rb/nfcast_rb_world.cpp` 61 -> 55, `lib/ffi/nfcffi_poly.cpp` 133 -> 127, `lib/ast/cmake/nfcast_cmake_graph.cpp` 147 -> 141,
`tools/pathb-ptx-emit/emit_module.cpp` 238 -> 232, `lib/ast/nfcast_lib.cpp` 236 -> 230; the other 20 files are unchanged. Total 3929 ->
3844 refused (-85), checked 6133 -> 5894 (the functions with a contract are not walked), 0 errors, no exit 1 or 2 and no crash, no
file gained a refusal (`lib/ffi/nfcffi.cpp` times out before and after; `tools/pathb-amdgpu-emit/main.cpp` does not dump). By callee,
refused functions naming the `std::function` constructor or assignment from a callable 27 -> 23, `std::make_shared` 5 -> 1,
`_M_init_functor` 113 -> 105, `_M_create` 95 -> 87. What remains is almost entirely `[&]`/`[this]` captures (first-party lambdas
capture by reference) and function objects built from them, which stay refused by design.

### Loan-carrying closures (`tests/pathb-borrow/closures/`)

`[&]` and `[&x]` are the usual captures of first-party code, and a lambda that captures by reference holds the addresses of the
captured variables (the front end lowers each capture to a pointer field marked `(borrow-held ...)`, a "reference member": see
"Reference members"). Until now the closure was usable only as a by-value argument of a first-party function (the closure's
call operators' `(held K OFF MODE)` effects are applied at that call), and every library call that took one had no contract:
`std::sort(first, last, comp)`, `std::for_each`, `std::find_if`, `std::function`'s constructor and assignment. Two cases are now
described, each on the same two facts: a reference member is bound to a place the caller keeps for as long as its frame lives, so
the closure's reads and writes through it are accesses of that place by the code that calls the closure; and the closure's call
operators already have verified summaries whose held effects say which members are read and which are written.

**1. A closure that a library algorithm only calls** (`algo_*.cpp`). A template mode `callable` (`pathb-containers.effects`) takes
the closure passed by value (`(byval (struct "...Ul...E_"))`) that `std::sort`, `stable_sort`, `for_each`, `find_if`,
`find_if_not`, `count_if`, `any_of`, `all_of`, `none_of`, `remove_if`, `partition`, `stable_partition`,
`max_element`, `min_element`, `accumulate` and `replace_if` (over `std::vector` or `std::string` iterators) call during
the call and keep nothing of. The first two arguments are `tbyval` iterators: the range must be exactly `begin()` and `end()` of one
object, the rule `sbyval` algorithms use (`SYSTEM_TIED`, `range is not tied to one object`, `hole_for_each_mixed_iters_refused.cpp`).
`transform` and `copy_if` (an output iterator whose extent the call cannot know, `hole_transform_dest_small_refused.cpp`) have no
contract with a closure, as before; an in-place `transform` is refused for the same reason. The call's effects are the declared ones (the iterators are `uses`, as for the overloads without a
callable) plus, for each reference member of the closure that a call operator reaches, a `(held K OFF MODE)` entry, derived at the
call from the operators' summaries (`BorrowCallEffects#callable_entry`): `write` when any operator writes the object, else `read`.
The caller checks each exactly as it checks the held effects of a first-party callee: the member's pointer is a live local (ended
storage is `use-after-scope`), a written object may not be one another argument or a live loan reaches (`for_each(v.begin(),
v.end(), [&](int x) { v.push_back(x); })` is refused, `a closure writes the container that the algorithm walks`, since a non-const
member call is a write by contract even when it only reads (`fp_count_if_reads_container_refused.cpp`); a read through a const
reference to the walked vector is accepted, the algorithm's own iterator loans being the one thing it may not conflict with
(`fp_count_if_const_reader_ok.cpp`); a reference into another vector that the closure grows is `loan-conflict` at its next use), and a closure that writes memory the caller owns is refused when another
argument may reach it. The closure type qualifies only when every field is a reference member or a value that holds no address
(`system_effects_callable?`: scalars that are not pointers, strings, vectors and functions of such, structs of those); a captured
pointer, `this` (a pointer field that the body loads, with no region of its own), a `std::string_view`, a function pointer or a
`std::function` comparator leaves the call without a contract, as before. The result of `max_element`, `min_element` and
`find_if` is a position within the range, as for `find` and the other contracts: dereferencing the result of `max_element` over an
empty range is not caught (a trust gap shared with `max_element` without a closure). Each call operator of the closure type (found by name:
the closure's own name followed by `cl`) must have a closed, nothrow-or-throwing, non-aliasing summary whose other arguments are
values or pointers that the algorithm can give (an element reference is read or written, a value is a scalar), and whose held
effects name only the closure's own members; one that stores the address of a local or of an element in a captured pointer has no
summary (the store is `contract-escape`), so the call is refused (`algo_store_address_refused.cpp`,
`algo_element_address_refused.cpp`). Inference visits a closure's call operators before the function that builds the closure.
The operators are checked as program code (`SYSTEM_ENTER`), as for `functor`. The element type's operators and assignments are
trusted as for `sort` without a comparator.

A helper whose parameters the closure reaches gets a summary like any other. `algo_param_ok.cpp` (a closure that counts into a
local) and `algo_param_collect_ok.cpp` (`collect(in, out, lim)` walks `in` and appends to `out`: `in` is read, since the iterators'
owned memory is touched by the call, and `out` is written) are accepted, and a caller that passes one vector for both is refused
(`algo_param_alias_refused.cpp`, overlapping arguments). The iterators of an argument's object are not told apart from external
memory, so a closure that writes one argument while the algorithm walks pointers that may be external or the same object is refused
(`a closure writes memory the caller owns that another argument may reach`, `algo_param_self_refused.cpp`: `grow(v)` appends to the
vector it walks, a heap-use-after-free under AddressSanitizer).

**2. A `std::function` built from a closure that captures by reference** (`fn_*.cpp`). The constructor from a callable and the
assignment (`functor` mode) now also take a closure whose fields are reference members and address-free values, when its call
operators have summaries (`derive_lfunctor`). The object keeps a copy of the closure, so it holds the addresses its reference members
hold. The checker names them in the pointer state of the object, as the pointers of a member bound by an `into` effect are
named, at two model offsets of the object: byte 0 for the places the call operators only read, byte 8 for those they write. The
bytes themselves belong to the library; the state keys are the checker's. Three summary forms, parsed by `BorrowCallEffects`
(they are never read by the QBE emitter), state what the std::function members do:

- `(calls K)` (`operator()`): the object may call its closure. The places at byte 0 are read and those at byte 8 are written, as
  held effects are: an ended place is `use-after-scope`, an expired or conflicting loan is reported, a place another argument
  overlaps is refused, and the pointers a write may have changed are forgotten. A place that is itself a std::function that holds
  addresses (a function that captures another, or a struct holding one) is refused, and so is any write of a std::function
  (`a std::function is written by a closure that is called through a std::function`: `f = [&] { f = []{ return 0; }; ... }`
  destroys the closure that is running, `hole_self_reassign*_refused.cpp`), because the call would run another closure;
  the function's own object is the exception (`fn_recursive_ok.cpp`: `std::function<void(int)> walk = [&](int n) { ... walk(n - 1); }`
  reads its own object, the usual recursive idiom).
- `(carry D S)` (copy and move constructors, copy and move assignment): D is a copy of S and takes its model pointers (the join of its
  sources' on every path, a write replacing them). A move takes them before the call writes the source. A copy into memory the
  checker does not track or into a place it cannot name (a heap object, a global, an out parameter, a result buffer, an exception
  object) is refused when the source holds an address of this frame, so a `std::function` that holds one cannot leave the frame
  by being returned, thrown, stored in a global or a member of an external object, or put on the heap.
- `lcf` (derived for the constructor and assignment from a closure): after the call the object holds the places the closure's
  reference members hold, split by the modes of the operators' held effects. It must be one known local place (a result buffer,
  an argument's object, a global, a dynamically indexed element is refused: `fn_return_lambda_refused.cpp`,
  `fn_out_param_refused.cpp`, `fn_global_lambda_refused.cpp`). A closure member that refers to a `std::function` that holds
  addresses of this frame is refused (`fn_nested_refused.cpp`), except the object itself.

Every other call that receives such an object is refused before its effects are applied (`lcf_before_call`): a std::function member
of the library is the only callee that can be told to keep it, and the others (an inferred first-party function, `make_shared`,
`vector::push_back`, `std::thread`, `std::swap`) could copy it into memory the frame does not own. This is checked for each argument
by the type: every `std::function` that the argument's type holds (a `std::function` argument, a struct with a member, a closure that
captured one by value) is looked up in the pointer state, and an address that is neither external nor unknown makes the call
`a std::function that holds references of this frame reaches a call that may keep it` (`fn_pass_refused.cpp`,
`fn_pass_value_refused.cpp`, `fn_make_shared_refused.cpp`, `fn_capture_by_value_refused.cpp`, `fn_member_refused.cpp`), as does a
reference member of a closure that refers to one. A function that is a parameter, or reached through a pointer or a result, has no
such pointer state: the invariant of the earlier batches, that a `std::function` which checked code reaches holds no address of a
local of the frame, still holds for it, because nothing but the library's std::function members receives one that does.

What the checker reports: a captured local that ended before a call of the function (or of a copy of it) is `use-after-scope`
(`fn_scope_dangling.cpp`, `fn_copy_scope_dangling.cpp`, `fn_move_scope_dangling.cpp`, `fn_loop_dangling.cpp`); a call whose closure
writes a vector while a reference to one of its elements is still used is `loan-conflict` (`fn_element_ref_conflict.cpp`,
`fn_branch_conflict.cpp`: a path where the function is assigned makes its places those of either path); a helper whose
parameter a closure writes gets a `write` summary for it, so its caller's reference is reported (`fn_param_write_conflict.cpp`).

**Census** (`scripts/pathb-borrowck-census.sh -j 2 -t 900`, the 67 first-party files under 100 kB that mention `[&`, `[this` or
`std::function`; the callee-naming patch was applied locally and not committed). Refused functions 6338 -> 5902 (-436), checked
9181 -> 8941 (a call with a contract is not walked: the std::function constructors and the algorithm instances), 0 errors, no
exit 1 or 2 and no crash, and no file gains a refusal (the run on the branch merged with the main that followed, `provenance2` and
batch 5, gives 5053 refused, 0 errors, no file with more refusals than before). Twelve files improve: `lib/ast/nfcast_jitprof.cpp` 235 -> 132,
`tools/pathb-ptx-emit/emit_module.cpp` 216 -> 158, `lib/ast/py/nfcast_py_compile.cpp` 210 -> 159, `tools/bundle/nfcbundle.cpp`
149 -> 122, `tools/pathb-spirv-emit/emit.cpp` 443 -> 387, `tools/mpy/mpy_lower.cpp` 108 -> 78, `tools/pathb-ptx-emit/lower_mem.cpp`
90 -> 35, `tools/pathb-ptx-emit/module.cpp` 141 -> 125, `ir.cpp` 29 -> 15, `main.cpp` 23 -> 15, `lib/uop/nfcuop_lower.cpp` 126 -> 116 and
`lib/poly/nfcpoly_sql.cpp` 224 -> 216. The baseline named 23 functions refused at the constructor of a `std::function` from a closure
(and two at its assignment), and a handful at an algorithm with a comparator or predicate; what remains in these files is a
closure that captures `this`, a pointer or a view, a helper that hands its function to a first-party callee, and the indirect
calls (`contracted calls require direct function symbols`) that this batch does not touch.

**Not covered, so refused.** A closure that captures a pointer (a closure that captures `this` is covered in "Captured `this`" below); a function passed to, or returned from, a
first-party function (the callee could keep it, and a summary says nothing of what a callee does with the closure inside a
std::function parameter; `fn_pass_refused.cpp`); a loan-carrying function in a struct, container, array or `shared_ptr`;
`std::bind`, `std::ref`, `std::async` and `std::thread` over such closures; a closure whose call operator has an argument the
library could not give (a `std::string` by value, a result buffer) for the algorithms; lower_bound and upper_bound with a
comparator; algorithms over raw pointers, deques or reverse iterators; a comparator that is a `std::function` or a function pointer.
A closure that calls a non-const member of the container an algorithm sorts or walks (`[&](int a, int b) { return v.size() > 0 && a < b; }`
over `v` is fine when `v` is const-qualified through a reference, a write by contract otherwise) is refused.

### Captured `this` (`tests/pathb-borrow/closures2/`)

A lambda in a member function that names `this`, or a member (`[this]`, `[&]` or `[=]` using a member, `[this, &x]`), keeps the object's address in
an unnamed pointer field of its closure. The front end refused the closure's layout at that field (`ir_layout_record`: a field without a name
that is not a union), so no `(borrow-layout ...)` and no `(borrow-held ...)` was emitted, the closure was an opaque struct, and every call that
took one had no contract (`algo_this_refused.cpp`, which is now `algo_this_ok.cpp`). The first (and only) unnamed pointer field of a lambda
closure (`is_lambda_closure_class`) is now the field `<this>` of the layout, marked `borrow-held` as a reference member is: it is bound when the
closure is made, to the object of the member function, and never rebound (a lambda cannot assign `this`). Everything of "Loan-carrying
closures" then applies without a change, since a `this` pointer is a pointer a caller keeps for as long as its frame lives, as a reference
parameter's object is: the call operators' summaries say `(held 0 OFF read)` or `write` for the whole object, the algorithm contracts and the
`std::function` constructor take the closure (`system_effects_callable?`, `derive_lfunctor`), and the pointer's value is the member function's
`this` argument region, which is not `external`.

What that gives, with the checks that make it sound (all by the existing machinery; the fixtures `closures2/this_*.cpp` pin each):

- Accepted: `std::sort`/`count_if`/`for_each`... with a `[this]` comparator or predicate over a vector that is not the object's own storage written by
  the closure; a `std::function` or a local closure that stays in the member function; recursion.
- The object is one region: a closure that writes a member while the algorithm walks another member (`for_each(v.begin(), v.end(), [this](int x) {
  total += x; })`) is refused as `a closure writes memory the caller owns that another argument may reach`, as a write of `v` would be
  (`this_total_refused.cpp`, conservative: the checker does not tell the members of one object apart for held effects), and so is one
  that grows the vector it walks (`this_selfwalk_refused.cpp`). A closure that writes `this` while the algorithm walks the vector of another
  argument that may be the same object is `overlapping mutating call arguments` at the caller (`this_alias_refused.cpp`).
- The closure cannot outlive the object: a `std::function` that holds `this` cannot be returned, stored in a member (the object may be
  copied or moved, and the member would name the old one), a global, a container, the heap, an exception or an out parameter
  (`this_return_refused.cpp`, `this_member_refused.cpp`, `this_global_refused.cpp`, `this_container_refused.cpp`, `this_heap_refused.cpp`,
  `this_throw_refused.cpp`, `this_out_param_refused.cpp`), nor handed to a first-party callee, which could keep it (`this_pass_refused.cpp`: the
  `this` pointer is an argument region of the member function, so the "may keep it" rule applies to it as it does to a local's address). A closure
  struct that holds the address of a local object cannot leave the frame (`this_closure_escape_refused.cpp`,
  `this_local_escape.cpp`: `[this, &x]` returned), and a local object that ended before the call is `use-after-scope`
  (`this_scope_refused.cpp`).

**Heap objects.** A closure that holds the `this` of an object that is not known to be a local or the member function's own object could
outlive it with nothing in the checker saying so: `A* p = new A; auto f = p->mk(); delete p; f();` (also a `unique_ptr` reset or
assignment, `release`, a `shared_ptr` reset, `vector<unique_ptr<A>>::clear`, a callee that deletes, `free`). The checker does not track
the release of heap objects, so a plain reference or a `[&a]` closure over one has the same hole, which is left as it was. For a closure
over `this` it is closed by two refusals: a function that would return such a closure to its caller (an into effect from an argument at a
`<this>` field, `search_modes`) gets no summary, so every caller that makes one from a heap, smart-pointer or container object is refused
(`this_heap_delete_refused.cpp`, `this_uptr_reset_refused.cpp`, `this_closure_value_refused.cpp`); this also avoids the `loan-conflict` errors that a
returned closure's exclusive loan on the object gave for a const read, a second closure or a write (which `mk(A&)` returning a `[&a]` closure also
gives on main: a returned closure's loan kind is not derived from its call operators). And a function that has a closure over this, or a
`std::function`, among its locals refuses a call of `free`, `operator delete` or a deleting destructor, so `delete this` with such a closure
live is refused (`this_delete_this_refused.cpp`).

**A callee that frees the object** (`this_callee_*_refused.cpp`, `this_owner_*_refused.cpp`, `this_algo_*_refused.cpp`). The refusal above was local to the
frame. A frame that makes a closure over this (a local or temporary of a closure type that has the captured `this`; a `std::function` made of it holds a copy) refuses every call that is not provably free-free
(`MayFree`, computed once per module from the call graph), by default, not by a list of what frees:

- A first-party function may free when its body calls `free`, `operator delete`, a deleting destructor or `realloc`, makes an indirect call, or
  calls a function that may (propagated to its callers, so `go -> mid -> die` is found).
- A library call (a `(system)` function or a declaration without a body) is **denied** unless its mangled name parses and **every type it
  spells is plain** (`MayFree.plain_name?`; const members get the same test, since a const member such as `std::map<K,int>::count() const` runs
  the program's `K::operator<`). It is a small structural parser of the Itanium name, not a token match. A plain type is a builtin scalar
  (`void` only as the function's own result or empty parameter list, or as the SFINAE argument of a function template; not as a template
  argument or a pointee of a class), or an instantiation, inside `std`, `std::__cxx11`, `std::__detail` or `__gnu_cxx` (decided by the nesting
  prefix, never by the bare identifier: a program's class named `hash` or `__Del` is not under std), of the identifiers on `TYPE_OK` (vector,
  basic_string, map, set, unordered_*, deque, list, pair, tuple, array, less/greater/equal_to/hash and the other std functors, `unique_ptr` with
  `default_delete`, reverse/normal iterators, the standard streams, iterator_traits and a few nested typedefs) over plain types. Refused: any
  other name (a program class, a base class such as `shared_ptr<Base>`'s `Base`), a function type or pointer to function (a custom deleter,
  a comparator pointer), `shared_ptr`/`weak_ptr` (their deleters are not visible), `function`, `optional`, `variant`, `any`, `bind`,
  `reference_wrapper`, `void` as an element or pointee (`shared_ptr<void>`, `unique_ptr<void, D>`), and any name the parser does not
  understand. A back reference (`S0_`) names something spelled earlier in the same name and checked there; a closure type cut out of the name
  (see below) is the one place where a back reference could name a stripped type. Other calls: a std::function constructor out of library
  names only. **Nothing that allocates, frees, does I/O or takes a callback is allowed**, because the program may replace the global
  `operator new`/`operator delete` (and `malloc`), install a signal handler, a printf specifier, an `atexit` function or a `fopencookie`
  `stdout`, and every one of those runs program code: `operator new` (so `make_unique`, `new` and every allocating std call) is may-free; of the
  standard calls only the non-allocating ones are allowed, decided by the function, its class **and the types the name spells**, not by the name alone
  (`MayFree::nonalloc?`): an iterator or comparison/hash functor class is allowed whole (`less<int>::operator()`, `__normal_iterator`'s operators);
  `operator[]` only on sequences (`vector`, `array`, `basic_string`, `string_view`, `deque`: on a `map` or `unordered_map` it inserts a node); `*` and `->` on a
  `unique_ptr`; the read-only members (`size`, `empty`, `begin`/`end`, `front`/`back`, `data`, `c_str`, `at`, `find`, `count`, `compare`, `get`,
  `lower_bound`, ...) of any plain class; the comparison operators; the read-only algorithms (`find`, `find_if`, `count_if`, `for_each`, `any_of`,
  `min_element`, `equal`, ...); and the algorithms that copy or move elements (`sort`, `reverse`, `fill`, `fill_n`, `copy`, `copy_n`, `iota`, `accumulate`)
  only when every type the name spells is a scalar, or a vector, array, pair or iterator of scalars: an element that is a named class, a string, a vector or a back-reference
  directly inside `vector`/`array`/`pair`/`tuple`/`allocator` is not a scalar (a back-reference may name `vector<int>`), so `std::fill`/`std::copy` over `vector<std::string>`,
  `vector<vector<int>>`, `array<vector<int>, N>`, `pair<int, vector<int>>` and `vector<pair<int, vector<int>>>` are refused (and so, conservatively, `vector<int*>` and `vector<pair<int,int>>`).
  **A frame that makes a closure over this neither throws nor catches**: `__cxa_throw`, `__cxa_begin_catch`, `__cxa_end_catch`, `__cxa_allocate_exception` and the other exception-runtime
  calls are refused before the contract lookup (the destructor of the exception object runs in `__cxa_end_catch`, and `at`, `compare(pos, ...)` and the like throw a
  message-allocating `out_of_range`); an exception unwinding through the frame is not a path that uses the closure (`this_throw_catch_dtor_refused.cpp`,
  `this_at_catch_refused.cpp`, `this_fill_nested_vector_refused.cpp`, `this_fill_nested_pair_refused.cpp`). Constructors, destructors and assignments of the containers and strings, `default_delete::operator()`, `push_back`,
  `emplace*`, `insert`, `resize`, `reserve`, `append`, `reset`, `swap`, `stable_sort` and the like are refused (`this_fill_strings_refused.cpp`,
  `this_copy_strings_refused.cpp`, `this_map_index_refused.cpp`, `this_unordered_index_refused.cpp`, `this_default_delete_refused.cpp`). The closure text of a
  library name is cut out only when it is exactly one closure type (no local class or nested closure inside the cut). The function's own name is checked against that list, so a program function declared in `namespace std` does not pass. **C functions are denied by
  default** (`MayFree::C_OK` is only the pure ones: `mem*`/`str*` without locale or allocation, `ctype`, math): the `printf` family (`%Y` with
  `register_printf_specifier`), `puts`/`putchar` (stdout may be a cookie), `malloc`, `free`, `raise`, `signal`, `atexit`, `exit`, `qsort`, `bsearch`,
  `longjmp`, `fputs`/`fwrite`/`fflush`/`fprintf` and the `__cxa_*` exception functions are not on it (`this_new_replaced_refused.cpp`,
  `this_push_back_realloc_refused.cpp`, `this_printf_spec_refused.cpp`, `this_puts_cookie_refused.cpp`, `this_c_raise_refused.cpp`,
  `this_c_fputs_cookie_refused.cpp`, `this_c_qsort_refused.cpp`). The coverage loss is real and accepted: a member function that holds a closure over this
  and also grows a vector, builds a string or `new`s an object is refused. Also refused, not on any list: `std::thread`, `async`, `call_once`,
  `exception_ptr`, `set_new_handler`, `terminate_handler`, `locale` and facets, a custom deleter. **Standard streams are denied**: `basic_ostream`, `basic_istream`, `basic_streambuf`, `basic_ios`, the string and file streams and the
  `Si`/`So`/`Sd` abbreviations are not on the list, because `os << x` and `os.flush()` call the virtual functions of whatever buffer the stream wraps,
  which may be a program class (`this_stream_virtual_refused.cpp`); the checker cannot tell a local `ostringstream` from a parameter's stream by the call's name, so no
  stream operation is allowed in such a frame. So `unique_ptr<A>::reset`,
  `shared_ptr<Base>::reset`, `vector<shared_ptr<void>>::clear`, `optional<std::function>::reset`, `std::copy` into a vector of shared_ptr,
  `std::map<K, int>::count` with a program key and every `any`/`variant` operation are refused, while `vector<int>::size`/`operator[]`, `std::string::size`/`compare`
  and `std::sort` over ints are not (`this_lib_*_refused.cpp`, `this_plain_calls_*_ok.cpp`).
- **Closures passed to the library must be plain** (`MayFree::closure_plain`): every captured field a scalar or a pointer or reference, and every call operator
  with scalar, pointer or reference parameters (read from the closure's name, since the IR shows a by-value `std::string` as a pointer to the caller's copy) and a scalar
  or void result. An algorithm copies the closure (`for_each` returns it by value) and calls it with elements, so a `[&n](std::string s)` or a closure that captured a string
  allocates inside the library, where the program may have replaced `operator new` (`this_foreach_byvalue_string_refused.cpp`,
  `this_countif_byvalue_string_refused.cpp`, `this_anyof_string_capture_refused.cpp`). `std::plus<std::string>::operator()` and its siblings are allowed only over scalars.
- **A reference to a class parameter must be the call's own element type.** An algorithm's wrapper (`_Iter_pred`, `_Iter_comp_iter`, ...) converts the element to the
  closure's parameter type when they differ, building a temporary that may allocate or run a converting constructor (`find_if` over `vector<const char*>` with a
  `const std::string&`, `[](const W&)` over `vector<int>` with `W::W(int)`, `const pair<const K, V>&` over `pair<K, V>`). The closure text is cut from the name, so the conversion is not
  in the call graph. A closure that takes a class by reference is therefore accepted only when the mangled class text appears in the call's name as a pointee (`P<T>` or `PK<T>`:
  the iterator's element), which compares the spelled types including cv-qualification, and a back-reference parameter (`S6_`) cannot be compared and is refused; scalars,
  pointers and references to builtins need no conversion that runs code (`this_pred_conv_*_refused.cpp`, `this_pred_same_class_ok.cpp`).
- **std::function in such a frame** (`this_stdfn_member_call_refused.cpp`, `this_stdfn_param_call_refused.cpp`). The callable of a `std::function` that is a member, a parameter, a global or a
  result may have been set in another unit, where a handler that deletes the object is invisible to the module's call graph. A call, copy, assignment, `swap` or destructor of a
  `std::function` is therefore may-free everywhere (in a callee's body too), except in a guarded frame on a **local that the frame filled itself from a closure or functor of the
  module** (the template constructor, which `LocalLifetime#stdfn_frame_guard` records per local): there every handler is visible and the call, the drop of its closures and the destructor are judged
  by the call graph. A default-constructed local may be destroyed; `operator bool` reads no callable.
- **Where the callable lives.** libstdc++ stores a callable in the `std::function`'s own 16-byte buffer only when it is at most 16 bytes, aligned to at most 8 and trivially
  copyable; otherwise the constructor allocates (`operator new`, which the program may replace) and the destructor deletes. The guard accepts the constructor of a local
  `std::function` only for plain closures of this module of that size (`MayFree.stdfn_local_storage?`, from the `borrow-layout` sizes: all fields scalars, pointers or references): a larger closure,
  one with a captured class that has a copy constructor, and a functor class of the program are refused (`this_stdfn_heap_closure_refused.cpp`, `this_stdfn_heap_copyctor_refused.cpp`).
  A local loses its "built here" status when its address is used by anything but the `std::function` member calls (a `memcpy` over it, a store of the address, a call
  of another function): `LocalLifetime#stdfn_escaped_slots` (`this_stdfn_memcpy_refused.cpp`). Coverage note: when the closure's text in the constructor's name is written with
  substitutions that differ from its own name (a function with other parameters that repeat a type), the closure cannot be matched and the constructor is refused, so adding an unrelated
  parameter can turn an accepted `std::function` local into a refused one.
- **The std::function signature.** `std::function<R(Args...)>::_M_invoke` converts the arguments to the closure's parameter types, and the result to `R`, inside the library: a class
  on either side (`std::function<int(const char*)>` over a closure taking `const std::string&`, `std::function<int(int)>` over `const Foo&` with a converting constructor, a converted temporary whose
  destructor runs after the call, a class result) is an allocation or program code that the call graph never sees. The guard therefore accepts a local `std::function` only when its signature (`MayFree.stdfn_sig_plain?`, result
  included) has scalar, pointer and builtin-reference types only, and its closure has no class-reference parameter (`@closure_refs`); a scalar-to-scalar conversion is harmless
  and allowed. The same check applies to the call in the frame (`this_stdfn_sig_*_refused.cpp`, `this_stdfn_ret_conv*_refused.cpp`).
- **Weak and interposable functions.** A first-party function defined with `__attribute__((weak))` (the front end's `(weak attr)` marker; a COMDAT copy of an inline function or a
  template is plain `(weak)`) is replaced at link time by a strong definition of another unit, so its body here is not its definition: it is may-free whatever the body says
  (`this_weak_helper_refused.cpp`; `this_inline_helper_ok.cpp` keeps the inline and template helpers analysed). An `alias`, an `ifunc` and a weak declaration have no body in the module and are refused by the
  default for unknown callees. An ordinary external, non-inline function is assumed to be the definition the program links (the usual ODR and link model: no symbol interposition by a preload
  or a second strong definition).
- **`std::move` and friends.** Only the cast signatures (`move(T&&)`, `forward`, `addressof`) are treated as running no code: the three-argument `std::move(first, last, out)` algorithm move-assigns elements (freeing
  buffers through `operator delete`) and goes through the ordinary rules (`this_move_algo_refused.cpp`).
- **Signals and traps (assumed, not modeled).** A handler for an asynchronous signal, or for a trap that the frame's own code does not raise through a call, is assumed not to free objects that the
  frame still uses. In particular floating-point traps (`feenableexcept` with a `SIGFPE` handler that deletes the object and masks the trap) would make plain float arithmetic, `sqrt` and division run program code;
  that is not modeled (refusing float arithmetic in such a frame is not worth its cost). The calls that raise a signal explicitly (`raise`, `kill`, `abort`, `alarm`) and `signal`/`sigaction` are not on the C list.
- **Comparison and hash functors over a class.** `std::less`, `greater`, `equal_to`, `hash` and the arithmetic functors are plain over scalars and pointers only. Over a class (`std::string`, a pair, a
  program class) they are refused, including a container's own `less<std::string>` (`map<std::string, V>`): over any type other than the container's key every comparison or hash builds a temporary through
  `operator new` in library code the call graph never walks (`map<const char*, V, less<std::string>>`, `unordered_set<const char*, hash<std::string>, equal_to<std::string>>`, a pair key), and the real
  mangled spelling of a string key (`NSt7__cxx1112basic_string...`, with the functor's argument a back-reference `S5_` into a substitution table this parser does not keep) cannot be compared with the
  container's key safely, so the identical-key case is refused too. Coverage loss: `size`, `count` and `find` on a `map<std::string, V>`, `set<std::string>` or `unordered_*<std::string>` are refused in a
  frame with a closure over this (scalar-keyed containers are accepted). `this_functor_key_conv_*_refused.cpp`, `this_functor_own_key_ok.cpp`.
- **Namespaces are judged per identifier.** The prefix `St` stands for `std` and `__gnu_cxx` for the library's extension namespace, but a program may declare a class in `__gnu_cxx`
  (`namespace __gnu_cxx { struct hash { ... }; }` used as `unordered_set<int, __gnu_cxx::hash>`): inside `__gnu_cxx` only the identifiers the library defines there are plain
  (`GNU_OK`: `__normal_iterator`, `__ops::_Iter_*`, `__aligned_membuf`, `__alloc_traits`, `new_allocator`, ...); `hash`, `less` and the like are `std` names only
  (`this_gnu_cxx_hash_refused.cpp`, `this_gnu_cxx_less_refused.cpp`). Declaring names in `std` itself is undefined behaviour and is assumed not to happen.
- **Program headers that are marked as system headers.** `(system)` is what EDG says of a header (`#pragma GCC system_header`, a `-isystem` directory, the compiler's own directories); a
  program function defined in such a header is not a library function, whatever it is named (`__gnu_cxx::find`, `extern "C" abs`). `scripts/pathb-dump.rb` passes the real paths of the
  compiler's own include directories (`HostSys.sys_includes`, and `$CUDA_HOME/include`) in `NFCXX_PATHB_TOOLCHAIN_DIRS`, and the back end (`ir_borrow_user_system` in `be/nfcxx_ir.c`)
  adds `(user-system)` to a `(system)` function whose file is under none of them. The checker removes `(system)` and `(user-system)` from such a function at once: it is checked, summarised
  and judged by its body (`MayFree` walks it) like first-party code, never trusted by name or by a declared contract (`this_sysheader_gnu_find_refused.cpp`, `this_sysheader_c_abs_refused.cpp`,
  `this_isystem_gnu_find_refused.cpp`, a vendored `-isystem` directory). The test uses the PHYSICAL file of the declaration (`source_file_for_seq(..., physical_line=TRUE)`), which ignores `#line` directives and GCC linemarkers, so a header cannot take a toolchain header's name (`this_sysheader_lm_abs_refused.cpp`, `this_sysheader_line_abs_refused.cpp`, `this_sysheader_line2_abs_refused.cpp`: both orders of `#line` and the pragma). The consumers of the IR (`pathb-qbe-emit.rb`, `pathb-ir-opt.rb`) ignore `(user-system)` as `(system)`. A preprocessed `.ii` input has no physical headers (every function's physical file is the `.ii`), so all of its `(system)` functions become `(user-system)` and are analysed by body, which usually ends in a refusal: the borrow check of a `.ii` is conservative, and the normal (non-preprocessed) path is unchanged. Assumptions, not checked: a macro that redefines a reserved identifier (`#define __builtin_memmove(...)`) before the standard headers are included puts program code into trusted system inline bodies (undefined behaviour, [macro.names]); a program's own header installed under a toolchain include directory (`/usr/local/include`, `/usr/include/<x>`) is treated as installed library code. The residue: with `--freestanding` or `-nostdinc` no directory is passed and the variable is unset or empty, so
  `(system)` is trusted as before in a freestanding unit (its system headers are the program's own there); a file reached through a symlink out of a compiler directory counts as the
  compiler's (real paths are compared).
- **Two class parameters.** A closure with two class-reference parameters (a two-range algorithm's comparison) needs both to be the same class and the algorithm to have exactly one top-level template argument besides the closure
  (`toplevel_arg_count`): Itanium substitution can hide a second, different iterator type behind `S1_`, so `equal`, `mismatch`, `lexicographical_compare` with a predicate and `lower_bound` with a value and a comparison are refused
  (`this_equal_t_equal_conv*.cpp`; they are also missing a contract today).
- **Two-range algorithms.** A closure with two class-reference parameters (`equal`, `mismatch`, `lexicographical_compare` with a predicate) is accepted only when both are the same class and
  the call spells at most one iterator type: matching each parameter against "some" element type in the name could accept a second range that converts. (`std::get`, `tie`, `optional`,
  `bitset`, `variant` and pointer-to-member closures are not on any list: `this_other_std_types_refused.cpp`.)
- **Unwinding.** The throwing members (`at`, `compare(pos, ...)`) are off the list, a function that throws is may-free, and a program destructor
  (`~Guard`) called from a guarded frame is refused: an exception unwinding through the frame runs the destructors of its locals, and one of them may call the closure
  after the throw has run a replaced `operator new` that freed the object (`this_unwind_guard_refused.cpp`, `this_unwind_guard2_refused.cpp`, `this_string_at_refused.cpp`).
  Init-captures of the pointer (`[p = this]`, `[&x = this->v]`) and a captured raw `A*` are an ordinary pointer or reference capture, not the `<this>` field: they have the plain-pointer gap, not this guard.
  Assumed, not checked: a program that defines a libc or libstdc++ name itself in another unit (`toupper`, `strlen`, `sqrt`, a declared `std::count`) is ISO undefined behaviour and does not happen.
- **Closures.** A closure type in a library call (its text in the name, or the closure struct of the callee's parameters) is replaced by its call
  operators, which join the call graph: an algorithm whose lambda deletes, resets a `unique_ptr<A>` or clears the vector that owns the object
  frees (`for_each(..., [](auto& p) { delete p.release(); })`). A closure that cannot be matched to operators refuses the call.
- **std::function.** A call may reach every closure type that the module makes a `std::function` of (found in the library's
  `_Function_handler`/`_Base_manager` instances), and an unknown callable (a function pointer, `bind`) frees; a copy, assignment, `reset` or
  destructor may free when the destructor of one of those closures does.

The rule is deliberately coarse (a function that holds such a closure and also deletes some other object is refused, and so is `new`/`delete` of a local).
Limits: the list of standard identifiers is fixed, and a plain standard container is trusted not to free the object even when its element is one the list admits
(an element is plain only if it is a scalar, string or another plain instantiation, so it owns nothing of the program's); a frame that makes no closure over
this is not guarded at all (`this_*` closures only: a `std::function` over a reference parameter has the plain-reference gap, and the fixtures of `closures/` keep their
library calls). Not covered: an explicit destructor
call of a class whose destructor is trivial (no call is emitted, nothing is freed), and an object freed through a global owner by a callee the module cannot see.

**The call operator is not a frame that makes the closure.** The guard is for a frame that owns a closure object: a local or
temporary of the closure type, or its own copy of a by-value parameter. `this_closure_frame?` also counted the region of a pointer
argument (`*%N`), which is what the closure is to its own call operator (and to a library wrapper that takes it by reference), but
only while a summary candidate was verified: the check of the same body without a summary has no region and never applied the
guard. So a call operator that calls anything not provably free-free (`v.push_back(x)`, `s + "x"`, `vector<MBlk>::size`) had no
summary for the guard's reason, and its maker was refused for `a call of ...clE..., which has no contract`. The region no longer
counts. Nothing is accepted that was not: the closure is a local of the frame that made it, which is guarded for as long as the
closure lives and judges the operator by the call graph (`MayFree`) at each call that can reach it, so the maker is refused by
its own guard (`closures2/this_operator_body_called_refused.cpp` pins that message), and in the operator's own body the object
is what `this` is to a member function (the plain-reference gap, as before). What changes is that the operator has a summary and
the maker's refusal names the guard.

**Not covered, still refused.** The common first-party shape `S->def_command("x", [this](Call& c) { ... })` hands the closure to a function that
stores it: refused, correctly. `[*this]` (a copy of the object, an unnamed field of class type) keeps no layout. A lambda with a captured
pack or a second unnamed pointer field (none exists in the front end's output) keeps no layout. `delete this` in a function with no closure local is not caught (`delete this; return v;`, as before), and a callee that deletes the object is the plain-reference gap above.
First-party code has `if (--refs == 0) delete this;` in a few reference-counted release functions, none of which builds a closure.

### Library contracts, sixth batch (`tests/pathb-borrow/library6/`)

The census (`scripts/pathb-borrowck-census.sh`, with the callee named in `calls require lifetime/effect contracts`) was read again for the
callees with no contract that can be described soundly, and a list of everyday uses of the containers, strings, views and algorithms was
checked one by one (a function per use, the refusal naming the callee). What was added (`pathb-containers.effects`,
`pathb-string.effects`, `pathb-stdio.effects`; every one has an accepted and a must-reject fixture in `library6/`, `// EXIT:`/`// DIAG:`):

**std::move, std::forward, std::addressof** (`move_forward_ok.cpp`): the same address back, whatever `T` is (nothing of `T` runs), so a
type the checker has no layout for (`std::pair<__int128, __int128>`, a struct with a bit-field) no longer refuses its caller. The result
aliases the argument (`(from-arg 0 0 auto)`: shared for a const object, exclusive otherwise), so returning `std::move(local)` is
`inactive-loan` (`move_return_local_refused.cpp`) and storing the alias in a global is refused. EDG mangles the instance of a template with
a type of internal linkage as `_ZN<n>_INTERNAL_<unit>St7forwardI...`; `system_effects_lookup_name` drops that marker before the templates
are matched (it changes no other contract: only `(system)` functions are looked up).

**erase(iterator) is NOT described** (a first version was, and a review showed it unsound): `erase` needs a dereferenceable iterator of THIS
container, and the checker can prove neither: `m.erase(m.end())`, `s.erase(s.find(missing))`, `a.erase(b.begin())` of another container's
iterator, and erase of `begin()` of an empty container are all undefined (`erase_other_container_refused.cpp`, `erase_end_refused.cpp`,
`string_erase_refused.cpp`). `std::string::erase(iterator)` and `erase(first, last)` are refused for the same reason; `erase(key)` is the way
to write it. `containers/map_erase_iterator.cpp` is the original test again. (A vector's `erase(other.begin())` has the same hole on main,
`vector::erase`/`insert` are unchanged here.) The walk over heap memory (`--heap-use`) knows `erase(iterator)` in its own way, see
"Spans, optionals and erased iterators".

**std::string::insert(const_iterator, char)** (`string_iter_ok.cpp`): the string is taken exclusively and the position is an `ownpos`
argument (a `position`, plus `check_own_position`): it must be exactly `begin()` or `end()` of **this** string, as a temporary of the call
(`slot_origin_callees`: the slot is written by the `(sret ...)` of a library `begin()`/`end()`, possibly through whole-slot copies and the
iterator-to-const_iterator conversion, and named nowhere else). Another string's iterator and `begin() + 90` are refused
(`string_insert_other_refused.cpp`, `string_insert_offset_refused.cpp`); a stale reference is `loan-conflict` (`string_insert_stale_ref.cpp`).

**std::string_view comparisons and searches** (`pathb-string.effects`, `string_view_ok.cpp`): `compare`, `starts_with`, `ends_with`,
`find`, `rfind`, `find_first_of`, `find_last_of`, `find_first_not_of` and `find_last_not_of` with a view, a character, a `const char *`
(`cstr`) or a `const char *` and a count (`(counted char 3)`) argument. The view's pointer is `uses`d, and the second view of a two-view call is
a by-value argument whose pointer is used too, so a view of a string that ended is `inactive-loan` (`string_view_dead_string.cpp`) and one of
a string that was appended to is `loan-conflict` (`string_view_stale_string.cpp`); a `const char *` is read to its terminator
(`string_view_cstr_uninit_refused.cpp`) or for a count that must fit the local array it names (`string_view_counted_past_refused.cpp`).
The comparison operators of two views and `char_traits::find` are checked from these (their bodies are inferred).

**Algorithms over scalar ranges** (`algo_scalar_ok.cpp`): `std::count`, `max_element`, `min_element`, `remove`, `unique`, `iota`,
`lower_bound`, `upper_bound` and `binary_search` over a `std::vector`'s or `std::string`'s `__normal_iterator` range, with no callback.
Two new template modes and one new check (the checker only; `system-effects` is never seen by the QBE emitter):

- `sbyval "PREFIX"` is `byval`, and the iterator's element must be a **builtin** arithmetic type named by one Itanium letter in the iterator's
  symbol (`Pi`, `PKc`; an enum lowers to `int` in the layout but is a name in the symbol, and `operator==`/`operator<` of an enum can be program
  code: `algo_enum_refused.cpp`, `algo_enum_max_refused.cpp`), so only built-in comparisons and assignments run on the elements, never an
  operator of the program or of `std::string` (`algo_user_operator_refused.cpp`, `algo_string_elements_refused.cpp`, `algo_pointer_elements_refused.cpp`). `scalar` (a
  `const T &` value) and `svalue` (a by-value value) require a builtin `T` in the function's symbol (`system_effects_builtin_targ?`), so a class
  with a conversion operator and an enum with a comparison against `int` are refused (`algo_value_class_refused.cpp`, `algo_enum_value_refused.cpp`).
- **Ranges are exactly `begin()` to `end()` of one object** (`SYSTEM_TIED`, `check_tied_range`, `exact_iterator_owner`): both iterators must be
  temporaries of the call written by a library `begin()` and an `end()` (first a begin, last an end, found in the IR by `slot_origin_callees`),
  and their pointers must be owned pointers under a loan of the same local or argument place with no element tag. `begin() + k`, a named or
  incremented iterator, a result of `find`, a reversed pair, two containers, two iterator parameters and an element of a nested vector are
  refused (`algo_offset_begin_refused.cpp`, `algo_reversed_refused.cpp`, `algo_two_containers_refused.cpp`, `algo_nested_elements_refused.cpp`),
  so the extent is the object's. (Provenance alone cannot tell `begin() + k` from `begin()`: the moved pointer has the same origin.) The
  third batch's `sort`, `find`, `fill`, `copy` and `accumulate` keep `byval` and are not tied (changing them would refuse code that passes today).
- A stale iterator is `loan-conflict` (`algo_stale_iterator.cpp`), the elements written by `iota` conflict with a live reference
  (`algo_iota_ref_conflict.cpp`), and an iterator result of a vector that ended is `inactive-loan` (`algo_dead_vector.cpp`).

**std::unique_ptr moved into a container** (`unique_ptr_vector_ok.cpp`): a `std::unique_ptr` whose layout is a single pointer (the default
or any empty deleter; a deleter with state adds a field, `unique_ptr_stateful_deleter_refused.cpp`) holds only the pointer to its heap object,
which every way in (the constructor from a pointer, `reset`, `release`) takes as external memory, so the `move` mode (`push_back(T &&)`,
`emplace_back`, a map's `operator[]` value assignment) accepts one. `emplace_back(&local)` is still `a pointer kept by a call may hold a
local address` (`unique_ptr_emplace_local_refused.cpp`). **A hole on main was fixed on the way**: the constructor from a pointer was matched by the infix
`vEEPS` (a class pointee, `PS0_`), so `std::unique_ptr<int> p(&local)` of a scalar pointee (`Pi`) was not described and was accepted
(inferred from its body), and a vector of such pointers with it; the infix is now `vEEP` (`unique_ptr_scalar_local_refused.cpp`).

**Smaller ones**: `std::istringstream(std::string &&, openmode)` (the string is written: a pointer into it that is used afterwards is
`loan-conflict`, `istringstream_move_conflict.cpp`) and `std::vector::shrink_to_fit()` (the write of `reserve`, `shrink_to_fit_stale_ref.cpp`).

**Known gaps** (each is the current behaviour, not a contract):

- `std::string_view(ptr, n)` (a main contract) does not tie `n` to the buffer: `std::string_view(s.data(), 1000)` is accepted, and the new
  searches then read out of bounds (`known_string_view_length_accepted.cpp`). The view reads trust the view they are given.
- `std::vector::erase(it)`/`insert(it, ...)` (main) accept the iterator of another vector, `end()` or an offset; unchanged here.
- Heap ownership of `std::unique_ptr` is untracked on main (double `reset`, `release` then use, `delete` of a released pointer, two owners of
  one pointer taken from `get()`): a `unique_ptr` is "a pointer to external memory", so moving it into a container is as sound as that.
- The third batch's `std::sort` and `std::find` (and `fill`, `copy`) over vectors of any element type, and `vector::shrink_to_fit` /
  `reserve` for any element type (relocation), still trust the element's operators and special members; the new algorithms accept scalars only.
- `emplace`/`insert` with a string literal argument, `std::make_unique<std::string>("lit")` (the `std::forward` of a reference to a
  character array has no effective contract: the call stays refused), `std::array`, and the range forms of `erase`
  stay refused.

**Census** (`scripts/pathb-borrowck-census.sh` with the callee named in the refusal, a temporary patch not committed; the gate view with the
eight effects files, `-j 2 -t 900`, the 90 first-party files that finished before, of 154; 83 dumped). Refused functions 2582 -> 2536 (-46),
checked 4784 -> 4275 (the functions with a contract are no longer walked), 0 errors before and after, no check exit 1, 2 or crash, every
file keeps its exit status (75 exit 3, 8 exit 0), and no file gained a refusal. (Before the review fixes the drop was 59: `erase(iterator)` and the offset-tolerant algorithms were accepted.) Most of the census's top callees are left (above); the drop is
`std::forward`/`std::move` of first-party structs and the `std::unique_ptr` moves. `tests/pathb-borrow/run.sh` passes
1797, `tests/pathb-ir/run.sh` and `tests/borrowck/run.sh` pass, and the mrbbc closed-world build of the checker gives 3412 of 3413 cases the
same stdout, stderr and status as CRuby (the other is the `no_such_file.ir` stderr difference).

**Not added, and why.** The big groups of the census are left on purpose: the free `std::copy`/`__copy_move*`/`uninitialized_copy` family and
`_M_realloc_insert` (the fifth batch's reasons: the extents of the two ranges cannot be stated, and the copied elements may hold an address),
`std::optional` payload construction and destruction (the payload is a union the layouts do not name, and `operator*` would need the engaged
flag), `std::vector<bool>` (`_Bit_reference` and `_Bit_iterator` are pointer-holding proxies: they need loans like an iterator's), the string
internals `_M_mutate`/`_S_copy`/`char_traits::copy` (counted copies whose bounds the callers establish; only the members that call them are described),
and a first-party function that itself has no summary (`nfcpoly::detail::Var::Var(Var &&)`, `nfcuop::Match::operator[]`).

### Library contracts, seventh batch (`tests/pathb-borrow/library7/`)

The census (`scripts/pathb-borrowck-census.sh`, with the callee named in `calls require lifetime/effect contracts`) was read once more,
and the candidates of the plan were tried one by one (a function per everyday use, the refusal naming the callee). Most of the list already
passed on main (`std::to_string`, `std::stoi` family, `std::getline`, `snprintf` with string arguments, the `std::map`/`std::set`/
`std::unordered_map` lookups and insertions of plain keys and values, `std::pair` and `std::tuple` of scalars, `std::min`/`std::max`/`std::abs`/
`std::swap` of scalars, and the inserters of scalars). What was missing, and is added (`pathb-libc.effects`, `pathb-stdio.effects`,
`pathb-string.effects`, `pathb-stdlib.effects`; each has an accepted and a must-reject fixture in `library7/`):

**<math.h> over scalars** (`math_ok.cpp`, `math_uninit_refused.cpp`): `sqrt`, the trigonometric, hyperbolic, exponential and logarithmic
functions, `pow`, `atan2`, `fmod`, `hypot`, `fmin`/`fmax`, `copysign`, `round`, `rint`, `cbrt`, `ldexp`, `lround`/`llround`/`lrint`, in their
`double` and `float` forms (`fabs`, `floor`, `ceil`, `trunc` were already there). They read and write no program memory; the domain and range
errors set `errno`, the thread-local slot `__errno_location` names, which holds no local address (the trust of `strtod` and `std::stoi`), and
raise floating-point status flags, which the checker does not model. The ones that write through a pointer (`frexp`, `modf`, `remquo`,
`sincos`) are not described. An uninitialized argument is reported as for any value.

**Stream inserters** (`pathb-stdio.effects`): `operator<<(const void *)` takes the pointer as `(addr void)` (the place must be live and its loans
active: a pointer to an object that ended is `use-after-scope`, `ostream_pointer_dead_refused.cpp`; no byte is read and nothing is kept);
`operator<<(std::string_view)` has **no contract** (a first version used `byval-deep`, and a review showed it accepts a view of
uninitialized bytes and one longer than its buffer: the deep read checks neither): `ostream_string_view_*_refused.cpp`. Not
detected-and-refused any more means refused outright. The `<iomanip>` manipulators with an argument (`setw`, `setprecision`, `setfill`, `setiosflags`, `resetiosflags`, `setbase`) store a one-field
struct of scalars into the stream's `ios_base`, which an inferred body cannot reach (it goes through the virtual base's offset in the vtable),
so the inserter has a contract (`iomanip_ok.cpp`). The `ios_base` manipulators (`std::hex`, `std::fixed`, `std::boolalpha`, `std::left`, ...) are
passed to `operator<<(ios_base &(*)(ios_base &))` and `operator>>` with the existing `(manipulator void)` mode: only a library function
named directly in the call is accepted, so a manipulator of the program (which could keep the stream's address) and a function pointer
held in a variable are refused (`iomanip_user_manipulator_refused.cpp`, `iomanip_pointer_manipulator_refused.cpp`). `is >> std::ws` stays
refused (`ws` is a declaration with no definition in the module, so it is not a library function the checker can name).

**std::string, counted overloads** (`string_counted_ok.cpp`): `insert(pos, const char *, n)`, `replace(pos, len, const char *, n)`,
`replace(pos, len, n, c)`, `replace(pos, len, string, pos2, n)`, `insert(pos, string, pos2, n)`, `assign(n, c)`, `assign(string, pos, n)` and the
const `find(const char *, pos, n)` (`counted`, so a count past a local array, `string_counted_past_refused.cpp`, and uninitialized
characters, `string_insert_uninit_refused.cpp`, are reported; a pointer into the string that is used after the write is `loan-conflict`,
`string_insert_stale_pointer_refused.cpp`). `std::char_traits<char>::copy` and `move` (std:: and `__gnu_cxx::`; the sixth batch left them out) are `memcpy` and `memmove`
(`char_traits_ok.cpp`, `char_traits_past_refused.cpp`, `char_traits_uninit_source_refused.cpp`), `char_traits<char>::find` reads its count like
`memchr` and returns an unknown pointer, and `std::__throw_out_of_range_fmt(const char *, ...)` is NOT described (a first version used the `printf` tail rule, which accepts `"%s"` with an int
and a format with missing arguments: `throw_fmt_*_refused.cpp`).

**std::less<T *>, error categories** (`pathb-stdlib.effects`): `std::less<P *>::operator()` (`(system-effects "_ZNKSt4lessIP" "EclE" ... addr addr addr)`:
only pointer instantiations, whose comparison is built in) orders two pointer values and reads neither object (`less_pointer_ok.cpp`; a dead
object's address is `use-after-scope`, `less_pointer_dead_refused.cpp`); it is what `std::string::_M_disjunct` calls. `std::system_category()` and
`generic_category()` return static objects of `libstdc++.so` (an external result), and `std::error_code`'s `operator==` reads two `error_code`s, so
`std::error_code(errno, std::system_category())` is accepted (`error_code_ok.cpp`). A category object of the program's own has virtual
members and is refused where it is destroyed (`known_error_code_local_category_refused.cpp`).

**std::map and std::unordered_map `insert_or_assign(key, value)`** (`pathb-stdlib.effects`, `map_assign_ok.cpp`): the key is copied (or moved from) and the
mapped value assigned from the forwarded argument, under the `move` rule of `operator[]`'s assignment: a scalar that is not a pointer, a
`std::string`, a plain struct, or a pointer that is external or null. A pointer to a local (`map_assign_local_pointer_refused.cpp`), a struct holding one
and a `std::string_view` (`map_assign_view_refused.cpp`) get no contract, and a reference to a mapped value that is used after the call is
`loan-conflict` (`map_assign_stale_iterator_refused.cpp`).

**std::regex_traits<char>::value** (`pathb-stdlib.effects`, `regex_traits_value_ok.cpp`): libstdc++'s body is `istringstream is(s); is >> std::hex >> __v;`
and reads `__v` only when the stream did not fail. Once the manipulator contract let the function be checked it was an `uninitialized: __v` error
(a false positive, found on `lib/ast/cmake/nfcast_cmake_vm.cpp`). Extraction contracts keep needing an initialized target (`write`: a failed extraction
may leave it unchanged, `fstreams/ifstream_extract_uninit.cpp`, `extract_uninit_still_refused.cpp`), so the function has a contract of its own
(scalar arguments, `may-throw`).

**Known gaps** (each is the current behaviour, not a contract):

- `insert_or_assign`'s hint overload `(const_iterator, key, value)` has four parameters, the contract three: it is not matched and stays refused
  (`map_assign_hint_refused.cpp`).
- `std::char_traits<char>::copy(&s[0], p, n)` into an owned string with `n` past its size is accepted (the destination has no extent), and so is
  `s.insert(0, p, n)` / `replace` with a local pointer `p` whose `n` bytes are read from an owned or external region of unknown extent.
- A `counted` read through a pointer into an owned buffer has no extent: `s.insert(0, t.c_str(), 1000)` and `s.find(t.c_str(), 0, 1000)` are accepted, as
  `s.append(t.c_str(), 1000)` is on main (the count is checked against a local array only). A `std::string_view` built with
  `string_view(ptr, n)` and printed has the same hole (the view constructor does not tie `n` to the buffer, sixth batch).
- `std::char_traits<char>::copy(&s[0], s.c_str() + 1, 3)` (two ranges of one owned buffer) is accepted: overlap is refused only between local places, as for
  `memcpy` on main. `copy(a + 1, a, 4)` on a local array is refused (`overlapping mutating call arguments`).
- `std::array` (`operator[]`, `at`, `front`, `data`), `std::optional` `operator*`/`value`/`value_or` (the engaged flag is not tracked, and a batch-4 fixture
  keeps a disengaged read refused), `std::pair<std::string, int>("lit", n)` (the `std::forward` of a character array reference still has no
  effective contract), `std::minmax` (a pair of references to its arguments), `vector<pair<..>>::emplace_back(a, b)` and `i >> std::ws` stay refused.
- `std::less<T *>` is described for every pointee, including a function pointer or a pointer to a class with an overloaded `operator<` (the
  comparison of two pointers is built in, whatever the pointee).

**Census** (`scripts/pathb-borrowck-census.sh` with the callee named in the refusal, a temporary patch not committed; the gate view with the
eight effects files, `-j 2 -t 900`; origin/main with the fifth batch (before #2730) against this branch, the 99 first-party files, of 154, that both runs finished,
91 dumped). Refused functions 2983 -> 2876 (-107), checked 4845 -> 4861, 0 errors before and after, no check exit 1, 2 or crash, every file keeps
its exit status (83 exit 3, 8 exit 0), and no file gained a refusal. The drop is the `<math.h>` calls, the stream inserters, `std::less<const char *>`
(`std::string::_M_disjunct`) and the error categories. `tests/pathb-borrow/run.sh` passes 1922 (after merging #2730), `tests/pathb-ir/run.sh` and `tests/borrowck/run.sh`
pass, and the mrbbc closed-world build of the checker gives 3412 of 3413 cases the same stdout, stderr and status as CRuby (the other is the
`no_such_file.ir` stderr difference).

### Library contracts, tenth batch (`tests/pathb-borrow/library10/`)

Chosen from a census of 236 first-party files (the ones under 60 KB that the front end lowers), by the number of functions
each missing summary blocks through its callers.

- `_Base_bitset<N>::_M_getword(pos) const`: a read of the bitset's words, by value (`bitset::operator[] const`, `test`).
  The non-const one returns a reference into the bitset and has no contract.

**Not added.** `__copy_move<..>::__copy_m` and `__copy_move_backward<..>::__copy_move_b` are still the largest library
group of this census. A template `(args heap heap heap)` for them was tried and makes the callers of `std::copy` over a
vector's elements check, but it accepts what the fifth batch refused on purpose: a copy into raw storage that is too
small or freed (`library5/uninit_copy_heap_refused.cpp` then stops at another diagnostic only because its source is a
local). It was taken out again; the sound form is still a count taken from `last - first` (the ninth batch's note).
Also open: `vector::insert` of a range, `std::u16string` (the `char_traits<char16_t>` bodies are defined, and a counted
contract is not checked against a defined function), and `std::function` (`no layout of (union "_ZSt9_Any_data")`; the layout is there since "Union objects", the callables' managers still call functions without contracts).

**Census** (`scripts/pathb-borrowck-census.sh -j 4 -t 300`, CRuby, the gate view; the 267 first-party files under 60 KB, before and
after the changes of this branch: success through an `&&` chain, arrays filled by a counted loop, the pointers handed over by reference
and this batch). The 236 files both runs lowered: inferred 23549 -> 24259, checked 27436 -> 27942, refused 18198 -> 17682, errors 4 -> 0
(the four were false: a value set under a success chain, and arrays filled by a loop); no file gained a refusal, and the three files
that ended with exit 1 now end with 3. Not dumped 31 -> 18: the census's include directories, and `tools/cmake/presets.cpp`, which
failed an assertion of the front end (a thrown aggregate with constants, fixed in `3rd/edg`). Of the 13 files checked for the first
time, one has errors: `tools/edg-tidy/ext/misses.cc`, two `loan-conflict`s in `macro_shapes` (`out` and `t`). The one on `t` was
false and is gone with "Const views of a non-const accessor" (249 files: errors 2 -> 1, every other count and every exit status
unchanged). The one on `out` stays: `out.find(w)` while the loop's mutable iterator over `out` is live, and the two references the
body then holds (`entry.second` written, `used->second` read) are the same object when a macro mentions itself.
`tests/pathb-borrow/run.sh` passes 2562, and `tests/borrowck/run.sh`, `tests/pathb-ir/run.sh`, `tests/pathb/run.sh` and `tests/run.sh`
(Path B, 104 cases) pass.

**System calls and clocks** (added after the batch, from the census's list of library callees without a contract that a
first-party function calls): `std::chrono::steady_clock::now()` and `system_clock::now()` (the result is one integer, written
whole), `std::thread::hardware_concurrency()`, `flock`, `sysconf`, `pipe2` (as `pipe`: the descriptors are written where it returns
zero), and a directory stream (`opendir`, `fdopendir`, `readdir`, `closedir`, `dirfd`), which is external memory as a `FILE` is: a
use of the stream or of an entry after `closedir` is not found. Still without one: `fcntl` and `ioctl` (variadic, the third argument
is a pointer or an integer by request); `std::ctype<char>::tolower` (an inline virtual call) has one since the next paragraph. `library10/system_ok.cpp`,
`pipe2_unchecked.cpp`, `dirent_dangling.cpp`.

**Locales, hashing and the smaller library callees** (from the same list of a later census, `c14`: 267 first-party files).
- *A vector of pointers built from an initializer list* (`std::vector<const UOp *>{x, y}`, 32 callers in `lib/uop`). The `ilist` mode
  took elements whose copy keeps no address, and so no pointer. A pointer element is now taken as `push_back` takes one (`keep`): the
  constructor copies the list's pointers into storage the checker does not track, so each pointer of the list's array must be external
  or null at the call (`check_kept_list`: the array is the local the list's pointer points into, every one of its bytes must be a
  pointer the state knows, and a list's pointer of unknown provenance is refused). That is all the vector machinery can say: the
  vector's elements are external memory when they are read back, so a list with the address of a local is refused (`a pointer kept
  by a call may hold a local address`), not followed. A function that puts its own pointer parameters in the list is checked, and
  gets no summary in the gate view (a summary's pointer argument is the caller's memory, which may be a local), as with `push_back`.
  `library10/ilist_ptr_ok.cpp`, `ilist_ptr_dangling.cpp`, `library5/vector_ptr_ilist_refused.cpp`.
- *Arrays of a class with a destructor.* `__cxa_vec_ctor(array, N, size, ctor, dtor)` was N calls of the constructor only where
  `dtor` was null. The helper runs `dtor` only when a constructor throws, and the constructor must not, so a destructor argument is
  accepted. `__cxa_vec_dtor(array, N, size, dtor)` at the array's end, and `__cxa_vec_cleanup` on the unwinding path, are N calls
  of the destructor (`element_destructor`: N and the size constant, N at most 64, a destructor with a summary of one argument that
  does not throw), each applied with the destructor's own summary as a call the program wrote would be: a destructor that writes
  through a pointer the element holds is checked against what the pointer names at the array's end. An array has no drop
  obligation, so nothing is asked of the order of the calls. A count that is not a constant (`new T[n]`: `__cxa_vec_new`), a
  destructor without a summary or one that may throw stay refused. `library10/array_dtor_ok.cpp`, `array_dtor_dangling.cpp`,
  `array_dtor_element_dangling.cpp`.
- *Locales.* `std::locale`'s copy constructor (it shares the implementation and counts the reference), `std::locale::id::_M_id()`,
  `std::use_facet` of `std::ctype<char>` and `std::collate<char>`, and the ctype facet's `tolower`, `toupper`, `narrow`, `widen` (of one character: an inline call of the
  virtual `do_*`, so may-throw and open) and `is`. A facet is a reference counted object of the locale's
  implementation, external memory as what a `shared_ptr`'s `get()` gives is: the members take it as external memory only, and a use
  of a facet after the last locale that holds it ended is not found. `library10/locale_ok.cpp`, `locale_dangling.cpp`,
  `locale_copy_dangling.cpp`, `locale_id_local_refused.cpp`.
- *Others.* `std::_Hash_bytes` and `std::_Hash_impl::hash` (a counted read: `std::hash<std::string>`; `hash_dangling.cpp`),
  `_Prime_rehash_policy::_M_need_rehash` and `_M_next_bkt` (libstdc++.so; they set the policy's threshold through a const object, so
  the policy is written; `rehash_dangling.cpp`), `std::thread::join` (`thread_join_dangling.cpp`), `__assert_fail`, `__signbit`
  and `__signbitf`, `__cxa_throw_bad_array_new_length` and `std::__throw_regex_error` (`regex_error_ok.cpp`).

Not described. `std::_Optional_base_impl<T, ...>::_M_get` is the body of `operator*`, `operator->` and `emplace`: it casts the
(empty) base down to the optional that holds it, which no body check follows (`local access is outside its storage range`), and a
contract for it would be the one `scripts/pathb-optional.effects` gives `operator*`: the address of the payload, with nothing said
of the engaged flag. The gate view claims that each read is of an initialized object and leaves that file out for this reason
("Spans, optionals and erased iterators"); the driver view has the file, where `operator*` and the others are trusted and `_M_get`
is not reached. `fcntl` and `ioctl` stay out (variadic, the argument's meaning depends on the request). `__dynamic_cast` returns a
pointer into its argument at an offset the contract language cannot state, `std::_Rb_tree_rebalance_for_erase` relinks nodes
through pointers no argument names, and `__cxa_vec_new`/`__cxa_vec_delete` allocate and release the array as well (with a count
that is seldom a constant). Most of the
frequent callees without a contract are not library functions at all but functions of the program, or inline library templates
(`<regex>`'s `_State`, `_Compiler` and `_Executor`), whose own body got no summary for another reason.

**Census** (`scripts/pathb-borrowck-census.sh -j 4 -t 300`, CRuby, the gate view, the same 267 first-party files before and after;
249 lower): inferred 27813 -> 28395, checked 31801 -> 32572, refused 20031 -> 18838, errors 0 -> 0. No file gained a refusal or an
error or changed its exit status, and 47 files have fewer refusals. Of the callees a function was refused for, the list's
`std::vector<const UOp *>` constructor (32), `__cxa_vec_dtor` (21), the locale and facet functions (about 370 lines of `<regex>`'s
instantiations name one of them) and the others above are gone; `_Optional_base_impl<std::string, ...>::_M_get` (39) stays.

### Library contracts, ninth batch (`tests/pathb-borrow/library9/`)

Chosen from the candidates the eighth batch left open (`std::array`, `std::optional`, `std::minmax`, `vector<pair<..>>::emplace_back(a, b)`, by-value `std::string_view`,
`__copy_m`), each re-checked against the checker and libstdc++ (GCC 13 headers: `<array>`, `<optional>`, `<bits/stl_algo.h>`, `<bits/stl_pair.h>`,
`<bits/vector.tcc>`) before any contract was written; only the ones that could be stated soundly landed.

**Landed**

- `std::pair<const A &, const B &>(const A &, const B &)` (`_ZNSt4pairIRK..EC1ES`, `EC2ES`): the two members are the arguments' addresses, `(into 0 0 (from-arg 1 0 shared))`
  and `(into 0 8 (from-arg 2 0 shared))`. libstdc++'s constructor only stores the two references (`pair(const _T1& __a, const _T2& __b) : first(__a), second(__b)`); nothing is read or
  written through them and it cannot throw. The match is structural on the mangled name (`pair<const T &, const T &>` of a builtin `T`, `IRK<letter>S1_E`): a pair with a pointer-valued member (`pair<const int &, const int *>`) holds the value, not the argument's address, and an earlier looser pattern gave it a false `inactive-loan` error (`pair_ptr_member_*_refused.cpp`).
- `std::minmax(const T &, const T &)` of a builtin `T` (one template per builtin letter, `_ZSt6minmaxI<letter>ESt4pairIRK..`): the result pair's members are each *either* argument,
  `(into 0 0 (from-arg 1 0 shared)) (into 0 0 (from-arg 2 0 shared)) (into 0 8 ...) (into 0 8 ...)`; both arguments are read. The pair is a value of references, so it is valid while
  both arguments are: a dead local (`use-after-scope`), a pair of temporaries (`use-after-scope` at the use), and the pair returned from the function that made it (refused) are
  rejected (`library9/minmax_*.cpp`). A class `T` has no contract: `minmax` calls the program's `operator<`. Two checker changes make this expressible:
  (1) several `into` effects for the **same** destination pointer are now a union (the second used to overwrite the first, which would have kept only one of the two sources);
  (2) the "sources of one argument must be disjoint" check of a contract no longer applies to the *same* shared, non-owned range named twice (two shared loans of one range coexist; other overlaps stay refused, `returned/two_offsets_overlap.ir`).
  `std::min`/`std::max` already had inferred two-source summaries. `std::minmax` of an initializer list, or with a comparison, is still refused.
- `std::vector<std::pair<A, B>>::emplace_back(a, b)` (`library9/emplace_pair_*.cpp`): `(args write copy copy)`. Accepted only when the element is a `std::pair` with no reference member (a reference member is a pointer in the layout, so a pair with a pointer member must have no `R`/`O` in its template arguments: `vector<pair<const int &, const int &>>::emplace_back(a, b)` would keep the locals' addresses, `emplace_ref*_refused.cpp`) whose members are pointers, a scalar,
  a `std::string` or a plain struct (no pointer, reference or view member), and every argument is a scalar, a string literal or a pointer (a pointer is `keep`: it must be external or null, as for
  `vector<T *>::emplace_back`). A `std::string` argument is not described: the name pattern cannot tell an lvalue (copied) from an rvalue (moved from). A `std::string_view` member
  (`pair<int, string_view>`) is not described. The vector's usual invalidation applies (`emplace_pair_invalidate_refused.cpp`: a reference taken before the call is a `loan-conflict` after it).
- **A soundness fix found on the way.** The one-argument `vector<T>::emplace_back` contracts copied their argument as an element whatever `T` was, so
  `std::vector<std::string_view> v; { std::string s(...); v.emplace_back(s); } v[0]` was *accepted* (the element keeps `s`'s buffer address), and so was
  `vector<std::reference_wrapper<int>>::emplace_back(local)`. Every `vector::emplace_back` contract now requires the element to keep no local address whatever it is built from: a pointer
  (bounded by `keep`), a type whose copy keeps none (a scalar, a `std::string`, a plain struct), the argument's own type (`unique_ptr` moved in), or a `unique_ptr` built from an external
  pointer (`system_effects_emplace_element?`). `library9/emplace_view_refused.cpp` and `emplace_refwrap_refused.cpp` are the former false acceptances, now refused. Not fixed: the
  same hole in `std::deque::emplace_back` (its element type is not recoverable from the deque's layout the way a vector's is; still `copy`/`move` on any element).

**Not added, and why**

- `std::array<T, N>` (`operator[]`, `at`, `front`, `back`, `data`): re-examined, still unsound to describe. Its elements are bytes of the object itself, and `(from-arg K OFF KIND)` names one
  offset, so `a[1] = 3; return a[2];` would read element 0's initialization for element 2. The checker's own *ranged* pointer would be the right result, but a read through one requires
  every byte of the range initialized and a write through one initializes nothing (`## Array indexing`), so `std::array<int, 4> a; a[0] = 1; ... a[0]` (safe code: each element is written
  before it is read) would become a checker **error**, not a refusal. `at` also calls `__throw_out_of_range_fmt`, which has no contract. Needs a ranged form whose reads refuse (not
  error) on bytes that are not initialized, and which initializes per-element on a constant index; left for a checker change.
- `std::optional` (`operator*`, `operator->`, `value`, `value_or`, `has_value`, construction and destruction of an engaged payload): `_M_is_engaged` has had a contract since the fourth batch (`optional_dead_flag.cpp`).
  The payload is a union the layouts never claim initialized, so a read through `_M_get` is refused by the checker's own initialization tracking, not by a missing contract;
  describing it would need the engaged flag tracked as a fact (`*o` of a disengaged optional is a read of uninitialized bytes, which `library4/optional_disengaged_deref_refused.cpp`
  keeps refused). `value()` / `value_or()` check the flag themselves, but their result is a reference into a payload the layouts do not name; destruction of an `optional<std::string>` runs
  `std::destroy_at` of a field, which `heap` refuses. No change.
- A `std::string_view` parameter taken **by value**: a callee that reads through the view's pointer (`s[0]`, `s.data()[i]`) has no inferred summary, deliberately
  (`byval_deref_refused.cpp`, "a pointer a by-value argument holds is never read as external memory in a summary body"): the view's length is not tied to the buffer, and a `byval-deep`
  form checks only the caller's side, so a body reading past the length would be accepted (the sixth batch's review found exactly that for `operator<<(string_view)`). Unchanged.
- `std::__copy_move<..>::__copy_m<T, T>` and the `memmove` family over raw pointer ranges: the extents of the source `[first, last)` and the destination are a pointer difference no
  contract form names (the fifth batch's reason, unchanged). A sound form would be `(args (counted-range-of 0 1) ...)`, i.e. a count taken from `last - first`, with the destination
  checked against it; that is a new argument form in all three call-effects parsers, not a contract.

**Census** (`lib/poly`, 13 files, 2 do not dump): inferred/checked/refused 2594/3003/2133 -> 2591/2999/2129, errors 0 before and after, no file changed its exit status (11 exit 3). Only
`nfcpoly_c.cpp` moved (refused 145 -> 141): the `emplace_back(free_userdata, userdata)` of a `vector<pair<void (*)(void *), void *>>` is now contracted, so its four library
instantiations (`emplace_back`, `_M_realloc_insert`, `construct_at`, `allocator_traits::construct`) are no longer walked. No function became checked: the batch's
candidates are rare in first-party code, and the large ranked groups are not library contracts at all (the eighth batch's ranking).

Verification: `tests/pathb-borrow/run.sh` (2108 pass), `tests/pathb-ir/run.sh`, `tests/borrowck/run.sh` pass, and the mrbbc closed-world build of the checker gives 3412 of 3413 cases the
same stdout, stderr and status as CRuby (the other is the `no_such_file.ir` stderr difference); the accepted fixtures were compiled and run under `-fsanitize=address,undefined`
(clean), and the rejected ones that really dangle (`minmax_dead_refused`, `minmax_temp_refused`, `emplace_refwrap_refused`) are reported `stack-use-after-scope` by ASan.

### Library contracts, eighth batch (`tests/pathb-borrow/library8/`)

The census (`scripts/pathb-borrowck-census.sh`) was run on all 154 first-party files of origin/main with a local patch (not committed) that names
the callee in `calls require lifetime/effect contracts: CALLEE` **and** lists every callee of the refused function that has no summary (a static
walk of its body, `FNMISSING` lines), so the refusals could be ranked two ways: by the first callee the checker stopped at, chased through the refused
functions below it to the root that has no body or no summary (`root`), and by the number of refused functions that call a callee at all.

**The census of origin/main (cf26a4fc0)**: 154 first-party files, 17 do not dump (a third-party header is not in the checkout), 9 exit 0, 122 exit 3, 6 time out at the
900 s limit on a loaded machine (`lib/ast/nfcast_tier.cpp`, `lib/ffi/nfcffi.cpp`, `lib/uop/nfcuop_cgen.cpp`, `lib/uop/nfcuop_tinygrad.cpp`, `lib/ast/cmake/nfcast_cmake_gen.cpp`,
`tools/pathb-ptx-emit/check_prove.cpp`); 15276 functions checked, 11890 refused, 2 errors (the known ones of "Census triage: first-party errors"). Of the 12013 refusals
listed (one per function and file), 11669 name a callee without a summary and 344 stop at something else (`contracted calls require direct function symbols` 165, `memory call arguments require known
local provenance` 32, `a reference member reaches external memory that another argument may reach` 28, ...). By name, 5143 of the refused functions are libstdc++ instantiations
and 6870 are first-party. So the answer to "how much could be checked" is: about 56% of the functions the checker is given are checked today, **9 files of 154 exit 0**, and the rest is not
a long list of library contracts: the ranking below is flat and led by first-party functions.

*Ranking 1, by root* (1583 distinct roots; the 40 below cover 4929 of the 11669 functions that name a callee; the callee the checker stopped at in a refused function, followed through the refused functions below it to the callee that has no body, or whose body is checked but
yields no summary; "files" is the number of files the refused functions are in):

| # | refused functions | files | kind | callee |
| --- | --- | --- | --- | --- |
| 1 | 785 | 1 | no summary | `nfcast::owner_proto(nfcast::Frame&)` |
| 2 | 631 | 1 | no summary | `nfcast::Node::adopt(nfcast::Node*&)` |
| 3 | 332 | 1 | no summary | `nfcast::ArithBase::~ArithBase()` |
| 4 | 295 | 6 | no summary | `nfcpoly::detail::Var::src() const` |
| 5 | 217 | 9 | no summary | `nfcpoly::detail::Var::Var(nfcpoly::detail::Var&&)` |
| 6 | 180 | 5 | no summary | `nfcuop::hir::Graph::value(int) const` |
| 7 | 152 | 1 | no summary | `nfcast::CmpBase::~CmpBase()` |
| 8 | 126 | 3 | no summary | `nfcast::py::is_kind(nfcast::py::Value, nfcast::py::OKind)` |
| 9 | 113 | 9 | refused | `nfcast::State::strv(std::basic_string_view<char, std::char_traits<char> >)` |
| 10 | 109 | 3 | no summary | `unsigned char* std::__copy_move<true, true, RA>::__copy_m<unsigned char, unsigned char>(unsigned char*, uns...` |
| 11 | 108 | 1 | no summary | `nfcast::Value nfcast::read_operand<1>(nfcast::Frame&, nfcast::Opnd const&, nfcast::Node*)` |
| 12 | 108 | 1 | no summary | `lua54::Ctx::line(std::string const&)` |
| 13 | 107 | 1 | no summary | `[cycle or non-contract refusal below: _ZN38_INTERNAL_16_nfcast_nodes_cpp_830e79536nfcast40_GLOBAL__N__16_nf...` |
| 14 | 104 | 2 | no summary | `nfcuop::ut::Tensor::dtype() const` |
| 15 | 100 | 5 | no summary | `nfcpoly::detail::TypeDesc::operator=(nfcpoly::detail::TypeDesc&&)` |
| 16 | 95 | 7 | no summary | `unsigned int* std::__copy_move<true, true, RA>::__copy_m<unsigned int, unsigned int>(unsigned int*, unsigne...` |
| 17 | 91 | 17 | no summary | `std::_Bit_iterator_base::_M_incr(long)` |
| 18 | 91 | 7 | no summary | `nfcpoly::detail::Var::Var(nfcpoly::detail::Var const&)` |
| 19 | 87 | 1 | no summary | `refuse(std::string const&)` |
| 20 | 78 | 6 | no summary | `long* std::__copy_move<false, true, RA>::__copy_m<long const, long>(long const*, long const*, long*)` |
| 21 | 68 | 3 | no summary | `void std::__copy_move<false, false, RA>::__assign_one<nfcuop::UOp const*, nfcuop::UOp const* const>(nfcuop:...` |
| 22 | 68 | 6 | no summary | `unsigned int* std::__copy_move<false, true, RA>::__copy_m<unsigned int const, unsigned int>(unsigned int co...` |
| 23 | 64 | 5 | no summary | `long* std::__copy_move<true, true, RA>::__copy_m<long, long>(long*, long*, long*)` |
| 24 | 64 | 7 | no summary | `unsigned char* std::__copy_move<false, true, RA>::__copy_m<unsigned char const, unsigned char>(unsigned cha...` |
| 25 | 60 | 8 | no summary | `std::ranges::__cust_imove::_IMove::__result<std::string* const&>::type std::ranges::__cust_imove::_IMove::o...` |
| 26 | 55 | 6 | no summary | `nfcast::String::view() const` |
| 27 | 54 | 3 | no summary | `nfcpoly::detail::class_name_hint[abi:cxx11](void const*)` |
| 28 | 54 | 6 | no summary | `unsigned int* std::__copy_move<false, true, RA>::__copy_m<unsigned int, unsigned int>(unsigned int*, unsign...` |
| 29 | 53 | 1 | no summary | `Lowerer::line(std::string const&)` |
| 30 | 53 | 6 | no summary | `std::_Optional_payload_base<std::string >::_Storage<std::string, false>::_Storage<std::string const&>(std::...` |
| 31 | 53 | 6 | no summary | `std::__new_allocator<std::__detail::_Hash_node_base*>::deallocate(std::__detail::_Hash_node_base**, unsigne...` |
| 32 | 51 | 15 | no summary | `__cxa_vec_dtor` |
| 33 | 45 | 4 | no summary | `std::_Rb_tree<int, int, std::_Identity<int>, std::less<int>, std::allocator<int> >::end()` |
| 34 | 42 | 2 | no summary | `std::__throw_regex_error(std::regex_constants::error_type)` |
| 35 | 42 | 1 | no summary | `__dynamic_cast` |
| 36 | 40 | 6 | no summary | `unsigned long* std::__copy_move<false, true, RA>::__copy_m<unsigned long, unsigned long>(unsigned long*, un...` |
| 37 | 40 | 1 | no summary | `Spv::t_int(int)` |
| 38 | 40 | 2 | no summary | `nfcast::py::StateImpl::raise_fmt(nfcast::py::Type*, char const*, ...)` |
| 39 | 37 | 2 | no summary | `FnCtx::fresh(std::string const&)` |
| 40 | 37 | 4 | no summary | `std::back_insert_iterator<std::vector<std::string, std::allocator<std::string > > >::operator=(std::string ...` |

*Ranking 2, by callee blockers per function* (the number of refused functions that call the callee at all, so the functions with several blockers count for each; a static walk of
the body, so it also counts calls the checker would not have reached; `__cxa_free_exception`, which appears in 337 functions and is never reached, is left out):

| # | refused functions | kind | callee |
| --- | --- | --- | --- |
| 1 | 330 | refused | `nfcast::ArithBase::~ArithBase()` |
| 2 | 262 | no summary | `nfcast::Node::rewire(nfcast::Node*)` |
| 3 | 261 | no summary | `nfcast::owner_proto(nfcast::Frame&)` |
| 4 | 211 | refused | `nfcpoly::detail::Var::~Var()` |
| 5 | 165 | refused | `nfcast::ArithBase::ArithBase(int, nfcast::Node*, nfcast::Node*)` |
| 6 | 162 | refused | `nfcast::ArithBase::bind()` |
| 7 | 150 | refused | `nfcast::CmpBase::~CmpBase()` |
| 8 | 113 | no summary | `__cxa_vec_cleanup` |
| 9 | 113 | no summary | `__cxa_vec_dtor` |
| 10 | 111 | no summary | `nfcpoly::detail::Var::Var(nfcpoly::detail::Var&&)` |
| 11 | 109 | refused | `std::vector<nfcpoly::detail::TypeDesc, std::allocator<nfcpoly::detail::TypeDesc> >::push_back(nfcpoly::deta...` |
| 12 | 107 | no summary | `nfcpoly::detail::TypeDesc::operator=(nfcpoly::detail::TypeDesc&&)` |
| 13 | 101 | no summary | `__vcall:nfcast::ArithBase:17` |
| 14 | 99 | refused | `nfcast::arith_deopt(nfcast::Frame&, nfcast::ArithBase*, nfcast::Value const&, nfcast::Value const&)` |
| 15 | 92 | no summary | `nfcast::py::NRes::ret(nfcast::py::Value)` |
| 16 | 83 | refused | `nfcpoly::detail::declare_method(nfcpoly::detail::Impl*, nfcpoly::detail::ClassInfo*, std::string const&, st...` |
| 17 | 83 | refused | `nfcast::Rets::push(nfcast::Value const&)` |
| 18 | 82 | no summary | `nfcast::py::is_kind(nfcast::py::Value, nfcast::py::OKind)` |
| 19 | 80 | refused | `nfcast::py::vobj(nfcast::py::Obj*)` |
| 20 | 77 | refused | `nfcast::State::rt_error(std::string const&)` |
| 21 | 75 | refused | `nfcast::CmpBase::CmpBase(int, nfcast::Node*, nfcast::Node*)` |
| 22 | 74 | no summary | `__vcall:nfcast::CmpBase:17` |
| 23 | 72 | refused | `nfcast::cmp_deopt(nfcast::Frame&, nfcast::CmpBase*, nfcast::Value const&, nfcast::Value const&)` |
| 24 | 72 | refused | `nfcast::CmpBase::bind()` |
| 25 | 68 | refused | `nfcast::ArithGen* nfcast::respec<nfcast::ArithGen, int&, nfcast::Node*&, nfcast::Node*&>(nfcast::Frame&, nf...` |
| 26 | 64 | refused | `nfcast::ArithGen::compute(nfcast::Frame&, nfcast::Value const&, nfcast::Value const&)` |
| 27 | 64 | refused | `lua54::reg(lua54::Ctx&, unsigned int)` |
| 28 | 64 | no summary | `nfcast::py::StateImpl::raise_fmt(nfcast::py::Type*, char const*, ...)` |
| 29 | 62 | refused | `nfcast::py::StateImpl::raise(nfcast::py::Type*, std::basic_string_view<char, std::char_traits<char> >)` |
| 30 | 62 | no summary | `std::pair<std::_Rb_tree_node_base*, std::_Rb_tree_node_base*>::pair(std::_Rb_tree_node_base* const&, std::_...` |
| 31 | 58 | refused | `nfcpoly::Value::~Value()` |
| 32 | 53 | no summary | `lua54::Ctx::line(std::string const&)` |
| 33 | 52 | no summary | `nfcuop::ut::wrap(nfcuop::ut::Tensor const&, nfcuop::UOp const*)` |
| 34 | 52 | no summary | `nfcpoly::detail::Var::Var(nfcpoly::detail::Var const&)` |
| 35 | 52 | refused | `SFn::res(unsigned int, std::initializer_list<unsigned int>)` |
| 36 | 49 | refused | `nfcast::py::check_args(nfcast::py::StateImpl*, nfcast::py::CallArgs const&, char const*, int, int, bool)` |
| 37 | 49 | refused | `nfcuop::np::Tensor::dtype() const` |
| 38 | 48 | no summary | `nfcast::py::StateImpl::tname(nfcast::py::Value)` |
| 39 | 48 | refused | `std::stack<std::__detail::_StateSeq<std::__cxx11::regex_traits<char> >, std::deque<std::__detail::_StateSeq...` |
| 40 | 47 | refused | `skip_literal(std::string const&, long)` |

What the ranking says. (1) The largest roots are first-party functions that read through a **pointer member** (`owner_proto` walks `Frame::prev`, `Node::adopt`, `Tensor::dtype() const { return u_->dtype; }`):
a load through a pointer held in argument memory is `unknown pointer provenance`, so no summary is inferred, and every function that calls one is refused. `(held K OFF MODE)` exists for
reference members only; a summary form for "reads what the plain pointer member at OFF points to" (checked at the call against the pointer state of the argument's bytes) is the one
checker change that would move most of this list. (2) The next group is a function **declared in a header and defined in another translation unit** (`nfcpoly::detail::Var::Var(Var &&)`,
`Var::src()`, `nfcuop::hir::Graph::value(int)`): a per-file census cannot see a body, and no contract file for first-party code exists. (3) `std::__copy_move<..>::__copy_m` of scalars
(1279 functions rooted in 69 instances over scalar and pointer element types): the extents of the two ranges are a pointer difference no contract form names. (4) The library contracts of this batch address
`std::_Bit_iterator_base::_M_incr` (78 roots, 17 files), the mutex calls (`pthread_mutex_lock`: 27 roots in the first 115 files), `__cxa_thread_atexit` and the forwarded string literals; the rest of
the library items (`__cxa_vec_dtor`, `__dynamic_cast`, `std::regex`) are refused on purpose (a destructor loop over a local array the drop obligations do not see, an interior pointer of unknown offset, a
state machine with a hundred blockers).


What was added (`pathb-libc.effects`, `pathb-containers.effects`, `pathb-stdlib.effects`, `pathb-stdio.effects`, `pathb-string.effects`; each has an
accepted and a must-reject fixture in `library8/`, `// EXIT:`/`// DIAG:`; `known_*.cpp` pin the current behaviour of a gap):

**Locks** (`mutex_ok.cpp`, `mutex_nested_guards_ok.cpp`, `cv_wait_ok.cpp`, `pthread_ok.cpp`, `pthread_local_ok.cpp`; `pthread_dead_refused.cpp`, `mutex_dead_refused.cpp`,
`unique_lock_dead_refused.cpp`, `shared_lock_dead_refused.cpp`, `mutex_direct_lock_refused.cpp`, `cv_wait_null_lock_refused.cpp`): `pthread_mutex_lock/trylock/unlock`,
`pthread_cond_signal/broadcast/wait` and `pthread_rwlock_*` take the lock object by address (`(addr void)`: it has to be live and its loans active; nothing is read,
kept or conflicted with, since a program never reads the bytes of a lock). The **RAII guards** are described, and the mutex's own members are not: libstdc++'s
`std::mutex::lock()` calls `__gthread_mutex_lock`, which has no contract (the first version described the `<gthr-posix.h>` wrappers and accepted `m.lock(); m.lock();`, an unlock of
a mutex nobody locked and a lock of a mutex destroyed and rebuilt by placement new), so a program's own `m.lock()`, `m.unlock()`, `std::lock` and `scoped_lock` are
refused (`mutex_direct_lock_refused.cpp`). `std::lock_guard`, `std::unique_lock` and `std::shared_lock` call their mutex through a pointer member, which inference cannot
follow (`memory call arguments require known local provenance`), so their constructor from a mutex, destructor (`lock_guard`, `shared_lock`; `unique_lock`'s is inferred over
its described `unlock`), `lock`, `unlock` and `try_lock` have `system-effects` templates, trusted (their bodies are not checked). `(uses 0 0)` says the mutex pointer is used at the call
(an ended mutex is `use-after-scope`); the constructors store the mutex's address as `(into 0 0 (from-arg 1 0 shared))`, a **shared** loan: a mutex is internally synchronized, so
two guards of one mutex (a `recursive_mutex` locked twice, two `shared_lock`s, two `defer_lock` unique_locks, a new guard while a `unique_lock` is unlocked) and a mutex passed by
reference while a guard lives are legal (an exclusive loan reported `loan-conflict` errors on all of them); only ending the mutex while a guard still holds it is an error.
`std::unique_lock`'s `lock()`, `unlock()` on a lock that does not own or holds no mutex throw (`system_error`), so they are safe to accept. `std::condition_variable`'s constructor,
destructor, `notify_one`, `notify_all` and `wait(unique_lock &)` (libstdc++.so functions) take the object by address; `wait` calls the mutex the lock holds, so it has `(derefs 1 0)`: a default-constructed lock
(null mutex) is `unknown pointer provenance` (`cv_wait_null_lock_refused.cpp`). `std::__throw_system_error(int)`, `__throw_bad_optional_access`, `__throw_bad_variant_access`
and `__throw_bad_weak_ptr` are noreturn throwers like the ones before them.
A `std::condition_variable::wait` with a predicate stays refused when the closure captures `this` (the front end gives such a closure no layout).
**Gaps**: one thread is modelled, so a deadlock (two non-recursive guards of one mutex) is not reported; `cv.wait(lk)` on a lock that is not owned (after `unlock()`) is not reported;
`(addr void)` does not check that a raw `pthread_mutex_t` was initialized, nor that the pointer is not null (`known_pthread_uninit_accepted.cpp`), and the C calls have no lock-state either.

**Atomics, thread-local destructors** (`atomics_ok.cpp`, `atomic_local_refused.cpp`): the `__atomic_load/store/exchange/fetch_{add,sub,and,or,xor}_{1,2,4,8}`
builtins `std::atomic<bool>`, `<char>`, `<short>` and `<long>` use (the fourth batch described the 4- and 8-byte adds and loads) with the same trust: the
object is `(external void)`, so a global or heap atomic is accepted and a local one is refused. `__cxa_thread_atexit` (a `thread_local` object with a destructor)
is `__cxa_atexit`'s contract.

**String literals forwarded to constructors** (`literal_ok.cpp`; `literal_local_array_refused.cpp`, `literal_pointer_vector_refused.cpp`,
`literal_uninit_array_refused.cpp`): three independent causes made `std::pair<std::string, int>("lit", n)`, `m.emplace("k", v)` and `v.emplace_back("lit")` refused.
(1) The sixth batch's `std::forward<const char (&)[N]>` contract (`read`) was **never applied**: an `(array N (const char))` has no semantic layout (the
constructor of the contract table drops a form that names one without a word), so every instance was refused as a callee without a contract. It is `addr`
now (the array is named by address, `from-arg 0 0 auto`). (2) `BorrowLayouts#field_type` did not see through `const`, so a first-party function with a
`const char (&)[N]` parameter, such as `std::pair`'s inferred converting constructor, had no summary; a `const` member or element has the layout of its type, and the
inferred summary reads the array (an uninitialized local array passed to one is reported, `literal_uninit_array_refused.cpp`). (3) The `copy` and `move` modes
of the container templates took a character array as nothing; it is now an argument that must be **a string literal** (`SYSTEM_LITERAL`: constant data, `rodata?`; else
`a character array argument must be a string literal`), whatever the element type does with it (a `std::string` copies the characters up to a NUL, a `std::string_view`
or a `const char *` keeps the address). A first version took any external array: `char g[3] = {'a','b','c'}; m.emplace(g, 1)` read past the global (`literal_global_unterminated_refused.cpp`).
(`std::string s(g)` of such a global is accepted on main as before: a `cstr` read of external memory is untracked.)

**std::exception_ptr** (`exception_ptr_ok.cpp`): `std::current_exception()` stores a pointer to the in-flight exception object, which the runtime allocated on the heap
(`(into 0 0 (external))`), `std::rethrow_exception` has **no contract** (a null handle, default-constructed or `current_exception()` outside a handler, is undefined there: `exception_rethrow_refused.cpp`), `std::swap<void *>` swaps two `void *` variables (`(into 0 0 (loaded 1 0))` and
the reverse: the pointers keep their provenance, so only external ones: a swap of pointers to locals is refused, `swap_pointer_local_refused.cpp`, and a swap that would store a
local's address into a heap object is the escape rule's, `swap_pointer_escape_refused.cpp`) and the handle's move assignment is `move` (the handle holds only a heap pointer).

**`is >> std::ws`** (`ws_ok.cpp`, `ws_user_manipulator_refused.cpp`): `std::ws` is an instantiation libstdc++.so holds, so the module only declares it and the
manipulator rule (`named directly in the call`, `SYSTEM_FUNCTIONS`) refused it. A function of namespace std (`_ZSt...`) that an `--effects` file gives a contract is the library's too;
the contract is `write` of the `istream`. A manipulator of the program's own is still refused.

**std::vector<bool>** (`vector_bool_ok.cpp`; `vector_bool_stale_ref_refused.cpp`, `vector_bool_stale_read_refused.cpp`, `vector_bool_stale_iter_refused.cpp`,
`vector_bool_dead_refused.cpp`): the bits are words the vector owns, and `std::_Bit_reference` (a word pointer and a mask) and the iterators `_Bit_iterator` and
`_Bit_const_iterator` (a word pointer at offset 0 and a bit offset) hold a pointer into them as a `__normal_iterator` holds one into a vector's elements. `operator[]`
takes the owned storage under a **shared** loan (two bit references of one vector are live together, `v[3] = v[1]`; an exclusive loan reported `inactive-loan` on that
legal statement), `begin()` as the vector's own does, so `push_back`, `resize` or `assign` while a reference or iterator is still used is `loan-conflict`. The bit
operations (`operator bool`, `operator=`, `flip`, `==`, `<`, the iterators' `*`, `[]`, `++`, `--`, `+=`, `-=`, `+`, `==`, `-`) are described with a new contract
form **`(derefs K OFF)`**: as `(uses K OFF)`, and the callee reads or writes through the pointer, so a pointer of **unknown** provenance (an iterator or reference that was
assigned, or reached through a parameter, whose bytes were copied with no named source) is refused (`unknown pointer provenance`, `vector_bool_dead_refused.cpp`)
as a load through it is, instead of being accepted unchecked; and it **accesses** the object the pointer is into (a read), so the function's inferred summary reads that parameter and
the caller's overlap rule fires for `f(v, v)` where `f` holds a bit iterator of one parameter and resizes the other (`c1`-style repros, `vector_bool_alias_refused.cpp`). `derefs` is for the checker's `system-effects` templates only; the QBE emitter never sees them. `(uses K OFF)` may
now come with a returned alias (`operator=` returns a reference to the bit reference and uses its pointer); the three call-effects validators (the checker, the QBE
emitter and its oracle) dropped the rule `uses effects describe a void or scalar call` together. Also described: `push_back(bool)`, `resize(n, bool)`, `flip()`,
and `operator[] const` (a `bool`; `members/vector_bool_value_result.cpp` now expects it accepted). The comparison and difference of two bit iterators need both pointers to be owned pointers under loans of **one** object (`SYSTEM_SAME`, `check_same_object`: `iterators are not tied to one object`),
so a generic algorithm body (`std::reverse`, `std::count` over `_Bit_iterator`s, whose parameters have no provenance) and a range from two vectors (`std::reverse(v.begin(), w.end())`) are refused
(`vector_bool_range_two_vectors_refused.cpp`), while a loop over one vector's iterators checks. **Gaps**: the index and the offsets are not
checked against the size, as `std::vector<T>::operator[]`'s are not (`known_vector_bool_unchecked_index_accepted.cpp`); `at`, `insert`, `erase`, `swap(v[i], v[j])`, `std::fill`
and `std::copy` over bit iterators are not described.

**Not added, and why** (the census names them; each was tried):

- `std::array` (`operator[]`, `at`, `front`, `data`): the elements are bytes of the object itself, and `(from-arg K 0 KIND)` names one offset, so `a[1] = 3; return a[2]`
  would read element 0's initialized state for element 2 (an uninitialized read accepted). A sound contract needs a result form that is the checker's own *ranged* pointer
  over the argument's place (what a dynamic index of a raw local array gives); `std::array::at` also calls `__throw_out_of_range_fmt`, which has no contract (seventh batch).
- `std::optional`'s `operator*`, `operator->`, `value`, `value_or` and the payload members: the engaged flag is not tracked, so `*o` of a disengaged optional would be an
  accepted read of an uninitialized payload; and the contract the fourth batch wrote for `_Optional_base_impl::_M_get` (`from-arg 0 0`) is **dropped**: its argument is the
  empty CRTP base (one byte), the result is the payload (`int`, `std::string`), so the contract's range check fails, and the form is silently left out (as the string-literal
  `forward` above was). `value()` and `value_or()` check the flag themselves and could be described alone once the payload's layout is named.
- `std::minmax` (a pair of references to its arguments: two returned aliases of two sources in a pair the layouts do not name) and `std::__copy_move*`, `std::copy` of raw pointer ranges,
  `__uninitialized_copy_a`, `_M_realloc_insert` (the fifth batch's reasons: the extents cannot be stated).
- A function that is declared in a header and defined in another translation unit (the largest group of the census: `nfcpoly::detail::Var::Var(Var &&)`, `nfcpoly::Context::impl()`,
  `nfcuop::Match::operator[]`, ...) has no body in the module and no contract file: a per-file check cannot see it. And a getter that reads through a pointer member
  (`Tensor::dtype() const { return u_->dtype; }`) has no summary: a load through a pointer held in argument memory is `unknown pointer provenance`, and no summary form says
  "reads what the pointer member at OFF points to" for a plain pointer (`(held K OFF MODE)` exists for reference members only). Those are not library contracts.

**Census** (`scripts/pathb-borrowck-census.sh` with the callee named in the refusal and the missing callees listed, a local patch not committed; the gate view with the eight effects files,
`-j 2 -t 900`; the 22 first-party files, of the 115 that finished in the first run, whose refusals name a callee this batch describes, run again with this branch). Refused functions
1597 -> 1442 (-155, 10%), checked 2670 -> 2557 (the functions with a contract are no longer walked), **0 errors before and after**, no check exit 1, 2 or crash, every file keeps its exit status (all 22 exit 3),
and no file gained a refusal. The biggest drops: `tools/mrbbc/mrb_rite.cpp` 53 -> 22, `lib/ast/cmake/nfcast_cmake_parse.cpp` 40 -> 7, `tools/mrbbc/mrbbc_lower_main.cpp` 30 -> 19, `tools/mrbbc/mrbbc_dump.cpp` 7 -> 2, `lib/poly/nfcpoly_c.cpp`
154 -> 144, `lib/ast/nfcast_jitprof.cpp` 121 -> 106. **No file leaves exit 3**: what is left in each is a first-party callee with no summary. `tests/pathb-borrow/run.sh` passes 2026, `tests/pathb-ir/run.sh` and
`tests/borrowck/run.sh` pass, and the mrbbc closed-world build of the checker gives 3412 of 3413 cases the same stdout, stderr and status as CRuby (the other is the `no_such_file.ir` stderr difference).
Cross-checks: every accepted fixture compiles and runs clean under AddressSanitizer and UBSan (`atomics_ok`, `exception_ptr_ok`, `literal_ok`, `mutex_ok`, `pthread_ok`, `swap_pointer_ok`, `vector_bool_ok`, `ws_ok`), and
the rejected `vector_bool_dead_refused` and `vector_bool_stale_read_refused` are a use-after-scope and a heap-use-after-free under the sanitizer.

### Heap allocation (`scripts/pathb-heap.effects`)

The global `operator new` forms return external memory, and the `operator delete` forms take it:

```text
(call-effects "_Znwm" (returns (ptr void) (external)) (may-throw) (noescape) (closed) (args (value unsigned_long)))
(call-effects "_ZdlPv" (returns void) (nothrow) (noescape) (closed) (args (external void)))
```

`(external)`, alone after the result type, says the result points into memory that no local storage reaches, a
fresh allocation. At a call the result's provenance is external, so its accesses are not tracked, and a store of a
local's address into it is refused (the escape rule). `(external void)` takes only an external or null pointer, so
deleting a local, or a pointer of unknown provenance, is refused at the call (`tests/pathb-borrow/heap/*.ir`). The
heap itself is not modelled: these contracts report no use after delete, double delete or leak. That is the trust the
file carries (the walk of "Heap memory after its release", below, reports the first two). The gate loads it. `malloc`, `calloc` and `realloc` return external memory with the same trust, and
`free` and `realloc` take `(external void)`.

A body checked against an `(external)` result must return only external pointers (`contract-return-mismatch:
external memory`), so summary inference tries that result last for a pointer-returning function, and an allocator's
`allocate` gets it. An argument that the body passes to an `external` argument is reported as `external-argument`
on its region, and inference makes that argument `external`, so `deallocate` gets `(external T)`. Placement new
(`operator new(size_t, void*)`) and placement delete are defined inline, and inference gives them `(addr void)`
arguments; placement new's result is `(from-arg 1 0 exclusive)`. A `void` source takes no loan of its own: the
result is the argument pointer itself, so construction into a local buffer is still governed by the buffer's scope
(`placement_local_scope.ir`).

## Returned alias loans

A trusted summary may return a pointer into one argument's declared memory region:

```text
(call-effects "identity"
  (returns (ptr int) (from-arg 0 0 shared))
  (nothrow) (noescape) (closed) (args (read int)))
(let %r (ptr int)
  (call-borrow (ptr int) "R" root &"identity" $"x"))
```

`from-arg` takes a zero-based argument index, a nonnegative byte offset, and `shared` or
`exclusive`. The returned pointee must fit wholly inside that argument's region. Shared results
require an `addr`, `read` or `write` source; exclusive results require `addr` or `write`. An `addr`
source grants what the caller's place grants, since the callee does not access it, and the loan the
call takes of it needs no initialized bytes: a read through the result checks them then. `value`, `init`, and `consume`
sources are refused. A result pointer to `const`, such as `(ptr (const int))`, grants no writes,
so its alias must be `shared`. Its width comes from the unqualified pointee. The checker, the
QBE emitter, and the emitter oracle validate this identically. An ordinary `call` cannot discard
the required returned-loan identity.

`root` requires a direct local place or constant offset. For a result derived from an existing
loan, use `(parent "P")` instead; the actual source must preserve that parent's identity and
constant offset. The result cannot upgrade shared permission, outlive the parent or referent,
or escape the checked function as a local address. Existing `loan-end` and opt-in last-use inference
apply to the returned loan and its ancestors. Field-range results protect only their returned range
after the call, while call preconditions still cover the complete argument effect region.

A returned pointer with no provenance, `return nullptr` on a not-found path, aliases nothing and needs no source, so a getter
with such a path keeps its summary (`members/alias_null_return_ok.cpp`). A returned pointer to external memory (a string
literal: `return strtab && off < strsz ? strtab + off : ""`) matches any source too, since it is no local's address and never
dangles; the caller reads it as the safe over-approximation, a pointer into the source. A function whose results are external
memory on every path keeps its `(external)` summary instead, so a caller may keep the result past its arguments.

These contracts remain trusted: the checker does not inspect the callee to prove where its pointer
actually points. Retained borrows, generic lifetime signatures, and Rust frontend emission remain
unsupported; memory an argument owns is an owned source (below). The emitter erases `call-borrow` to an ordinary call. A native C identity helper verifies the actual pointer return,
write through the result, byte-identical metadata erasure, and emitter/oracle agreement.

### Several sources

A result that may point into any of several argument ranges lists one `from-arg` per range:

```text
(call-effects "pick"
  (returns (ptr int) (from-arg 0 0 shared) (from-arg 1 0 shared))
  (nothrow) (noescape) (closed) (args (read int) (read int) (value int)))
(call-effects "get"
  (returns (ptr int) (from-arg 0 0 exclusive) (from-arg 0 4 exclusive))
  (nothrow) (noescape) (closed) (args (write (struct "Pair")) (value int)))
```

These are `fn pick<'a>(a: &'a i32, b: &'a i32, c: bool) -> &'a i32` and NLL's "problem case 3", a
`&mut` result that borrows one of two fields. Each source is validated as above. Two sources in one
argument must not overlap, since a call takes a loan of each, and two exclusive loans of one byte
would conflict with each other. At a call, the result's provenance is the union over the sources:

- A source whose argument is a pointer value contributes that pointer moved by the source's offset,
  with its loans.
- A source whose argument is a local place gets an implicit loan, as below. With several sources,
  these loans are named `&CALLEE#N.K`, for the K-th source of the N-th call site.

The result therefore keeps every source borrowed while it is live. A write to any source then
conflicts, and the end of any source's storage leaves the result dangling. A read through the result
reads every possible place. A write through it is a weak update of each (see "Refusals and limits").
`call-borrow` names a single loan, so it is refused for a summary with several sources.

### Owned sources

Some results point into memory that an argument owns rather than into the argument itself. A
`std::string` holds a pointer to its characters, which are its inline buffer or a heap allocation,
and `_M_data()` returns that pointer. No `from-arg` offset names that memory. An owned source does:

```text
(call-effects "data" (returns (ptr char) (owned 0 shared))
  (nothrow) (noescape) (closed) (args (read (struct "Str"))))
```

`(owned K KIND)` (also `(owned K KIND (index N))` and `(owned K KIND (elem N))`, which select one element: see "Disjoint element
references") takes the argument index and `shared` or `exclusive`, with the same rules on the
source's mode and on `const` pointees as `from-arg`. Its range is the whole argument, so it overlaps
any other source in that argument and cannot be combined with one. The checker, the QBE emitter and
the emitter oracle parse it alike. At a call:

- A source argument that is a local place gets an implicit loan of the whole argument, as for
  `from-arg` (`&data#N`), and the result's provenance is `owned:&data#N`.
- A source that is a pointer value through a loan L (an argument region `*%N` in a body, say) gives
  `owned:L`. A source in external or owned memory gives the same provenance as the source.
- `call-borrow` names a range loan, so it is refused for an owned source.

An owned pointer keeps its loan live, and the loan ends with it: a use after the owner's scope ends
or after the loan ends is `inactive-loan`, and a write to the owner while the result is live is
`loan-conflict` (`tests/pathb-borrow/inferred/owned_*.ir`). An access through the result needs the
loan and its ancestors active. A write also needs the loan to be exclusive (`write-through-shared-loan`).
The bytes it reaches are not tracked, as for external memory: their initialization is the owner's
business. Pointer arithmetic stays in owned memory, a pointer loaded from it is unknown, and a store
or copy of a pointer that is not external into it is refused, as it may escape a local address.
A returned owned pointer whose owner is a local is `return-local-address` of the owner.
An owned pointer may be passed to an `external` argument (a string's `_M_destroy` hands its buffer to
`operator delete`): the owner's loan must be active, and exclusive for a `void` pointee, which the callee takes
only to free. An owned pointer whose owner's scope or loan has ended is an error at the call
(`tests/pathb-borrow/heap/owned_delete*.ir`). Summary inference offers `external` only for a scalar or `void`
pointee, the only ones an external argument may name.

A body checked against a contract with an owned source returns an owned pointer of that argument's
region. A pointer the body loads from the region and did not store there would be unknown. For a
declared contract only (a module's or an `--effects` file's), it is taken as an owned pointer of the
region instead: the contract states that the argument's stored pointers point into memory it owns,
which is libstdc++'s invariant for `_M_p`. This is the trusted part of an owned contract. Summary
inference never assumes it, since a pointer member may point anywhere, a local included
(`tests/pathb-borrow/summaries/owned_field_not_inferred.ir`: the function gets no summary, so its caller is refused;
checked without one, its parameter is external memory and the loaded pointer is external). `scripts/pathb-string.effects`
declares `_M_data()` so. Inference then finds owned summaries for its callers that return its
result, such as `data()` and `c_str()`, by verifying their bodies.

#### Trailing storage, and objects a reference member refers to

Two more kinds of memory an argument owns are matched by the same `(owned K KIND)` source, so inference finds them with no
new form:

- *Storage that follows the object.* `reinterpret_cast<const char *>(this + 1)` (a GC string's header followed by its
  characters in one allocation, `nfcast::String::data()`) is a pointer one past the argument's region, which no `from-arg`
  offset names. A returned pointer that lies at or past the end of a non-empty argument region matches that argument's owned
  source: the caller keeps the whole argument borrowed for as long as the result lives (a write to the object while the
  result is live is `loan-conflict`, the object's end leaves it `inactive-loan`), and the bytes are not tracked, as for a
  string's buffer. This rests on the assumption that C++ pointer arithmetic stays inside the object it started in, which
  here means the allocation the header lives in: a read of the byte after a local header is out of bounds in C++ too.
  Fixtures: `tests/pathb-borrow/members/getter_trailing_*.cpp`.
- *Memory an object a reference member refers to owns.* `Parser::peek()` (`return t[p]` with `const std::vector<Tok> &t`) and
  `Gen::inst()` (`return in.insts[i]`, a `std::deque` in the object the reference refers to) return memory that the object the
  member refers to owns. The body reaches the member as `(held K OFF MODE)` (see "Reference members"), the container's
  `operator[]` returns an owned pointer through the held region's loan, and that loan's owner is the held region of the
  argument: the pointer matches the argument's owned source, which then comes with its `held` entries,
  `(returns (ptr (const (struct "Tok"))) (owned 0 shared) (held 0 0 read))`. At a call the result carries the owned pointer
  of the loan the member holds, in addition to the argument's own, so the member's referent stays borrowed: pushing to the
  vector while the result is used is `loan-conflict` (`getter_held_conflict.cpp`), and the vector's scope ending leaves the
  result `inactive-loan` (`getter_held_expired.cpp`). A member that holds a plain pointer to a local with no loan (an
  aggregate-initialized `Parser ps{toks, 0}`, where no constructor's `into` effect lent it) names no loan to keep, and the
  call is refused (`owned result of a reference member that names no loan`); a constructor-bound member has the loan.

### Disjoint element references

`std::vector<T>::operator[]` takes the vector exclusively and returns an exclusive owned pointer, so two element references
of one vector were `loan-conflict`, as two `&mut` of one `Vec` are: `auto &a = v[0]; auto &b = v[1]; use(a, b);` and
`swap(v[i], v[j])` with different indices are valid C++. An owned source may now say which element of the owner's memory a call
selects, and two references to provably different elements of one container are live together
(`tests/pathb-borrow/elements/`).

```text
(call-effects "at" (returns (ptr int) (owned 0 exclusive (index 1))) (nothrow) (noescape) (closed)
  (args (write (struct "Vec")) (value long)))
(call-effects "front" (returns (ptr int) (owned 0 exclusive (elem 0))) (nothrow) (noescape) (closed)
  (args (write (struct "Vec"))))
```

`(owned K KIND (index N))`: the result is the element that the `value` argument N selects of the memory argument K owns:
address `base + N * sizeof(T)`, `T` the result's pointee (a `void` or unsized pointee is refused, since the range needs the
element size; `KIND` is `shared` or `exclusive`, not `addr`). `(owned K KIND (elem N))`: element N itself (`front()` is element
0). Both are trusted at calls, like every owned contract, and not checked against a defined body (`std::string`'s
`operator[]` has a body that is). `scripts/pathb-containers.effects` and `scripts/pathb-string.effects` give `operator[]` and
`at` of `std::vector`, `std::deque` and `std::string` the index form (const and non-const), and `front` the element form.
`back()`, `data()`, `begin()`, `end()` and every mutator keep the plain form: the whole range. The three copies of the
call-effects parser (`scripts/pathb-borrowck.rb`, `scripts/pathb-qbe-emit.rb`, `tests/mruby/oracle/pathb-qbe-emit.rb`) accept
the same forms and refuse the same malformed ones (`tests/pathb-borrow/elements/form_*.ir`).

**What a loan and a pointer carry.** At such a call the checker names the element as a descriptor:

- `c|INDEX|SIZE`, for a constant index (the argument is a constant, or a register or local variable the checker knows to hold
  one), the byte range `[INDEX * SIZE, (INDEX + 1) * SIZE)` of the owner's memory, with `SIZE` the element size of the result
  type. An index of 2^40 or more is not tracked (the element is out of any real container, but its range must not be able to
  wrap into another).
- `s|SYM|SIZE`, for an index that is a symbolic value (below).
- Nothing, for any other index: the whole range, as before.

The implicit loan of a local vector (`&CALLEE#N`, as for any owned source) records the descriptor in the state
(`elem:ID`), and the owned pointer it gives carries it as a tag after its range, `owned:ID @OFF+WIDTH #DESC@D`; a pointer given
through a reference parameter's loan (no loan of its own) carries the same tag. `D` is how far into the element the pointer
has moved. The call being applied (`@elem_new`) is compared with each live loan and each owned pointer of the same container
at the two places where a call conflicts with them: an access to the vector's bytes (the argument of the call, whose loop over
the live loans of the place skips a loan whose descriptor is provably different from the call's) and the end of the owned
pointers a mutation through a loan gives (`expire_owned`, which keeps a tagged pointer whose descriptor is different from the
call's). Every other access to the vector, a call without an element source in particular, has no descriptor and conflicts
with every live loan and pointer exactly as before: `push_back`, `emplace_back`, `insert`, `erase`, `resize`, `reserve`,
`clear`, `assign`, `swap`, `operator=`, a move, a destructor, a non-const `begin()` and `data()` take the vector exclusively,
so a live element reference conflicts with them, and an element reference taken while an iterator or a `data()` pointer is
live conflicts with theirs (`neg_mutators_*.cpp`, `neg_iterator_local.cpp`). A reference that outlives the vector is
`inactive-loan` as before (`neg_scope.cpp`). Const references are shared loans: any number of them are live together, of the
same element too (`pos_const.cpp`).

**When two descriptors are different.** Both must name an element of the same size, and

- two constants differ (their byte ranges `[I * SIZE, (I + 1) * SIZE)` do not overlap), or
- two symbolic values are `conv(TOKEN + K0) + K1` of the same token, type and conversions, with exactly one of `K0` and `K1`
  different: an addition of a constant and a widening conversion are injective, so the same value cannot give the same index
  for two different constants.

A constant against a symbolic value, two symbolic values of different tokens or shapes (`v[i]`, `v[j]`) and a symbolic pair
whose two constants both differ are not provably different, and conflict.

**Symbolic values** are tracked only in a function that calls an element source with an index that is not a constant, and only
for integer locals that are plain slots (an argument region, whose memory the caller may alias, is not one). A symbolic value is
a string, `c,T,N` for a constant and `v,TOKEN,T0,K0,CHAIN,K1` for `conv(TOKEN + K0) + K1`, that a register (`sym:%N`) or a
variable (`sval:SLOT:OFF:WIDTH`) holds in the state. `iconv` to a type of the same width or wider (`CHAIN`), `wadd`, `cadd`,
`wsub` and `csub` of a constant make the values; any other operation, a narrowing conversion included, makes none.

- A load of a variable gives the value known for it (its last store of a known value, or an earlier load) or, when none is,
  a new token named by the load. Every write of the variable's bytes forgets the value: a store, a call that takes its address,
  a store through a pointer to it (the writes all pass through `access`, which looks at the slot the place resolves to).
- The same load in the next iteration of a loop would give the same token to another value, so a load that makes a token that
  the state may already name forgets every value, element descriptor and pointer tag made from it (`purge_token`).
- A loop head gives each integer variable a new token, named by the head and the variable (`generalize_syms`), on its
  entry edge and its back edge alike, and forgets what was known of the old one. The first and the later iterations then agree,
  and what a pointer kept across iterations says of the old value (`neg_loop_carried.cpp`) is not related to the new one.
- A join of two different values of a variable has no value: the next load makes a token.

**Pointer arithmetic.** A pointer into an element may move: a field's address is a constant displacement, and `&v[0] + 1` reaches
the next element. A tagged pointer moved by a constant stays within its element while `0 <= D + displacement < SIZE`, and keeps
its tag; any other movement (a dynamic index, a displacement out of the element, `moved` for an iterator) drops the tag, and the
loan it came from is treated as a whole-range loan for the rest of the function (`@elem_demoted`: the flag is set while the
fixpoint visits the pointer arithmetic and the report pass reads it, so it holds at every conflict that is reported). `neg_arith.cpp`
checks that `int *p = &v[0]; int *q = p + 1;` against `v[1]` is still `loan-conflict`.

**Soundness.** A call without an element source behaves as before, and so does an element call against everything that has no
descriptor, so the only new acceptance is two element calls on one container, with provably different descriptors. The
contract says that call's result is the element at `base + index * sizeof(T)` and that it changes nothing, so the loans of the
two calls cover different bytes, unless an index is out of range. A constant index is checked against a bound (and the byte
ranges compared with the real element size from the call's result type, an unknown size being no element source at all), so
a large constant cannot wrap into another element; a symbolic index is in range, as in the real call: an index out of
the container is undefined behaviour whatever the checker says, and the range of an out-of-range index of a symbolic value
could alias an element only through a wrap of `index * SIZE` that no in-range index makes. The checker keeps the
other cases of aliasing it did not have to prove: a pointer's displacement, a value it cannot name, and the join and the loop
that forget a value. The symbolic values are must-facts: a value is dropped by any write the checker sees, so a pointer that
is made from one is never compared with the variable's later value, and every token a loop could reuse is regenerated.
Bounds are not tracked.

**Not covered.** Through a reference parameter, an element reference and a non-const `begin()` iterator are both owned pointers of
the parameter's loan, which a call that only takes the address (`begin()`) does not mutate, so they coexist (this was so before; a
local vector conflicts). `std::array` still has no contract. A read of the whole vector (`v.size()`, `v.empty()`) while an exclusive element reference is live is `loan-conflict`
as before: the call reads only the vector's header, which no element reference reaches, but the contract has no way to say so yet.
The same index twice in one expression (`lines[i] = f(lines[i])`) is the same element and still conflicts. An element reference alive across a call of an element source with an
index of another shape is still `loan-conflict`: write the two indices as one variable plus constants.

#### Const views of a non-const accessor (`tests/pathb-borrow/members/const_view_*.cpp`)

`const std::string &x = t[i];` on a non-const vector calls the non-const `operator[]`, whose result is an exclusive loan, of the
whole element range when the index is not a constant. A second `t[j]` while `x` is live was then `loan-conflict`, though both
are only read (`macro_shapes` in `tools/edg-tidy/ext/misses.cc`). Before the templates are applied, a call of a library member
`_ZN...` whose result register has one use, a `bitcast` to a pointer to const, is renamed to the const member `_ZNK...` when a
template describes that one (a declaration is made for it when the module has none). The two overloads of a library accessor
(`operator[]`, `at`, `front`, `back`, `data`, `begin`, `find`) differ in the constness of what they return and in nothing they do,
so the caller holds the shared loan the const one states. It stays a loan: a `push_back` under it, a mutable reference to an
element beside it, and a use after the vector ended are reported as before. A first-party class keeps its own summaries (its
non-const accessor may do what the const one does not: `const_view_own_class.cpp`), as does a library function with a
`call-effects` form of its own.

### Header reads

`v.size()`, `v.empty()` and `v.capacity()` read the container object's header (the begin, end and capacity pointers, or a
length and a capacity), never the element storage the header points to. A mutable element reference (`auto &x = v[i]`,
an iterator from `begin()`) holds an exclusive loan of the whole vector, so a plain `read` argument made `v.size()` a
`loan-conflict` while `x` was live, though no element is touched. The argument effect `(header T)` (T a struct) says
the call reads the header only:

```text
(call-effects "size" (returns unsigned_long) (nothrow) (noescape) (closed) (args (header (struct "Vec"))))
(system-effects "_ZNKSt6vectorI" "E4sizeEv" (returns) (nothrow) (args header))
```

At a call the argument is a read of the container's bytes, with one loan set aside: the loans that an *owned source*
took (`(owned K KIND ...)`: `operator[]`, `at`, `front`, `back`, `data`, `begin`, as `&CALLEE#N`, recorded in
`@owned_src_loans`). Such a loan grants the memory the container owns, which a header read does not touch; it is skipped
in the loop over the live loans of the place (`access`, `@header_read`). Everything else is checked as for `read`:

- A loan that is not an owned source's still conflicts with the read when it is exclusive: a reference to the container
  itself (`auto &r = (v = w); v.size(); r.push_back(1);` is `loan-conflict`, `neg_header_borrowed.cpp`), a returned alias
  `(from-arg ...)` of it.
- Every call that may reallocate, move, free or hand out the elements is unchanged, and takes the container with `write`
  (`push_back`, `emplace_back`, `insert`, `erase`, `resize`, `reserve`, `clear`, `assign`, `swap`, `operator=`, `append`,
  a non-const `data()` and `begin()`): the live element reference conflicts with it whether or not a `size()` came
  before it (`neg_header_mutators.cpp`, `neg_mutators_*.cpp`). A header read is never what ends or expires an owned
  pointer, since it is a read.
- A header read through an owned pointer (the inner vector of a `vector<vector<int>>`) is the usual access through that
  loan: the loan must be live.
- A `(header T)` is trusted at calls and is not checked against a defined function's body (refused); a function that
  only calls `size()` gets an inferred plain `read` of its argument, so a caller holding an element reference still
  conflicts with a call of it (conservative).

Why this is sound: the checker's element model already treats the owned pointers as pointing outside the container
object's bytes, whose reads and writes it does not track (a write through `x` is not a write of `v`'s header). The
elements never alias the header bytes: a `std::string`'s inline buffer is in the object, but `size()`, `length()`,
`empty()`, `capacity()` and `max_size()` read its length and capacity fields, which only the (`write`) mutators change.
Contracts that use `(header T)`: `size`, `empty`, `capacity`, `max_size` of `std::vector`, `size`, `empty`, `max_size` of
`std::deque`, the five of `std::string`, `size` and `empty` of `std::map`, `std::set`, `std::unordered_map` and
`std::unordered_set` (their node count). `c_str()`, `data()`, `begin()`, `end()`, `front()`, `back()` and `operator[]`
are not header reads: they read, or hand out, the element pointer. A new contract author states this about the function,
as for every trusted contract. The three copies of the call-effects parser accept the same form and reject a non-struct
`(header int)` alike (`tests/pathb-borrow/header/form_header*.ir`); the emitters read it as `read`.

### Iterators

`std::vector<T>::begin()` returns a `__gnu_cxx::__normal_iterator`, a struct holding one pointer (`_M_current`) into
the elements the vector owns, through the caller's buffer (`(sret ...)`). A returned alias names the result itself, so
four forms describe where a pointer an argument holds points, and what a call does with it:

```text
(call-effects "begin" (returns void (into 0 0 (owned 1 exclusive))) (nothrow) (noescape) (closed)
  (args (init (struct "It")) (addr (struct "Vec"))))
(call-effects "end" (returns void (into 0 0 (owned 1 addr))) (nothrow) (noescape) (closed)
  (args (init (struct "It")) (addr (struct "Vec"))))
(call-effects "deref" (returns (ptr int) (loaded 0 0)) (nothrow) (noescape) (closed) (args (read (struct "It"))))
(call-effects "next" (returns (ptr (struct "It")) (from-arg 0 0 exclusive)) (nothrow) (noescape) (closed)
  (args (advance (struct "It"))))
(call-effects "eq" (returns bool (uses 0 0) (uses 1 0)) (nothrow) (noescape) (closed)
  (args (read (struct "It")) (read (struct "It"))))
```

- `(into K OFF SOURCE)`, after the result type of a void or scalar call: after the call, the pointer at byte `OFF`
  of argument `K` (an `init`, `write` or `advance` argument whose type holds a pointer there, by its layout) points
  into `SOURCE`. The pointer's provenance is set as a store of it would set it; into argument memory under a summary
  it is `contract-escape`, as such a store is. `SOURCE` is an owned source of another argument, which takes a loan at
  the call as an owned result does (an implicit loan `&CALLEE#N`), or a loaded one.
- `(loaded K OFF)`, a result source or an `into` source: the object that the pointer stored at byte `OFF` of argument
  `K` (a `read`, `write` or `advance` argument) points into, the pointer as it was before the call. It takes no loan:
  the result keeps the stored pointer's own, so `*it` through an iterator from `begin()` keeps the vector's loan, needs
  it live, and needs it exclusive to write. The pointer is moved within its object (C++ pointer arithmetic stays
  there): external and owned memory stay so, a pointer into a local array becomes its ranged view, an unknown pointer
  stays unknown, and any other local pointer is refused, as arithmetic on it is. A pointer stored in memory the checker
  does not track is unknown. A loaded result has no other source.
- `(uses K OFF)`, after the result type of a call: the callee uses the pointer held at byte `OFF` of
  argument `K` as a value (an iterator comparison compares it). It must not point into ended storage
  (`use-after-scope`) or through an ended loan (`inactive-loan`), as a dereference must not, and its loans count as
  used at the call. Nothing is accessed through it. It may come with a returned alias (`_Bit_reference::operator=`
  returns the reference and uses its word pointer). `(derefs K OFF)` (the checker's `system-effects` templates only) is
  `uses` for a callee that reads or writes through the pointer: one of unknown provenance is refused, as a load through it is.
- `(advance T)`, an argument effect: a `write` that moves each pointer wholly inside the value within the object it
  points into, as `loaded` moves it (an iterator's `++`). The pointers keep their provenance instead of becoming
  unknown, so the iterator still holds its vector's loan after `++`. It needs one place, as `init` does.
- `(owned K addr)`, an owned source (of a result or of `into`) with an address-only kind. Its loan grants no access:
  an access through a pointer of it is refused (`access through an address-only owned pointer`). Taking another loan
  does not conflict with it, and taking it conflicts with nothing, but a mutation of its place (a `write` argument, a
  store, a move, a destructor) conflicts with it while it is live, as with a shared loan.

`scripts/pathb-containers.effects` gives `vector::begin()` and `cbegin()` an owned source under a shared loan for a
const vector and an exclusive one otherwise, and `end()` and `cend()` an address-only one. A range-based `for` calls
`begin()` and then `end()` on the same vector: an exclusive loan for each would conflict, and the end iterator is never
dereferenced, only compared. With an address-only loan the pair coexists, a write through `*it` is checked against
`begin()`'s exclusive loan, and a mutation of the vector while either iterator is still used (a `push_back` in the
loop body) is `loan-conflict` (`tests/borrowck/cases/vector_iter_invalidate.cpp`). `*(v.end() - 1)` is refused;
`back()` is the checked spelling. A non-const `begin()` and every `end()` take the vector as `addr` (they read only
its `_M_start` or `_M_finish` pointer, which no loan of the elements excludes; an exclusive owned source needs an
`addr` or `write` argument), so `end()` does not conflict with `begin()`'s exclusive loan either. The cost of `addr` is that an uninitialized vector is not reported there; a C++ vector is constructed before
any call, and ended storage, a moved-out value and a destroyed object still are.

`std::string`'s iterators (`__cxx11::basic_string<C>::begin()`, `end()`, `cbegin()`, `cend()`) have the same
contracts: the characters are memory the string owns, as `data()` and `operator[]` already say, so a range-based `for`
over a string checks and a `push_back` inside it is `loan-conflict` (`tests/pathb-borrow/iterators/string_*.cpp`).

The `__normal_iterator<P, C>` members get `operator*`, `operator->` and `operator[]` as loaded results, `++`, `--`,
`+=` and `-=` as `advance`, the postfix forms, `+`, `-` and the constructors (from a pointer or another iterator) as
`into` with a loaded source, `base()` as a shared alias of the iterator, and the comparisons and the difference of two
iterators as `uses` of both. The comparisons are free function templates whose arguments are both iterators: a
template's mode may be written `(MODE "PREFIX")`, which instantiates only for a pointee struct whose name starts with
`PREFIX`. The author thereby states that the argument is such an object, which the function reads and does not keep,
so it is not held to the rule for arguments after the first. An argument that a `loaded` source reads is not either:
what the function keeps of it is described. A template's `(sret %N T)` parameter takes the mode `init`, and the rule's
first argument is then the first other parameter.

**Raw pointers that the library moves.** `std::move_iterator<T *>` (a vector's reallocation, `std::make_move_iterator`) holds one
pointer at offset 0 as `__normal_iterator` does, and `std::advance<T *, N>` with the `std::__advance<T *, long>` it calls
(`std::next`, `std::prev`) is `__i += __n` through a reference to a raw pointer. Their bodies load a pointer from argument memory,
move it and store it back, which no inferred summary describes (`projection requires known local pointer provenance` for `++`,
`pointer arithmetic requires a local array object` for `+=`): 111 of the 1412 functions with those two reasons in the census of
"Fifth round" below. `scripts/pathb-containers.effects` gives `++`, `--`, `+=` and `-=` of `move_iterator<T *>` and the two
`advance` functions the `advance` mode: the pointer keeps its provenance and becomes what arithmetic on it gives, so one into
a local array is a ranged view of that array, one to a single local object is refused at the call as `p + n` is, and a use
after the array's scope is reported (`library10/ptr_advance_*.cpp`, `ptr_move_iterator_*.cpp`). A `move_iterator` over any
other iterator type is not matched.

An implicit loan needs a direct place as its source. A range-based `for` reaches the vector through its `__range`
temporary, a pointer slot stored once with `&v`; for an owned source, a register loaded from such a slot gets the loan
of that place, and the call checks that the source is that place, refusing the call otherwise.

Through a reference parameter (a region `*%N` with its loan) the call takes no loan of its own: the iterators hold
`owned:*%N`, the parameter's loan. A mutation of the vector through that loan then could not conflict with it, so a
mutation through a loan, or a child of it, ends the owned pointers that loan gave (they become pointers through an
ended loan) when it overlaps the bytes of the owner they name. An owned pointer remembers that owner range, so
`s.count++` inside a loop over `s.v` keeps the iterators; `s.v.push_back(1)` there ends them. A use of one afterwards is `inactive-loan`, and so is a comparison of one (`uses`). This also closes the
same gap for every owned source, such as `data()` or `operator[]` through a reference: `int &a = v[0];
v.push_back(1); return a;` in a function taking `std::vector<int> &v` was accepted before. The function gets no summary
now, so its callers are refused (`tests/pathb-borrow/iterators/ref_owned_push.ir` reports it under a declared summary).

These forms are trusted at calls only: a defined function is not checked against a contract with `into`, `loaded`,
`uses`, `advance` or an address-only source, and summary inference never chooses them. The checker, the QBE emitter and
its oracle parse them alike. Not covered: iterators of other containers (`std::string`'s `begin()` has no contract),
`reverse_iterator`, the vector members that take iterators (`insert`, `erase`), and a first-party function that
returns an iterator, which stores an owned pointer into its result buffer (`contract-escape`) and gets no summary.
A comparison through an iterator held in memory the checker does not track (a heap object) is not checked.

### Deques, and the vector members that keep or move elements

`scripts/pathb-containers.effects`, `tests/pathb-borrow/deques/`.

**Pointer elements** (`vector<GCObject *>`, `vector<const char *>`, `deque<T *>`). `push_back` and `emplace_back` now use
the `copy` and `move` modes, which also give a `std::vector<std::string>` and a vector of plain structs their
`push_back`/`emplace_back` (the `_M_realloc_insert` internals are never reached: the public member has the contract).
A pointer pointee in such a mode becomes a `(keep (ptr T))` argument, a `read` that records the argument index (in the
three copies of the call-effects parser). The vector keeps a copy of the pointer in memory the checker does not
track, which by the escape rule holds no local address, so at the call the pointer slot's provenance must be
`external` or null. A pointer to a local, into memory a place owns (`s.c_str()`, an element reference) or of unknown
provenance is refused (`a pointer kept by a call may hold a local address` / `has unknown provenance`):
`vec_ptr_ok.cpp` (a parameter's pointer, `new`, `nullptr`, a string literal) against `vec_ptr_local.cpp`. A function that
pushes its own pointer parameter has no closed noescape summary, so its callers are refused; the same function checks.

**Constructors and assignment.** `vector(n)`, `vector(n, value)`, the copy and move constructors, copy and move
assignment, `assign(n, value)` and `resize(n, value)` (the allocator is `peek`ed, the value `copy`ed). A copy or move
of the vector is the class itself, as for `std::function`.

**insert and erase** of a vector take the vector exclusively (they move elements, and invalidate the iterators at and
after the position, all of them on reallocation) and return an owned iterator under that exclusive loan. The position
arguments are `(position "PREFIX")`: a `__normal_iterator` passed by value, or a `_Deque_iterator` the ABI passes by
address, which is not a use of the loan its pointer holds, since the callee reads no pointer through it. The loans
that pointer holds, and the container's loans that only temporaries hold (`v.begin() + 1` computes from a `begin()`
temporary), end at the call: every pointer that held one, a copy of the iterator the caller keeps included, is a pointer
through an ended loan, so a use afterwards is `inactive-loan` (`vec_erase_stale.cpp`). A loan a named variable holds
(another iterator, a reference to an element) stays, and conflicts with the write: `vec_erase_other.cpp`. The classic
`it = v.erase(it)` loop checks. Two `begin()` calls alive at once (`v.erase(v.begin(), v.begin() + 2)`) conflict as two
non-const `begin`s do; write `v.begin() + 2` against `end()` or one `begin()` at a time. `insert` of a range, of an
initializer list and `emplace(pos, ...)` are not described.

**std::deque<T>.** The elements sit in separate chunks (not contiguous). In C++ a push at either end keeps the references
to elements and invalidates the iterators, and an insert or erase in the middle invalidates everything. The checker has
no loan that says "references stay, iterators do not", so every mutator takes the deque exclusively, exactly as a
vector's does: it is sound, strictly stricter than C++ for a reference across `push_front`/`push_back`
(`deque_ref_push.cpp` reports it; `deque_iter_push.cpp` and `deque_pop_loop.cpp` are the true invalidations). Described:
the default, copy, move and `(n, value)` constructors, the destructor, assignment, `swap`, `size`, `empty`, `clear`,
`resize(n)`, `push_back`, `push_front`, `emplace_back`, `emplace_front`, `pop_back`, `pop_front`, `operator[]`, `at`,
`front`, `back` (an owned pointer, shared for a const deque, exclusive otherwise), `insert(pos, value)`, `erase(pos)`,
`erase(first, last)`, and `begin`/`end`/`cbegin`/`cend` with the iterator's members (`*`, `->`, `[]`, `++`, `--`, `+=`,
`-=`, `+`, `-`, `==`, `!=`). A `_Deque_iterator` is four pointers (current element, chunk bounds, map node); only the
current one, at offset 0, gets a provenance, and the others are never dereferenced by the checker. The iterator buffer
that the ABI passes as an ordinary pointer (32 bytes, not an `sret`) is written `(init "PREFIX")` in a template: it is
the result buffer, not the object. Not described: `<`, `>`, `<=`, `>=` and the difference of two deque iterators,
`shrink_to_fit`, `assign`, `emplace(pos, ...)`, the range and initializer-list constructors, `rbegin`/`rend`.

**std::array<T, N>** stays refused (`array_refused.cpp`). Its elements are the object's own bytes, and a `from-arg`
source names one offset, not the one an index selects, so a contract would give every element the offset of the first
(initialization and range tracking would be wrong). No first-party file in the sample uses it.

### Associative container iterators

`std::map`, `std::set`, `std::unordered_map` and `std::unordered_set` members that return an iterator, or a pair holding
one, are described in `scripts/pathb-stdlib.effects` with the forms of "Iterators". A tree iterator
(`_Rb_tree_iterator<T>`, `_Rb_tree_const_iterator<T>`) and a hash table's (`__detail::_Node_iterator`,
`_Node_const_iterator`) is a struct whose one pointer, at offset 0, names a node the container owns (or, for `end()`,
the header inside the container object). Unlike `__normal_iterator` the pointer is a node, not an element, but the
contract needs nothing more: the node is owned memory of the container, so `(into 0 0 (owned 1 KIND))` gives it the
provenance of an owned result, `operator*` and `operator->` return `(loaded 0 0)` (a pointer into the same node,
keeping the container's loan), `++` and `--` are `advance` (they move to a neighbouring node of the same container,
which stays within its owned memory), and the comparisons `uses` both iterators.

| Member | Result | Loan of the container |
| --- | --- | --- |
| `begin`, `find`, `lower_bound`, `upper_bound` (non-const `map`, `unordered_map`) | iterator into the nodes | exclusive (an element can be written through it) |
| the const versions, `cbegin`, and every `std::set` / `std::unordered_set` one | iterator into the nodes | shared (the elements are const) |
| `end`, `cend` | iterator holding an address | address-only (`addr`): no access, no conflict with `begin`'s or `find`'s loan |
| `insert`, `emplace`, `try_emplace` | `pair<iterator, bool>`, the iterator at offset 0 | exclusive |

A looked-up key is `peek`ed. An inserted value (`insert`, `emplace`, `try_emplace`) is a copy or a moved-from
argument (`copy`, `move`), and the template accepts it only when the kept value holds no local address: a scalar that
is not a pointer, a `std::string`, an object of the class itself, or now a struct the module's `(borrow-layout ...)`
forms show holds only such values, which is a map's `std::pair<const K, V>`. A map of pointers (`std::map<int, int *>`)
or a `emplace("literal", 1)` (a reference to a `char` array is not a scalar) gets no contract, and the function that
calls it is refused (`tests/pathb-borrow/containers/map_pointer_value.cpp`).

What is reported follows from the loans, as for a vector: `erase(key)`, `insert`, `emplace`, `clear` or `operator[]`
while an iterator or an element reference is still used is `loan-conflict` (`map_erase_iter.cpp` erases inside a
range-based `for`, `map_find_clear.cpp`, `map_elem_insert.cpp`, `set_insert_iter.cpp`, `unordered_insert_iter.cpp`), and
an iterator used after its container's scope ended is `inactive-loan` (`map_scope.cpp`). A function that takes the
container by reference and keeps an iterator across a mutation through it gets no closed summary, so its caller is
refused (`map_param_erase.cpp`), as for a vector. Two non-const `find`s (or a `find` and a `begin`) alive at once
conflict, because each takes the container exclusively; take the second after the first iterator's last use, or use a
const reference. A range-based `for` over a non-const `std::set` calls the const `begin()` on a register that is a
pointer-to-const conversion of the `__range` slot; the implicit loan sees through that conversion (`ref_place`).

Not described, so a function that calls them is refused: `erase(iterator)` and `erase(first, last)` of the associative containers (the iterator cannot be proven dereferenceable and of this container; a vector's and a deque's are described by the `position` arguments above), `equal_range`, `emplace_hint`, `insert`
with a hint or an initializer list, `insert_or_assign`, `extract`, `merge`, `rbegin`/`rend`, an unordered container's
bucket interface and `unordered_set::emplace` with a non-scalar argument. The trust is the contract's: the
comparator, hasher and node constructors are not entered, as for the other members in `scripts/pathb-stdlib.effects`.

### Reference members

A struct's reference member (`const std::vector<Tok> &t;` in a parser, `Unit &U;` in a code generator) is bound when the
object is made and never rebound. With `NFCXX_PATHB_BORROW=1` the C++ frontend prints `(borrow-held (struct "N") OFF)`
beside the struct's record for each one. A method then reaches what the member refers to. Without more, a pointer
loaded from a member of `*this` has unknown provenance, and such a method gets no summary.

A summary says which reference members a function reaches, and how:

```
(call-effects "_ZNK6Reader3eofEv" (returns bool (held 0 0 read)) (nothrow) (noescape) (closed)
  (args (read (struct "Reader"))))
```

`(held K OFF MODE)`: the object that the reference member at byte OFF of argument K refers to is read (`read`) or
written (`write`). Argument K must be a `read` or `write` argument whose type has a reference member at OFF, at any
depth. A member of `const` type is only read.

Under such a summary the object is a region of the body too, named `*%N@OFF`, like an argument's (see "Verified callee
summaries"). It is the caller's memory, reached through a loan that lasts the whole call, shared for `read` and
exclusive for `write`. A pointer loaded from the member is that loan. Accesses through it are checked as accesses to an
argument region are. Its address cannot escape: a store of it into argument memory is `contract-escape`, and a return
of it is `contract-return-mismatch`. The body never rebinds the member: a store, a copy or a counted write over a
reference member of argument memory is refused.

The caller checks the access at the call, as it checks an argument of that mode, through the pointer the member holds
there:
- a local place: its loan must be live (and exclusive for a write), and its bytes initialized;
- memory a place owns (a vector's element): its owner's loan must be live, and exclusive for a write;
- external memory: an access to external memory.

The object takes part in the check for overlapping arguments, so `f(&g, &u)` with `g.U` bound to `u` is refused when
either is mutated. A member whose pointer the checker does not know is refused: one bound in a constructor (an `init`
argument), or a member of memory the checker does not track. A `write` call keeps the pointers the object's reference
members hold, since the callee does not rebind them.

Summary inference offers every reference member of a `read` or `write` argument: `read` for a `const` member, else
`write`. After a body verifies, the summary keeps the members the body reaches, each `write` only if the body writes
that object, and is verified again. Fixtures: `tests/pathb-borrow/members/held_*.cpp`, and `declared.ir`, which
the checker, the QBE emitter and its oracle parse alike.

A constructor binds them (see "Pointer members" below): its object is an `init` argument, whose reference members it
may store, each to what an `into` effect of its summary names.

Not covered: a function that returns a pointer into the bytes of a member's object itself (`b.toks[p]` with `toks` an array
inside the referent: the pointer is the held loan moved by a dynamic index, which names no source; one into memory the
object owns, a vector's or deque's element, is covered, see "Trailing storage, and objects a reference member refers to");
a reference member of a member's object (only one level is a region); and access through a pointer member, which may be
null or rebound (a plain pointer member has its own form: "Pointer members that a method reads through").

A method that reads through a reference member and also writes a field of its own object (`int next() { int r = t[p];
p++; return r; }`) is a `write` argument whose member is only `read`: `(args (write (struct "Cursor")))` with
`(held 0 0 read)`. Summary inference tries `init` before `write`, and an `init` object has its members unbound, so the
first use of one refuses; the search then moves that argument on to `write` instead of giving up (see "Inferred
summaries"). The summary found is verified as every inferred one is, and the caller's check of the member's object is
unchanged: `members/held_write_mixed_conflict.cpp` is a loan conflict on the vector the member is bound to.

The census of first-party code (`FNREFUSED` lines, see "Refusals on first-party code") shows that most
`reference member of untracked memory` refusals are the final check of a method whose own summary was not found, so its
`this` is external memory and a callee's `held` effect has nothing to follow; the cause is whatever refused the search.
What stays refused for its own sake:

- a constructor that binds a member to something reached through another member or an element (`f_(m.bc.fns[k])`):
  `from-arg` names the address of an argument's own bytes, not of an object an argument refers to;
- a method that returns a pointer into the bytes of a member's object itself (an array member of it, indexed at run time:
  `b.toks[p]`); `peek()` over a `std::vector` the member refers to is covered since the second round;
- a lambda whose captures are reference members when one of the functions it calls has no summary.

#### By-value and external objects

Two more places a reference member is reached are tracked with the same field-level provenance (the pointer the member holds)
as a pointer member, no new state:

- *An object passed by value* (a lambda `[&]`-capturing locals, `map1(a, [&](unsigned v) { return v + k; })`: the closure's
  captures are reference members). The callee's parameter is its own copy, the synthetic slot `*%N`; its members hold what
  the caller's copy held, memory that outlives the call. A summary names them as it does for a `read` or `write` argument,
  `(held K OFF MODE)`, with K a `(byval T)` argument: the body gets the region `*%N@OFF` for each, a pointer loaded from the
  member is its loan, and a copy of the parameter keeps that loan. The caller checks each access at the call through the
  pointer its own copy's member holds there (`(byval T PLACE)`: the local's stored pointer), exactly as for a read or
  write argument: the loan must be live (exclusive for a write) and the referent must not have ended, and the object takes
  part in the overlap check, so a closure that writes a vector another argument reads is refused. Inference offers every
  member of a `byval` argument and keeps the ones the body reaches.
- *An object in external memory* (a struct reached through a pointer parameter of a function that has no summary, or
  loaded from external memory): a `held` effect of a callee on it reaches external memory, an access to external memory.
  This is the rule for every pointer loaded from external memory (checked code never stores a local address there, the
  escape rule, and a member is never rebound), so a reference member of a struct the function does not own refers to memory
  that outlives it. It applies only when every origin of the argument is external: an argument that may be a local place
  is checked through the pointer its member holds (a local struct bound to a local keeps that local's loan, so returning
  its member, storing the struct where it escapes, or reading it after either dies is still an error), and memory a
  place owns (a vector's element) stays refused, as its members may hold a local address.

A held effect that reaches external (or owned) memory names no place, so the overlap check cannot compare it with another
argument: such a write is refused when another argument reaches external memory (`a reference member reaches external memory
that another argument may reach`), and a by-value closure's write through a member bound to memory the caller owns (an argument
or held region) is refused when another argument reaches caller memory too (`a closure writes memory the caller owns that
another argument may reach`): the caller cannot see that two external pointers alias (`hole_*`).

Fixtures: `tests/pathb-borrow/refmembers/` (`byval_*`, `ext_ok`, and the must-reject `bad_*` and `hole_*`).

Census effect (the 11 files that showed the refusals; `reference member of untracked memory` or `of unknown pointer
provenance`, then no refusal of either; no new error, check exit 3 as before): `tools/pathb-ptx-emit/emit_fn.cpp` 18 to 0,
`tools/gc7000/interp.cpp` 17 to 0 (a `map1`/`map2` instance per lambda), `tools/mpy/mpy_lower.cpp` 7 to 0,
`lib/ast/cmake/nfcast_cmake_cmds.cpp` 7 to 0, `lib/ast/cmake/nfcast_cmake_vm.cpp` 6 to 0, `lib/poly/nfcpoly.cpp` 4 to 0,
`lib/ast/cmake/nfcast_cmake_parse.cpp` 2 to 0, `lib/uop/nfcuop_hir.cpp` 2 to 0, `tools/yarvbc/yarv_lower.cpp`,
`lib/ast/cmake/nfcast_cmake_graph.cpp` and `tools/pathb-spirv-emit/emit.cpp` 1 to 0 each: 66 to 0, 54 more functions checked.
Most of those functions are refused for another reason too (a callee without a contract), so the refused count drops less.

### Pointer members

Three summary forms describe the pointer that a member holds, and are checked against bodies as well as trusted at
calls (`tests/pathb-borrow/summaries/loaded_*.ir`, `tests/pathb-borrow/members/bind_*.cpp`):

```
(call-effects "get" (returns (ptr char) (loaded 0 0)) (nothrow) (noescape) (closed) (args (read (struct "Box"))))
(call-effects "It::It(const It&)" (returns void (into 0 0 (loaded 1 0)) (into 0 8 (loaded 1 8))) (nothrow) (noescape)
  (closed) (args (init (struct "It")) (read (struct "It"))))
(call-effects "Reader::Reader(const Buf&)" (returns void (into 0 0 (from-arg 1 0 shared))) (nothrow) (noescape)
  (closed) (args (init (struct "Reader")) (addr (struct "Buf"))))
```

- A getter returns the pointer an argument holds: `(loaded K OFF)` (see "Iterators"). The caller gets back what it
  stored there, so a getter of a member bound to a local gives that local's address, and its use after the local's
  scope is `use-after-scope`. A pointer member of a union is a loaded source too: a scalar stored over it leaves the
  caller's pointer unknown.
- A copy constructor copies the pointers: `(into K OFF (loaded J OFF))` for each pointer member. A container's
  `begin()` copies those of the iterator it holds at byte BASE: `(into K OFF (loaded J BASE+OFF))`.
- A pointer handed over by reference (`tests/pathb-borrow/members/ref_pointer_*.cpp`): a getter `N *get(N *&q)` returns
  `(loaded K 0)`, the pointer the argument refers to; a constructor `H(N *&q) : p(q)`, `std::pair<N *, N *>(x, y)` and
  libstdc++'s `_Head_base(T *&)` put it in a member, `(into K OFF (loaded J 0))`, the pointer members and the arguments
  that refer to a pointer of the member's type taken in order; a swap of two pointers (`std::swap<char *>`) is
  `(into K 0 (loaded J 0))` with `(into J 0 (loaded K 0))`. Each is a candidate the search checks against the body, as
  the others are. Before, such a function had no summary (`return with unknown pointer provenance`, `store of unknown
  pointer provenance into argument memory`) and every caller was refused. A move constructor that also nulls its source
  (`__shared_ptr(__shared_ptr &&)`) is still refused: `store into a reference member of argument memory`.
- A constructor binds a member to an argument: `(into K OFF (from-arg J OFF2 KIND))`, the address of byte OFF2 of
  argument J. The caller lends that place (an implicit loan, as for a returned alias) for as long as the object holds
  the pointer: a write to the place while the object is still used is `loan-conflict`, as is an exclusive binding
  while a shared one is in use. `KIND` is `exclusive`, or `shared` for a pointer to `const`. The member's pointee type
  gives the loan's width.

In the body, the object a loaded source points to is an address-only region named `*%N@OFF`: the pointer stored at
the source on entry is its loan, and a store or a call that writes those bytes replaces it. A returned pointer that
still carries the loan is the stored pointer, moved within its object; any other is `contract-return-mismatch`. The
body may not access the object (`contract-address-only`), since the summary grants no access there. Passed on to
another loaded source, the loan stays as it is: only which object it names is checked. On every return,
the pointer at an into effect's destination must be the one it names (`contract-into-mismatch`), and storing it there
is not `contract-escape`. An init argument's reference members may be stored, to what its into effects name; those of
any other argument region are never rebound.

The pointers an `init` argument holds after a call, other than the ones its `into` effects name, point to memory no
local reaches: a summary that stores no address of its arguments (a verified one cannot: such a store is
`contract-escape`, and a store of a pointer read from other argument memory is refused) and a declared contract that is
`noescape` leave only pointers to a heap object, a global or null. The state keeps such a pointer as `unknown:init`.
A load gives it as unknown, as before, so no access through it is allowed: it may be null or singular
(`iterators/unknown_deref.ir`, `calls/init_pointer_unknown.ir`). A transfer takes it as external memory: an `into`
effect's loaded source, `(into 0 0 (loaded 1 0))`, and an aggregate copy into the caller's buffer or argument memory
no longer refuse it as unknown, so a returned local `Buf b; ...; return b;` whose move constructor copies the pointer
is accepted (`members/init_pointers_ok.cpp`). The destination holds the same marker. Only `init` arguments get it: a
`write` argument may keep a pointer it held before the call (a local's address), so those stay as they were.
A constructor that binds a pointer member to a local still has its `into` effect, which is applied after, so its
pointer is the local's address and `members/init_pointers_escape.cpp` stays refused.

A getter may move the stored pointer by a dynamic offset (`strtab + off`, `Obj::str(off)`): the moved pointer is a ranged view
of the loaded region, which keeps the region's loan, so a returned view still names the stored pointer's object and matches
the loaded source (`members/getter_loaded_index_ok.cpp`; a use of it after the object it points into has gone out of scope is
`use-after-scope`, `getter_loaded_index_dangling.cpp`). A read or write through the view is `contract-address-only`, as
through the region itself.

A loaded source may be exact, `(loaded K OFF exact)`: the pointer itself, not moved within its object. This is like
`__single` in Clang's `-fbounds-safety` or Checked C's `_Ptr<T>`. The body's pointer must carry the loaded region's
loan, not a view of it that pointer arithmetic made (`summaries/loaded_moved_exact.ir`). The caller keeps the pointer
it stored as it is, so it need not point into a local array (`members/exact_single.cpp`). A moved source makes it a
ranged view, which needs one. Inference makes every loaded source of a verified summary exact if the body still
verifies (`summaries/loaded_moved.ir` does not).

Summary inference tries a loaded result for each pointer member of each argument, after the from-arg and owned
sources. It tries into effects for a function returning no pointer whose body does not verify otherwise: every
pointer member copied from another argument of the same type, or from an object of that type within one (an
iterator's copy constructor, `deque::begin()`), then every member
whose pointee is the type of exactly one other argument bound to it (a constructor). It also offers `external` for a
struct pointee, so a function that stores its argument into an external field (`Value::object(Tag, GCObject *)`)
takes that argument as external memory. That argument is blamed alone before others the same store makes fail (the
result it is copied into). For two writable arguments of one struct type, it tries a swap: each
takes the pointer members the other held on entry (`_Vector_impl_data::_M_swap_data`, `vector::swap`). The write to
both arguments invalidates every pointer taken into either before the call, so the swapped owners cannot leave one
behind. When the only errors left are `contract-into-mismatch`, the into effects whose destination
held another pointer at a return are dropped and the rest tried again. A move constructor, for example, copies one
member from its source and resets another. Those errors blame no argument's mode.

Not covered: a constructor that binds a pointer member to an element (`It(int *p) : cur(p)`): its width is the
element's, not the array's; and an into effect of an owned source is trusted at calls only. A constructor that leaves
a member uninitialized (an implicit one, for a struct with an `int` and a member with a constructor) gets a `write`
summary, not `init`, so its caller must initialize the object first (`Range r{3, It()}` does).

### Pointer members that a method reads through

A reference member is bound once and never rebound, so `(held K OFF MODE)` can say what it refers to. A plain pointer member
(`int *p;`, `Node *head;`, `Session *s_`) may be null, uninitialized, rebound by anyone, or dangling. A method that reads
`*p` used to get no summary, because a pointer loaded from argument memory has unknown provenance, and every caller was refused
(the largest group of `no-summary` roots in the census of first-party code). The same form now describes it:

```
(call-effects "Box::get() const" (returns int (held 0 0 read)) (nothrow) (noescape) (closed) (args (read (struct "Box"))))
(call-effects "Box::next()" (returns int (held 0 0 read)) (nothrow) (noescape) (closed) (args (write (struct "Box"))))
```

`(held K OFF MODE)` on a pointer member means: the callee reads (`read`) or writes (`write`) the object that the pointer at byte OFF
of argument K points to, as the pointer was *on entry*, and **does not rebind the member**. Argument K is a `read` or `write`
argument (not a by-value one). The member is a field of pointer type at any depth of the struct that is neither a reference member
nor an external field, not in a union and not an array element, and its pointee is a scalar or a struct with a semantic layout
(not `void`, a function, a pointer to a pointer, an incomplete type). A pointer to `const` is only read. No syntax is new, so the
three parsers of `call-effects` (this script, `scripts/pathb-qbe-emit.rb`, `tests/mruby/oracle/pathb-qbe-emit.rb`) are unchanged:
which kind of member OFF is comes from the struct's layout (the borrow marks), and the checker alone gives the form its meaning.

**The body** gets the same region as for a reference member, `*%N@OFF`, reached through a loan that lasts the whole call. What
makes a plain pointer different is checked by the body's verification:

- A store over the member, an aggregate copy over it (`*this = z`), a counted write over it, and a call that may write it (a
  call whose argument is the object with `write`, `init` or `advance`, unless that callee's own summary names this member as held,
  which keeps it) are refused or leave the member unknown: the pointee read after would not be the one the caller checked. At every
  normal return the member must still be as it was on entry (`a pointer member the summary reaches may have been rebound`).
- The pointee cannot be freed: `delete p` and `free(p)` pass the region's pointer where a callee needs an owned or external one
  (`external-argument` on the region, which names no argument, so inference ends with no summary).
- Its address cannot escape: a store of the pointer into other argument memory is `contract-escape`, as for a reference member.
- The pointee is one object of its type. A string or counted argument of a call that runs on past it (`strlen(s)` or a `memcpy` of
  several bytes from a `char *s` member) reaches bytes the caller would not check: refused (`string or counted argument through a
  pointer member`; `bad_strlen.cpp`, `bad_memcpy.cpp`). The same holds for an out-of-range constant offset (`check_range`).
- Only one level is a region. A pointer loaded from the pointee (`head->next->v`) and a reference member of the pointee have no
  region: they are refused as before. A pointer moved by arithmetic (`p[i]`) is read under `(held K OFF span)`, below.

**The caller** checks the pointee at the call exactly as for a reference member (see "Reference members"), through the pointer
that its own state holds in the member:

- a pointer the checker knows nothing about, or none (a null member: a null pointer has no provenance), is refused: the callee
  would dereference it. A member never stored is an uninitialized byte of an argument that must be initialized;
- a local place: the loan must be live (a pointee that has gone out of scope is `use-after-scope`) and exclusive for a write,
  and its bytes must be initialized (`uninitialized`);
- memory a place owns (a vector's element): the owner's loan must be live (`loan-conflict` after a growth);
- external memory, or an object in external memory: an access to external memory;
- the pointee takes part in the overlap check with the other arguments and the other held members: `f(b, x)` with `b.p == &x`
  is refused when either mutates, as are two members of one object that point to one local and are both written, and a member
  that points into its own object.

A `write` call that names the member as held keeps the pointer that the caller knows (the body is verified not to rebind it), so
`b.next(); b.next();` is checked twice. A `write` call that does not name it (`bump()` that only touches `n`) may rebind it: the
pointer is unknown afterwards and a later method that reads through it is refused (`ptrmembers/bad_after_write.cpp`).

**Inference.** Summary inference is unchanged for a function that gets a summary without it. A function whose search ends with a
refusal that mentions provenance, and that has an argument pointing to a struct with plain pointer members (at most
`LOADED_CANDIDATES`), is searched a second time with `(held K OFF MODE)` offered for those members (`read` for a pointer to `const`,
else `write`), all of them at once, then one at a time: a body that rebinds one member and reads another is still summarized for the
second. The candidate is verified as every one is, and the summary keeps the members the body reaches, `write` only if the body
writes the pointee ("Reference members"). An object argument tried as `init` first (its members unbound) moves on to `write`. A
library call that calls a closure (`std::function`, a user template) refuses a closure operator that has such an effect: a by-value
pointer capture is not described by it.

Fixtures: `tests/pathb-borrow/ptrmembers/` (`*_ok.cpp`, and the must-reject `bad_*.cpp`: null, uninitialized member, uninitialized and
dangling pointee, a struct holding a local's address returned, a callee that rebinds the member (store, aggregate copy, a nested
call before or after the read), frees it (`delete`, `free`), stores it into another argument, aliasing (the pointee as an argument,
two members, two objects, the object itself), a second-level pointer, a vector that grew), and `declared/`, the
form declared by hand: the checker verifies the body, and the QBE emitter and its oracle parse it.

#### Pointer members that a method indexes (`(held K OFF span)`)

`unsigned char byte() { return p[pos++]; }`, `int at(long i) const { return p[i]; }`: the member's pointer is moved by a dynamic
index and read. A pointer loaded from argument memory had no provenance, so the index was `pointer arithmetic requires a local array
object`, and under `(held K OFF read)` the pointee is one object, which the index leaves. This was the most frequent first-party
shape behind that refusal (a byte reader over a buffer, a table of rows).

```
(call-effects "Reader::byte()" (returns unsigned_char (held 0 0 span)) (nothrow) (noescape) (closed) (args (write (struct "Reader"))))
```

`(held K OFF span)` is `(held K OFF read)` whose pointer may also be moved: the callee reads elements anywhere from the member's
pointer to the end of the object it points into, reads only, keeps nothing and does not rebind the member. It is to a pointer
member what `(span T)` is to a pointer argument, and it is for a plain pointer member with a scalar pointee only.

- *The body* gets the held region with the span's rule: a pointer moved from it is a ranged view that may be read with no bound;
  a write through it is `write-through-shared-loan` or a refusal, a returned view matches no source, and everything else that
  holds for a held plain pointer still does (the member as it was on entry at every return, no free, no escape). So `*p++` on the
  member itself (`bad_index_walk.cpp`) and `p[pos++] = v` (`bad_index_write.cpp`) still get no summary.
- *The caller* checks the rest of the object from the pointer that its member holds, as for a `(span T)` argument
  (`held_span_width`): of a local, every byte from there to the end of the object or loan must be initialized (else the call is
  refused, `string or counted argument may read bytes not known to be initialized`: the callee may stop before it), the object
  must be live (`use-after-scope`) and the rest is conflict-checked as a read; external and owned memory are as for any held
  member (the owner's loan must be live: `bad_index_vector_grow.cpp`); a null or unknown member is refused. In the caller's own
  argument memory the rest is known only for a `(span T)` argument, whose caller checked it: for any other argument the call is
  refused, and the refusal names the argument, so inference tries `(span T)` for it (`first(const unsigned char *d, n) { Reader
  r{d, n, 0}; return r.byte(); }` is `(span unsigned_char)`: `index_arg_ok.cpp`, `bad_index_one.cpp`). A wrapper cannot hide the
  extent behind a `read` of one element this way.
- *Inference* runs the second search (the one that offers `held` for plain pointer members) also when the first one's refusal
  was arithmetic on a pointer of unknown provenance. There, arithmetic on the object of a held scalar member is retried once
  with `span` for that member, whatever the member's constness; the candidate is verified as every one is. Nothing else
  changes: a function that had a summary keeps it.

Why this is sound: the body's reads through the view are covered by the caller's check of the whole rest, which uses the pointer
the caller's own state holds (so a dangling, null or unknown one is caught there); the one fact that is trusted is the one every
`span` and every pointer parameter relies on, that the callee's reads stay inside the object the pointer points into. The form is
parsed by the checker (`span` is `read` plus the mark) and accepted by the QBE emitter and its oracle, which only validate it.
Fixtures: `ptrmembers/index_*.cpp`, `ptrmembers/bad_index_*.cpp`, `ptrmembers/declared/declared_span.ir`.

Not covered: a pointee reached through a second pointer, a write through an indexed member, an array member's elements, a by-value
argument's pointer members, and the loop that walks a chain (`owner_proto(Frame &)`: `r = r->prev` reads `prev` of an object that
is itself reached through `prev`); `Node::adopt(Node *&)` stores the address of its own argument into the pointee, which is
`contract-escape`. Those callers stay refused. A pointer-result getter whose pointee has no layout (`Var::src()` returning `Lang *`)
is another gap, not this one.

### External fields

`[[nfcxx::external]]` on a pointer member says the member holds external memory only: a garbage-collected object, a
heap object no local owns. The EDG patch in `3rd/edg` takes the attribute on a nonstatic data member. The frontend
prints `(borrow-external (struct "N") OFF)` beside the struct's record for the member, also for a member of a union
member, at the union's offset:

```cpp
struct Value {
  unsigned char t;
  union { int64_t i; double d; [[nfcxx::external]] GCObject *o; };
};
```

A pointer loaded from the field is external memory, also from argument memory. So `Value::s()`, which returns
`reinterpret_cast<String *>(o)`, has the summary `(returns (ptr (struct "String")) (external))`. The checker enforces
the mark on every write that can reach the field:
- a pointer stored into the field must be external memory (or null); a local's address is `external-field`, and one of
  unknown provenance is refused;
- a copy into the field must come from memory the checker does not track (which holds no local address), from an
  external field of the source's own type, or carry an external pointer;
- a counted write (`memcpy`) over the field is refused.

The mark goes by the storage's own type: a buffer of another type cast to the marked struct holds no external field.
Scalar members of the union (the `int64_t`) can hold no local address either, since a pointer-to-integer conversion is
refused. Fixtures: `tests/pathb-borrow/members/external_*.cpp`.

Code that other compilers also build spells the attribute through a macro that `__has_cpp_attribute(nfcxx::external)`
enables, so gcc and clang see nothing and warn about nothing (`NFCAST_EXTERNAL` on `Value::o` in `lib/ast/nfcast.hpp`).
A function that stores its pointer argument into the field takes that argument as `external` (see "Pointer members"),
and its callers can pass no local's address.

Summary inference leaves an external field out of the `into` effects it tries for a copy or move constructor, a
`begin()` and a swap: its pointer holds external memory only, so copying its bytes needs no effect, and an `into`
effect cannot name a union member. A struct with a plain pointer, an external union pointer (`nfcast::Value`) and a
`std::string` therefore gets a move constructor summary naming the plain pointer, as it would without the union
(`members/external_union_move.cpp`). Before, the search formed an effect for the union member and failed on it.

### Open summaries

A summary is `(closed)` or `(open)`. `(closed)` promises no access outside the argument regions. `(open)` allows
accesses to external memory as well: globals, the objects that external pointers reach (`o->gctype` through an external
field), and `stderr`'s buffer through `fprintf`.

External memory holds no local address (the escape rule), and accesses to it are not tracked, so a caller checks an
open callee as it checks a closed one. A closed summary's body reports any access to external memory as
`contract-not-closed`. Summary inference retries such a body as `(open)`. The checker, the QBE emitter and its oracle
accept both forms. The `closed` in the destructor reasoning under "Throwing calls" concerns local storage only, which an
open destructor does not touch either.

## Verified callee summaries

When a module defines a function and also declares `call-effects` for its name, the checker
checks the body against the summary while analyzing that function. Callers keep using the summary
as before, so a module whose definitions all verify no longer depends on trusting them.

The signature must agree: the return type is the summary's result, the parameter count is the
argument count, `value` parameters are nonpointer scalars of the same ABI class, and memory effects
take pointer parameters. Disagreement is malformed IR.

Each memory argument `%N` points to a synthetic region named `*%N`, sized by the effect type.

| Effect | Region at entry | Access inside the body | Required on every normal return |
| --- | --- | --- | --- |
| `addr` | nothing | an exclusive loan `*%N`, but any access is `contract-address-only` | nothing |
| `read` | declared fields initialized | through a shared loan `*%N` | nothing |
| `write` | declared fields initialized | through an exclusive loan `*%N` | declared fields initialized |
| `init` | uninitialized | through an exclusive loan `*%N` | declared fields initialized |
| `consume` | live drop obligation `*%N` | owned place | obligation consumed or moved |

The argument loans last for the whole call. They cannot be ended with `loan-end`, and last-use
inference never expires them. The body can reborrow them (`(reborrow ... "c" shared "*%0" %0)`) or
use them as a `call-borrow` parent. A consumed argument is released by `(drop-state "*%N")` or by
passing it to another consuming call. Padding never counts as initialized at entry. A `write`
argument does not track the drop obligations of its caller.

The other promises are checked as follows:

- `closed`: any load or store through external storage, such as a global, is `contract-not-closed` (an `(open)` summary allows it, see "Open summaries").
  Pointer values loaded from argument memory have unknown provenance and are refused when used.
- `noescape`: storing a local, argument, or loan-derived pointer into argument memory is
  `contract-escape`. Storing a pointer of unknown provenance there is refused. Returning an
  argument pointer is allowed only through the declared returned alias.
- Returned alias: every returned pointer must lie in a declared source's argument region at that
  source's offset. An `exclusive` source also needs an all-exclusive loan chain. A returned
  pointer that matches no source is `contract-return-mismatch`, naming the region of a source in
  the same argument, or else the first source's region.
- `nothrow`: every call in the body already needs a contract, and no contract the body calls is `may-throw`.
  A body that calls a `may-throw` callee, other than itself, is `contract-may-throw` under a `nothrow` summary.

A verified function needs no local declaration facts beyond `(decl %N param)`. Region names
cannot collide with local slots, symbols, or loan IDs. A body that calls an uncontracted function
is still refused. Recursive and mutually recursive definitions are checked against the same
summaries they use, so the summaries work as an inductive hypothesis. That is sound only for
partial correctness: a non-terminating call satisfies any summary. External definitions,
summaries that this module does not define, and C/C++ prototype correspondence remain trusted.

The fixtures are in `tests/pathb-borrow/verify`. The runner also lowers
`tests/pathb-borrow/contracts/callees.cpp` through the real frontend, prepends correct and incorrect
summaries, and checks both results. `tests/mruby/pathb-edge/verified_callee_facts.ir` links verified
callees with their caller and runs natively.

## Inferred summaries (opt-in)

```sh
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries example.ir
```

This mode gives each defined function other than `main` that has no `call-effects` form a summary
inferred from its body. Each inferred summary is printed as an `inferred: (call-effects ...)` line
before the result, in a form the checker and both emitters accept. Callers are then checked
against it, exactly as for a hand-written summary. Explicit summaries are never replaced; they are
verified as before. The option combines with `--infer-loan-ends`, which applies both to the search
and to the final check.

The search is a verification loop, not a separate analysis:

1. Functions are visited callees first. A self-recursive call uses the candidate under test.
2. Scalar parameters become `value`. Each pointer parameter starts at `read` and moves to `init`,
   then `write`, only when a diagnostic names its region `*%N`. A diagnostic that names no argument
   region, or a refusal, ends the search with no summary. One refusal is not final: a candidate that
   makes an `init` argument of a struct with reference members refuses at the first use of a member (an
   `init` object's members are unbound, see "Reference members"), so that argument moves on to `write`
   and the search goes on (`members/held_write_mixed_ok.cpp`). A parameter with a `(readonly %N)` fact
   (a Rust `&T`, from the monomir translator) is only ever `read`, and as a result's source only
   `read`/`shared`.
   An `init` argument that some return leaves unwritten first tries a success condition (`(success nonzero)`, for an integer
   result also `(success zero)`) before it moves to `write`: "Out-parameters written on success".
3. A pointer result tries each argument region and each aligned offset in turn. Its source
   argument tries `write`/`exclusive` first, because a pointer to non-`const` lets the caller
   write through it. It then tries `read`/`shared`, then `write`/`shared`.
4. The first candidate whose body has no diagnostics is kept.
5. If no single source verifies, the result tries the set of argument ranges that the candidates'
   bodies returned (on any path), once it has at least two. Each source argument's modes advance as
   in step 3. A candidate that returns a range outside the set adds it, and the larger set is tried,
   at most once per range. `pick` above returns `*%0` on one path and `*%1` on the other, so no
   single source verifies, and the set of both does.
6. Each argument region is tried as an owned source, after all offsets (see "Owned sources").
   The set of step 5 may include it.
7. A `read` or `write` argument whose bytes the kept candidate's body never accessed becomes
   `addr` if the body still verifies so. `std::addressof`, `pointer_traits::pointer_to` and
   `basic_string::_M_local_data()` take their argument's address only, and their callers may then
   pass storage that is not initialized yet, such as a string's inline buffer.
8. A pointer argument the body passes to an `external` argument becomes `external`, and a pointer
   result that no source verifies tries `(external)` last (see "Heap allocation"). A `void` pointer
   argument is only ever `addr` or `external`.

A function with no surviving candidate keeps the plain analysis, and calls to it are still refused.
So inference cannot accept anything the verifier would reject. It can only fail to find a
summary. Pointee types come from the parameter types with `const` removed; `void` pointees,
and aggregates without semantic layouts are not inferred. What a function with no pointer result keeps of its arguments is inferred
from its own stores ("Spans, optionals and erased iterators"). A `const` pointer
result tries only `read`/`shared`, then `write`/`shared`. `consume` is never inferred, because it would assert an ownership policy that the body
alone does not establish. Mutually recursive functions get no summary and need explicit ones.

The order chooses one summary when several verify. `read` is preferred, and `init` over `write`,
so a callee that only stores gets `init`. A returned alias is `exclusive` whenever the body
allows it, even if the body only reads, so callers can write through the result. One source is
preferred over several, since every source stays borrowed at a call. The C++ `std::max` and `std::min`
of libstdc++ get two-source summaries this way.

### Members a callee leaves alone, and deep borrows

A `write` argument may have any of its pointers replaced, so after the call the caller no longer knows what they
point to. `(intact K OFF)` says that the callee does not rebind the plain pointer member at `OFF` of its write argument `K`
(`contract-rebound` where a return may find it changed), and the caller keeps what it knew. It claims nothing
about the object the member points to; `(held K OFF MODE)` does, and implies it.

Inference looks for these where a function has the `(infer-intact)` fact, which the Rust route puts on every function.
The fact also changes the search for a summary: `external` is tried last, since no caller of a Rust function
could satisfy it with a local; pointer members of by-value arguments and pointers behind a `&mut &mut T` are offered as
held members too; and a callee that reaches a member the candidate does not mention starts that search. C++ functions
do not have the fact, and their summaries are as before.

In such a function, borrows are deep, as in Rust. A borrow of all of `w`, or a move of it, conflicts with a live borrow made
through a `&mut` reference inside it: with `a = &mut w.r.x` live, `g(w)` is an error whether or not `g` goes there. Loans made
through a pointer stored in the borrowed bytes are found as descendants of the loan that pointer holds, and so on
through what it points to. A call's result is left to the loans it `keeps`. `tests/pathb-borrow/summaries/intact_*.ir` are
the cases.

### Members a callee may set, and loans that linger

The same fact turns on these, so C++ results do not change:

- **Set on some paths.** `(intact K OFF)` together with `(into K OFF SOURCE)` says that the member is unchanged or
  refers to `SOURCE`. `(into K OFF (null))` says that it is null, which borrows nothing. A caller takes the union.
- **Several sources.** Two members, or a member and the result, may name the same argument, and a member may take what
  another member of the same argument held (a swap). Sources the body never stores are removed from the summary.
- **Several places.** An `init` or `into` argument may be one of several places. Each then holds the new value or its old one.
- **Overlapping arguments** of a call are an error (`argument-overlap`), not a refusal.
- **Lingering loans.** A store to a member, `w.r = p`, does not end the loan that `w.r` held: `w`'s type has one lifetime
  for both, so the loan lives while `w` is used. A store of the whole local ends it. `(assign-whole $"w")` marks an
  assignment of the whole local that is made field by field.
- **Loans made again in a loop.** A static loan has one ID, so making it again would end the demand for its earlier
  instance. If a local that holds that instance is still used before it is assigned whole, the demand is kept
  (`keep_remade_loans`): an exclusive loan is then `loan-already-active`, and a write between two shared ones conflicts.
- `(let-go ADDR)` forgets the reference stored at `ADDR` without using it: the drop of a `Vec<&T>`.
- **A local that ends while a slot may still hold a reference to it**, lingering or not: `loan-conflict` where the slot is used
  again, and at once if the slot is a parameter's memory (E0597).
- **Members of held objects.** `(held K OFF INNER MODE)`, `(intact K OFF INNER)`, `(into K OFF INNER SOURCE)` and
  `(loaded J OFF INNER)` speak of the member at byte INNER of the object that the member at OFF of the argument refers to:
  `q.w.r` in `&mut Q`. They need the outer `(held K OFF MODE)`. The loan of such an object is named `*%N@OFF@INNER`.
- `(through-mut ADDR)` precedes a write or an exclusive borrow through the `&mut` stored at `ADDR`. It conflicts with any loan of the
  place that holds the reference, shared ones too: with `let r = &w` live, `w.r.x = 1` is E0506.
- `(may-hold DEST SOURCE...)` says that the memory DEST may hold what the SOURCEs hold from here on, whatever the callee's body does: a
  signature's lifetimes. DEST and SOURCE are `(at "slot" [OFF|all])`, the slot's own bytes, or `(behind "slot" [OFF|all])`, those the
  reference in the slot points to. The loans linger in DEST, and follow a move or copy of it to another slot. When
  DEST is a `behind` with an offset, the pointer there may also be any of the sources' (a weak update: `Cell::set` of a reference). The same
  source forms after the names in a reborrow's `(keeps ...)` are what a call's result keeps borrowed.
- **What a held pointer may point to.** On the Rust route the object a pointer member refers to may be a reference or an array
  too (`&mut [&T]`), and a source may be loaded from a `byval-deep` argument. A held object that is written may be one of
  several places: each is written weakly.
- **Enum bytes.** Variants share bytes, so on the Rust route: a borrow of a payload that the enum's record does not describe
  is one of plain bytes; a copy into or out of bytes that only variants' obligations cover is no move of an owned value; and the drop
  of a variant's value uses the pointers at its own type's offsets, not another variant's there. A value inside an array of
  structs may have undefined padding.

`tests/pathb-borrow/summaries/{into,loan_remade,may_hold,member,nested,through_mut}_*.ir` are the cases, with the `loop`, `member` and `option` cases of
`tests/mrustc-borrow`.

### Declared result sources

`(result-sources %N...)` in a function states what its signature promises: a pointer result borrows
from these parameters and from no other. It is what a Rust signature's lifetimes say, and a caller
is checked by rustc against the signature, not the body. With the fact, every candidate's sources
include each listed parameter (one the body does not return is a source at the first place in the
argument where the result fits), so `fn first<'a>(a: &'a i32, b: &'a i32) -> &'a i32 { a }` keeps
`b` borrowed at its calls too. A summary whose result borrows from a parameter outside the list is
reported as `lifetime-signature: %N` (exit 1): the body returns a borrow the signature does not
allow. Listed parameters are tried as sources first, and only a source the body was seen to return is reported
(a body that never returns breaks no signature). Loaded, owned and external sources are not compared with the list. A function without the
fact is inferred as before. `tests/pathb-borrow/summaries/result_sources_*.ir` are the cases.

## Implicit returned loans

A returned alias normally needs `call-borrow` to name its loan. The C++ frontend emits a plain
`call` instead. When a plain `call` matches a returned-alias summary and its source argument is a
direct local place or constant offset, the checker creates a root loan for that call site. The
source can also be a register defined once by a pointer `bitcast` of such a place. That is the
qualification conversion C++ inserts when it passes `&s` to a pointer-to-`const` parameter. The
loan is named `&CALLEE#N` and has the summary's permission and range, so

```text
(let %0 (ptr int) (call (ptr int) &"pick" $"x"))
```

checks like `(call-borrow (ptr int) "&pick#1" root &"pick" $"x")`. A summary with several sources
gets one such loan per source whose argument is a place, `&pick#1.1`, `&pick#1.2`, and so on (see
"Several sources"). Lowered C++ has no `loan-end`
facts, so these loans require `--infer-loan-ends`; without it the function is refused.

A source whose provenance is only known by dataflow, such as a pointer loaded from a slot, gets no
loan of its own. Rust passes such pointers: the argument is a reference the caller already holds.
The result is the source pointer moved by the summary's offset, with the same provenance, as a copy
of the pointer would be. Its uses therefore need the source's loans and storage live, and
`--infer-loan-ends` keeps them live while the result is used. A `call-borrow` with a declared parent
still names a separate child loan.

Together with `--infer-summaries` and the temporary facts, a lowered C++ program can be checked
end to end with no annotations. `tests/pathb-borrow/contracts/aliases.cpp`
passes `bump(second(&s))` through an implicit exclusive loan. A variant that writes `s.b` while it
still holds the alias reports `loan-conflict`.

## noreturn

A call that never completes normally ends its path. The checker knows three kinds of such call:

- The runtime's own: `__throw`, `__rethrow`, `__cxa_throw`, `__cxa_rethrow`, `std::terminate`, `__cxa_call_unexpected`
  (the lists `EH_THROWS` and `EH_NORETURN`).
- A callee whose summary carries `noreturn` as a second word of its throw form: `(nothrow noreturn)` or
  `(may-throw noreturn)`. A declared contract says so for the libc functions that end the process (`exit`, `_exit`,
  `_Exit`, `quick_exit`, `abort`: `scripts/pathb-libc.effects`) and for the `std::__throw_*` helpers
  (`scripts/pathb-string.effects`, `may-throw noreturn`). The three parsers (`scripts/pathb-borrowck.rb`,
  `scripts/pathb-qbe-emit.rb`, `tests/mruby/oracle/pathb-qbe-emit.rb`) accept the form and no other second word.
- A first-party function whose inferred summary carries it. `--infer-summaries` marks a candidate that verifies
  `noreturn` when no `return` statement of the body is reachable: every path ends in a call of the first two kinds, in
  `(unreachable)`, or in a loop that never exits. `FnLower::fail`-style helpers (`[[noreturn]] void fail(...) { throw ...; }`)
  and the functions that only call them get it with no attribute from the front end: the attribute is not read, the body
  is the evidence. (A front end `(noreturn)` fact would help a function declared `[[noreturn]]` with its body in another
  translation unit; the checker takes none yet, so such a callee has no summary and stays a refusal.)

At a call of such a callee (an `(eval (call ...))` of a direct symbol) the statement has no normal successor: the state
after it is bottom, so the code after the call, and the function exit it would reach with an `sret` buffer or an output
argument uninitialized, are not checked on that path. What is kept:

- The call's own checks run: its arguments are read and checked as for any call, so an uninitialized read before the call,
  or at it, is still reported.
- The exceptional edges are independent of the normal edge. A `may-throw noreturn` callee still counts as a throw point:
  `refuse_live_drops` refuses a live drop obligation there, an enclosing `try` still gets its handler edge, and the
  function's own summary becomes `may-throw`. A `nothrow noreturn` callee (`abort`, `exit`) leaves no unwinding path, so
  a live obligation needs no cleanup before it: the process ends.
- A function's own name is not trusted by its own summary: a recursive call that never returns is not evidence that the
  function does not return (the candidate verifies without it, and the body then has a reachable return).

Soundness. Inference requires every path dead: the checker's reachability over-approximates the real one (a branch
condition it cannot decide goes both ways), so `no reachable return` implies no execution returns. The reachable set is
computed with the callee summaries as they are, so a callee marked noreturn must itself have passed the same test (or be a
declared contract the file's author vouches for, as every declared effect is trusted). A summary that claims `noreturn`
and is checked against a body with a reachable `return` is the diagnostic `contract-noreturn-returns`. Nothing marks a
function noreturn from an attribute alone; nothing marks one from a path the checker refused to follow (a refusal ends the
whole function with no summary). The cost of a wrong declared `noreturn` is a hidden error on the normal path of the call, as
for any wrong declared contract.

## Refusals and limits

Exit status is 0 for supported local checks passing, 1 for a detected lifetime/initialization
error, 2 for malformed IR, and 3 when analysis is unsupported. Diagnostics identify functions and
slots, and name the source line of the statement when the IR has `loc` statements.

With `--emitted-only` the checker analyzes only the functions the QBE emitter keeps (its `prune`): external
definitions, `(constructor)`/`(destructor)` functions and alias targets, and whatever they refer to by `&` or
`@`, transitively, including through global initializers. A `(weak)` (inline, template) or `(static)` definition
nothing reaches is not emitted, so the checked code is the emitted code: another translation unit that needs a
weak definition has its own copy, checked with that unit. The many unused library instantiations of a hosted
C++ unit then no longer refuse it (`tests/pathb-borrow/emitted`). It is opt-in because a source language may
require more: Rust rejects a borrow error in a function nothing calls, and the Rust translator marks every
function `(weak)`.

`scripts/pathb-borrowck-tally.rb` lowers a corpus (by default the C++ programs under `tests/`) and counts the
verdicts and first refusal messages in four modes: plain, with `--infer-loan-ends --infer-summaries`, with the
runtime and libc effects files too, and with `--emitted-only` on top.
Verdicts listed in `scripts/pathb-borrowck-tally.known` (a file and its exact first diagnostic) are reported as
known rather than as errors. The two entries are `tests/cases/qbe_uninit_*.cpp`, which copy an indeterminate
one-char struct by value: the checker's `uninitialized` is correct, and those programs stay as QBE regressions. On 139 lowered programs, before and
after accepting external projections and external call arguments (and adding `--emitted-only`):

| mode | accepted | errors | refused |
| --- | --- | --- | --- |
| plain | 35 → 38 | 11 → 11 | 93 → 90 |
| inferred | 70 → 72 | 13 → 13 | 56 → 54 |
| inferred, effects files | 74 → 76 | 13 → 13 | 52 → 50 |
| inferred, effects files, `--emitted-only` | — → 78 | — → 13 | — → 48 |

Every error stayed the same error. Counted with each function checked on its own, refused functions in the
inferred mode fell from 8416 to 6152, and to 759 among emitted functions. The leading program refusal is still
a call without a contract: mostly a module function that gets no summary, because a parameter points to a
struct with no layout record (`std::string`, `void *`), it touches globals, or its body is refused.

A `switch` is a branch to each of its `(case C)` and `(default)` markers, at any depth of its body's blocks (a
nested switch's markers are its own), and to the statement after it when it has no default. The checker does not
follow which case the value selects, so every entry is checked, as both arms of an `if` are. `break` leaves the
switch, and a case without one falls through into the next (`tests/pathb-borrow/emitted/switch_*.cpp`).

`(set %N OPERAND)`, which lowers `?:`, `&&` and `||`, reassigns a register. A pointer register
assigned on each branch carries the union of their provenance. `(null PTR)` has no provenance, so
it adds nothing at a join, and a value that can only be null cannot be dereferenced.

A store through a pointer that may name several places writes one of them. It is a *weak update*:
every place must allow the write (live storage, no conflicting loan, no shared loan), and each place
may keep its old contents. Its bytes become initialized only where they already were. A stored pointer
joins the provenance it may replace, which is none if the bytes were never initialized, and a scalar
store makes a pointer held there unknown. A `write` call argument that may name several places is
handled the same way. A store into drop-obligated storage, a dynamic index among the places, and `init`
or `consume` arguments still need one place. `cases/weak_store_*.ir` cover an uninitialized place, an
initialized pair, and a stored pointer to a local whose scope ends. Functions
with an `(ellipsis)` parameter are refused. A `byval` parameter is the callee's own copy (see
"Aggregate copies").

An aggregate result is returned through a caller's buffer, `(sret %N TYPE)` in the callee and
`(sret TYPE PLACE)` as the first argument of the call. The callee's buffer is a pointer parameter whose
summary mode is `init`: the callee must initialize all of the result's declared bytes, and the caller's
buffer is initialized by the call. Summary inference gives it that one choice. The result is therefore
checked like any other output, so a callee that leaves a field unwritten has no summary, and a caller
that uses the buffer before the call reports `uninitialized`. `tests/pathb-borrow/contracts/sret.cpp`
and `int128_return.cpp` cover the cases, the second with `__int128` passed and returned by value over
the runtime helpers. The C++ cases `cpp/conditional_*.cpp` cover a
pointer `?:`, an uninitialized branch value, and a branch pointer to an ended scope.

Calls without a supported closed effect contract are refused. So are
aggregate values, dynamic indices, general pointer arithmetic, unknown pointer provenance,
and external stores. Unknown instructions are
refused. Escapes never establish initialization. Unannotated functions are refused rather than
silently checked using function-wide storage lifetimes.

Full Rust move semantics, container invalidation beyond the vector contracts ("Iterators"), interior mutability beyond state-preserving writes
("Interior mutability") and cross-function region inference are not implemented. Exception handling is checked
through EDG's `try` protocol ("try and catch"), not through cleanup edges of its own.
`rref-arg` does not mean that an ordinary C++ moved-from value is dead. C++ destructors end objects
only as described in "C++ destructors"; placement new and storage reuse by the program are refused.

### Virtual calls

The front end lowers `p->f(x)` to a load of the object's vtable pointer, a load of a slot of the table and a call through the
register that holds the result, which has no direct function symbol. The vtables and type_infos of the module are globals with
initializers (`_ZTV...`, `_ZTI...`), so the functions such a call may reach are known when the class of the object is. The
checker resolves a call before it checks any function (`Devirtualizer`, a rewrite of the callee symbol; every later rule sees a
direct call), in two cases:

- **A local object of known class.** The object pointer is the address of a local variable of class `D`, or a load of a pointer
  variable that is stored exactly once, with such an address, and is used only by loads and that store (its address is never
  taken, so nothing can rebind it). Nothing may be able to rewrite the object's vtable pointer either: the object's storage is named
  only by the declaration, as a method's receiver, by a read of its vptr, by the store of its own class's vtable (an inlined
  constructor), by a field access at an offset of 8 or more, and as the value stored into that pointer variable (directly or
  through a cast); every pointer loaded from the variable is only a receiver or a vptr read. A punned store through `&a` or through
  the pointer (`*reinterpret_cast<void **>(&a) = ...`), a copy or a projection at offset 0 leaves the call refused
  (`local_vptr_punned_refused.cpp`, `local_vptr_punned_ptr_refused.cpp`). A receiver may still be a method that does the same to
  `this`; that is not tracked. The dynamic type of a local variable is its declared class, so the call is the direct call of
  `D`'s vtable entry. `Animal &a = dog; a.speak(1)` is accepted when the class is open; a pointer assigned in two places
  (`p = &b; if (c) p = &d;`) is not known and the call is refused (`local_object_ok.cpp`, `local_rebound_refused.cpp`).
- **A class of an anonymous namespace** (a component of its mangled name other than the last, the class's own, is the anonymous
  namespace's `_GLOBAL__N_...`; the text inside an identifier, a template argument or a substitution does not count,
  `not_anonymous_name_refused.cpp`). No other translation unit can name it, so
  it cannot be derived from there: the classes derived from it in this module, read from the type_info graph
  (`__si_class_type_info` base pointers), are all there are, and the call reaches one entry of their vtables. A class that has
  no vtable here has no objects. A pure virtual entry (`__cxa_pure_virtual`) terminates and is left out. One remaining function is
  a direct call; several are one call of `__vcall:CLASS:SLOT` whose summary is the **join** of theirs. An open class (external
  linkage, not `final`) is never resolved this way: another translation unit may derive from it. (`final` classes and methods were
  already direct calls: the front end devirtualizes them.)

Only single inheritance is resolved: the classes involved (the static class in both cases, every class derived from it, a dynamic class)
must have a type_info of kind `__class_type_info` or `__si_class_type_info`, so every object's vtable pointer points 16 bytes
into its class's table and a slot is at the same offset in every table. A virtual base or multiple inheritance anywhere in the
derived set refuses (`anon_multiple_inheritance_refused.cpp`; a static class with a virtual base, `anon_virtual_base_refused.cpp`: its table has a vbase-offset word before the slots). A vtable defined here whose type_info is not defined here also
refuses (the derived classes could not be listed).

The join (`BorrowCallEffects#join_entries`) is deliberately narrow. Every candidate must have a summary (declared, or inferred:
`SummaryInference` visits the candidates before the caller), and the summaries must be equal as data except for these: the
receiver (argument 0) is a struct of its own class, the largest one is used (the others start at the same address); the mode of an
argument may be `addr`, `read` or `write` and the strongest wins; `may-throw`, `noreturn` and `open` join as or, and, or. Anything
else differing (a result that borrows from an argument in one override and is null in another, a kept pointer, `into`, `held`)
leaves the call refused, so an override cannot hide a dangling pointer behind a harmless sibling
(`anon_alias_differs_refused.cpp`; with one override the same program is the direct call and its dangling read is an
error, `anon_single_alias_error.cpp`). A virtual destructor is a virtual call (`anon_virtual_dtor_ok.cpp`).

Not resolved, and left refused: a call through a function pointer (a parameter, a member or a table: a data pointer can be cast to
one, so a function pointer field is not plain, `fnptr_field_refused.cpp`), through `std::function`, through a pointer to member
function, on a class of external linkage whose object is not a local (`open_class_param_refused.cpp`: `Callable::arity` and
`Handle`'s destructor in `nfcpoly.hpp`, the bulk of the first-party refusals of this kind), and on an object reached through a
reference parameter or a field. These need a contract for what every override in every translation unit may do, not a summary of
the ones this module has.

The census's largest group of these refusals, `Callable::min_arity` calling the virtual `arity()` in each `FnCallable<...>` of
`nfcpoly.hpp` (the largest group among the first-party refusals of this kind; 12 more functions of `nfcpoly_sql.cpp` verify once it is resolved), was a class that
nothing derives from: it is now `final`, which the front end devirtualizes. Marking a leaf class `final` is the source-level fix
for a virtual call on an open class. `tests/pathb-borrow/indirect/ir/*.ir` are frozen lowerings of five fixtures, so that the
bc2cpp world (`tests/bc2cpp/run_pathb_borrowck.sh`) runs the resolution compiled as well.

### Refusals on first-party code

Two censuses of first-party C++ files (checked with `--emitted-only --infer-summaries --infer-loan-ends` and every
`--effects` file, each function on its own, so one refusal does not hide the next) found these reasons among the
first-party functions, with the root causes behind them. Counts are the second census's (16 files); the first's are
given where they differ, and "now" says what the checker does after the changes described here.

| Reason | Count | Root causes |
| --- | --- | --- |
| `reference member of untracked memory` | 25 (first: 30) | Mostly a symptom: the method's own summary was not found, so the final check sees `this` as external and a callee's `held` effect has nothing to follow. Fixed in the first round: `init` tried before `write` for a method that reads a member and writes its own fields. Left refused, each for its own reason: a method that returns a pointer into a member's object (`Gen::inst()`, `Parser::peek`: `in.insts[i]` reached through a reference member); a member bound through another member or an element (`FnLower(Module &, k)`: `f_(m.bc.fns[k])`); lambdas whose captures are reference members when a function they call has no summary (the `lean_lower` lambdas); methods of such a class that call a std container without a contract (`FnLower::edge`, `get_global`: a `std::map<size_t, std::vector<Kind>>` and a `std::deque`); and `[[noreturn]]` helpers, below. |
| `string or counted argument may read bytes not known to be initialized` | 13 | `char b[32]; snprintf(b, sizeof b, ...); return b;` (`hex`, `ir_escape`, `dbl_lit`, `hash_hex`, and the like): fixed by `(counted-write-str char K)` ("String windows"). Left refused: `fgets` (`read_ldso_conf`), `realpath` (`expand_origin`, `stubs_path`), `getcwd`: they write a string only when they succeed (a non-null result), which the success conditions cannot test, since those compare an integer result; `fread` into a buffer that `out.append(buf, n)` reads back, where `n` is its result (`read_file`): the bytes `[0, n)` are initialized, a fact about a register's value that the state does not hold; `number_to_string`: `buf[strspn(buf, ...)]` is a dynamically indexed read of the window, now refused as `read of bytes a string write may not have initialized` (it was a refusal at the `strspn` call before), and `strcat` has no contract. |
| `memory call arguments require known local provenance` | 9 | Three patterns. A null pointer passed to a parameter whose inferred mode is `read` (`Engine::Impl::Impl()`: `build::default_driver(__FILE__)` leaves `compiled_in = nullptr`, which the body guards with `compiled_in && ...`; a summary has no mode for "read if not null"). A pointer read from a by-value aggregate parameter (`SqlCache::get/put/erase(std::string_view)`, the comparison and iterator functors of `std::sort`): it points into the caller's memory, which no place names, and calling it external would let the shallow `(byval T)` check at the caller pass a dangling view that the body then reads, so the parameter would need `byval-deep` and a pointer class of its own; left refused. A table of structs holding string literals indexed at run time (`jit::api`'s `entries[]`, and `FnCtx::sra_word`'s range-for over a braced list, whose backing array EDG's lowering ends before the loop). The rest are libstdc++ algorithm instances over by-value iterators (`__relocate_a_1`, `__do_uninit_copy`, the heap functions): library contracts. |
| `owned returned alias requires a borrowed source` | 4 | `begin()` and `end()` on a by-value `std::initializer_list` parameter, in libstdc++'s `vector(initializer_list)`, `vector::operator=(initializer_list)` and `map(initializer_list)` bodies (first-party code reaches them through `std::vector<T> v = {...}`). The register held the address of the callee's own copy of the list, which the implicit loan of an owned source did not recognize (`cast_place`). Fixed: it names the synthetic slot, so the pointer is borrowed from the copy; a pointer to the list's backing array that the function returns is refused (see "std::initializer_list"). The constructors then stop at the next missing contract (`std::copy`, `uninitialized_copy` over pointers). |
| `return with unknown pointer provenance` | 2 | `std::__niter_base` and `char_traits::copy` instances: a pointer loaded from a by-value iterator aggregate has no provenance. Not first-party code. |
| `contracted calls require direct function symbols` | 3 | A call through a function pointer or `std::function` (`jit::release`'s table, `ProfCall`'s destructor, `arg_error`): no contract can name the callee. Left refused. A virtual call is resolved when its class is closed or its object is a local ("Virtual calls"); the rest of the census's refusals of this kind are virtual calls on open classes. |
| `into effects require one known local place` | first census: 18 | A struct holding a `nfcast::Value` (external union pointer) failed to form its move constructor's `into` effects (fixed in the first round, see "External fields"); `std::construct_at` and `__copy_move` instances over such types construct into a vector's own memory, which no `into` effect names: left refused. |

#### Third round: small functions with no summary

The largest group left in the third census was a first-party callee that is small and has no summary, so each of its callers
is refused with `calls require lifetime/effect contracts: CALLEE`. The per-function driver names why inference failed, and
the causes fall into a few kinds:

| Callee (census count) | Why inference found nothing | Now |
| --- | --- | --- |
| `nfcast::String::data()` (3 refused callers, then `str_equal`, `raw_equal`, `key_equal`, `Table::find_str`, `String::view`) | returns `reinterpret_cast<const char *>(this + 1)`: a pointer one past the argument's region, which no `from-arg` offset names (`contract-return-mismatch`) | owned result: the storage that follows the object ("Trailing storage"). `str_equal` and its callers verify |
| `Gen::inst()` (10, then `ty`, `proto`, `enter`, ...), `Parser::peek` | returns `in.insts[i]`: memory the object a reference member refers to owns; the owned pointer came through the member's held loan, which matched no source | owned result with a `(held K OFF MODE)` entry ("Trailing storage, and objects a reference member refers to"). The callers that reach more than `inst()` still need their own summaries, see below |
| `Obj::str(off)` (4) | `strtab + off`, a pointer member moved by a dynamic offset: `pointer arithmetic requires a local array object`; its not-found path returns `""` | loaded result: the moved pointer is a view of the loaded region. A string literal on a path is external memory and matches any source |
| `Obj::at(va, n)` (nfcbundle, 722 candidate refusals) | `return nullptr` on the not-found path: a return with no provenance was `contract-return-mismatch` | a null return aliases nothing. `at` gets `(loaded 0 96)`; its caller `rd64` is then refused for the unknown provenance of the mapped pointer `Bytes::p`, see below |
| `hash_value` (core) | `reinterpret_cast<std::uintptr_t>(v.o)`: `expression p2i` | `p2i` of external memory is a scalar. `find_node`, `Table::get_int_hash`, `Table::next` verify |
| `hash_bytes(const char *, size_t)` | `s[i]` for `i < n` through an argument's pointer: `pointer arithmetic requires a local array object`. A bound would need `i < n` known for each access, and the checker tracks no scalar | `(span char)`, a read of the rest of the object ("Spans"). Its caller `State::str(std::string_view)` still stops at `memory call arguments require known local provenance` (below) |
| `check_limit`, `out_of_memory`, `die`, `fail` | end in a `[[noreturn]]` call or call a function that does | not changed here (the noreturn work is separate) |
| `nfcast::tier_view(Node *, TierView &)` (5), other-unit callees | defined in another translation unit: no body to infer from | no summary without a declared contract; left |
| `put(std::vector<unsigned char> &, size_t, const void *, size_t)` (10) | `memcpy(b.data() + off, p, n)` reads `n` bytes through a `const void *` parameter: a void argument can only be `addr` or `external`, and a counted read through its (empty) region is `string or counted argument at the end of its object` | left: it would need a typed `(span unsigned_char)` for a `void *` source, which no parameter type names |
| `tier_site(serial, p)` (then `Gen::site_of`, `enter`, `leave`) | `for (x : parts)` over a local `const std::uint64_t parts[2]`: the slot's type is `(const (array 2 ...))`, which the dynamic-index view did not see as an array (`local access is outside its storage range`) | a const array is an array; every range-for over a `const` local array is checked (`members/const_array_loop_ok.cpp`) |
| `FnCtx::fresh(const std::string &)` (8) | no summary found; the class has a vtable pointer and nested containers. Not diagnosed to a single cause | left |

What stays refused for its own sake:

- A getter whose pointer is the held loan moved by a dynamic index inside the referent's own bytes (`b.toks[p]`).
- A pointer loaded from argument memory with no `[[nfcxx::external]]` mark (`Bytes::p`, the address of a mapped file): its
  provenance is unknown, so `memcpy(&v, d.data() + off, 8)` in `Obj::rd64` has no known source. The member holds external
  memory by construction; an annotation on `Bytes::p` would say so, as `NFCAST_EXTERNAL` does for `Value::o`.
- A by-value `std::string_view` parameter's data pointer (`State::str`): see the `memory call arguments require known local
  provenance` row above.

- An out-parameter written on some paths only (`float_to_integer(d, &k) && k == a.i`: the inferred mode was `write`, so the
  object had to be initialized by the caller). Fixed: "Out-parameters written on success" (`(success nonzero)`, verified at
  each `return`); the initializers of `raw_equal`'s `k` and `string_to_number`'s `i` are reverted.

Measured on the third census's per-function run (`--emitted-only --infer-summaries --infer-loan-ends`, every effects file),
refused functions before and after, with the first-party ones in parentheses (library instantiations excluded by name):

| File | refused | summaries inferred | errors |
| --- | --- | --- | --- |
| `lib/ast/nfcast_core.cpp` | 59 (44) -> 52 (37) | 71 -> 77 | 0 -> 1 (`raw_equal`, fixed in the source) |
| `lib/ast/nfcast_tier.cpp` | 298 (88) -> 289 (79) | 400 -> 410 | 0 -> 0 |
| `tools/bundle/nfcbundle.cpp` | 216 (18) -> 215 (17) | 419 -> 421 | 0 -> 0 |

A finding behind several of the leftover refusals: a `[[noreturn]]` function is not modeled. The IR has no `noreturn` fact,
so the path after a call to `fail(...)` (a function that always throws) continues to the function's end. A function that
returns an aggregate through its result buffer and ends with such a call (`FnLower::constant_jv`: a `switch` over an enum
whose last statement is `fail("unknown")`) then reaches its exit with the buffer uninitialized, which is
`contract-output-uninitialized` for its only choice, the buffer's `init`, and no summary is found. Two fixes would work: the
frontend emitting `(unreachable)` after a call to a function declared `[[noreturn]]`, or an inferred `noreturn` fact (a
body with no reachable normal return) that ends the path at its callers. Neither is implemented.
A finding behind several of the leftover refusals was that a `[[noreturn]]` function was not modeled: the path after a call
to `fail(...)` (a function that always throws) continued to the function's end, and a function that returns an aggregate
through its result buffer and ends with such a call (`FnLower::constant_jv`: a `switch` over an enum whose last statement is
`fail("unknown")`) reached its exit with the buffer uninitialized, so no summary was found. Fixed: see "noreturn". `fail`
gets an inferred `(nothrow noreturn)`/`(may-throw noreturn)` summary and the path after a call to it is dead. The
measured effect on `tools/lean/lean_lower.cpp` is in the changelog fragment and below.

These are refusals, not missed errors: the checker reports no diagnostic for such a function and says so.

#### Fourth round: provenance of pointers (`tests/pathb-borrow/provenance2/`)

A fourth census (first-party files, each function on its own, the same flags) counted five refusals about the provenance of a
pointer: `memory call arguments require known local provenance`, `return with unknown pointer provenance`, `into effects require
one known local place`, `memory call argument does not have a pointer ABI class` and `projection requires known local pointer
provenance`. Naming the function and callee behind each showed that nearly all of them were libstdc++ instances that first-party
code reaches through `std::vector::push_back`, `std::string`, `std::copy`, `std::shared_ptr`'s move constructor and `std::sort`,
with four root causes:

| Pattern (functions) | Cause | Now |
| --- | --- | --- |
| `vector::_M_realloc_insert` (`_S_relocate(..., __position.base(), ...)`), `std::__niter_base`, `__miter_base`, `__sort_heap`, `std::move` of a functor, the comparison functors of `std::sort`, `SqlCache::get(std::string_view)` | a pointer loaded from a by-value parameter's copy (an iterator, a view): the copy held pointers "of unknown provenance", so passing one on, returning it or copying it had no source | see "By-value parameters" below |
| `char_traits::copy`, `char_traits::move`, `char_traits::assign` (and so `basic_string::_S_copy`, `_M_construct`) | `memcpy`, `memmove` and `memset` have an `(unknown)` result in `pathb-string.effects`; returning it is `return with unknown pointer provenance` | the result of these three is their first argument: the same pointer, with the provenance it has in the body |
| `shared_ptr`'s and `exception_ptr`'s move constructors, `vector::swap`, `construct_at` of a struct holding a pointer, `_Bit_iterator_base` | an `into` effect (`(into 0 0 (loaded 1 0))`, a swap) whose destination is memory the checker does not track (the caller's `this` is an external pointer): `into effects require one known local place` | the store is a store through external storage: accepted when every pointer it stores is external or null, refused (same message) when one may name a local |
| `Var::ci()`-style getters in `object_ptr<T>(const Var &)`, `Writer::value(Value)` | a getter's `(loaded K OFF)` result on an argument that is external memory had no provenance | a pointer loaded from external memory is external memory, as a load through an external pointer gives (no local address is ever stored there) |

**By-value parameters.** The pointers a by-value parameter's copy holds on entry are the caller's. Reference members and external
fields keep their own rules ("Reference members", "External fields"); every other pointer member, at any depth, now has a
provenance:

- In a body checked without a summary (a function nothing could summarize, or an entry function) the pointers are external memory,
  as the function's pointer parameters are: the function is checked on its own, and nothing describes what the caller passed.
  `byval_checked_alone_ok.cpp`: `void drop(Cur c) { delete c.p; }` is checked (it was refused for the unknown pointer). Its callers
  are not helped: a function that has no summary is still `calls require lifetime/effect contracts` at each call.
- In a body checked against a summary (inference's candidates, a declared contract) each pointer is the loan of an address-only
  region `*%N@OFF`, as a `(loaded K OFF)` source's is. It may be compared, moved, passed to an `addr` argument (the callee takes the
  address only), returned under `(loaded K OFF)` and copied under `(into J OFF2 (loaded K OFF))`. Any access through it, or any
  other mode of call argument (`read`, `write`, `external`), is a refusal, not an error: `access through a pointer that a by-value
  argument holds`, `external-only call argument may name local storage`. The region is the checker's own, so a body that reads
  through it is not diagnosed `contract-address-only`; it just gets no summary.
- Summary inference tries `(loaded K OFF)` results for by-value arguments (`std::__niter_base(It)`: `(returns (ptr char) (loaded 0
  0))`) and `(into J OFF (loaded K OFF))` for a copy of a by-value argument of the same struct type into an `init` or `write` one
  (`std::__miter_base`, a struct returned by value: `Cur id(Cur c)`: `(into 0 0 (loaded 1 0 exact))`). At the call the pointer comes
  from the caller's own object (`byval_getter_dangling.cpp`, `byval_copy_dangling.cpp`: a pointer to a local that ended is
  `use-after-scope`). This also closes a gap: a body that copied a by-value aggregate into its result had the summary `(init) (byval)`
  with no `into` effect, so the result's pointers were `unknown:init`, which a transfer into external memory takes as
  external; the summary now names where they come from, and a candidate without the effect is `contract-escape`.
- A pointer a by-value argument holds is never read as external memory in a summary body: if it were, the inferred summary would be
  `(external)` and a caller would keep a pointer into its own local past that local's scope.

The register of a by-value parameter is the address of the callee's own copy, so passing it to a memory argument has a pointer ABI
class (`memory call argument does not have a pointer ABI class` came from `std::move(functor)` and the heap algorithms taking a
by-value comparator).

**Soundness notes.** A result that is `external` is still never inferred from a pointer a by-value argument holds
(`byval_getter_dangling.cpp`). The `memcpy` result is the argument's own value, so a local buffer's address returned through it is
`return-local-address` (`memcpy_return_local.cpp`) and a result kept past the buffer is an inactive loan
(`memcpy_return_dangling.cpp`). An `into` effect into external memory refuses a pointer that may name a local
(`into_external_local.cpp`, `byval_into_external_local.cpp`, and `into_external_swap_local.cpp`, a swap whose second effect stores a local's pointer into a heap object); the pointers a by-value argument holds count as the caller's object's
own, which `byval_into_external_ok.cpp` and `into_external_ok.cpp` keep accepting for heap pointers. A function that dereferences a pointer
a by-value argument holds gets no summary, so its caller is refused (`byval_deref_refused.cpp`).

**Copies of caller pointers (review fix).** A pointer an argument's pointee (a `write` or `read` region) or a by-value parameter's
copy holds on entry has no entry in the state unless a `(loaded K OFF)` source names it, so an aggregate copy out of it carried
nothing: `void sw(S &a, S &b) { S t = a; a = b; b = t; }`, `std::swap`, `std::exchange`, a move assignment and a swap of a global
and a by-value argument got summaries with no `into` effect, and a caller's local address moved into a heap object or a global
without the caller seeing it (stack-use-after-scope at run time; the first batches of this checker accepted them too). A copy
whose source is such memory now carries each pointer of the copied range that has no state as `unknown`: stored into another
argument's memory, external memory or a field it is a refusal (`copy of unknown pointer provenance into argument memory`, `into
effects require one known local place`), and swap inference still finds `(into K OFF (loaded J OFF))` where the body really
swaps them. A scalar read of the bytes of a pointer that is not external (the integer member of a union:
`h->l = c.l`) is `integer read of the bytes of a pointer`. Fixtures `reject_*.cpp` (ten programs, all exit 3).
Gap: a by-value struct with no semantic layout record has no pointer offsets, so a copy out of it still carries nothing.

Measured on the per-function census (`--emitted-only --infer-summaries --infer-loan-ends`, every effects file, 115 first-party
files that dump; the same flags before and after): the five refusals fell from 472 functions to 19 (`memory call arguments require
known local provenance` 253 -> 18, `return with unknown pointer provenance` 59 -> 0, `into effects require one known local
place` 71 -> 0, `memory call argument does not have a pointer ABI class` 67 -> 0, `projection requires known local pointer
provenance` 22 -> 1); refused functions 6563 -> 6159, checked 10505 -> 10909, errors 0 -> 0, no checker crash, no file gained a
refusal, and every file keeps its exit status. Most of the functions that left the five went on to `calls require lifetime/effect
contracts` or were accepted. The census stopped at 115 of the 154 first-party files (the largest ones, whose checks take most
of an hour each under load, were not reached).

Known gaps: a by-value struct with no semantic layout record (only an `abi-type`) gives no pointer offsets, so its pointers stay
unknown; a moved loaded result (`return id(c.q)`) is a ranged view, which a caller refuses on a scalar local ("pointer arithmetic
requires a local array object"); a null pointer passed to a parameter whose inferred mode is `read` or `write`
(`map::lower_bound(key)` on an empty hint, `Lexer::bracket(i, nullptr)`) is still `memory call arguments require known local
provenance`; `shared_ptr`'s `_Sp_counted_ptr_inplace` allocator constructors still need a library contract.

#### Fifth round: pointers that are moved (`projection requires ...`, `pointer arithmetic requires ...`)

In a census of 267 first-party files (249 lower; each function on its own, the gate's flags) the two most frequent reasons for a
function without a summary, after `local access is outside its storage range`, were `pointer arithmetic requires a local array
object` (851 functions) and `projection requires known local pointer provenance` (561). A function is listed once for each file
that instantiates it, so 909 of the 1412 are libstdc++ instances. Classified on 64 of them from 20 files, by the pointer that is
moved (the checker was made to name it):

| Moved pointer (sample count) | Shape | Now |
| --- | --- | --- |
| loaded from a member of `*this` and indexed (11) | `p[pos++]` in a byte reader, `t->data + row * w` (10, a scalar pointee, read); `argv[k]` (1, a struct pointee) | the scalar ones: `(held K OFF span)`, "Pointer members that a method indexes"; a struct pointee is left |
| loaded from a closure's capture (11) | `[&]` or `[this]`: the capture is a pointer to a pointer, or to the enclosing object whose member is then moved | left: two levels |
| a `T *` behind a reference or in an iterator, stored back (7) | `std::__advance`, `move_iterator::operator++`, `(*pp)++` in `read_uleb` | the two library ones have contracts ("Raw pointers that the library moves"); a first-party `T **` cursor is left |
| the vtable pointer of an argument's object (7) | a virtual call on an argument: the slot's offset is a projection of a loaded pointer | left: the call would be refused next (`contracted calls require direct function symbols`) |
| loaded from a pointer member, then a field of the pointee at an offset the region does not hold (5) | `s->sec->off`, a member of a class that owns memory | left |
| a local that holds a call's result or an unknown pointer (5) | `as_obj(v)->field` | left: the provenance is not known |
| a scalar pointer argument, moved and written through or returned (8) | `std::__copy_move::__copy_m` (`__result + n`), `out[i] = v` | left: a span is read only |
| a struct pointer argument, indexed (3), an array member of `*this`, indexed (4) | `p[i].x`, `_M_local_buf`, `_M_w[i]` | left: `(span T)` is for a scalar `T`, and a ranged view is of a whole local array |
| a pointer argument moved and stored or cast (2), other (1) | `end = data + size` in a constructor, `(header *)obj - 1` | left |

With a moved pointer accepted, the next statement is often a call that takes it (`memcpy(dst, p + pos, n)`,
`out.assign(p + pos, p + pos + n)`): the read-only ones are accepted now (see "Spans"); a destination, or a pair of pointers
that a library range constructor takes, is still refused.

Measured on the same lowered IR of the 249 files, the checker before and after, under CRuby: functions without a summary for
`projection requires known local pointer provenance` 561 -> 502 and for `pointer arithmetic requires a local array object`
851 -> 780; refused functions 18855 -> 18701 (50 of the 154 are instances of the two `advance` functions, whose bodies are no
longer checked since they have a contract; 104 are checked whole now, 17 of them first-party and the rest libstdc++ instances
that reach `move_iterator` or `advance`); summaries inferred 28504 -> 28570; errors 0 -> 0; 79 files have fewer refusals, none
has more, and every file keeps its exit status. The search runs a few more candidates (eight files measured: 0.98 to 1.21
times as many runs of a candidate, 6322 -> 6617 in all; a profile of `tools/pathb-jit/jit.cpp` has 2% more samples, all of them
under `search_members`), which is within the noise of the elapsed time of the census (289 to 400 s for the old checker, 338 to
421 s for the new one, four files at a time on a shared machine).

Two gaps that this work found, older than it, are closed in the next section.

#### Sixth round: two soundness gaps (owned memory for an external argument, a pointer passed on to a span)

`tests/pathb-borrow/members/external_owned_*.cpp`, `span_forward_*.cpp`, `string_view_cstr_*.cpp`; `tests/borrowck/cases/released_bad.cpp`
(`kept::bad_set`), `helpers_ok.cpp` (`say`, the form on the driver's IR, which has source locations) and `released_ok.cpp` (`kept::ok_set`, `ok_alive`). Both programs below were accepted, in the gate's view and the
driver's.

**An inferred `(external T)` argument took memory that a local owns.**

```cpp
struct V { [[nfcxx::external]] G *o; };
void set(V &v, G *g) { v.o = g; }             // inferred: (args (init V) (external G))
V v; { std::vector<G> a(3); set(v, a.data()); } return v.o->x;
```

The store of `g` into the external field makes `g` an external argument (`external-argument`, `check_marked_store`). At a call, the
`external` branch of `apply_call_effects` accepted memory that a place owns (`a.data()` is `owned:LOAN`) with the owner's loan live
at the call. That rule was written for a declared contract, whose callee does not keep the pointer (printf's format, `operator
delete`); an inferred external argument is one that the body may keep, and after the call the field holds `external`, which nothing
ends. The direct store, `v.o = a.data()`, was already `external-field`. Now:

- A call that gives owned memory to an inferred external argument is refused: `external-only call argument that the callee may keep
  names memory a place owns`. The use may be fine (the owner still alive, `external_owned_alive_refused.cpp`): the kept pointer
  carries no loan that could say so, so it is a refusal and not an error.
- Unless the summary says `(passed K shared)` or `(passed K exclusive)`: the body only passes argument `K` on to callees that do
  not keep it. Inference adds the form (`SummaryInference#tell_passed`): the body is run once more with its external arguments as
  regions (a span for a scalar, a read for a struct with a record, address only for `void`), and where all that is reported is
  `external-argument` for those regions, each from a call whose callee is known not to keep the pointer, the argument is passed on
  only. A region's pointer that is stored anywhere, returned or written through is reported by that run, and a refusal ends it, so
  what is left is passing it on. The callees known not to keep one are `operator delete` and `free` (exclusive: they end the
  memory), a variadic callee's named pointer (shared: the format), and a function whose inferred summary says `passed` itself. Any
  other declared external argument may keep the pointer (the constructor of a `std::unique_ptr`, `__cxa_atexit`):
  `external_owned_kept_refused.cpp`. A function that calls itself gets the form only when every external argument is passed on
  only: the run takes the self call as its own hypothesis, so `f(h, g)` in `f(g, h)` would hide that `g` is kept where `h` is
  (`external_owned_recursive_refused.cpp`). With the form a caller's owned memory is checked as for those callees: the owner's loan live,
  and exclusive where one frees (`external_owned_passed_ok.cpp`, `external_owned_freed.cpp`). Like `(outside K)`, the form is
  written by inference and read by the checker only, not by the QBE emitter.
- What an external argument takes otherwise is unchanged: a pointer the caller was given itself, a global's address, the heap, null
  (`external_owned_param_ok.cpp`); a local is `external-only call argument may name local storage` as before.

The same program with a `std::unique_ptr<G>` passes `a.get()`, which is external memory by its contract (the heap), so the call is
accepted; the use after the `unique_ptr` ended is `HeapWalk`'s to find ("Heap memory after its release"), and it did not, because
the end of a `unique_ptr` forgot every place that another name reaches (`v`, whose address `set` was given): the destructor of the
managed object may write there. Where `default_delete<T>::operator()` in the module is one call of `operator delete` and nothing
else (`HeapUse#plain_deleter?`: `T` has no destructor), the end or `reset()` of a local `unique_ptr<T>` writes its own
pointer only, and nothing is forgotten: `use-after-free: a` in `kept::bad_set`. With a destructor that writes the field
(`kept::ok_set`) the place is forgotten as before. With `new` and `delete` the error was found already.

Not closed: a declared external argument still takes owned memory whatever its callee does with it (`std::unique_ptr<G> u(v.data())`
passes; the contract is trusted), and `drop(v.data())` with a `drop` that frees is accepted as `operator delete(v.data())` is, when
no other loan of `v` is live (the vector's own second release is not seen). These are older limits of the walk for released
heap memory, and a pointer that an inferred external argument takes as heap memory meets them: `std::shared_ptr::get()`,
`std::unique_ptr<T[]>::get()` and `up->data()` of a `unique_ptr<std::vector<T>>` given to `set` are accepted where the owner ends
before the use (the first two are reported with a direct store), and so is a use after `a = nullptr` or
`a.reset(new T)` once `v`'s address has been given away, with or without `set`.

**A pointer argument passed on, unmoved, where the callee reads or writes on.**

```cpp
unsigned f(const char *s, unsigned long n) { return hash_bytes(s, n); }   // hash_bytes: (span char); f was (read char)
char b[8]; b[0] = 1; return f(b, 8);                                       // reads b[1..7]
```

In the body of `f`, `s` is a region of one `char`, and the extent of a string, span or counted argument was taken to be the rest of
the object the pointer names (`extent_width`), here that one element, which the caller of `f` checked. Now a string, span or
counted argument of unknown extent (`cstr`, `span`, a count that is not a constant) that names argument memory without a `(span T)`
contract is refused, `string or counted argument of unknown extent` (`lone_region?`), when the region is one scalar or one pointer,
or a struct or union of which the byte is in no array member (`(const char *)s` of a `const S *s`, `memcpy(d, s, n * sizeof(S))`: the
caller may have an array of `S`; `span_forward_struct_refused.cpp`, `span_forward_union_refused.cpp`). For a callee that only reads, the refusal names the argument
and inference tries `(span T)` for it, as it does for pointer arithmetic, so `f` is `(span char)` and its caller must show the rest
of the buffer initialized (`span_forward_refused.cpp`; two wrappers and one that calls itself, `span_forward_two_refused.cpp`,
`span_forward_ok.cpp`; `strlen`, `span_forward_cstr_refused.cpp`). Kept as they were: a string or count that starts in an array
member of a struct argument (`strlen(s->name)`: it ends in the struct, `span_forward_struct_ok.cpp`), a constant count that fits the
region (`memcpy(d, s, sizeof(S))`), and a span argument passed on.

- A wrapper of a callee that **writes** as far as a count goes (`memcpy`'s destination, `memset`, `read`) has no summary: a span is
  read only (`span_forward_count_refused.cpp`). Before, its argument was `(write T)`, one element that the caller had to have
  initialized: a false `uninitialized` for `char c[8]; copy(c, b, 8);`, and an overflow unseen.
- `std::string::_S_copy`, `_S_move` and `_S_assign` have contracts (`(counted-init char K)`: exactly `n` characters, `memcpy`'s
  form). Their inferred summaries took one `char` for `n` of them, which this rule refuses. `_S_copy_chars`, which computes its
  count from two iterators, has no summary any more.
- A null constant for a `(span T)` argument of an inferred summary is accepted as it is for a read one.
- An argument that a run finds passed on as external memory after a refusal's hint made it a span becomes external (span is the
  last choice of the search; the move back was missing).
- `std::string_view(const char *)` has a contract now (`pathb-string.effects`: a `cstr` source, `(into 0 8 (from-arg 1 0
  shared))`). Its inferred summary read one character (the body calls `char_traits::length`); as a wrapper it would need a span
  source for an `into` effect, which the contract forms do not have. A string's window ends the read, as for `strlen`
  (`string_view_cstr_ok.cpp`, `string_view_cstr_uninit_refused.cpp`). A first-party constructor of that shape (`p(s), n(strlen(s))`)
  has no summary any more.
- A wrapper of a string function is a span, which is stricter than the callee's own `cstr`: a local buffer that `snprintf` filled
  must be initialized to its end to be passed to the wrapper, where the string function itself takes the string's window. A
  `cstr` contract is trusted at calls only and not inferred.

With mutual recursion neither function has a summary in the gate's view, as before; with `--assume-calls` both get `(external T)`
and a local buffer is `external-only call argument may name local storage` (partly checked).

Measured on the lowered IR of the same 249 files, the checker before and after (gate view, CRuby): no lifetime error before or
after, and the same 18701 refused functions, none newly refused. Inferred summaries go from 28570 to 28437: 112 are of functions
that have a contract now (84 `std::string_view(const char *)`, 23 `_S_copy`, 5 `_S_move`), 20 of `_S_copy_chars`, and one is of a
lambda that gives a vector element to the copy constructor of a `std::optional<std::string>`, whose inferred source is external
(a conservative refusal: that constructor keeps no pointer). Of the summaries that changed, 720 gain `(passed K ...)`, 690 have a
`span` where they had a `read`, and 23 (all `std::string::_M_destroy`) take their string as `write`, since the deallocator they
reach now asks for the owner's loan exclusively. On the ten files that cost the most, the runs of a candidate go from 15679 to
16049 (454 of them `tell_passed`'s) and the checker's CPU time from 116 to 120 s.

A wrapper that copies a count of bytes to a plain `char *` (`char *copy(char *d, const char *s, unsigned long n) { return (char *)
memcpy(d, s, n); }`) had a summary and has none; `tests/pathb-borrow/provenance2/memcpy_return_{ok,dangling}.cpp` use array
members now.

## Rust frontend boundary

Rust programs are checked through mrustc's monomorphised MIR: `scripts/mrustc-borrowck.rb prog.rs`
runs mrustc, `scripts/monomir-to-pathb.rb --borrow`, and this checker with `--infer-loan-ends` and
`--infer-summaries`. [mrustc-borrowck.md](mrustc-borrowck.md) describes the facts it emits, the
verdicts mrustc gives itself, and `tests/mrustc-borrow`, which records rustc's verdict for each
case. Generic bodies are checked only as the instances a program uses. Moves of non-Copy places
are `move`s (aggregates) or `move-value`s (scalars), and values with drop glue are drop obligations
whose MIR drops are `drop-state` facts, tested under a drop flag.

Borrows through a reference are `reborrow`s whose parent is the argument region or the local's
own loan ("Reborrows through a pointer parameter"). Drop flags are
tested (`(if %R (then (drop-state ID)))`, "Drop flags"), and the values inside enum variants are
variant obligations ("Enum variants"). `(result-sources %N...)` carries the signature's lifetimes
("Declared result sources").

`(readonly %N)`, `(interior-mutable ...)`, `(result-sources ...)`, `drop-vacant`, `drop-maybe` and
the `(variant ...)` of an obligation are checker input only: the QBE emitter does not read them, as
this IR is never emitted. `(readonly %N)` and `(interior-mutable ...)` are the facts only that translator emits. The first says
that parameter `%N` is a pointer the function does not write through (a Rust `&T`), except for interior
writes, and summary inference gives it read-only modes. A slice or `&str` parameter is passed as two
parameters, its pointer and its length, and a function returning one returns its pointer, so that
summaries describe both as they do thin references.

## Tests

Run `tests/pathb-borrow/run.sh`. The suite checks exact diagnostics and exit statuses on hand-written
IR, and checks real C++ lowering for accepted code, partial initialization, and dangling pointers.
The C++ IR must also remain accepted by the QBE emitter. Tests include branch joins, pointer aliases,
backedges, zero-iteration loops, redeclarations, local-address returns, and explicit refusals.
Paired fixtures in `tests/pathb-borrow/inferred` check both explicit and inferred results, including
last-use release, future-use conflicts, branch-specific release, backedges, stored pointers, and
parent/child demands. Refusal cases are also run with inference enabled. Value-transfer fixtures
run in both loan modes and cover moved-state joins, reinitialization,
consuming pointer carriers, and conflicts with live loans. Field-range fixtures cover partial
moves, byte repairs, overlapping loans, projected reborrows, pointer-field provenance, storage
reuse, and conservative padding checks. Semantic-layout fixtures verify field-only initialization,
nested layouts, moved fields, raw padding reads, storage lifetimes, and malformed descriptor graphs.
Drop-state fixtures check conditional flags, double consumption, missing cleanup, construction
registration, field ownership, typed transfers, reconstruction, and live-loan conflicts;
`drops/aggregate_move*` and `field_owner_move` cover `move` of an owner and of one field owner, a drop
after the move, an unregistered destination, an overwrite, a live loan, a moved-out read, a
conditional move, and a partial move; `deep_dangling` and `shallow_dangling` a held pointer to
ended storage at the cleanup of a deep obligation and of a plain one.
`calls/str_*.ir`, `strings/snprintf_*.cpp` and `variadic/snprintf_*.cpp` cover string windows: a string read after
`snprintf`, a count of zero or a dynamic one, a store into or past the window, a counted write over it, a join, and the
reads of single bytes.
Call fixtures cover preconditions, aliasing, scalar signatures, initialization, ownership
consumption, stored-pointer lifetimes, and padding/provenance invalidation. Returned-loan fixtures
cover root/parent identities, field ranges, permissions, scope and parent expiry, malformed
contracts, and inferred last-use release.
Two-phase fixtures, `cases/loan_two_phase_*` and `inferred/two_phase_receiver`, cover reads while
reserved, a shared loan live at activation, a write or an exclusive loan while reserved, and
activation on one branch.
Interior-mutability fixtures in `tests/pathb-borrow/interior` cover a store and a `write` call through
either of two shared loans, a write outside the cell's bytes or without the form, a stored pointer and a
scalar over one, a direct write while borrowed, and a form without a layout;
`summaries/interior_readonly` infers a `read` summary for a `readonly` parameter whose cell is written.
Implicit-loan fixtures in `tests/pathb-borrow/inferred/implicit_*` cover last use, future
conflicts, dangling results, and loops, in both loan modes.
Two-source fixtures (`inferred/implicit_two_sources_*`, `returned/two_*`, `verify/alias_two_*`,
`summaries/alias_two_*`) cover a write to either source while the result is live, a source that dies
first, a write through a two-field result, overlapping sources, `call-borrow`, a body that returns
an undeclared range, and inference of both shapes. `contracts/two_sources.cpp` infers both shapes
from lowered C++, reports a conflict for a write to the second argument or the second field while
the result is held, and runs natively.
Summary-inference fixtures in `tests/pathb-borrow/summaries` cover each inferred effect,
alias offsets and permissions, recursion, caller misuse, and functions left without a summary. A
lowered C++ program is checked with inferred summaries, and fails once its initializing call is
removed.
`tests/pathb-borrow/contracts/layouts.cpp` checks a reader of a padded nested struct through the
frontend's layout records and is refused once they are removed, with identical QBE either way.
`nolayouts.cpp` lists struct shapes that must get no record.
Copy fixtures in `tests/pathb-borrow/copy` cover loans over either side, external sources,
escaping copies, and copies from ended storage. The C++ cases `cpp/copy_*.cpp` carry an
uninitialized field and a dangling pointer field through struct copies, and `cpp/byval_*.cpp`
check a by-value parameter's copy and a returned address of it.
`contracts/byval.cpp` passes a struct by value through an inferred `(byval T)` summary, finds an
uninitialized field in the caller's copy, and runs natively. The fixtures `calls/byval_*.ir` cover
an uninitialized argument and a by-value contract passed by address, and `calls/byval_deep*.ir`
a `byval-deep` argument whose stored reference stays borrowed until the call or dangles at it.
`contracts/longdouble.cpp` checks `long double` and `__int128` arithmetic through the runtime
summaries. It is refused without them and finds an uninitialized operand at the helper call. A
module's own summary overrides the file's. The emitter and oracle accept every summary in the
file, and the program runs natively.
`contracts/raii.cpp` checks a local with a destructor, its exception-stack frames, and the
destructor's inferred summary, and runs natively. A variant that uses the object through a pointer
after its scope reports `use-after-scope`.
`tests/pathb-borrow/destructors` lowers C++ with destructors and checks it with inferred summaries and
loan ends: `raii_ok.cpp` (locals at exits, temporaries in a loop, a class result, a reference-bound
temporary, a moved-from object, a caught throw) is accepted and runs natively; a pointer into a destroyed
temporary, a loan live at a temporary's destruction, a read after an explicit destructor, a write after it,
and a temporary live at a caught throw are reported or refused; a conditional temporary under its guard flag is
accepted, also with the flag set before the object is made. Three mutations of its IR are refused: the flag set in
the other arm, set to 1 before the expression, or the condition tested instead of the flag. Without the drop
facts the dangling temporary is accepted, with identical QBE. The `drops/object_*.ir` fixtures and
`throws/live_object_ok.ir` cover each rule of object obligations, and `tests/mruby/pathb-edge/object_drop_facts.ir`
their erasure. The fixtures in `tests/pathb-borrow/eh` cover push and
pop, frames left pushed on some path, a pop after the frame's scope, unknown entries, and
scalar and escaping stores to globals.
`contracts/const_alias.cpp` infers a shared summary for a `const int *` result. A variant that
writes the source while holding the result reports `loan-conflict`. The fixtures
`returned/const_*.ir` cover the shared, conflicting, and refused exclusive forms.
Iterator fixtures in `tests/pathb-borrow/iterators` cover each form of "Iterators" on a toy vector, with the emitter
and its oracle parsing every module alike, and lowered C++ through `scripts/pathb-containers.effects`: a range-based
`for` (const and not) and iterator loops, a `push_back` in the loop, an iterator used after its vector's scope, and
`*(end() - 1)`.
Array-indexing fixtures in `tests/pathb-borrow/index` cover dynamic reads, weak writes, loans and
shared loans of arrays, use after scope, and refusals. The C++ cases `cpp/array_*.cpp` check a
range-based `for`, an indexed loop, an uninitialized element, and a dangling array pointer.
Verified-summary fixtures cover each argument effect, nested and recursive contracted calls,
argument reborrows, returned alias offsets and permissions, closed and noescape violations,
missing outputs or consumption, and malformed signatures.
A native test checks both the unchanged QBE and the stricter conservative result when metadata is
removed. The explicit-loan and
reborrow cases cover permissions, overlapping loans, copies, branch joins,
loop iterations, parent restoration, nested children, shared siblings, and invalid parent graphs. A native execution check verifies that loan metadata erasure leaves the QBE output
unchanged and that the emitter agrees with its oracle. Closure fixtures in `tests/pathb-borrow/closures` (see "Loan-carrying closures"): `algo_*`
cover the library algorithms that call a closure and `fn_*` a `std::function` built from a closure that captures by reference, each
with its accepted forms and the must-reject cases (a conflict, a use after a captured local ended, and every way such a function
could leave its frame); `functions/capture_refused.cpp` and `function_lambda/lambda_ref_*` keep the earlier refusals that still hold.
The Path B CI workflow runs this suite
alongside the stage 1/2 tests.

### The world check: the native checker against CRuby

The CI job `mrbbc-worlds` compiles the checker with mrbbc and compares stdout, stderr and the exit status of nearly 5000 command
lines with CRuby's (`tests/bc2cpp/run_pathb_borrowck.sh`): every IR of `tests/pathb-borrow` in each mode, the driver's options, and
`--jobs` and `--cache` (whose files must be the same too, after a first run and after one that reads them). To run it locally:

    # Ruby 4.0 first in PATH (3.x fails the check at once), and libuv1-dev and pkg-config installed
    git submodule update --init --depth 1 3rd/naraku
    export BUNDLE_PATH=/some/folder RUBY_YJIT_ENABLE=1    # gems of this Ruby, apart from another version's
    bundle install
    rm -rf build/mrbbc-scripts    # CRuby must not hand its work to a compiled helper; setup-mrbbc-scripts.rb --all makes them again
    scripts/setup-mrbbc.sh && touch build/mrbbc/mrbbc_lower
    bash tests/mrbbc/runtime/naraku.sh
    SCRIPT_WORLD_JOBS=2 bundle exec ruby tests/bc2cpp/run_worlds.rb pathb_borrowck

`SCRIPT_WORLD_JOBS` is the number of cases at a time (default: one per processor). A case that differs is named on a `DIFF` line.
An apt or distribution Ruby is usually older than 4.0; building 4.0 from source with `--prefix` in a scratch folder is enough.

## Driver

A command that names a C++ source and has neither a flag nor `NFCXX_BORROWCK` gets `-fborrowck=warn`; `-fno-borrowck` and
`NFCXX_BORROWCK=0` turn it off. A C source is checked only when asked. A check of 10 s or more under CRuby names the missing native
checker (`NFCXX_BORROWCK_NOTES=1`: every check under CRuby does).

`nfcxx -fborrowck` runs the checker on each Path B compile, in the mode the tally measures (inferred loan ends and
summaries, the runtime, libc, string, heap, stdio, container and stdlib effects, emitted functions only), with `--lenient-init`
("Valid C++", below). The driver takes the flag in `scripts/nfcxx.rb` and exports `NFCXX_BORROWCK=1`, which
`scripts/pathb-cc.rb` reads, so every route of the driver that compiles with Path B is checked: its plan, the general route
(`scripts/nfcxx-body.rb`: several sources, or an `NFCXX_` variable that the plan does not read), `--backend=pathb` and
`--freestanding`. `pathb-cc.rb` then runs itself twice at the same time (`check_beside`): `--borrow-gate`, which runs the front end
with `--borrow --ir-loc` and the checker on that IR, and the compile. The object is built from the normal IR, so it is the same
file as without the flag. It is written beside the output and renamed once the check has passed.

- A lifetime error (exit 1) or malformed IR from the front end ends the build with the diagnostic and `file:line`, and leaves an
  older output file as it was. `pathb-cc.rb` exits 97 then, which the driver turns into status 1: the gcc fallback that another
  failed Path B compile takes cannot build the program around it.
- A source that the front end does not take, with or without the borrow facts, is not checked: a note says so, and the compile
  reports the error or falls back to gcc as without the flag. So is one whose check runs over `--timeout` (300 s).
- `-fborrowck=warn` (`NFCXX_BORROWCK=warn`) prints a lifetime error as a warning and builds. What was not checked is not named, unless
  `NFCXX_BORROWCK_NOTES=1`. Whatever becomes of the check, it stops no build. An object that the compile cache gives back repeats no
  warning.
- A call without a contract, or another statement that the checker cannot follow, is taken as opaque (`--assume-calls`, "Calls
  without a contract", below) and the rest of the function is checked. A note says how many functions were checked in part.
  `NFCXX_BORROWCK_ASSUME=0` refuses such a function instead, as the census and the CI gate do.
- A refused function (exit 3: what is left is mostly a value of a type without a layout, or a local over 4096 bytes) prints a note
  and is built unchecked. The refusal is not an error, because the checker does not model that construct yet.
- `-c` compiles are checked the same way. Each object is its own gate.
- `[[nfcxx::unchecked]]` on a function (a C++ attribute, in the `nfcxx` namespace) opts that function out of the
  checker explicitly. The IR carries an `(unchecked)` head on it, the checker skips it, and the gate names it on
  standard error as `unchecked: NAME (not checked: [[nfcxx::unchecked]])`, so the skip is visible in the build. Its
  callers still go through their contracts. Use it only for code the checker cannot yet verify, and keep it in
  the source where a reviewer can see it.
- Within a program, each function is checked on its own. A refusal in one function (a `volatile` local, too) no longer hides a
  lifetime error in another: errors are reported first (exit 1), then refusals (exit 3).
- Not checked: the gcc backend (`--backend=gcc`, `--emit-c`, a program Path B does not build, which is then built by
  gcc unchecked).
- The compile cache (`--cache`) works with the flag. Its key holds `NFCXX_BORROWCK`, `NFCXX_BORROWCK_INIT` and every file of
  `scripts/`, the checker and its effects among them, and only a build that succeeds is stored, so an object that it gives back was
  checked by the same checker. The notes of that check are not printed again.

`tests/borrowck/run.sh` covers the clean, dangling, uninitialized, refused, `-c`, default, cache, driver-route, valid-C++, unchecked-attribute
and refusal-does-not-hide-error cases, and the counted writes and stdio calls (`memcpy_ok.cpp`, `memcpy_uninit.cpp`).

### Valid C++

A build check must not fail a valid program. Over 835 C++ programs of the test corpus (150 that the front end or the platform does not
build) `-fborrowck` reports twelve, all wrong on purpose (eight of them use heap memory after its release), and over the 191
first-party files none. `tests/borrowck/cases/valid_cxx.cpp` and `opaque_ok.cpp` hold most of the forms that were once reported:

- **A local that some path leaves unset.** `int x; if (c) x = 1; if (c) use(x);` is valid, and the checker does not relate the two
  conditions. With `--lenient-init` a read is an error only where the byte is uninitialized on every path to it. A store at an
  index the checker does not know may set each element, and a read at one is an error only where no byte of the array was ever set.
  `nfcxx -fborrowck-init` asks for the strict rule: a read that any path reaches without a value is an error. Argument memory,
  a caller's contract and Rust always have the strict rule, and so do the census and the CI gate.
- **A jump past a declaration into its scope** (a `case` after `int x;`, a `goto`). The local exists there, without a value: the
  checker finds the scopes that a label is in and opens their dead slots as uninitialized at the label.
- **A temporary bound to a reference** (`const int &i = n + 1;`) lives as long as the reference: the front end puts its
  `(scope-end)` at the reference's, not at the end of the full expression.
- **A handler inside a handler** catches an object of its own, whose end is not that of the outer one. From there on the outer object is
  not followed, so a pointer into it that outlives the outer handler is missed.
- **A thrown pointer.** `catch (const char *s)` gets the pointer that was thrown, not the address of the exception object, and may
  return it. The address of a caught object, or of its member, still ends with the handler.
- **A temporary alive at a `throw`** (`throw std::string(std::string(n, 'x'));` in a loop). The unwind destroys it, but its slot, which
  spans the function, is still there in the handler: it holds a destroyed object, which the next round makes again.
- **A program's own `operator new` and `operator delete`** and **atomics that return void**: refused, no longer malformed IR.

- **A temporary bound to a reference member of an aggregate** (`W w{n + 1};`) lives as long as the aggregate. One bound in a
  constructor (`C(const int &x) : r(x)`) does not, and a pointer member extends nothing: both are still reported.
- **A GNU compound literal** (`int *p = (int[]){n, 2};`, `P *s = &(P){n, 4};`). This compiler gives it the lifetime of its block, as
  AddressSanitizer's facts have it; the front end ends its storage with the pointer it is first stored in (at the function's end, for an
  array whose address goes into a global, a member or through a pointer) and prints `(block-end "tmp")` where its own block ends. Only
  the walk of `--heap-use` reads that fact ("What a call does with pointers"). A block that is left by a jump has none on that way, nor
  has a statement expression, so a pointer kept past those is missed. g++ takes no such address. `const P *p = &(P){n, 4};` is still reported: in the
  IR it is the address of any class temporary.
- **A temporary with constant parts** (`P{n, 2}`, a braced list): the lowering writes the constants in a statement of its own, before
  the full expression. The storage starts there and ends with the full expression, or with what the temporary is bound to
  (`tests/borrowck/cases/valid_lists.cpp`).
- **A class value of a statement expression** (`({ P q; q; })`) is the block's local itself, copied after the block: for the checker
  the block's locals end with the enclosing block.
- **A union that a callee returns** (with `--lenient-init`): which member is set is not known, so each byte may be.
- Marks for the inliner and the linker (`noinline`, `used`, `section`) and fences and compiler barriers no longer refuse a function.

- **A pointer that a test found null** (`if (!hit) { v.push_back(x); hit = &v.back(); }`) names no place in that arm (`assume-null`),
  whatever the variable may hold on other paths.
- **Two pointers to one object.** C++ has no rule against them, so with `--lenient-init` a loan conflict is an error only where a
  pointer into the memory that an object owns is used again, before it is set, after a call that ends such pointers: the destructor of
  the object (`p = std::string(...).c_str();`), a `std::vector` or `std::string` member that moves or drops the elements (`push_back`,
  `insert`, `reserve`, `assign`, `=` ...), or a `clear()` of any container. A function that also calls `reserve` or `pop_back` may push
  without a move, and reports only its one `reserve`. A pointer kept from before `erase`, `resize`, `swap` or `pop_back`, or across a
  function of the program that grows the vector, is missed. So
  is an iterator kept across `erase` or `insert` of a container that is an element of another one (`auto &v = m[k];`): it holds the
  same loan as the reference, which goes on.
- **An argument that a callee writes, or may** (`int n; in >> n;`) needs no value before the call. A callee that reads it first is missed.
- **A struct filled in part** may be passed, and `memcpy` of a struct reads its padding: an error is a struct with no byte set.
- **A write through a pointer to const** is no lifetime error in C++. The rule still holds while a summary is checked, where it tells a
  `(read)` argument from a `(write)` one. Integer index tracking (which tells two elements apart) is off for C++ code.
- **`if (std::string s = c ? "" : f(); ...)`**: the IR declares `s` in the arm that names it first; the other arm opens it too.

### Calls without a contract

`--assume-calls` (the driver's gate passes it; the census, the CI gate and the tests of the checker do not) changes what a statement that
the checker cannot follow does. Without it the function is refused. With it the statement is opaque, and what is reported of
the rest of the function holds whatever the statement did:

- The result is unknown. A pointer of unknown value is never an error to use.
- A call that can reach no local (its arguments are scalars and pointers from outside the function, and no local's address was given away
  before) changes nothing that is known here, so the function still counts as checked whole, and a pointer that it returns is outside
  memory. That the callee frees what the caller's own caller holds is not seen, as before.
- Every local that the arguments reach, through pointers stored in them too, is *leaked* (the state entry `leak:SLOT`). Code that is
  not checked may hold its address and write it at any later call, so its contents are forgotten then and after each later call or
  store to memory that is not a local's. A read of a leaked local is never `uninitialized`, nor is one of a copy of it.
- The lifetime of a leaked local is still its declaration's: `use-after-scope` is reported as before. A pointer to a dead local that is passed
  to an opaque call is an error for any callee.
- The callee may throw if its name is a C++ one.
- `missing-drop` is not reported (C++ code has no drop of its own to forget), and `double-drop` only where every path dropped.

The summaries (`--infer-summaries`) are inferred before this, with the strict rules: a function that is checked in part has no
summary, so a call of it is opaque and no contract rests on an assumption. That also ends the cascades, a function refused because a
callee was. A run that assumed anything prints `partly checked: N of M functions, the first for REASON` on standard error, and
`partly checked: N of M functions not at all, the first NAME: REASON` where some are still refused (`--per-function` lists them all, as
`FNPARTLY`). Its exit status is that of the errors
found (0 or 1), or 3 if no function could be checked; without the option nothing is assumed, and 0 means that every function was checked
whole. A `volatile` local and one of more than 4096 bytes are not followed, neither their lifetime nor their initialization, and the rest of the function is
checked (`without_large_slots`).

Of the 687 programs of the test corpus that build, none is refused whole; without the option 355 have a refused function.
In the first-party files what is not checked at all is a function of over 20000 statements in four of them, the libstdc++ functions that
`lib/ehshim` defines (`lib/ast/js/nfcast_js_vm.cpp`, the largest, was not measured again). What is assumed is mostly a call without a
contract; then a function that holds a closure over `this` and calls something that may free an object, and pointers of
unknown value.

### Helpers that reach external memory only

With `--assume-calls` a function whose plain search finds no summary is searched again (`SummaryInference#search_outside`). Most first-party
helpers without one walk memory that their arguments reach (`f->parent->vars`), which no loan of an argument can name. What a summary can
say of them now:

- `(external T)` for a pointer argument, and `(outside K)`: the pointers that argument `K` holds (`BorrowLayouts#outside_offsets`: not its
  reference members, nor those inside a library class that owns memory) are external or null before the call. The body is checked with
  that, and `check_outside` checks the caller: `the argument holds a pointer that may name local storage` leaves the caller partly checked. All
  pointer arguments are tried first, then the summary is searched without each one that need not be external, and `drop_outside` takes
  out each `(outside K)` that the body does not need.
- `(into K OFF (external))`: the body leaves an external pointer (or null) there at every return.
- `(into 0 OFF ...)` beside a result `(from-arg 0 0)`: `return *this` of a move assignment, and placement new.

**A function that releases memory gets no `(outside K)`.** The checker takes external memory as what nothing ends. A summary of `~Own() { delete p; }`
that called `p` external would hide that a pointer which the caller got from the object dangles. `find_releases` finds the functions that free memory
they did not get from operator new themselves, and all that call them; their callers stay partly checked, and `--heap-use` follows them.
This is the largest first-party cause that is left (`nfcpoly::detail::Var` and what holds one).

Calls and places that need no contract, in the same mode:

- A call given only scalars and external memory, in the body of a helper too: open, may throw, and its result is external.
- One that returns a class by value (`(sret T PLACE)`): the form is used only for a class that is returned in registers or in a buffer of the
  callee's own (`pathb-hosted.md`, "Aggregates by value"), so the callee never has the address of the caller's object. It is filled with
  external pointers.
- A null constant for an argument that an inferred summary reads or writes. The body was checked for an argument that is there, which
  is all that it can touch.
- `__cxa_vec_ctor` of at most 64 elements, with a constructor that has a summary and does not throw: that many calls of it (in both
  views; with a destructor too, and `__cxa_vec_dtor` as that many calls of the destructor, since "Locales, hashing and the smaller
  library callees").
- A bit-field of external memory. (One of a local was refused then, since the layout did not describe it; it is checked since
  "Bit-fields" in "Semantic struct layouts".)

A `closed` candidate whose only fault is that it touches external memory is taken as the `open` one without a second run. The search costs
more all the same: on the 14 files below the native checker takes about 1.5 to 4.5 times as long as before (`nfcast_nodes.cpp` 21 and 86 s,
`nfcpoly.cpp` 23 and 55 s, elapsed, two at a time on a shared machine), since functions that ended at their first call without a contract are now searched
to the end. (Before the changes of "Speed" below that keep candidates from being solved twice: with them the 247 first-party files that lower
take 1590 s in all, two at a time, 2762 s without them, and 1019 s before this search; other work ran beside each.)

| 14 first-party files | before | after |
| --- | --- | --- |
| functions | about 8270 | about 9200 |
| partly checked | 2509 | 1413 |
| of these, for a helper without a summary | 1358 | 458 |
| for an external function without a contract | 829 | 343 |
| for a statement of their own | 322 | 612 |

No file has a new report. What is left, by size: external functions that are given the address of a local (a summary would have to come from
another translation unit); classes whose destructor releases memory (a summary would have to say what it releases, and the caller to
know which pointers came from the object); pointers of unknown value; bit-fields of locals (checked since "Bit-fields" in "Semantic struct layouts"); an object that holds a pointer into itself.
`--per-function` prints `FNNOSUMMARY`, the function and why each candidate was refused, for a function that got no summary.

### Speed

The check runs beside the compile. One parse serves both: with `--borrow-out=FILE` (`NFCXX_IR_BORROW_OUT`) the front end forks before
it prints, and the child writes the checker's IR to FILE while the parent prints the compile's and goes on without waiting; the check waits for that file and
runs the front end itself when there is none (the front end failed, or `-fopenmp`, where the check sees another program).

What is left is mostly the checker, one thread. The search for a summary dominates it. It keeps what it derives from a function's text
between candidates, does not check a function again that it has verified as clean, and leaves out the result sources that no earlier run
saw the body return. That includes the offsets into an argument where a finished run saw none returned: a `const char *` out of a map's node was
tried at each byte of the 750 byte object it came from (`pathb_jit_name`, 1500 runs, 45 of the 49 s of `tools/pathb-jit/jit.cpp`). Library contracts are looked up by name instead of matched one by one. CPU seconds of the native checker before and
after these: nfcast_js_proxy 1.4 and 0.5, sq_lower 4.5 and 1.4, dwarf 4.4 and 3.4, nfcast_js_regex 7.4 and 6.4, nfcuop_hir 8.7 and 7.0.

`--assume-calls` checks the functions that were refused before, which is more work. These keep it down:

- Library functions that nothing kept refers to are cut out of the text before it is parsed (`reached_text`): a fifth to two thirds of it.
- With `--assume-calls` the bodies of library functions (`(system)`) are not checked for errors of their own, only searched for a
  summary, with at most 32 candidates each. A function that nothing calls is not searched, nor one that calls a function without a
  contract (`uncontracted_callee`), which can have no summary.
- With `--infer-loan-ends` a function is solved twice: with every loan lasting, and with each loan ended where it is last needed. The
  second is left out where the first reports nothing, which is most functions: ending a loan only takes conflicts away. The messages
  that only say that a loan is still active are judged by whether it is needed there (`@while_active`). The second solution is kept
  where a local still holds a pointer of an earlier instance of a loan that is made again.

- A large module's text is read into forms directly, without a list of tokens, and equal names are one String. The copy of the call
  effects for a candidate summary shares the module's table and holds one entry of its own (`BorrowCallEffects#with`), and what
  `BorrowLayouts` finds of a struct type (`held_type`, `plain_pointer_type`, `loaded_pointers`, `held_offsets`, `external_offsets`)
  is kept by the type's name. The checker of `tools/pathb-cg/x64-isel.cpp` went from 6.5 to 4.6 s, `lib/uop/nfcuop_axera.cpp` from
  6.0 to 4.6 s; `tools/lean/lean_lower.cpp` stayed at 19 s (`--assume-calls`, one run each on a shared machine).
- A checker that the kernel kills (status 137, for lack of memory) is a note, `borrow check not run`, and the build goes on.
- The reader (`parse_forms`) says each `(struct "N")`, `(ptr T)` and `(const T)` once, and makes each list at its size: a third less memory on
  `lib/ast/nfcast_nodes.cpp` and `lib/poly/nfcpoly.cpp` (818 to 534 MB, 790 to 523 MB), a tenth on `mrb_lower.cpp`. No code may change a type in place.
- `tools/mrbbc/mrb_lower.cpp` (219 MB of IR) takes the compiled checker 350 s and 2.0 GB in one process, 216 s with `--jobs 2`, down from
  715 s and 6.5 GB, with the same output (the machine's speed changed by up to 1.5 times between runs). One process may still pass the
  driver's limit of 300 s, and then the file is not checked. `lib/uop/nfcuop_cgen.cpp` went from 129 to 45 s, `lib/ast/rb/nfcast_rb.cpp`
  from 165 to 90 s.
  What made the difference:
  - The reader freezes what it makes (atoms, types, lists), so the runtime tenures it ("Tenured objects" in `mrbbc-pathb.md`): a collection no
    longer goes through the module. **No code may change a form in place**: `without_slots` and `Devirtualizer#rewrite` return the
    form itself where nothing changes and a new one otherwise.
  - `gc_max` (`scripts/nfcxx-mrbbc.rb`, `-DMRBBC_GC_MAX_THRESHOLD`) is 384 MB for this helper instead of 1.5 GB. The runtime
    collects after three times the live bytes were allocated, and `gc_max` bounds that. It costs little now that a collection is cheap.
  - `eh_tables_setup` kept a copy of the scope's names for every statement that can throw (20000 lists of 6000 names in one function). It
    keeps them only where an edge leads to a handler, and nodes share a list until one changes it.
  - The states of `BorrowState` share tables of pages as well as pages, so a state of a function with thousands of places is small.
  - `solve` settles a loop before it goes to what follows it (`visit_order`, a weak topological order); a reverse postorder may put the
    code after a loop before the loop's body, and visited it in each round. The first sweep is still in reverse postorder until a statement
    is found that cannot be checked: the report names the first one, which should not depend on this.
  - The candidates for a function share what its text alone decides: the graph (`LAST_FACTS`) and the state keys of its slots (`SlotKeys`).
    A candidate that failed is not tried again (`FailedRun`), and is not solved a second time where the end of a loan cannot help it
    (`settled?`).
  - A function without loops enters each block once, so the pass that finds where loans are needed is the first solution itself
    (`WatchedBlocks`). What that solution saw is dropped where something learned later changes what a statement does
    (`adopt_found_parents`, `@elem_demoted`). Anything new of that kind must drop it too.
  - `value` and `transfer` do the common forms themselves and leave the others to methods of their own: a compiled method that has a block
    anywhere makes its frame on the heap on every call.
  - What one run shows for every candidate of a function is not tried again (`tests/borrowck/search_runs.rb` counts the runs). An argument
    that a run found passed on as external memory starts at `external` (`@passed_on`). A place where a run saw no pointer of the arguments
    stored is not given a source (`@unset`). A run that ends at a call whose callee takes external memory only, or an argument that holds
    such pointers only, ends the search for that set of `(outside K)` (`@stuck`): what is returned or stored does not change what the callee
    is given. All of them only leave candidates out, so they can cost a summary but not accept a wrong one, and none applies to a function
    with an `(infer-intact)` fact, where `external` comes last. The `std::` functions with a bounded number of candidates get further with
    theirs: some have a summary that asks less of the caller (`(addr T)` instead of `(external T)`).
  - A change to a run of bytes that all hold the same (a store, a move, a drop, a call's output) changes one record of the slot
    (`change_bytes`, `SlotKeys#record`), which the candidates share, not each byte.
  - An access asks which states its bytes have (`byte_statuses`). Where a slot has bytes in several states, that made the union anew for
    each byte that differs from the one before, though it had nothing new: 8% of the instructions of the check of `sq_lower.cpp`.
  - No single step stands out after that: no runtime call that a method makes is over 2% of the instructions. The solver's runs are
    50 to 70% of the time, setting up a checker and reading the module about 10% each. Collections are few (34 to 43 a file) and
    marking is about 2%, so a larger heap would not help.
- The compiled checker once differed from the script under Ruby: in a block, `out = f(out, last = v)` with both outer locals gave
  `f` nil. That was `mrbc_rb`'s copy of a bug of `mrbc` (`gen_setupvar`), fixed with `--mruby41`, which the native builds use.

| file | checker before, after (CPU s) | compile without, with the check (elapsed s) |
| --- | --- | --- |
| nfcast_js_proxy | 0.7, 0.3 | 1.5, 1.8 |
| sq_lower | 4.7, 2.2 | 4.5, 4.9 |
| dwarf | 5.3, 2.8 | 4.2, 4.2 |
| nfcast_js_regex | 11.2, 5.6 | 8.7, 8.6 |
| nfcuop_hir | 10.0, 5.7 | 10.0, 11.6 |
| lean_lower | 24.7, 19.8 | 16.5, 22.0 |

A function of more than 20000 statements that has an opaque one is refused (`ASSUME_MAX_NODES`): `infer` of `lib/uop/nfcuop_hir.cpp`,
47000 statements, took as long as the rest of its file. This is seen before its check where the statement is a call.

#### Kept results

The checker keeps what it found of each function (its own `--cache DIR`), in a directory named VERSION, a digest of the checker:
under `NFCXX_BORROWCK_CACHE=DIR` (`0`: keep nothing), else under `borrowck/` of a compile cache (`--cache=DIR`, `NFCXX_CACHE`),
else under `nfcxx/borrowck/` of the user's cache directory (`XDG_CACHE_HOME`, else `~/.cache`). From that last one, a version that
no compile used for 14 days is removed; a directory that was named is left as it is. Its size: 14 MB of entries for a 26 MB IR dump,
56 MB for an 89 MB one. An object that the compile cache
gives back needs no check at all; this is for a file that was edited, whose other functions are as they were.

The key of a function (`BorrowCache`) is a digest of all that its search and check read: its text, what the module says of each name
that the text reaches (layouts, marks, contracts, the facts of a library function, the call operators of a closure type, the targets of
a virtual call), and the summaries of the functions among them. A callee's body is not in it: a change that leaves the callee's summary
as it was leaves its callers' results too. One fact of a callee's body is no part of its summary and is in the key by itself: the
arguments whose containers' elements a call of it moves to another owner (`TakesBuffer`, asked with `--lenient-init`; with one cache,
`hand(k, v)` that does `k = std::move(v)` and one that copies had the same summary, and the caller of the second got the answer kept
of the first). Where that fact rests on more than 3000 bodies, so that the checker may give up on it, nothing of the caller is kept.
The `(loc ...)` statements are not in it either, so lines may move. Therefore a result with a
diagnostic, which names a line, is not kept and is found again each time. Neither is one that asked `MayFree`, which looks at the whole
module. Anything new that the checker reads must be in the key: `tests/borrowck/run.sh` runs programs that use the same names for
different things on one cache.

With `NFCXX_BORROWCK_HEAP_CACHE=1` (the checker's `--cache-heap`; off by default) the walk that looks for released memory
(`HeapUse`) is kept too, one walk of a function at a time (of more than 200 forms: a smaller
one costs about as much to read back), under its text and the offsets of
the optionals' flags. It asks other functions for their summaries while it goes, so each question and its answer are kept with the
result, which is used only when every question is answered the same now. A walk that found an error is not kept. Anything else that
`HeapWalk` comes to read must be in the key or asked through `HeapUse#ask`. On an 89 MB IR dump it made a native recheck no faster
(10.15 s without, 10.46 s with) and the entries 56 to 70 MB.

Files share few results: the library functions that are searched are mostly instances for a file's own types (nfcast_js_regex and
nfcuop_hir have 9 functions in common, of 726 and 576).

#### Several processes

`--jobs N` searches and checks functions in up to N forks (`BorrowWorkers`); with less than about 20000 statements and expressions to do
it starts none. A function is searched once the callees before it in the order of one process are done, so the answer is the same. A
worker that is gone or fails is noticed, and its functions are done by the checker itself. The driver gives N as the processors that are
idle when the check starts, at most 4 and at most what the free memory holds (16 times the IR's size for each), so the checks of a parallel build stay at one process each; `NFCXX_BORROWCK_JOBS=N` sets it.

| file | one process | `--jobs 4` | all results kept |
| --- | --- | --- | --- |
| dwarf | 2.7 | 1.5 | 0.9 |
| nfcast_js_regex | 5.8 | 4.2 | 1.1 |
| nfcuop_hir | 5.8 | 3.3 | 1.4 |
| lean_lower | 18.0 | 8.0 | 2.8 |

(Elapsed seconds of the native checker on 4 processors. Four processes take 1.3 to 1.5 times the CPU time of one.) What is left when all
is kept is reading the IR and the module's tables.

The native checker (`build/mrbbc-scripts/pathb-borrowck`, built by `scripts/setup-mrbbc-scripts.rb --all`) must be current: a stale or
missing one is replaced by the Ruby script, which is slower.

### Heap memory after its release

The checker takes heap memory as external and does not follow it. `--heap-use`, which the gate gives, adds a walk of its own
(`HeapUse`) over every function, also one that the checker refuses. It numbers the values that places and registers hold, so
two names of one pointer are the same number, and marks a number as released at `delete`, `free`, the end, `reset` or assignment of a
`std::unique_ptr` with the default deleter, and the end or `reset` of a `std::shared_ptr` from `make_shared` that is the only owner.
A call of a function of the program that releases its parameter on each path counts too. It reports

- `use-after-free: NAME`, a load, store or dereference through a released pointer,
- `double-free: NAME`,
- `use-after-move: NAME`, a dereference of a `unique_ptr` that was moved from, released or reset, and
- `empty-optional: NAME`, a read of a `std::optional` that is empty ("Spans, optionals and erased iterators").

A number is released only where it is on every path, and a place keeps its number only while nothing else may write it: a call, or a
store through a pointer that is not known, forgets each place whose address is known elsewhere, and a loop forgets at its head what it
writes. So what is reported is wrong whenever the line is reached, and these are missed: a release on some paths only
(`if (i == 0) delete p;` in a loop, whose next round is not known to be reached), one with two `shared_ptr`s,
and a pointer that passes through memory that a call may write.

### What a call does with pointers

`tests/borrowck/cases/released_bad.cpp`, `outlived_bad.cpp`, and their valid twins `released_ok.cpp` and `outlived_ok.cpp`. Four kinds of
error passed because one call between the pointer and its use had no contract: the result, or what the call wrote, was unknown from there
on. `HeapWalk` now asks what the callee does with the pointers in the memory of its arguments (`HeapUse#flow`). It walks the body of the
callee (one of at most 400 forms, a library function too), giving each pointer that was there at the call a number of its own, and
finds at its returns

- which of them it released, or read or wrote through, on every path (`~B() { delete[] a; }` releases the pointer at 0 of its object),
- the pointers that it put into its arguments' memory (`R r() const { return {a, a + 2}; }`, the converting constructor of `std::tuple`),
- the pointer that it returned, and
- which bytes it wrote; where that is all, the caller keeps what it knows of the rest.

Each says where the pointer came from: an argument, a place in an argument's memory (three pointers deep at most), operator new, null, or
a local of the callee. Anything else is unknown. The walk of the body takes two arguments to point to different memory; a caller that
cannot tell uses nothing of the result. Nothing is reported inside such a walk.

A value may also be the address of a local. It is released where the local's scope ends, its destructor has run, or its block ends (a
compound literal), and alive again wherever the local is named. A read or a write through it then is `use-after-scope: NAME`. This is
reported with `--assume-calls` only, for a function in which the check of the loans found nothing itself.

- **The value of an optional.** `reset()`, `= std::nullopt`, `emplace` and the optional's end run the destructor of the value, as a call
  of it does, if a pointer in the value was read before (so there is one). A read through a reference or a pointer to the value of a
  local optional that is empty by now is `empty-optional: o`. After `emplace` or an assignment such a reference names the new value,
  as the standard has it, and nothing is reported.
- **The first round of a loop** (`first_round`). `for (int x : B(n).r())` reads the freed array in its loop, whose head forgets what the
  loop writes. If something was released before the loop, its first round is walked by itself. An error there counts only if every
  round that comes to the line has it in the first: not in an arm of an undecided test (unless the other arm leaves the loop), in a
  `switch` or an inner loop, or after a `continue` or a jump.
- **A copied owner.** Two objects that release one pointer are `double-free` where it is from operator new; any other may be null, which
  may be deleted twice.

Missed: what a callee releases on some paths only (a count of references), after a call in it that is not known (a destructor that logs
first), or in a loop; and a call by a pointer to a function.

### Spans, optionals and erased iterators

What the build gate learned from a set of small programs with one lifetime error each (`tests/borrowck/cases/kept_bad.cpp`,
`erase_bad.cpp`; `kept_ok.cpp` and `erase_ok.cpp` are valid programs of the same shapes, of which nothing may be reported).

**What a function keeps of its arguments.** Inference tries a list of candidate summaries, and no candidate had, say, a constructor that
keeps two of its arguments in two members. Where the list has none that fits a function without a pointer result
(`SummaryInference#search_observed`), the body is run once as a probe, which records each pointer stored into argument memory and where
that pointer came from. Those stores become `(into K OFF ...)` effects, and the summary with them is verified like any candidate: the
probe proposes, it accepts nothing. A member that is given pointers of several sources gets no effect, and so no summary. A pointer moved
from the one that was loaded (`p + n`, an `end()`) is not `exact`.

**Spans.** `scripts/pathb-containers.effects` has `std::span`: it holds the pointer of the array, vector or `initializer_list` that it is
made from, and its iterators and elements give that pointer on. `initializer_list::begin()` is `(loaded 0 0 exact)`.

**Optionals.** `scripts/pathb-optional.effects` is read by the gate only (`scripts/pathb-cc.rb` gives it with `--assume-calls`). An
optional of a pointer or a `string_view` keeps what it is made from, and `*o`, `o->` and `value()` are the address inside the object. The
contracts say nothing of the engaged flag. A check that claims that each read is of an initialized object must not use the file, and
refuses the calls as before.
The flag is followed by `HeapWalk` (`--heap-use`), as a pointer that may be null is: `*o` or `o->` of an optional that is empty on every
path to it is `empty-optional: o`. It is empty where the code clears its flag (the front end writes a constructor with no value so), after
`reset()`, `= std::nullopt` and a copy or a move from an empty one, and where a test (`!o`, `!o.has_value()`, `o == std::nullopt`) says so.
Anything else that may write it (a call that is given its address, a loop that names it, another path) makes it unknown, and nothing is
reported. `value()` throws, so it is no error, and an optional that was moved from keeps its value, as the standard has it.
Not reported: a read on one path only of an optional that another path filled, one whose address went to an unknown call before
(`swap` too), a test kept in a variable (`bool b = !o;`), and `== std::nullopt` of a type whose name repeats a part of itself.
As a union's written member is not known, a callee that writes a union leaves each of its bytes "maybe set": no `uninitialized` then.

**Several places.** A reference that may name one of several places and has no loan of its own is of unknown memory in the gate, where the
strict check refuses the function.

**Erased iterators.** `HeapWalk` takes the iterator of a `list`, `set`, `map` or their `multi` and `unordered_` forms as
a pointer to its node. `erase(it)` releases the node, and `*it`, `it->`, `++it` and `--it` use it: `use-after-free: it`. A range's or a
key's erase releases nothing that the walk can name. The step of a loop is walked by itself after each way through the body (each branch
of an `if` that ends it, each `continue`; 8 at most), so `if (c) s.erase(it);` before a `++it` in the `for` is reported although the
other branch keeps the iterator. That is still an error whenever the line is reached.

**An element copied into its own container.** `v.push_back(v[i])`, and the `push_front`, `emplace_back` and `emplace_front` of a vector or a
deque, must read the element before they move the others. The element's loan does not conflict with such a call's write, and it ends
there: `int &r = v[0]; v.push_back(r); return r;` is `inactive-loan` (`tests/borrowck/cases/element_ok.cpp`, `element_bad.cpp`).

**A variable that an `if` or `switch` declares with no value** (`if (long v; f() && (v = g()) != 0)`): no declaration statement of its block
names it, and the front end wrote its `(decl ...)` at the first use, here on one path only, so that the use after the condition was
`use-after-scope`. It is written at the start of the block now (`ir_fact_block_vars`, `be/nfcxx_ir.c`).

Not reported: an iterator of a vector's `erase` or of `clear()`.

**Rounds of a loop** (`HeapWalk#first_rounds`). The walk of heap memory knows small integer locals, and takes only the arm of a test that they
decide. From the state before a loop it walks up to three rounds one by one, and goes on while each round is known to run whole: every test
that could leave the loop is decided, with no jump taken. So `for (int i = 0; i < 2; i++) { n += *p; if (i == 0) delete p; }` is reported, and a
loop whose length depends on a call or an argument is not walked this way. A new value gets another number in each round.

**Tests that go together** (`PathFacts`, `SummaryInference#confirmed`). The loan checker joins the states of the paths that meet, so
`if (c) p = &k; ... if (c) use(p);` was reported on the path that no run takes. A C++ function with errors is therefore checked a second
time on a graph in which paths are kept apart by what is known on them: the constants and comparisons that locals and scalar members of
locals hold, and the outcome of earlier tests of the same values. An arm (or a `switch` case) that contradicts them is left out, and only an
error that both runs find is reported. What is known of a local ends at each write of it, and, once its address was given away (other
than to a callee that only reads it and gives no pointer back), at each call and each store through a pointer. Where a statement would get more
than 24 copies (4 on a second try), a function has over 20,000 statements or the graph 60,000, or the second run is refused, the first
run's errors stand. A read through a pointer, or a call of a function that writes nothing, asked a second time of the same operands
gives the same value again, so `if (big(n)) p = &k; ... if (!big(n)) use(p);` goes together, as do a flag in an array or a
`vector<bool>`. What depends on memory is forgotten at whatever may write (a store that is not to a scalar local whose address is
never taken, a call of a function that may write, a copy); a variable that holds the value keeps it. A function writes nothing
(`PureReads`) where its whole body is loads, operations, stores to its own locals by name and calls of such functions, so one
that reads `volatile`, copies an aggregate or has a handler does not count; nor does one without a body, except the read-only
members of the standard sequences (`size`, `empty`, `capacity`, `data`, `front`, `back`, `[]`, `at`, all `const`)
(`tests/borrowck/cases/paths_again_ok.cpp`, `paths_again_bad.cpp`). These valid programs are still reported:
`if (v.capacity() == before) use(p);` after a `push_back`, and a test repeated after a write to unrelated memory.

**Storage that is used again.** Placement new in the storage of a local whose object was destroyed (also `std::construct_at`, or another
function that is given the address and is no other member of the class) gives the local an object again, whose destructor is due at the end of the scope.
References to the storage are good for the new object. Pointers to what the old object owned are not.

**Containers that are moved** (`TakesBuffer`). The move constructor, move assignment and swap of a `vector`, `deque`, `list`, `map`, `set` and
their kin move the elements' memory, so a pointer to an element goes with it: it is of a loan of the new owner from there on, and an error when
that dies or grows. Where the container is moved inside a callee (`take()`, `push_back(std::move(v))`, a class with a vector member),
found over the bodies in the module, the new owner is not known, and only `HeapWalk` may still find an error. That loses real errors that
were found before, when every such pointer counted as dead. Two owners are followed (`tests/borrowck/cases/moved_held_bad.cpp`,
`moved_held_ok.cpp`): a `std::optional` of a container, which holds the one object its constructor, `emplace` or assignment was
given (`TakesBuffer.holder?`; `reset()`, `emplace` and `= std::nullopt` end the elements' pointers), and a local vector of
containers that a container is pushed into (`NEST_PUSH`), whose `clear()` and end release them while growth does not. The
latter only where the function does nothing with the outer vector that hands out an element (`NEST_USES`), so that none was
moved out again. Elsewhere, as for a callee's move or an element of a container of containers that is used, the new owner is not known. `std::string` is left out, as the characters of a short string are in the string itself, and so are `std::pmr` containers.

**A callee that gives a container a new array** (`ElementMoves`). With `--lenient-init` a pointer to an element ends at a call of a
member that may move the elements (`MOVES_ELEMENTS`: `push_back`, `insert`, `reserve`, `assign`, `clear` and the like of a `vector` or
a `std::string`), and until now only where the function itself made that call: `void grow(std::vector<int> &v) { v.push_back(0); }`
followed by a read through a pointer taken before `grow(v)` was built without a word, and so was a callee that copies a vector and then
does `clear()` and `shrink_to_fit()` on it. Now the parameters of a function of the program whose containers it may do that to are found
over the bodies in the module, as for `TakesBuffer` and with its map from a callee's arguments to the caller's parameters: a parameter
that is the container, or that the container is loaded or reached through (a class with a vector member). A call that hands a local
at such a parameter ends the pointers into that local's containers, as the member itself would; a pointer that is not used again, or
is taken again, is no error, as before. The bodies of `vector` and `std::string` members are not read (they are judged by name), and
the rule about `reserve` and `pop_back` holds on both sides: a body that calls one of them is taken to push without a move, and so
is a caller that does. A name that reaches more than 3000 bodies has no answer and its callers are not told.
`tests/borrowck/cases/regrow_bad.cpp` (five callers, each reported) and `regrow_ok.cpp` (a callee that writes elements, reads, grows
another vector; a pointer taken again or not used). The fact is in the key of a kept result, next to `TakesBuffer`'s.

### What a vector's elements point to

`tests/borrowck/cases/element_target_bad.cpp` and `element_target_ok.cpp`; with `--heap-use`, so in the gate only.

`HeapPoints` runs for a function with a local vector of pointers, `std::string_view`s or `std::unique_ptr`s. It gives each slot, register
and vector the set of everything that is ever put there, in any order of the statements, so a set can be too large but not too small. What
goes to code that is not followed may be anything afterwards (`lose`). `HeapWalk` asks it at each read or write:

- A pointer read from an element is `use-after-scope: NAME` where **every** local that the vector was ever given the address of (or a
  view of) has ended on every path. With one still alive, or one source unknown, nothing is said. A string that is moved from counts as
  unknown, as its characters may live on.
- An object that `v[i].get()` gave is released by `v.clear()` and the end of `v` (`use-after-free: v`), if no element of `v` is ever moved,
  released, assigned or handed to code that is not followed.

Three more rules of `HeapWalk`:

- `swap`, the move constructor and the move assignment take a vector's buffer along: a pointer into it dies with the vector that has it last.
- `m[k]` and `m.at(k)` of a local `map` or `unordered_map` give an element that `m.erase(k)` releases when `k` has the same value, a
  constant or a variable that was not written in between. The loans do not see it, as an erase of another key keeps the element.
- `return [&k] { ... };` from a function that returns a `std::function` is `return-local-address: k` (this one is in the checker itself).

## Census triage: first-party errors

A census of first-party files reported `uninitialized` errors that were not lifetime bugs:

- `std::function` result into a local (tools/lean/lean_lower.cpp, 21 errors): a checker bug, fixed as above (the contract
  order let `read external` claim the result buffer).
- `std::int64_t i; if (str_to_int(s, &i)) ... use(i)` (lib/ast/nfcast_core.cpp `string_to_number`) and `FreeVar f;` followed
  by member assignments (lib/ast/nfcast_tier.cpp `Builder::free_index`): the checker is conservative, not wrong. A callee that
  writes its out-parameter on some paths only has the inferred mode `write` (the object must already be initialized), and an
  implicit constructor that leaves scalar members unset likewise; it has no path-sensitive "written when it returns true" nor a
  partial initialization. The sources initialize the object (`= 0`, brace initialization of every member), which changes no
  behaviour. Both were refused before, and showed once the string and container contracts let the checker reach them.
  Update: the out-parameter case (`string_to_number`'s `i`, and `raw_equal`'s `k`) is now accepted without the initializer
  ("Out-parameters written on success"); `free_index`'s `FreeVar f` is a partial initialization, not an out-parameter, and
  keeps its brace initialization.

## Broad census of first-party sources

`scripts/pathb-borrowck-census.sh [-j JOBS] [-t SECONDS] [-o OUTDIR] [-l LIST | FILE.cpp...]` runs the whole census in one
command. It takes every `lib/`, `tools/` and `src/` C++ file and top-level `*.cpp` from `git ls-files` (not `3rd/`, `tests/`,
`build/` or `.claude/`), smallest first, four at a time. Each file is lowered (`NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir`,
with `CENSUS_INC`'s include directories) and checked in the gate view, each function on its own (`--emitted-only
--infer-summaries --infer-loan-ends` and every `--effects` file; a copy of the checker prints `FNDONE`, `FNREFUSED` and
`FNERROR` lines). The IR is deleted as soon as the line for the file is recorded, so the disk use stays small (`OUTDIR` keeps
`summary.tsv`, one `NAME.err` per file and `totals.txt`). An ERROR (gate exit 1) is what a default borrow checker would turn
into a failed build; a refusal (exit 3) only skips the check. Exit 2 (malformed IR) or any status but 0, 1 and 3 is a bug in
the checker or the front end.

Result of the final round (152 files; the files whose first-round result changed with a fix were checked again with the
final checker, the others keep their first-round line):

| | |
| --- | --- |
| files | 152 |
| not lowered | 17: 12 need headers that are not in the checkout (`aie_api/aie.hpp`: the 4 files of `tools/xdna-llm/kernels`; `fused-gemm.hpp`; `Python.h`, `lauxlib.h`, `quickjs.h`, the embedded runtimes of `lib/poly/nfcpoly_{python,lua,js,php}.cpp`; `QObject`: `lib/pathb/call_qt.cpp`; `remote_transport.h`, a submodule: the 2 `tools/onnx-remote-workers` files), 5 make the front end exit 1 without a message (`tools/gc7000/glsl.cpp`, `tools/pathb-amdgpu-emit/main.cpp`, `tools/phpfe/php_lower.cpp`, `tools/mrbbc/mrb_lower.cpp`, `lib/ast/rb/nfcast_rb.cpp`; the stage 1 dump fails too, so it is the front end, not the checker) |
| checked | 135 files: gate exit 0 for 8, exit 3 (some function refused) for 126, timeout (15 minutes in the first round, 25 in the last) for 1 (`lib/uop/nfcuop_cgen.cpp`), exit 1 or 2 for none |
| functions | 26680 checked (summaries inferred for 23814), 22622 refused, **0 errors** |

The first round (before the fixes below) had 6 errors in 5 files, 18 files that exited 2 (17 for the layout below, 1 for `stdout.cpp`; they also hid 8 more errors in 3
files until they were checked) and 1 that crashed the checker; every one is triaged here.

### Errors and checker defects found, with their triage

False positives of the checker (fixed in `scripts/pathb-borrowck.rb`, regression tests in `tests/pathb-borrow/members/`):

- `missing-drop` of a returned `std::string` in `tools/weak-symbols/weak_symbols.cpp` `strip_attributes` and
  `tools/pathb-ptx-emit/ir.cpp` `read_string`: a function body that ends in `while (true) { ... return out; ... }`. EDG lowers the
  loop test as `(ne int (const int 1) (const int 0))` with the `else` arm a `break`, and the checker followed that arm to the end
  of the function, where `out` is live. `sequence` now follows only the taken arm of an `if` whose condition compares two integer
  constants (`constant_condition`). Sound: a path that cannot run is dropped, and every loop exit that exists (a `break`, a
  `return`) is still a path (`members/loop_forever_ok.cpp`; `loop_forever_dangling.cpp` shows an error inside such a loop is
  still reported).
- Exit 2 (`unknown semantic layout`) on 17 files with a `std::vector<S>` whose `S` has a `std::optional<std::string>` member
  (`tools/lua54bc/lua54_chunk.cpp`, ...): the front end states a contract for `vector<S>::operator[]` but prints no
  `borrow-layout` for `S` (the layout of `std::optional<std::string>` is not described). The contract table treated that as
  malformed IR for the whole program. A contract naming a struct without a layout is now dropped, so the callee has no contract
  and the function calling it is refused (`members/optional_string_vector.cpp`). Sound: no contract means refusal at the call.
  The front end gap itself is left (a layout for `std::optional`).
- A checker crash (`NoMethodError`, exit 1 without a diagnostic; `tools/gc7000/codegen.cpp`): a call whose write argument is an
  element of a local array at a dynamic index (`x[i] = std::move(src)` with a non-trivial `operator=`) has no constant offset.
  Refused (`memory call arguments at a dynamic index are not supported`, `members/call_dynamic_index.cpp`).

Conservative cases fixed in the sources (no behaviour change), as in "Census triage: first-party errors":

- `tools/gc7000/sim.cpp` `Machine::src`: `uint32_t tmp[4]` filled by a loop and read back: a store at a dynamic index is a weak
  update, so the array never becomes initialized. `= {}`.
- `lib/uop/nfcuop_onnx_import.cpp` `need_dtype` (`DType d; if (!dtype_of(t, d)) throw ...`), `lib/poly/nfcpoly.cpp`
  `pb_parse_timestamp` (`long long y, mo, d, h, mi, se;` written by `pb_digits(...) && ...`), `lib/ast/py/nfcast_py_compile.cpp`
  `Lexer::push` (`Tok k;` whose implicit constructor leaves `t` and `line` unset): the out-parameter and partial-initialization
  patterns of the earlier triage. Initialized.
- `loan-conflict` in `tools/pathb-ptx-emit/emit_fn.cpp` (`const std::string &d = ops[0]; ... ops[1]`) and
  `tools/cuda-rewrite/cuda_rewrite.cpp` `unroll_markers` (`lines[i] = lines[i].substr(0, lines[i].find('#'))`): the non-const
  `std::vector::operator[]` takes the vector exclusively and returns an exclusive owned alias (`scripts/pathb-containers.effects`),
  so two element references of a local vector live at once conflict, as two `&mut` of one `Vec` would in Rust. Valid C++, left
  as a known limitation of the contract (the first-party cases copy the element); `at`, `front`, `back` and `data` behave alike.
- `tools/wasm-explorer/examples/stdout.cpp` declared `int write(...)`: the libc contract's result is `long` (`ssize_t`), and a
  call whose declared result type disagrees with its contract is malformed IR (exit 2). Declared `long`.

Not fixed: `nfcuop_cgen.cpp` is checked within 25 minutes by no round (the per-function view of its IR is the slowest in the
tree); the five files that the front end does not lower.

### Census on a later main: one error

The census over 152 files (`-t 1500`): 17 not lowered (the same 12 missing headers and 5 front-end exits as above), 135 lowered;
gate exit 0 for 8, 3 for 125, 1 for 1 (`lib/ast/nfcast_nodes.cpp`), timeout for 1 (`lib/uop/nfcuop_cgen.cpp`), exit 2 for none.
26768 functions checked (summaries inferred for 24524), 21559 refused, 1 error:

- `missing-drop` in `Cloner::make<SubstConst, ...>` (`lib/ast/nfcast_inline.inc`): `new T(v, name)` with a by-value
  `std::string` parameter. EDG guards the argument temporary's destructor with an int flag (stored 0 before the expression, 1
  once the temporary is made), as for a conditional temporary, and the destructor runs under `(if (ne int (load int $F) 0))`.
  The flag is 1 on every path that reaches the test, but the checker followed the else arm anyway, with the temporary still live.
  An `assume-flag` for a value the flag's tracked value excludes is now no path (`transfer` returns nil, the flow skips it).
  Sound: a flag is a guard flag only when it is stored the constants 0 and 1 and nothing else, so a known single value holds on
  every path; the other arm cannot run. Tests `members/new_by_value_arg_ok.cpp`, `new_by_value_arg_dangling.cpp` (an error in
  such a function is still reported).

### Coverage of the census (files that produced no IR, and the one that timed out)

The census of 154 files had 17 that gave no IR (dump exit 1 or 4) and one (`lib/uop/nfcuop_cgen.cpp`) that timed out in the checker. Why,
and what changed:

| file(s) | why | now |
| --- | --- | --- |
| `tools/xdna-llm/kernels/*.cc` (4), `lib/sycl-ggml/stubs/fused-gemm.cpp`, `lib/pathb/call_qt.cpp`, `lib/poly/nfcpoly_{lua,js}.cpp` | headers of third-party SDKs that are not in the checkout (`aie_api/aie.hpp`, `fused-gemm.hpp` from ggml, Qt, `lauxlib.h`, `quickjs.h`; `3rd/quickjs` is an uninitialized submodule here) | still not lowered, a header problem, not a defect (the kernels need the AMD AIE toolchain) |
| `lib/poly/nfcpoly_php.cpp` | `phprt.h` is in `tools/phpfe/runtime` | `CENSUS_INC` gains it for this file (`extra_inc` in the script): lowered and checked |
| `lib/poly/nfcpoly_python.cpp` | `Python.h` is the interpreter's include directory | `-I` of `sysconfig`'s `include`: lowered and checked |
| `tools/onnx-remote-workers/{hexagon,axcl}/*.cpp` | `remote_transport.h` (`3rd/onnx-remote-transport`) and the vendor SDK headers (`remote.h`, `axcl.h`) | `-I3rd/onnx-remote-transport` and the test stubs the workers' own checks use (`hexagon/test/stub`, `axcl/test/axcl_stub`): lowered and checked |
| `tools/gc7000/glsl.cpp`, `tools/pathb-amdgpu-emit/main.cpp`, `tools/phpfe/php_lower.cpp`, `lib/ast/rb/nfcast_rb.cpp`, `tools/mrbbc/mrb_lower.cpp` | the front end **crashed** (SIGSEGV, no message; `pathb-dump.rb` reported exit 1) | see below |

**Front-end crashes.** EDG's constexpr interpreter dereferences a NULL list in `detach_partial_destructions` (`interpret.c`) when it
tries to constant-evaluate a large `std::set<std::string>`/`std::map<std::string, ...>` initializer (12 or more rows of strings, 100 for a
set in a function-local `static const`) and gives up part way: `while (*p_dlist != saved_dlist)` walks off the end of a list the failed
evaluation already unwound. Only C++20 and later run the interpreter on a dynamic initializer, so `-std=c++17` is spared; any file that
has such a table fails to lower, which is why these five did. The fix is one line in the front end (`3rd/edg/src/interpret.c`; the patch
is `while (*p_dlist != saved_dlist && *p_dlist != NULL)`: the unwound registrations are gone, so there is nothing to detach), pending in
the EDG repository. Until it is merged `pathb-dump.rb` says `the front end crashed (signal 11)` (it used to exit 1 with no message) and the
census lowers such a file a second time with `--max_depth_constexpr_call=1` (the interpreter then stops before the initializer's
constructors; the tables stay dynamic initializers, which is all the borrow facts need). That makes `glsl.cpp`, `amdgpu-emit/main.cpp`,
`php_lower.cpp` and `nfcast_rb.cpp` lower with an unpatched front end; `mrb_lower.cpp` does not, because it also has a
`std::tie` of 64+ lambdas that needs `--pending_instantiations=200` (EDG's default is 64) and the depth limit of 1 breaks `std::tuple`.
The census passes that option for it.

**Results** (`scripts/pathb-borrowck-census.sh -j 1`, the gate view with the eight effects files; the files now lowerable):

| file | lowered IR | exit | inferred | checked | refused | errors |
| --- | --- | --- | --- | --- | --- | --- |
| `tools/gc7000/glsl.cpp` | 3 MB | 3 | 87 | 112 | 33 | 0 |
| `lib/poly/nfcpoly_php.cpp` | 10 MB | 3 | 176 | 217 | 102 | 0 |
| `lib/poly/nfcpoly_python.cpp` | 9 MB | 3 | 74 | 94 | 94 | 0 |
| `tools/onnx-remote-workers/hexagon/remote_hexagon_worker.cpp` | 15 MB | 3 | 101 | 124 | 66 | 0 |
| `tools/onnx-remote-workers/axcl/remote_axcl_worker.cpp` | 15 MB | 3 | 209 | 256 | 110 | 0 |
| `tools/pathb-amdgpu-emit/main.cpp` | 15 MB | 3 | 287 | 349 | 133 | 0 |
| `lib/ast/rb/nfcast_rb.cpp` | 86 MB | 3 | 5850 | 5956 | 7136 | 0 |
| `lib/uop/nfcuop_cgen.cpp` (was a 900 s timeout) | 28 MB | 3 | 442 | 536 | 291 | 0 |
| `tools/phpfe/php_lower.cpp` | 36 MB | the checker's process was killed at 7.4 GB (cgroup OOM) twice | | | | |
| `tools/mrbbc/mrb_lower.cpp` | 161 MB | timeout at 3000 s | | | | |

No lifetime error in any of them. `php_lower.cpp` and `mrb_lower.cpp` lower but are too big for the checker in its current form
(memory in the first, time in the second); they are the next targets.

**`lib/uop/nfcuop_cgen.cpp`.** A sampling profile (a thread taking the main thread's backtrace) put nearly all of the time in
the guard-flag shadows (`guard_shadow_join`, `guard_shadow_keep`): a join or a block's end asked, for every success flag of the
function (one per call that can fail, hundreds in `Renderer::cl_matmul`'s lambdas), for that flag's entries with a scan of the whole
state, and then for the entries to drop with a second scan. The scans are now one native `grep` of the state per join (`guard_index`,
made when a flag first needs it), and the shadows to drop come from that list. `join_values` returns a frozen (already sorted, widened)
join result when the other side adds nothing, and `widen` returns a list with fewer than two members as it is. The results are
unchanged (`tests/pathb-borrow`, `tests/borrowck`; and on this file the whole standard output and standard error of the old and the new checker are
byte-identical). The file's check takes 14 minutes of CPU on a quiet machine (the old checker: 32 minutes); a single lambda of `cl_matmul` still takes about 3 minutes. The rest is the number of `solve` rounds times the
size of the state (`join_states`), which only a change of representation (a persistent state) would cut.

**The representation of a state.** That change is made. A state (`BorrowState`) is a map from keys (`byte:3:0`, `loan:l1`) to lists
of values, kept in buckets: one for each slot and kind (`byte:3:`), one for the guard entries of a flag, one for all `linger:`
entries, and buckets of 16 for the rest (`BorrowKeys`). A copy of a state shares all buckets, and a write copies only the bucket it
is in. The work that follows from it:

- A join looks at the buckets that are not the same object in both states, and gives back a bucket of the old state when the join
  adds nothing to it. The join of the same two buckets is made once per solve (`join_buckets`).
- `guard_index` is gone: a node or a join updates only the guard shadows that its changed buckets concern (`guard_flags_of`).
- `invalidate_pointers`, `expire_owned` and `holders` ask an index which buckets ever held a pointer of an origin
  (`buckets_holding`), and `expire_dead_loans` looks at the loans that an edge ends or that were set since.
- There is no `each` or `keys` of a whole state. Code that needs the entries of a slot or a kind uses `each_in("pointer:3:")`,
  `keys_in`, `each_of("value")` or `keys_of`.

`tests/pathb-borrow/scaling.rb` checks that twice the locals run about twice the lines of Ruby (it counts lines, not time).

### Objects with uninitialized members

`lib/ast/nfcast_tier.cpp` `make_meta` reported `uninitialized` for `MProto mp;` (a struct of scalars set one by one and
`std::vector`/`std::string` members). The code is correct: the constructor initializes the vectors and the string, and each
scalar is stored before `std::move(mp)` reads it. The checker was wrong. A constructor that leaves a scalar member alone cannot be
summarized as `init` (not every byte is written), so inference falls back to `write`, which the caller checks as a mutation of
initialized bytes; the destructor of an object with such a member gets the same summary. The call then reads the members that
were never written. A summary does not say which bytes the callee reads, so the checker cannot tell the constructor and
destructor, which do not read them, from a function that does. A call whose callee is a constructor or destructor (the Itanium
names `C1E`, `C2E`, `C3E`, `D0Ev`, `D1Ev`, `D2Ev`) with a first argument of a struct type that has uninitialized bytes is now
refused (`constructor or destructor call on an object with uninitialized members`), not reported. The match is on the
name, so an identifier that holds one of them is refused too, which only refuses more. A plain function that reads a
member left uninitialized is still an `uninitialized` error (`emitted/partial_struct_read_error.cpp`,
`emitted/ctor_object_member_read_error.cpp`). The cost: a read of a never-written member of an object with a constructor or
destructor is refused at its construction, not reported at the read. Tests `uninit_members/ctor_init_member_ok.cpp` (every
member initialized: accepted), `uninit_members/ctor_uninit_member_refused.cpp`. The other census error, `regex_traits::value`, is
a separate defect (fixed in its own change).

## CI gate

The census takes about 2 hours, so CI checks only what a change touches: `scripts/pathb-borrowck-gate.sh [-t SECONDS]
[-j JOBS] [-f FILE]... [BASE]` (default BASE `origin/main`) takes `git diff --name-only --diff-filter=ACMR BASE...HEAD`,
keeps the first-party C++ sources (`lib/`, `tools/`, `src/` and top-level `*.cpp`, `*.cc`, `*.cxx`; not `3rd/`, `tests/`,
`build/`), and runs them through `scripts/pathb-borrowck-census.sh` (lowered with the borrow facts, checked function by
function in the gate view, the IR deleted at once). It prints one line per file (`PASS`, `NOTE`, `FAIL`) and, for a `FAIL`, the
checker's diagnostics (`FNERROR` lines, or the backtrace of a crash).

| census status | gate |
| --- | --- |
| check exit 0 (checked), 3 (a function refused: a note only) | pass |
| check exit 1 (lifetime error), 2 (malformed IR), any other status (a crash) | **fail**, exit 1 |
| the file does not lower (a missing header, or the front end exits 1: the census's known-unlowerable list is in the script) | note, skipped |
| a timeout (`-t`, default 600 s per step; the checker is quadratic on huge files) | note, skipped |
| no changed first-party file | "nothing to check", exit 0 |

The `borrowck-gate` job of `.github/workflows/ci.yml` runs it on every PR the general suites run on (`full_ci`; it is in
the `build-and-test` gate's `needs` and in `CiScope::FULL_JOBS`, so a selected run must have it succeed). It restores
`build/pathb` as the `pathb-test` job does (and runs `scripts/setup-pathb.sh` on a miss), but only when a first-party C++ file
changed; otherwise it ends after the diff. A PR confined to the isolated trees (`tools/ocamlbc/`, `bc2cpp/`, docs) runs no
general suites and is not gated.

Local check before pushing: `scripts/pathb-borrowck-gate.sh` (needs `build/pathb`). A deliberately dangling local
(`int* p; { int x = 0; p = &x; } return *p;`) in a touched file fails with `main: use-after-scope: x`.

The gate checks each file a second time as the driver's `-fborrowck` does (`scripts/pathb-borrowck-census.sh -w`: `--assume-calls
--lenient-init`), which also checks functions that call something without a contract. What only that finds is a `WARN` line, and an
annotation on GitHub, and fails nothing. Most first-party files are built by the system's compiler, so no build would show it. The suites
that do build first-party code with `nfcxx` (`tests/ast`, `tests/ffi`, `tests/sqlite`) compile it with `NFCXX_BORROWCK=warn` and print
what it reports.

### Census of the files that use `std::optional` (before the optional layout merged)

The `std::optional<T>` layout ("Semantic struct layouts") gives more structs a record, so more contracts are usable and more
functions are checked. The census was run over the 34 first-party `.cpp` files that use `std::optional` directly or include a
header that does (the known unlowerable files left out; 15 minutes per step), once without the layout and once with it:

| | without | with |
| --- | --- | --- |
| files | 34 | 34 |
| gate exit | 3 for 32, 1 for 1 (`nfcuop_hir.cpp`), timeout for 1 (`nfcuop_cgen.cpp`) | the same |
| functions | 11852 checked (10377 inferred), 9840 refused, 1 error | 11907 checked (10743 inferred), 9380 refused, 1 error |

The layout adds no error and no crash: 22 files gain checked functions or lose refusals, and the one error (`missing-drop: tmp.2` in
`nfcuop::hir::Node::attr_ints`, `a ? a->ints : std::vector<int64_t>{}`) is the same on both sides. The layout did expose one
checker defect: `tools/pathb-ptx-emit/emit_fn.cpp` and `module_decls.cpp` exited 2 (`returned alias contract form`). `std::vector<bool>`
now has a layout (its bit-reference structs are described), so the `std::vector<T>::operator[] const` system-effects template
(`(returns (owned 0 shared (index 1)))`) was applied to `std::vector<bool>::operator[] const`, which returns a `bool` by value, and a
returned alias on a non-pointer result is malformed. A system-effects template whose `returns` names an alias (`owned`, `from-arg`,
`loaded`) is now skipped for a function whose result is not a pointer. Sound: no contract means the call is refused, and such a
template could never have been applied to a function with that result (exit 2); a pointer result is matched as before
(`members/vector_bool_value_result.cpp`).
