`chain_method_on`, `subclass_uniform_method_on`, and `self_uniform_method_on` now use per-method first-body reopen
safety (`reopen_blocks_method`) when `allow_reopen` is true, instead of rejecting every method on any class in
`g_reopened_after_call`. For non-core classes whose bodies are not in a loop, branch, or constant chain, a method
defined unconditionally in the class's first body before any executable send (or inherited through a reopened class
whose later bodies perform no `include`/`prepend`/`extend`/`alias_method`/`remove_method`/`undef_method`) may bind
directly. Methods defined in later bodies, reopened core classes, and classes with later mixins remain gated.
