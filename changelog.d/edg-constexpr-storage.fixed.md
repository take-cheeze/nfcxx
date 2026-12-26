- The C++ front end no longer crashes on a static container with a long list of strings (93 were enough for a `std::set<std::string>`), and
  a constant evaluation whose scope needs more than 64 KB runs all its destructors.
