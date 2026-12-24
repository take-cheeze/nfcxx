- The Rust borrow check checks a program's impl of a library trait for a library type (`impl From<Local> for Vec<i32>`): it was taken for
  the library's own, and its body was skipped.
