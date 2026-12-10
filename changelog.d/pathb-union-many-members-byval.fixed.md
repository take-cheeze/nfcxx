- Path B passes and returns by value a union of up to 16 bytes whose members together have more than 32 scalars
  (dn2cpp's explicit-layout structs, a byte array overlaid with a padded struct per field), as GCC does, instead of
  falling back to the gcc backend. `tests/cases/union_byval_many_members.cpp`.
