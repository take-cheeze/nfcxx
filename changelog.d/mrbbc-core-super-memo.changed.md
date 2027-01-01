mrbbc runtime: a `super` that ends at a core class's builtin (`super(key)` in the `[]` of a program's subclass of Hash) is
kept by class, owner, name and argument count for one method epoch (CORE_SUPER_MEMO), and `hash.delete(key) { }` and
`Set#delete` keep the Hash's index as `delete(key)` does. In the pinned Discourse world the first was a third of a
HashWithIndifferentAccess read, and the second made every touch of an LRU cache hash all of its keys again.
