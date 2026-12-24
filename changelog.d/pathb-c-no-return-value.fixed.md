- Path B: a C function with a value that ends without `return` no longer stops the program (`ud2`): C allows it as long as the caller does
  not use the value. In C++ it still traps (`tests/c/no_return_value.c`, `no_return_value_ld.c`).
