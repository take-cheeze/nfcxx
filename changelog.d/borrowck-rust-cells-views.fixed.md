- The Rust borrow check no longer misses a reference stored in a `Cell<&T>` that is a field: a method that stores it through `&self` is
  known from its signature, and a store that no signature tells of (through a closure, a struct's reference, a generic function) is refused.
- It accepts a closure or a struct that writes a `RefCell` or `Cell` through a shared reference (it reported an error), and functions
  that return references to elements in an `Option` or a `Vec` (`fn f(v: &Vec<String>) -> Option<&String>`, refused before). Closures
  over the iterators of maps, sets and a `VecDeque` are checked instead of refused.
