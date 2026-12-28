- **mrbbc runtime:** Guard `attr_call_kind` and the `instance_methods*`,
  `respond_to?`, and `warn`/`puts`/`print` arms of `super_lookup` and
  `mrbbc_super_builtin` with existing `BY_NAME_KEPT` flags so unused arms and
  `attr_call_kind` are dropped under `mrbbc_used.h` (`-422 B` `.text` on
  Cortex-M4: `super_lookup` `-228 B`, `mrbbc_super_builtin` `-72 B`,
  `attr_call_kind` `-88 B`).
