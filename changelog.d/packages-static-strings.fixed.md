- Reflection: `std::define_static_string` in two files gave the templates that take the strings as arguments the same symbols, and the linker kept one of
  them: wrong text at run time. The names of class values in template arguments are now gcc's. The characters after a NUL in such a string stay.
