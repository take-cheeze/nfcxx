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
- The switches that turn the static paths off are `--no-direct-static-sends`, `--no-recv-guards`,
  `--no-const-rom`, `--no-def-rom`, `--no-inline-calls` and the static-const flags. Module mode (`--module`)
  turns the closed-world-only rules (CALL_FACTS and the others that depend on the whole program) off.
- A new static rule needs a test that checks both the static path and a program that breaks the assumption
  (see `tests/mrbbc/lower/typed/` and `tests/mrbbc/lower/ivar_static.rb`).
- The design notes are `docs/notes/mrbbc-pathb.md` and `docs/notes/mrbbc-unported-bc2cpp-rules.md`.

## Pull Requests and changelog

- Record each change as a fragment in `changelog.d/<slug>.<category>.md`, not in `CHANGELOG.md`.
- One logical change per branch or PR. Work on a `claude/<short-topic>-<suffix>` branch, and never push to
  a branch you were not asked to use.
