- Rust borrow checking checks more programs that keep references in structs, where it refused them: functions that assign
  `w.r` on some paths only, functions that swap two such structs or two of their members, `Option<&mut T>` fields (matched, set,
  cleared, returned), `mem::swap`, `mem::replace` and `mem::take`, `Option::take`, `as_ref`, `as_mut` and `unwrap`, structs of two
  references returned from a function, and an argument that may be one of several places
  (`docs/notes/pathb-borrowck.md`, "Members a callee may set, and loans that linger").
- After `w.r = &mut t`, the old referent stays borrowed while `w` is used, as in rustc. It was free too early.
