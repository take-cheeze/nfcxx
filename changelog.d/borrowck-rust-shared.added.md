- The Rust borrow check (`scripts/mrustc-borrowck.rb`) covers `HashMap`, `BTreeMap`, the sets, `VecDeque` and `BinaryHeap` (also with
  references in them, their iterators and `entry`), `Rc`, `Arc` and `Weak`, `RefCell` of any value without references, `set`, `replace` and `take` of
  a `Cell<&T>`, indexing a `Box<[T]>`, and slices and iterators of arrays of references. It now also rejects a drop that uses a local
  declared later that needs no drop itself, and a `PeekMut` that outlives its heap.
