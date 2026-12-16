- The Path B borrow checker's summary inference finds summaries for more small first-party functions, so their callers are no
  longer refused with `calls require lifetime/effect contracts` (`docs/notes/pathb-borrowck.md`, "Refusals on first-party
  code"): a getter of the storage that follows its object (`reinterpret_cast<const char *>(this + 1)`, `nfcast::String::data()`)
  and a getter that returns an element of a container a reference member refers to (`Parser::peek`, `Gen::inst()`) are owned
  results, the second keeping the member's referent borrowed; a getter that moves a pointer member by a dynamic offset
  (`strtab + off`) is a loaded result; a `return nullptr` or `return ""` not-found path no longer prevents an alias summary;
  `p2i` of an external pointer (hashing a GC object's address) is accepted; and a loop over a pointer and a length
  (`hash_bytes(const char *, size_t)`) gets the new `(span T)` argument effect, a read of the rest of the object that its
  caller checks as a whole. The new effect is parsed alike by the checker, `pathb-qbe-emit.rb` and its oracle. No diagnostic
  was weakened: every inferred summary is still verified against its body.
