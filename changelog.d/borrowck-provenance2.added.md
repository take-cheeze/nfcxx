- Path B borrow checker: fewer refusals about the provenance of a pointer (`memory call arguments require known local provenance`,
  `return with unknown pointer provenance`, `into effects require one known local place`, `memory call argument does not have a
  pointer ABI class`, `projection requires known local pointer provenance`), most of them from the libstdc++ instances behind
  `std::vector::push_back`, `std::string`, `std::copy`, `std::shared_ptr` and `std::sort`. The pointers a by-value parameter holds
  (an iterator's, a view's) are external memory in a function checked on its own, and the loan of an address-only region in a
  summary body, so a getter or copy of one gets a `(loaded K OFF)` / `(into J OFF (loaded K OFF))` summary and its caller
  keeps the pointer's real provenance (a result used after the local it points to ended is `use-after-scope`);
  `memcpy`/`memmove`/`memset` return their first argument; a pointer loaded from external memory is external; an `into`
  effect into external memory is accepted when it stores external pointers and refused when one may name a local.
  Accepted and must-reject fixtures: `tests/pathb-borrow/provenance2/`.
