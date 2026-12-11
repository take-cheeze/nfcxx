- mrbbc: a method's registers after self and its arguments start as nil again when the entry is inlined (ENTER_INLINE).
  It stored the zero word, which is false since false became CRuby's 0. A local that no path assigned read as false:
  `ary_arg_index`, and Discourse's `GithubBody#compute_body`.
