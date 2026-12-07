- nfcasbind (`lib/asbind`): smart pointers to counted reference types in more places. A user's intrusive pointer class
  template annotated `[[=nfcasbind::intrusive_ptr]]` (`P()` null, `P(T *)` counting, `get()`, copies counting through the
  object's own count, an optional adopting `P(T *, nfcasbind::adopt_t)`) is mapped as `nfcasbind::ref_ptr` is, its fields
  followed by the garbage collector. A `std::optional` of a `shared_ptr`, `ref_ptr` or intrusive pointer is the same nullable
  handle `T@` (`nullopt` and an empty pointer both `null`). Namespace variables of these types are global property accessors
  (`@current = Node("c")`), and script interface methods take and return them. Script template instances may have handle and
  `const` subtypes (`Stack<Node@>` of `Stack<Node *>` or `Stack<nfcasbind::ref_ptr<Node>>`, `Fixed<const int>`)
  (`tests/angelscript/smartptrs2.cpp`).
