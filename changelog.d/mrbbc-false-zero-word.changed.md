mrbbc: in the word layouts (values 8 and 4), false, nil and true are now CRuby's words: 0, 4 and 0x14. They were nil 0,
false 4 and true 12.

- A zero-filled value is false, as a CRuby `VALUE` is.
- The runtime's globals that start as nil are initialized explicitly (`MRBBC_NIL_INIT`).
- The lowerer's nil block argument of `mrbbc_find_and_call_nb` now stores nil's word. It stored the zero word, which is
  now false.
- `object_id` of nil, false and true in layout 16 matches the word layouts.
