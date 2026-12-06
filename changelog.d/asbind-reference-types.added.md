- `lib/asbind/nfcasbind.hpp` binds reference types (`[[=nfcasbind::ref]]`: counted by `add_ref()`/`release()`, with
  factories; `[[=nfcasbind::nocount]]`: owned by the host), pointers to them as handles (`T@+`), the members of public
  bases (at their offsets, virtual calls kept) and the handle casts between a class and its base, `opCmp` from `<=>`, the
  bitwise, shift, `~` and prefix `++`/`--` operators, free operators (and their reversed `_r` forms), `get_`/`set_`
  accessors as properties, enums declared in classes, and namespace variables as global properties.
  `tests/angelscript/world.cpp` runs a script against them on both backends.
