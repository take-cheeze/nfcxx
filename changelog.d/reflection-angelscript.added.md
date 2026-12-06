- `nfcxx -freflection` turns on EDG's C++26 static reflection (P2996, P3394 annotations; GCC 16's spelling) on every
  route of the driver, Path B and gcc; `-fno-reflection` turns it off and `__cpp_impl_reflection` follows it. Path B now
  builds functions that keep a `std::meta::info` at run time (a null pointer, as EDG's lowering makes it) instead of
  refusing them. `tests/reflection/run.sh`, `tests/cases/reflection_members.cpp`.
- `lib/asbind/nfcasbind.hpp` registers a namespace's enums, value classes (properties, overloads, operators,
  constructors, static members) and free functions with AngelScript by reflection alone, the native-call class flags
  included; `scripts/setup-angelscript.sh` builds AngelScript 2.38.0 with g++ and `tests/angelscript/run.sh` runs a script
  against the bindings on both backends. `docs/notes/reflection.md` lists what is mapped and the EDG gaps met.
