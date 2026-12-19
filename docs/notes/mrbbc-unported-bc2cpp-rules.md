# mrbbc: bc2cpp rules not yet in the lowerer

Status of the bc2cpp proof rules that `tools/mrbbc/mrb_lower.cpp` does not yet apply. `mrb_lower.cpp` has no
`--call-facts` option, and none of the rules below is named there, except where the status column says otherwise.

| Rule | bc2cpp file | What it proves or emits | mrbbc status | Next step |
|------|-------------|-------------------------|--------------|-----------|
| Direct calls at proven sends | not a separate file; the proof is in `mrb_lower.cpp` (`typed_direct_prepare`) | a send whose target is proven emits a direct call, not a dispatch | ported in nfcxx #2552 (merged, `eb107ebeb`), on whenever `--typed-natives` is given | none |
| Direct self call | not a separate file (`direct_static_target` in `mrb_lower.cpp`) | a self call of a name binds to the one method that name is in the program | ported, on by default (closed world; `--no-direct-static-sends` turns it off) | none |
| CALL_FACTS | `bc2cpp/tools/bc2cpp/codegen_call_facts.rb` | after `x.m1` returns, `x` is an instance of a class answering `m1`; narrows the guard chain of a later `x.m2` | ported (`call_facts_prepare`, `call_facts_send_prepare` in `mrb_lower.cpp`; on in closed world, off in `--module`) | none |
| MONO_GUARD, POLY_SMALL_N, guarded IVAR_ACCESSOR | `bc2cpp/tools/bc2cpp/codegen_send.rb`, `codegen_ivar_poly.rb` | a class test before the direct call when the receiver is unproven | ported as RECV_GUARD (`recv_guard_arms`; up to 4 classes a name; names a native or core singleton may answer are left to the lookup) | native names (needs each native's owner) |
| MODULE_FUNCTION_SELF, CLOSED_WORLD_CONSTANT_OBJECT | `bc2cpp/tools/bc2cpp/codegen_send.rb`, `codegen_constant_object.rb` | `Const.m` resolved through the singleton ancestors | ported as MODULE_SINGLETON (`singleton_target`) for `def self.name` | none |
| NATIVE_WRAPPER, NATIVE_DIRECT | `bc2cpp/tools/bc2cpp/codegen_send.rb`, `codegen_native_direct.rb` | a class test and a direct call of a gem's native | not ported (`--typed-natives` covers proven receivers only) | owner-resolved native table and split natives |
| EXACT_CORE_ARMS | `bc2cpp/tools/bc2cpp/codegen_exact_core_arms.rb` | an extra proof that core-method arms are exact (`BC2CPP_EXACT_CORE_ARMS=0` turns it off) | ported (`exact_core_prepare`, `ty_exact_core` in `mrb_lower.cpp`) | none |
| CALL_INLINE | `bc2cpp/tools/bc2cpp/codegen_call_inline.rb` | inlines calls whose target is known | ported as CALL_INLINE (`mrb_lower.cpp`, `--no-inline-calls` turns it off); small straight-line callees at direct-bound sites are lowered into the caller's frame with the callee's registers mapped, instead of being called. Measured on optcarrot: 3 call sites (`CPU#run` fetch, two in `PPU#main_loop`), checksum 59662 unchanged, fps parity on a loaded host; 267 sites in bc2cpp's world, where it measured -1.0% callgrind instructions. Suite tests of the direct-binding proof run with `--no-inline-calls` | none |
| CLASS_POOLS, class_layout | `bc2cpp/tools/bc2cpp/codegen_class_pools.rb`, `class_layout.rb` | carries exact-class bits (`Klass.new`, ARR/HSH/STR/RNG, NIL) for ivars and arguments across methods | ported (`type_class_prepare` / cross-method class and value pools in `mrb_lower.cpp`, migrated in `a7a5f0cde`) | none |
| ARG_SHAPES | `bc2cpp/tools/bc2cpp/codegen_arg_shapes.rb` | direct calls for argument shapes (block, splat) with a resolved target | ported (`mrb_lower.cpp` ARG_SHAPES) | none |
| FREEZE_FOLD | `bc2cpp/tools/bc2cpp/codegen_freeze_fold.rb` | `nil?`, `is_a?`, `kind_of?`, `instance_of?`, `frozen?` folded to a bool when the class set decides it | ported in part: on by default on both sides (`BC2CPP_FREEZE_FOLD=0` turns bc2cpp's off); mrbbc folds the facts' proven receivers and classes (`freeze_fold_answer`) | none: the mrbbc side folds only what the class chains of the gate decide |

Paths are relative to the nfcxx root. The `bc2cpp/` tree is the bc2cpp source of truth; `tools/mrbbc/mrb_lower.cpp`
must not copy a rule without a comment naming its bc2cpp file.
