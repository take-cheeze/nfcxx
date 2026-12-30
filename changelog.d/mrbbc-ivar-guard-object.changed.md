- mrbbc: `IVAR_DIRECT`'s guard gives the object a body's instance variable sites read: self's, or where the guard fails the
  runtime's poison object (`mrbbc_rt_iv_poison`: frozen, every slot unset), so each site goes to the runtime's call with no
  test of the guard's flag. A variable a Float operator reads sets registers of the function and not the runtime's two
  globals; a write of a register that may hold a double stores an Integer in the slot; `FAST_ENTRY`'s budget stores nothing
  where fast code returns; and `mrbbc_find_ic_self` answers a kept hit of a run-time accessor, an alias or a
  `define_method` body itself. optcarrot's frame is 44.1 million instructions with the default backend where it was 48.5
  million (42.3 million from 46.4 million with the C backend). `docs/notes/mrbbc-pathb.md` ("pathb-cg against the C backend
  on optcarrot"), `tests/mrbbc/lower/ivar_guard_object.rb`, `tests/mrbbc/lower/send_kept_hit.rb`.
