# OpenMP on Path B

`-fopenmp` compiles `#pragma omp` in C and C++ on x86-64 and arm64 Linux (`nfcxx`, and `nfcc` on Path B) and links GCC's libgomp.
`_OPENMP` is 201511 (4.5). On other hosts `nfcxx` warns that the pragmas have no effect, and `nfcc` refuses the option.

## How it works

1. **Front end** (`be/nfcxx_omp_fe.h`, patched into EDG by `scripts/setup-pathb.sh`, section 1c). With `NFCXX_IR_OPENMP=1`
   (`scripts/pathb-dump.rb --openmp`) an `omp` line stays in the IL as a pragma, macro-expanded and bound to the statement after
   it. Stand-alone directives (`barrier`, `taskwait`, ...) get an empty statement where no statement follows.
2. **Lowering** (`be/nfcxx_omp.h`). The clauses are read from the text. Private copies, reductions, worksharing loops, sections and
   atomics become ordinary IR with calls of `GOMP_*`. Code that other threads run stays in place, marked
   `(omp-outline KIND (args ...) (body ...) (outer ...) (eh ...))`; `outer` says how each variable from outside is seen.
3. **Outlining** (`scripts/pathb-omp.rb`, run by `scripts/pathb-cc.rb --openmp` before any other pass). Each marked piece, the
   innermost first, becomes a static function `NAME._omp_fn.N` that takes a block of addresses and values, and a call of
   `GOMP_parallel` or `GOMP_task` replaces it. The exception pads and cleanup nodes are divided between the two functions.

An exception that leaves a construct ends the program (`std::terminate`), as with GCC.

Two details of the front end matter in C++:

- The declaration in the head of a `for` or `while` is moved before the loop, into a block without a source position, while the
  pragma stays with the loop. `ir_omp_inside` finds such a block, so that the declaration is part of the construct. A `break` out of
  such a loop jumps to a label after it, which is lowered inside the construct too.
- `x += f()` is `t = f(), x += t`, followed by the destructors of its temporaries. An `atomic` takes that list apart
  (`ir_omp_comma`).

Clauses are text, and their expressions are the program's. At the start of a statement with directives the front end scans each one as a
hidden statement, `(void)(EXPR);`, so that names, templates, lambda captures, member access and overloads mean what they do there
(`nfcxx_omp_prepare`). The lowering keeps such a statement for its clause instead of running it (`ir_omp_hidden`), and finds it by a key made
of the text. The same way it gets the functions that make, copy, assign and destroy an object of a class: calls of small templates that are
declared at the start of the unit (`nfcxx_omp_prelude`).

- `declare reduction` becomes two functions per type, `__nfcxx_omp_comb_OP` and `__nfcxx_omp_init_OP`, declared where the directive stands.
  In C++ overload resolution picks one; in C the lowering picks it by the type. One in a block is a local struct with the two as static
  functions in C++, and in C a statement expression where the clause is.
- In C++ `threadprivate` makes the variable `thread_local`, so each thread makes its object at the first use.
- An item that is no variable of the function (a capture, a member, a structured binding) gets one in the lowering. While its private copy is
  in use, each expression of the program that means the object means the copy.
- A parameter of a class with a copy constructor is the address of an object (`ir_omp_isref`), so it is treated as a reference.
- A task's `firstprivate` object of a class is made by its copy constructor, in the copy function that `scripts/pathb-omp.rb` writes for
  `GOMP_task`.
- A range-based `for`, or one whose variable is an object of a class, is written again before it is parsed: a loop over a number, with the
  program's variable declared inside (`nfcxx_omp_rewrite_loop`). The directives go to that loop by the number of its `for` token.

The lowering holds ids (loop bounds, data addresses) over the statement of a construct. When that has a label, such as an exception
handler, a definition before it does not dominate what follows. `keep_ids!` in `scripts/pathb-omp.rb` moves such an id to a slot; the
`(omp-directive)` marks tell it which functions to look at.

## What is supported

- Directives: `parallel`, `for`, `simd`, `loop`, `sections`, `single`, `master`, `masked`, `scope`, `critical`, `atomic`, `barrier`, `flush`, `ordered`
  (also with `depend(source)`, `depend(sink: ...)`, and `doacross(...)` with `omp_cur_iteration`), `task`, `taskloop`, `taskgroup`, `taskwait`, `taskyield`, `cancel`, `cancellation point`,
  `teams`, `distribute`, `target` and its `data`, `enter data`, `exit data` and `update` forms, `threadprivate`, `declare reduction`,
  `declare target`, `declare mapper`, `declare variant`, `depobj`, `scan`, `tile`, `unroll`, `stripe`, `reverse`, `interchange`, `fuse`, `split`, `taskgraph`, `metadirective`, `dispatch`, `allocate`, `error`, `assume`, `nothing`,
  and the combined forms.
- Clauses: `private`, `firstprivate`, `lastprivate`, `shared`, `default`, `reduction` (`+ - * & | ^ && || min max`, also as `N::operator+`, and the program's own, on scalars, `_Complex`
  objects, arrays and array sections; also `task` and `inscan`), `copyin`, `copyprivate`, `schedule`, `collapse` (over class iterators and
  ranges too), `linear`, `ordered`, `nowait`, `num_threads` (also `strict: N` with `message` and `severity`, and a list), `if`, `allocate`, `apply` of the loop transformations, and for tasks `depend` (every kind, array sections, and iterators), `in_reduction`, `final`, `untied`, `mergeable`, `priority`, `grainsize`, `num_tasks`, `detach`.
- `target` regions run on the host, through libgomp's fallback: nothing is offloaded, and `map` moves nothing. libgomp gets the numbers of
  `device` and `if` (`ir_omp_device`), so `OMP_TARGET_OFFLOAD=mandatory` stops the programs that it stops with GCC. A scalar that no clause names is
  `firstprivate` in the region.
- `collapse` also takes loops whose bounds depend on an outer loop's variable (`ir_omp_skewed`): the iterations are counted by running the
  loops without their body, and a thread finds the first of its part the same way.
- `collapse` takes loops with other statements between them (OpenMP 5.0; GCC 13 does not). The nest is then lowered as loops in each other
  (`ir_omp_walk_loop`), so these statements run once for each iteration of the loop outside, and once more where another thread or chunk goes
  on with that iteration. OpenMP leaves the number open, up to once for each iteration of the innermost loop. The bounds are read before the
  nest, so one that names a variable made between the loops is refused. When a bound depends on the variable of a loop outside
  (`ir_omp_walk_skewed`), the iterations are counted while the nest runs, and an iteration of an outer loop that has none of the thread's is
  left out with the statements between.
- The step of a loop may be a sum (`i = i - 12 + 2`, `i = 1 - 6 + 7 + i`: `ir_omp_sum`), a call or a volatile variable. It is computed once.
- Loops over class iterators and ranges are written again in the front end as loops over a number (`nfcxx_omp_rewrite_loop`), when the first
  value has a class type. The program's variables are set in the innermost loop; with `ordered(n)` after each loop that `collapse` does not
  name (`nfcxx_omp_put_var`), as the body of such a loop runs also when the next one has no iterations. The counter's name holds the
  iterator's, by which a `sink` finds it (`ir_omp_sink_names`). A variable that is a member of the object may be written with its class
  (`T::t`); when no clause names it, the front end adds `private(T::t)` (`nfcxx_omp_member_private`).
- After a `simd` loop without iterations the variable has its first value, as with GCC: programs go on with `for (; i < n; i++)`.
- EDG counts a pointer to arrays of variable length in their elements (`p += n`, the size in a variable of its own), and makes `p++`
  `(t = p, p += n), t`: `ir_omp_increment` and `ir_omp_vla_elems` find the step of one array, which `!=` needs.
- After `loop` and `simd` the loop's variable has its value after the loop, as with `lastprivate`; for a class iterator the front end adds that
  clause (`nfcxx_omp_last_by_rule`). A `loop` without `bind` belongs to the `teams` or `parallel` that is directly around it in the function,
  else to the thread that meets it (`ir_omp_in_teams`).
- `ordered(n)` with `collapse(m)`: libgomp counts the m loops as one, so the iteration it is given is that of the m loops together
  (`ir_omp_across_join`). `ordered` alone with `ordered doacross(...)` inside is `ordered(1)`.
- `declare reduction` is made into functions that are declared where the line stands (`nfcxx_omp_reduction_text`), also when it is the last line of
  a class, a namespace or the file (`nfcxx_omp_at_end`), and before the type is complete. One for a base of the item's class gets the base in
  the object, whose other parts are only made and destroyed (`nfcxx_omp_reduction_calls`). On a `_Complex` object the front end writes the
  operation (`nfcxx_omp_complex`); an integer `_Complex` works too (`docs/notes/pathb-cint.md`).
- A loop's variable can be a member of the object (`ir_omp_counts`).
- Task reductions go through libgomp's registry, so a task in another function finds them: `taskgroup` and `taskloop` register the items
  (`ir_omp_reg_group`), a loop, `sections`, `scope` or `parallel` with `reduction(task, ...)` does with `GOMP_scope_start` (`ir_omp_reg_begin`), and
  `in_reduction` asks for the thread's copy (`GOMP_task_reduction_remap`). A byte after each copy says that it has been made; the thread
  itself looks at it too, since it can run tasks of the next loop while it is still in the barrier before that loop.
- An array of variable length is copied by its elements, in memory from `malloc` (`ir_omp_vla`; the front end writes the count, `VN:ITEM`); objects
  of a class are made, assigned and destroyed one by one (`ir_omp_class_all`). A
  task's copy is made by the thread that makes the task, and the task frees it.
- A shared variable that a task only reads, and that nothing takes the address of, is passed by value (`only_read?` in
  `scripts/pathb-omp.rb`) when no task writes it. GCC does the same, and programs rely on it for the variable of the loop that makes the tasks.
- The stand-alone directives before a statement get an empty statement of their own: the front end can take the next one apart
  (`return x;` with destructors to run).
- `cancel` works when `OMP_CANCELLATION=true`, as with GCC. The jump runs the destructors of the objects it leaves: the cleanups of the
  exception regions between the directive and the construct's end (`ir_omp_unwind`). With `-fno-exceptions` there are no regions; the
  destructor calls are then the ones that the front end put at the ends of the blocks around the directive, after the statement that holds
  it (`ir_omp_unwind_blocks`). A temporary is destroyed there only when a statement before that one names it.
- `depend(iterator(...), ...)`: the front end writes the code that counts the items and fills libgomp's array, a statement expression with
  the iterators as loops (`nfcxx_omp_depend_iterators`). The array is `malloc`'s, freed after the call that takes it.
- `declare variant(F) match(...)` before a function, also one of a namespace or a class: a direct call of the function calls `F` where the
  selector matches (`ir_omp_variant_of`, in `ir_call`), as GCC 13 chooses it: of the selectors that match, one that is a part of another is
  out, then the highest score wins, and of equal ones the last line (for an instance of a template the first). Constructs, `kind`, `arch` and
  `isa` have scores of their own (`nfcxx_omp_matches`). `construct` selectors are matched against `target`, `teams`, `parallel`, `for` and
  `simd` around the call in its function, inside of the innermost `target`; a function between `declare target` and its end is in a
  `target`, and a variant is in the constructs of its own selector. `isa` is what the function is compiled for, with its `target` attribute.
  A `kind`, `arch`, `isa`, `vendor` or `extension` that is not known matches nothing. A variant for `construct={simd(CLAUSES)}` is for the
  vector clones of a function, which are not made, so it is never called (GCC calls it only in those). In C++ `F` is the function with that name and the type of the base function; among
  several, the one that the name means where the directive stands, found by the encoded names (`ir_omp_routine`).
- A task copies the objects of classes that no clause names and that are not shared, as `firstprivate` would. In a lambda that holds
  for what it captured, by copy or by reference, unless a parallel region of the lambda is around the task (`ir_omp_implicit_firsts`).
- A loop with `reduction(inscan, ...)` that is shared out runs twice: the part of the body that adds to the variables, each iteration into an
  element of a buffer, then the running totals by one thread, then the part that reads them (`ir_omp_scan_for`).
- In C++ the parts of such a body, before and after the `scan` line, become blocks (`nfcxx_omp_part_scan`), so an object made in one is
  destroyed at its end.
- `tile` makes loops over the tiles (`ir_omp_tiles`), which a loop directive, a `taskloop` or another `tile` before it takes; `unroll partial(N)` before a loop is a
  tile of one loop, and any other `unroll` leaves the loop as it is. `stripe`, `reverse`, `interchange` and `fuse` (OpenMP 6.0) are made the same
  way (`kind` of `ir_omp_tiles`), and can stand under each other; `fuse` takes a block of loops, and only a loop directive or another of these
  can stand before it.
- `split counts(...)` and the clause `apply` (OpenMP 6.0): a loop that `apply` names and that only runs backwards has a mark in `back`, and
  `ir_omp_tile_run` turns its numbers round. Another directive for the first of the outer loops (`tile ... apply(grid: interchange)`) is the
  same as one written before the line (`under` of `ir_omp_dir`). The parts of a `split` are one loop, whose iterations are turned round in
  the parts that run backwards, so the body is there once.
- `num_threads(A, B, C, ...)`: `A` is for the region, the others are for the regions inside, one for each level. libgomp has one number for each
  task and a list only from `OMP_NUM_THREADS`, so `be/nfcxx_ompnest.c` keeps the rest of the list for each thread: the region is started with
  `__nfcxx_omp_parallel_list`. It is a member of `libnfcxxld.a` of its own. Every other `parallel` refers to `__nfcxx_omp_parallel` weakly, and calls
  it when the program has it, and `GOMP_parallel` when not. So a region in another file takes its number from the list too, but one
  in between that GCC compiled does not take one off: the regions in it get the same number again.
- `num_threads(strict: N)`: each thread compares the size of the team first; if it is another, thread 0 calls `GOMP_error` (or `GOMP_warning`)
  and the others wait for it. `taskgraph` is a `taskgroup` whose tasks are made each time, nothing is recorded. `threadset`,
  `replayable`, `transparent(omp_not_impex)` and `original(shared)` or `original(default)` in a reduction change nothing here
  (`nfcxx_omp_plainer` takes them out).
- A template's variant is named in the body of each instance, as a hidden call with the function's parameters (`nfcxx_omp_name_variants`), so
  `v<T>` is instantiated and means what it does there. An instance without a body, or with a parameter that has no name, gets its variant
  after the instantiations (`nfcxx_omp_undefined_variants`). An explicit specialization has only the variants of its own lines.
  Lines before an explicit instantiation (`template int f<1>(int);`) are for that instance only, and their names are looked up there, in
  the scope of the function (`nfcxx_omp_instance_variants`). A line with a function whose variant is not known is refused (`ir_omp_unvaried`).
- `begin declare variant`: when the selector cannot match, the tokens up to the end are left out. Else each function defined there gets a
  name of its own (`nfcxx_omp_between_lines`), and is a variant of the function with the old name and its type. An operator gets an ordinary name. Of a
  template, each instance is paired with the variant's instance of the same type after the instantiations (`nfcxx_omp_between_instances`), if the
  two templates have the same type (or, for `f<1>`, whose parameters do not tell the arguments, by the arguments); an instance without one keeps
  the base. An explicit specialization becomes a function, and is declared again with a `declare variant` for it. A class template keeps the
  names in each instance: an instance has no bodies, so its functions are known by the sequence numbers of their tokens.
  The names come from the file, the line and the selector, so that the linker, which keeps one of the inline functions of a name, does not
  take that of another file for it.
- `dispatch` adds its construct to the selectors for its own call only, not for calls in the arguments; `novariants` and `nocontext` turn the
  choice or that off; when they depend on the running program, the call is written for each value (`ir_omp_dispatch`). `adjust_args` changes
  nothing on the host.
- `[[omp::directive(D)]]` and `[[omp::sequence(...)]]` (C++, as GCC 13) are made pragmas in the lexer (`nfcxx_omp_attributes`): `get_token`
  reads a list of attributes that has one ahead, keeps the other attributes, and puts `#pragma omp D` on the token that follows. So they work
  wherever a pragma works, and `declare variant` also after the name in a declarator, where it belongs to that declaration alone
  (`nfcxx_omp_declarator`; a template keeps it for its instances).
- A line whose first word starts no directive of OpenMP is ignored with a warning, as with GCC (`nfcxx_omp_no_directive`).
- The modifiers of OpenMP 6.0 that any clause can have are taken out by the front end (`nfcxx_omp_unmodified`), before the rest reads the line:
  the name of a construct (`num_threads(parallel: 4)`, `reduction(for, + : s)`) and the argument that says if a clause counts (`nowait(0)`). One
  that only the program knows is evaluated before the construct for `nowait` (`ir_omp_nowait`) and `nogroup`, and refused for the others. In a directive
  with `teams`, `target`, `distribute` or a task and another construct, the name stays on the clauses that make copies, which is refused: the copies
  would be made at another place. `priority` and `device_type(host)` of a target, `safesync` and `memscope` change nothing here.
- The compound directives of OpenMP 6.0 (`parallel single`, `teams parallel for`, `target task`: 19.1) become one directive for each part before
  the rest reads them (`nfcxx_omp_split`), whose clauses are those of 19.2. A variable that only an inner part copies is `shared` in the outer
  one. The combinations that OpenMP had before stay one directive.
- `task_iteration`: libgomp's `taskloop` has no dependences, so the loop becomes a `taskgroup` with one `task` for each iteration
  (`nfcxx_omp_rewrite_iteration`). Its `if` makes the dependences an iterator of 1 or 0 values.
- `scan init_complete`: the initialization phase is moved to the start of the input phase, the only one that uses its variables (`nfcxx_omp_part_scan`).
- `reduction(original(private), OP : x)` on `for`, `sections` and `scope`: the threads add their copies to that of one thread, whose address
  `GOMP_single_copy_start` gives them, and then each adds that to its own `x` (`ir_omp_reduce_own`).
- `default` and `defaultmap` with a category (`scalar`, `pointer`, `aggregate`) are only about these variables. `default` on `target` is `defaultmap`.
  The arrays and class objects that `defaultmap(firstprivate)` copies are named in a clause by the front end (`nfcxx_omp_defaults`).
- `ordered(n)` of as many loops as `collapse` has, with an `ordered` block inside and no `doacross`, is `ordered`: libgomp's doacross loops have no such blocks.
- `induction(step(S), OP : x)` (OpenMP 6.0, 7.6.13) is written anew by the front end (`nfcxx_omp_rewrite_induction`): `x` is `firstprivate` and
  `lastprivate`, copies of its value and of the step are made before the loop, and the body starts with `x`'s closed form. By default that is
  computed only where a thread or task goes on with another iteration than the next one, and in between `x` is what the body makes of it; with `strict` it is computed in each. The number
  of the collapsed iteration comes from the lowering, as a `linear` variable of its own (`ir_omp_is_index`). `*` takes the power by squaring.
  `declare induction` makes functions as `declare reduction` does: C++ finds one by overload resolution, C with `_Generic`. The body has to do the
  step itself, as the specification's examples do. GCC 13 and Clang do not have the clause: the tests check it against the serial values.
- `metadirective` is replaced by the directive it chooses in the front end (`nfcxx_omp_choose`). Selectors: `device={kind, arch}`,
  `isa` (x86: what gcc's macros, such as `__AVX2__`, say), `implementation={vendor}` (`gnu`), `construct={...}` (the constructs around the statement in its function, which the front end tracks
  while it reads statements: `nfcxx_omp_guard`) and `user={condition}`. With a condition that is not constant the statement is written
  once for each directive that can be chosen, `if (C1) { S } else if (C2) { S } else { S }`, before it is parsed
  (`nfcxx_omp_rewrite_meta`; the statements between `begin metadirective` and `end metadirective` are made one first); so a label or a static variable in it is one per copy.
- `detach(e)`: libgomp writes the event at the start of the task's data, so `e` is a `firstprivate` item whose field is the first one.
- `lastprivate(conditional: x)`: `scripts/pathb-omp.rb` sets a flag after each store to the thread's copy (`(omp-track SLOT FLAG)`), and
  after an iteration the program notes its number. At the end the threads compare theirs under libgomp's lock, with a number in memory
  that they share. A write through a pointer to `x` or in a function that is called does not count (the standard leaves it undefined).
  With `scan` the two passes over the loop are merged one after the other.
- A bit-field in a clause has a variable of its own for each construct (`ir_omp_object`, `bits`), an object of the declared type whose low bits
  are the value; `ir_omp_bits_sync` reads and writes the member itself. Tasks find a reduction of it by the address of the variable that the
  group has registered, so `in_reduction` takes the same one (`held`). A task in another function than its group cannot, with GCC neither.
- libgomp 13 can hang in a later `parallel` after a `taskgroup` with `task_reduction`, or a `taskloop` with `reduction`, outside of any region, with GCC's code too.
- `default(private)` and `default(firstprivate)` both give each thread or task the value from before; for `private` it is
  no defined value anyway. The front end names the objects of classes and the arrays of variable length in a `private` or `firstprivate` clause (`nfcxx_omp_defaults`).
- The predefined allocators of `allocate` all give the memory that the variable has anyway, with the alignment asked for. With an
  allocator of the program's in the clause, or none (then it is the default one, which `omp_set_default_allocator` changes), a private copy is memory from `GOMP_alloc`, given back with `GOMP_free` at the end of the
  construct. On a task the copy is made in the task, from the one in its data.
  The directive with one makes a local variable such memory from there on (`ir_omp_allocate_var`). It is freed on each way out of the
  variable's scope, as for the attribute `cleanup` (`docs/notes/pathb-zero-cost-eh.md`), also when an exception ends the scope. An object that is made by code has the memory
  from its declaration on, before the constructor (`ir_omp_declared`), and the program stops (`abort`) when the allocator has another value at
  the directive. An exception gives its memory back too, also one of the object's own constructor.
  An array of variable length is moved (`__vla_move`, and `__vla_bytes` for its size, in `be/nfcxx_vla.c` and `lib/asan/nfcxx_vla_asan.c`).
- `error` is a message of the compiler, or of libgomp with `at(execution)`. (The default backend then still builds the program with gcc, see
  below; `--backend=pathb` stops.)
- `simd` runs the loop as it is written: it does not ask for vector code.
- An `atomic` on 1, 2, 4 or 8 bytes is a compare-exchange loop (`__atomic_*_N`); a larger scalar and
  a bit-field use libgomp's lock. Any other form that changes one object, and those of `compare`, run as they are written on a copy of the
  object in that loop (`ir_omp_atomic_any`); what does not depend on the object is computed before. `x == e` in a `compare` compares the
  bytes, so `0.0` is not `-0.0`, as with GCC.
- EDG's lowering makes `x = x` an expression without the write. `scripts/setup-pathb.sh` takes that out when `x` is `volatile`, and with OpenMP.

## What is refused

An unsupported directive or clause is `(unsupported openmp "...")` in the IR, so the unit does not compile: it is never ignored
(`scripts/pathb-omp.rb` stops at one that is not in a function). With the default backend `nfcxx` then builds the program with the gcc
backend, where the pragmas have no effect, and the message says so. `nfcc` gives the unit to gcc with `-fopenmp`.

- `lastprivate(conditional:)` on `distribute` and `taskloop`, and of something that is not a scalar; `linear` on `distribute simd` of a variable that is not the loop's;
  a reduction of a type that is not arithmetic without a `declare reduction`, one for a base of the item's class with `initializer(omp_priv = X)`
  (GCC refuses that too) or where several bases have one. Loops of a `collapse` with something else between them when a bound
  depends on it, or with `inscan`.
- `interop` (GCC 13's `omp.h` has no types for it).
- `declare variant` with `append_args`, with a variant of another type, or with a selector that is not understood (unless it cannot match on
  the host); `begin declare variant` around an explicit specialization of a member, a conversion function, a virtual function,
  a constructor or a destructor, or around a function that has no base outside of it. A call through a pointer
  or a virtual call chooses no variant.
- `metadirective` with a selector that is not known.
- The `allocate` directive with an allocator that is not predefined for a variable that is static or a reference,
  and for an object with a constructor, destructor or copy operation when something else than
  declarations of the directive's own variables is between its declaration and the directive (unless the allocator is a constant); an `align` that
  is not constant.
- In C, a directive that has a statement (`parallel`, `single`, ...) before a declaration, which is no statement there; GCC refuses it too. In
  C++ it is one, and is put in a block of its own (`nfcxx_omp_declaration_block`).
- `reduction(inscan, ...)` on `distribute`, with `ordered`, and with an array section, and `linear` of a class iterator: GCC refuses them too.
- `tile` and the like under a loop with `ordered(n)` or `inscan`, or of more loops than the one under it makes; `looprange` that
  leaves loops out when another directive takes the fused loop, and `split` when another directive would take its loops. In `apply`, a directive
  that is more than `reverse`, `nothing` or a `tile` or `unroll` of one loop for another loop than the first of the outer ones.
- `transparent` with another value than `omp_not_impex`, `reduction(original(private), ...)` on `loop` or with `nowait`, `dyn_groupprivate`,
  `flatten` and `workdistribute`.
- `task_iteration` in a `taskloop` with `simd`, `lastprivate`, `num_tasks`, a `grainsize` other than 1, or over a range.
- `induction` of an array section or element or of an array of objects that are more than their bytes, on `loop`, with `inscan`, and with
  another directive between it and its loop; in C, a `declare induction` in a block.
- A bit-field in `reduction(inscan, ...)`, and with a reduction of the program's own. GCC refuses these too.
- `declare variant` before the explicit instantiation of a class; GCC refuses it too.
- `threadprivate` after the definition of an object whose constant initial value holds its own address (`std::string`); GCC refuses it too.

## What is left

Parts of OpenMP 5.2 and 6.0 that are refused now and that a host could have. The approaches are ideas, not tried.

- `transparent` tasks (6.0, 17.9.6) with another value than `omp_not_impex`: the tasks of one take part in the dependences of the tasks around
  it. libgomp matches dependences only between the tasks of one parent, so this needs a table of its own, or a parent that waits.
- `reduction(original(private), ...)` with `nowait` (the threads would have to meet after the loop anyway) and on `loop`.
- Several `init` clauses on one `depobj`: one `depobj` directive for each.
- `groupprivate` (6.0, 7.13), and `dyn_groupprivate`: a copy for each contention group. On the host that is a team of `teams`, or the program.
- `begin declare variant` around conversion functions, virtual functions, constructors and destructors, and explicit specializations of members.
- `induction` of array sections and elements, of arrays of objects that are more than their bytes, on `loop`, and in C a `declare induction` in
  a block.
- `task_iteration` with `num_tasks`, a `grainsize` other than 1, `lastprivate`, `simd`, or over a range. A task of several iterations would need
  the dependences of all of them.
- The names of constructs on the clauses that make copies, in a combined directive that stays one here (`target teams distribute private(teams: x)`):
  `nfcxx_omp_split` could take these apart too.
- `interop`: GCC 13's `omp.h` has no types for it. `flatten` and `workdistribute`.
- `num_threads` with a list: a region between that GCC compiled does not take a number off (see above).

Not OpenMP, but found on the way: `tests/rb-compile-path/run.sh pathb-ldrt` fails in all 15 cases. Its sandbox has no `scripts/state-dir.rb`, and its
`oracle.sh` does not have what `scripts/pathb-ldrt.rb` does for `-static` (`static/libgcc_s.a`).

## GCC's own tests

The programs of GCC 13.3's `libgomp/testsuite` (`libgomp.c`, `libgomp.c++`, `libgomp.c-c++-common`, the last in both languages: 1064 runs)
are a good check. They are GPL, so they are not here. In December 2026: 986 give the same exit status and output as with GCC, 2 are refused
(`udr-6.C` and its copy, on purpose), 61 do not build or run with GCC itself here, and 8 print something that changes from run to run.
Seven stop in Path B's bounds check, rightly: `doacross-1.c` to `-7.c` read past the end of an inner array (`b[i - 3][j + 2][k - 2]` with `j` 6 of
8). With that condition corrected they pass. No other one fails when it runs.

Its compile-only tests (`gcc.dg/gomp`, `g++.dg/gomp`, `c-c++-common/gomp`) are 919 runs here, without those that check for an error. In December
2026: 905 compile, and the other 14 do not compile with GCC itself here. The functions that the objects call are the same as in GCC's, but for
what inlining and vector clones change.

## Tests

`tests/pathb-omp/run.sh`: programs compared with GCC's output at `-O0` and `-O2`, with `nfcc`, `-flto`, `-fsanitize=address` and
`-fno-exceptions`, and the refusals of `refused.txt`.
