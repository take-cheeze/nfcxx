- Borrow checker for Rust (`scripts/mrustc-borrowck.rb`): enums with references in several variants and recursive types.
  An enum such as `Either<'a>` or `Cow` now has a place for each variant's references, so it can be returned, stored in a `Vec` and
  passed to library calls. Types that own values of their own kind (`struct Node { next: Option<Box<Node>> }`, a recursive enum, a tree
  with a `Vec` of children) are checked with one summary place for all the nodes (`scripts/monomir-recursive.rb`). A conflict
  between two parts of one such value is refused, not reported as an error.
