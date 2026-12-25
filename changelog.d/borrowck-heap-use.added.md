- `-fborrowck` reports heap memory that is used after its release: `use-after-free` and `double-free` for `delete`, `free`,
  `std::unique_ptr` and a `std::shared_ptr` that is the only owner, and `use-after-move` for a `std::unique_ptr` that was moved from.
  Only a release on every path to the use is reported.
