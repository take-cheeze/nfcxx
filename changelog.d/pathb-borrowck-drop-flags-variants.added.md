- The Path B borrow checker follows `bool` drop flags and has drop obligations inside enum variants
  (`docs/notes/pathb-borrowck.md`, "Drop flags" and "Enum variants"). A cleanup under a test of a flag that is only
  stored constants, `(if %R (then (drop-state ID)))`, must find the value live wherever the flag is set and gone
  wherever it is not; the Rust route emits it for mrustc's `DROP x IF dfN`, whose flags were trusted before.
  `(drop-obligation ID T PLACE (variant "E" K))` is an obligation inside variant K of an enum, which may share bytes with
  those of other variants; `drop-vacant` and `drop-maybe` say which hold a value. The Rust route gives enums (the
  program's without an `impl Drop`, `Option`, `Result`) these obligations and an opaque layout record, so a program that
  drops an enum with a droppable payload, or passes or returns one, is checked where it was refused: a reference into
  the payload that outlives the enum is E0597, and one live when the enum is moved into a call is E0505.
