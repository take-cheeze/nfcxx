- mrbbc: a class that later files reopen binds its self calls direct to a method that its opening body defines, also when
  that body ran something before the def (a constant's value); nfld's linker class gets 628 more direct sends, and its
  `put32`/`put64` calls become stores in place (REOPEN_FIRST_BODY).
