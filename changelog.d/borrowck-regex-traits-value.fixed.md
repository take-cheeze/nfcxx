- Borrow checker: `std::regex_traits<char>::value` has a contract. Its libstdc++ body (`is >> std::hex >> __v`) was a false `uninitialized: __v` error once the
  seventh batch's manipulator contract let it be checked.
