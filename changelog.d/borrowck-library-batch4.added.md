- Path B borrow checker: contracts for the libstdc++ internals the broad census named most often (`docs/notes/pathb-borrowck.md`,
  "Library contracts, fourth batch"). `std::function`'s storage (`_Any_data::_M_access`, `_Base_manager::_M_get_pointer`,
  `~_Function_base`), `std::destroy_at`, `std::_Destroy` and `allocator_traits::construct`, `std::vector`'s storage and relocation
  (`_Vector_base`, `_S_relocate`, `__relocate_a`), raw node storage (`__aligned_membuf`, `_Rb_tree_node::_M_valptr`,
  `_Rb_tree::_S_key`), `std::optional`'s flag and payload, `std::shared_ptr` and its control block, the sized atomic builtins
  and `<ext/atomicity.h>` helpers, and the stream sub-objects (`locale`, `ios_base`, `basic_ios`, `basic_streambuf`) with
  `std::stringstream`. On 43 first-party files the refused functions drop from 3016 to 2006, with no new error,
  exit 2 or crash; each contract has an accepted test and a must-reject mutation in `tests/pathb-borrow/library4/`.
  `system-effects` templates gain the `heap` (external or exclusively owned memory, never a local), `ccopy` and `cmove` modes
  and `addr` of any pointee; a returned `(from-arg K 0 KIND)` alias over an `(addr void)` source (an opaque object) needs
  no layout of the result's pointee (the checker, the QBE emitter and its oracle alike).
