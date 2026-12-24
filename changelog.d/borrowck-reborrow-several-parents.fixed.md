- The borrow checker follows reborrows through a reference that is assigned more than once
  (`docs/notes/pathb-borrowck.md`, "Reborrows with several parents"). `(reborrow T "ID" KIND (parents "A" "B") ADDR)` lists
  the loans the pointer may hold and makes a child of the ones it holds there. The Rust route emits it for a reference local
  assigned on several paths, a reference parameter that is assigned, and a call's result, so two `&mut r.x` through one are
  now an error (rustc E0499). The loans one pointer may hold no longer conflict with each other: `*r = 1` after
  `r = if c { &mut s.x } else { &mut s.x }` was reported as a conflict.
