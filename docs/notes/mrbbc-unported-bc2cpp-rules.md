# mrbbc: bc2cpp rules not yet in the lowerer

Status of the bc2cpp proof rules that `tools/mrbbc/mrb_lower.cpp` does not yet apply. `mrb_lower.cpp` has no
`--call-facts` option, and none of the rules below is named there, except where the status column says otherwise.

| Rule | bc2cpp file | What it proves or emits | mrbbc status | Next step |
|------|-------------|-------------------------|--------------|-----------|
| Direct calls at proven sends | not a separate file; the proof is in `mrb_lower.cpp` (`typed_direct_prepare`) | a send whose target is proven emits a direct call, not a dispatch | ported in nfcxx #2552 (merged, `eb107ebeb`) under `--typed-direct-natives` | none |
| Direct self call | not a separate file (`direct_static_target` in `mrb_lower.cpp`) | a self call of a name binds to the one method that name is in the program | ported, on by default (closed world; `--no-direct-static-sends` turns it off) | none |
| CALL_FACTS | `bc2cpp/tools/bc2cpp/codegen_call_facts.rb` | after `x.m1` returns, `x` is an instance of a class answering `m1`; narrows the guard chain of a later `x.m2` | not ported | port the narrowing behind `--call-facts`, gated on flash size (in progress) |
| EXACT_CORE_ARMS | `bc2cpp/tools/bc2cpp/codegen_exact_core_arms.rb` | an extra proof that core-method arms are exact (`BC2CPP_EXACT_CORE_ARMS=0` turns it off) | not ported | measure first; no change planned until a gate shows a gain |
| CALL_INLINE | `bc2cpp/tools/bc2cpp/codegen_call_inline.rb` | inlines calls whose target is known | not ported | probably flash-positive; needs the flash gate before porting |
| CLASS_POOLS, class_layout | `bc2cpp/tools/bc2cpp/codegen_class_pools.rb`, `class_layout.rb` | carries exact-class bits (`Klass.new`, ARR/HSH/STR/RNG, NIL) for ivars and arguments across methods | partial: mrbbc has per-operand type facts (TyK) only, no cross-method pools | port the pools, or leave them out if the type facts cover the sends |
| ARG_SHAPES | `bc2cpp/tools/bc2cpp/codegen_arg_shapes.rb` | direct calls for argument shapes (block, splat) with a resolved target | ported for self calls (`arg_shape_target`), on by default: a literal block, or a `&blk` / rest target | explicit receivers need a class guard, which `--no-ic` lacks; splats need length facts |
| FREEZE_FOLD | `bc2cpp/tools/bc2cpp/codegen_freeze_fold.rb` | `nil?`, `is_a?`, `kind_of?`, `instance_of?`, `frozen?` folded to a bool when the class set decides it | partial: the bc2cpp side is off by default (`BC2CPP_FREEZE_FOLD=1` turns it on) | none in mrbbc until the bc2cpp rule is on by default |

Paths are relative to the nfcxx root. The `bc2cpp/` tree is the bc2cpp source of truth; `tools/mrbbc/mrb_lower.cpp`
must not copy a rule without a comment naming its bc2cpp file.
