- `-fborrowck` finds a pointer or `std::string_view` kept in a vector whose target has ended, an object used after the vector of
  `std::unique_ptr` that owned it was cleared or ended, a reference to a map's element after `erase` of its key, a pointer into a vector whose
  buffer was moved or swapped to one that ended, and a returned `std::function` whose lambda refers to a local.
