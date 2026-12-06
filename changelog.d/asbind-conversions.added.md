- `lib/asbind/nfcasbind.hpp` converts `const char *` and `std::string_view` to and from the script's `string` and
  `std::vector<T>` to and from the array add-on's `array<T>` (in, written back through a non-`const` reference, and
  returned) through generated wrappers, and binds postfix `++`/`--` (`opPostInc`, `opPostDec`), conversion operators
  (`opImplConv`, `opConv`), `opCmp` from `<` alone, and public classes declared in classes (`Inventory::Slot`); classes of
  the standard library are no longer registered by name. `scripts/setup-angelscript.sh` builds the `scriptarray` add-on;
  `tests/angelscript/extras.cpp` runs a script against all of it on both backends.
