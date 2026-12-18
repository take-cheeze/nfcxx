- nfcuop `CModule::compile` keeps compiled programs in an on-disk cache keyed on the C, the compiler command and its version
  (`NFCUOP_CACHE`, `0` turns it off), so the same program is not compiled again by another call or process; `NFCUOP_CFLAGS`
  replaces the `-O2` of the C compile (`docs/notes/uop.md`).
