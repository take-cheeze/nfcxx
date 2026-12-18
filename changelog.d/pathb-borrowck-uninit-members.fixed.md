- Path B borrow checker: a constructor or destructor call on an object some of whose members are left uninitialized (a struct with
  a `std::vector` member and a scalar the constructor does not write, as `make_meta` in `lib/ast/nfcast_tier.cpp` has) is refused instead
  of reported as an `uninitialized` error, which broke a valid file. A function that reads a member left uninitialized is still an error.
