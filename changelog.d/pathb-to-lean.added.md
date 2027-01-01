- `scripts/pathb-to-lean.rb`: borrow-checked C++ and Rust functions as pure Lean definitions, from Path B IR. Returned
  references become a value and a backward function; undefined behaviour and panics are failures a theorem has to rule
  out. A Rust function the checker's IR only approximates is left out.
  It replaces `mrustc-to-lean.rb` and `cpp-to-lean.rb` ([docs/notes/pathb-lean.md](docs/notes/pathb-lean.md)).
