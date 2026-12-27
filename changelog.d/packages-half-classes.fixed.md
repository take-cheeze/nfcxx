- x86-64: a class with a `_Float16` or `std::bfloat16_t` member can be passed and returned by value (`std::format` of libstdc++ 16 needs it). A
  class with padding beside its floats (`struct alignas(8) { float x; }`) is passed in the registers that gcc uses: Path B took general registers, so
  a call between its code and gcc's gave wrong values. `va_arg` takes a class with an alignment of 16.
