- pathb-borrowck: fewer refusals on first-party C++, each with a positive and a negative test. Summary inference moves
  an `init` argument with reference members on to `write` when the first use of a member refuses (a method that reads a
  member and writes its own fields); `into` candidates leave out `[[nfcxx::external]]` fields; a transfer takes the pointers an `init`
  argument holds after a call as external memory, a load still gives them as unknown (a returned local object's
  pointers); a pointer loaded through a
  dynamic index from a local array of pointers is the union of the elements' (a table of string literals). Refusals that
  stay, with their causes, are listed in `docs/notes/pathb-borrowck.md` ("Refusals on first-party code").
