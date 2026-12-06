- EDG (`3rd/edg`, branch `nfcxx/reflection-fixes`): `template for` iterates over a constant range (a `constexpr` array or
  `std::array`, `std::define_static_array(...)`), not only a brace list; `^^name` of a name found through a
  using-directive or using-declaration reflects the entity; `^^T` of a type argument written `typename[:r:]` is a valid
  reflection of the type; `has_parent`/`parent_of` work for namespaces; a consteval call that is the argument of another
  consteval call no longer makes a lambda an immediate function
  (`tests/cases/reflection_expansion_and_lookup.cpp`, docs/notes/reflection.md).
