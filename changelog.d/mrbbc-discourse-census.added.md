- `tests/bc2cpp/mrbbc_discourse_census.rb` lowers every `lib/**/*.rb` of the pinned Discourse one file at a time with
  `mrbbc_lower --report-all` (a shallow fetch of `worlds/discourse/PIN` into `build/discourse-census`, or
  `DISCOURSE_CHECKOUT`; it skips without one unless `--require-checkout`) and groups the refusals by reason, the method
  refusals by the method's name: mruby core, CRuby core, another Discourse file, or external (Rails and the gems).
  `--max-refusals N` and `--max-own N` fail above N. At the pin: 16001 refusals in 5390 of 15644 functions, 1807 of them
  mrbbc's own (forms and mruby core methods); 15558 and 1403 with the lowerings below.
- mrbbc lowers `dig`, `Array#at`, `Hash#except`, `slice` and `values_at` (of a splat too), `!~`, `has_key?` and `member?`,
  `flatten!`, `compact!`, `intersect?`, `one?` and `all?` without a block, `to_hash`, `String#lines`, `ceil`,
  `Kernel#Array`, `Kernel#sleep`, `detect`, `find_all` and `transform_keys` with a block, and `partition`, `sort_by!`,
  `max_by`, `min_by` and `each_pair` with a block. `recv.call(*args)` no longer reads fifteen argument registers (it was
  reported as a malformed function).
