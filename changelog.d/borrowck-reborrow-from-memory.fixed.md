- The borrow checker follows reborrows through references that a struct, a tuple or an argument holds. `(parents any)` lets the
  analysis find the loans a pointer from memory holds (`docs/notes/pathb-borrowck.md`, "Reborrows with several parents"), and the
  Rust route emits it, so two `&mut w.r.x` for a field `r: &mut S` are an error (rustc E0499), as are a write or a
  `Vec` push through `w.r` while a borrow through it is live. A function's reference result keeps the argument it borrows
  from by its signature borrowed even where the pointer is into what the argument holds (`(keeps ...)`).
- A lifetime inside an argument's type no longer counts as a borrow of the argument: `fn i<'a>(w: &R<'a>) -> &'a i32`
  may return a reference that outlives `w`. A summary's conflicts on a function's own locals no longer end its inference.
