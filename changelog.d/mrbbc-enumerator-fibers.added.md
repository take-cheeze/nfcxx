mrbbc: the Enumerator that `to_enum` / `enum_for` makes (the runtime's own object, `enumobj_*` in `mrbrt.c`) no longer runs its
producer to completion for everything but `each`:
- `next`, `peek` and `rewind` run the producer in a Fiber, one value at a time (the producer's side effects interleave with the
  consumer's), with `StopIteration` at the end (and on every `next` after it); an endless producer works.
- `first`, `first(n)`, `take(n)`, `take_while`, `find` / `detect`, `include?`, `any?` and `all?` with a block stop the producer
  as soon as they have their answer, by a break out of it, so its `ensure` clauses run as CRuby's do.
- `each_with_index`, `with_index(offset)`, `with_object`, `each_slice(n)` and `each_cons(n)` stream the producer into the block, and
  without a block they are another Enumerator; `each` without a block is the Enumerator itself, `entries` is `to_a`.
- `lazy` of such an Enumerator is an `Enumerator::Lazy` over the producer (it runs only as far as `map` / `select` / `reject` /
  `filter_map` / `take` / `take_while` / `each_slice` / `each_with_index` / `with_index` / `first` / `force` need); a Lazy gets
  `each_with_index` and `with_index(offset)` stages.
- `to_enum` / `enum_for` of a builtin method: `[1, 2, 3].to_enum(:each_slice, 2)`, `:each_cons`, `:each_with_index`, `:each_char`,
  `:each_byte`, `:each_line`, `:reverse_each`, `:each_index`, `:each_key`, `:each_value`, `:each_pair`, `3.to_enum(:times)`.
Not covered: `to_enum(:m) { size }` (a size block), `StopIteration#result`, and `next` of an Array's blockless `each_slice(n)`
(the Array stands for its Enumerator there).
