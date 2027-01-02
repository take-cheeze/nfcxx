# Project Guidelines

## Closed world (mrbbc and bc2cpp)

The Ruby lowered by `tools/mrbbc` (and bc2cpp) is compiled as a closed world: the program and the gems it
uses are all known at build time. The lowering relies on that to bind sends to one method, to use static
constant slots, to lay out instance variables and to drop unused gems. Any change to the lowering must keep
that assumption sound.

- Dynamic features break it: `method_missing`, `send` with a computed name, `const_get`, `const_set`,
  `remove_const`, `autoload`, `eval`, `define_method`, `alias`, ivar reflection (`instance_variable_get`
  and friends) and `rescue` modifiers. Each one must be refused, guarded by a receiver test, or left to the
  dynamic path, never silently assumed away.
  `const_get` only reads and does not turn closed constants off; `const_set` and `remove_const` of a literal name
  turn them off for that name alone (CONST_NARROW in `docs/notes/mrbbc-pathb.md`).
- The switches that turn the static paths off are `--no-direct-static-sends`, `--no-recv-guards`,
  `--no-const-rom`, `--no-def-rom`, `--no-inline-calls`, `--no-isa-inline`, `--no-core-consts`, `--no-core-first`, `--no-case-guard`, `--no-top-direct`, `--no-fast-entry`, `--no-const-final`, `--no-um-plain`, `--no-send-guard`, `--no-attr-site`, `--no-const-narrow`, `--no-flow-core-results` (`--check-core-results` is a test build's assertion of its lines), `--no-struct-flow`, `--no-iter-range-step`, `--no-unpack-kinds`, `--no-attr-clear`, `--no-fe-last-write`, `--no-flonum` (with a runtime built `-DMRBBC_FLONUM=0`) and the static-const flags. `--allow-core-redef` turns off the refusal of a redefined core
  method. Module mode (`--module`)
  turns the closed-world-only rules (CALL_FACTS and the others that depend on the whole program) off.
- A program that defines a core class's method again in the class's reopened body is refused (CORE_REDEF in
  `docs/notes/mrbbc-pathb.md`); `--allow-core-redef` (`BC2CPP_MRBBC_ALLOW_CORE_REDEF=1`) and module mode lower it. A rule
  that reads a core method therefore still needs its own-method test: it must hold with the switch, in a module, and for
  the forms the refusal does not see.
- What the build refuses (core redefinition, `Ractor` and `ThreadRactor` blocks, calls and code shapes the lowering does
  not take) is listed in "What the build refuses" in `docs/notes/mrbbc-pathb.md`. Keep that section true when a refusal is
  added, removed or reworded.
- The kinds of what builtins give (`tests/mrbbc/runtime/mrbbc_core_results.inc`, CORE_RESULTS) are promises about the C
  runtime: read the code before adding a line, and run the suite with `MRBBC_LOWER_FLAGS=--check-core-results
  RT_CFLAGS=-DMRBBC_CHECK_RESULTS`, which asserts them.
- A new static rule needs a test that checks both the static path and a program that breaks the assumption
  (see `tests/mrbbc/lower/typed/` and `tests/mrbbc/lower/ivar_static.rb`).
- The design notes are `docs/notes/mrbbc-pathb.md` and `docs/notes/mrbbc-unported-bc2cpp-rules.md`.


## Locked theorem statements (lean/Spec)

`lean/Spec/statements.txt` holds the statements of the theorems the proved code is trusted for, as Lean prints them,
with the axioms under each proof; `tests/lean/statements/run.sh` fails when one differs (`lean/Spec/README.md`).

- A proof may change freely. A statement may not change to make a proof go through: no added hypothesis, no weaker
  conclusion, no `axiom`, no `sorry`. When a statement cannot be proved as it stands, say so, with a counterexample
  if there is one, and ask.
- `tests/lean/statements/run.sh --update` rewrites the file. Run it only for a change of statement that was asked
  for or agreed to, and name each changed statement in the commit message.
- A new theorem that code is trusted for is added to `lean/Spec/theorems.txt` with its statement.
