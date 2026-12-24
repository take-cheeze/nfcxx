- The Rust borrow check no longer accepts a block whose value borrows a local of the block (`let p = { let t = 5; &t };`), nor a write
  to what an element of a `Vec` borrows when the element is an enum or a struct part with an `impl Drop` that uses it at the Vec's drop.
