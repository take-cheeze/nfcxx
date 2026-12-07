- nfcasbind (`lib/asbind`): `std::optional<T>` of a value type (a primitive, an enum, `std::string`, a bound value class,
  a script template's instance) as the script value type `optional<T>`, an explicit specialization of the script template
  `optional<class T>` registered once per engine for each `std::optional<T>` a bound declaration uses: `has_value()`,
  `value()` (a script exception, which the script can catch, when empty), `value_or()`, `reset()`, `opAssign` and
  construction from `T` (a `T` converts implicitly) and from `optional<T>`, `opEquals` when `T` has `==`. Parameters by value,
  `const &` and `&` (`optional<T> &inout`, with `asEP_ALLOW_UNSAFE_REFERENCES`), results by value and by reference, data
  members as properties at their offsets (the host sees the script's writes), namespace variables, `std::function`
  callbacks, arrays of optionals, natively (by value always in memory, whatever `T`) and through the generic calling
  convention. A script template instance's static member functions are now global functions in the namespace of its alias
  (`IntBox::make(5)`), and a value class holding a union (`std::optional<int>`) gets `asOBJ_APP_CLASS_ALLINTS` /
  `_ALLFLOATS` from the union's members (`tests/angelscript/optionals.cpp`).
