- `static constexpr Handle h{ rows };` where `rows` is a `static const` table holding `reinterpret_cast` values or
  C-style casts such as `(void*)&f` (dn2cpp's metadata tables of function addresses) is accepted, as GCC and Clang
  accept it: EDG evaluated the table's value though only its address is used. A read of the table's value in a constant
  expression is still an error. `tests/cases/constexpr_reinterpret_table.cpp`.
