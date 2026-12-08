- nfcasbind (`lib/asbind`): smart pointers to counted reference types as plain script handles `T@`. `std::shared_ptr<T>`,
  the new intrusive `nfcasbind::ref_ptr<T>` and (as a result, the script taking over its reference) `std::unique_ptr<T>`
  share the object's own count with the script's handles, so the host and the script may each keep the object as long as
  they like. A `shared_ptr` made of a script handle holds one reference through `nfcasbind::counted_deleter`; one given to
  the script must be count-backed (`nfcasbind::count_backed`: made of a handle, by `nfcasbind::share` or
  `nfcasbind::make_shared`), and one that is not (`std::make_shared`) is refused with a script exception rather than
  deleting an object the script still holds. Parameters, results, data members (property accessors), factories and
  constructors, `std::function` callbacks both ways, `std::vector`s of them as `array<T@>`, native and generic calls; the
  garbage collector follows `ref_ptr` fields (`tests/angelscript/smartptrs.cpp`).
