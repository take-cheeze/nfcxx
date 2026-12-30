`recv_direct_prepare` now binds flow-proven explicit-receiver sends inside blocks owned by a method body (`sh.frame_owner`
in `sh.method_ids`), passes `allow_native_free = !sh.native_owners.empty()` to `chain_method_on` for exact instances (still
gated by `guard_native_free`), and passes `allow_reopen = (c.kind != Kind::Main)` (`g_reopened_after_call`) to
`chain_method_on` and `recv_direct_target` (matching `direct_target_under`). On the Wio RPG2k world, this lowers
`mrbbc_find_and_call_guard` call sites from 6406 to 6387 and `mrbbc_find_and_call_nb4` from 2388 to 2384.
