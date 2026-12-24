- The Rust borrow check (`scripts/mrustc-borrowck.rb`) follows the lifetimes of a call's signature into structs: what `&'a` members hold stays
  borrowed for a result of lifetime `'a`, and an argument the signature lets a function store stays borrowed while the struct is used. It also
  checks references two levels of structs away, writes through a stored `&mut` while its struct is borrowed, locals that end
  while a struct may refer to them, missing and doubled drops of enum payloads, drop flags copied from others, and enums with
  their own `impl Drop`.
