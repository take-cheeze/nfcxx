- mrbbc: refine reopened-class tracking (`g_reopened_after_call`) to ignore classes whose bodies are separated only by
  pure declarations, and add `native_owners_core_free` so `--native-owners` allows `core_first_send` / `exact_core_send`
  when no native owner can answer on core classes. On the Wio RPG2k world, `mrbbc_find_and_call_nb4` drops from 2,921 to
  2,815 (-106 sites), `mrbbc_send0` rises from 1,290 to 1,351 (+61), and `direct_static_sends` rises from 10,763 to
  10,775 (+12).
