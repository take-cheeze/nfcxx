- mrustc's monomir dump carries what a borrow checker needs and the monomorphised MIR had lost, with
  `MRUSTC_MMIR_BORROW_FACTS=1` (`scripts/mrustc-borrow-facts.patch`; `docs/notes/mrustc-borrowck.md`, "What the dump
  carries"): a function's signature with its lifetimes and lifetime bounds (`SIG`), whether each type is Copy
  (`COPY;`), and which `&mut` is an autoref or the implicit reborrow of a call argument (`TWOPHASE`). `scripts/mrustc-borrowck.rb` uses them: a result borrows from
  every argument that shares its lifetime, also one the body does not return (`(result-sources ...)`; a body that returns
  a borrow of another argument is `lifetime-signature`), the use of a standard library type that is not Copy is a move
  (a `Range` moved while borrowed is E0505), and two-phase borrows are the marked autorefs in any function, where the
  translator matched source text and gave up on functions with branches. Without the variable the dump is unchanged.
