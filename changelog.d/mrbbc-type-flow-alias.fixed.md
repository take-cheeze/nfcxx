- mrbbc type flow (`ALIAS_BY_NAME`, `docs/notes/mrbbc-pathb.md`): a program with an `alias` or `alias_method` of `send`,
  `instance_variable_set`, `define_method`, `method`, `new` or another call by name, or an `alias_method` of computed
  names, has no type flow; the flow did not read calls made under the alias.
