- Borrow checker: library contracts, eighth batch (`tests/pathb-borrow/library8/`, docs "Library contracts, eighth batch"), chosen from a ranking of
  the callees without a contract over all 154 first-party files. POSIX mutexes, condition variables and read-write locks with `std::mutex`, `std::lock_guard`,
  `std::unique_lock`, `std::shared_lock`, `std::condition_variable` and libstdc++'s `<gthr-posix.h>` wrappers; the size-suffixed `__atomic` builtins and
  `__cxa_thread_atexit`; string literals forwarded to `std::pair`, `std::map::emplace` and `vector::emplace_back` (the `std::forward` contract of a character array
  was never applied, an array of `const char` had no layout, and the container modes took no array); `std::current_exception`, `std::rethrow_exception`,
  exception_ptr's move assignment and `std::swap<void *>`; `is >> std::ws`; and `std::vector<bool>` (`operator[]`, bit references and iterators, `push_back`, `resize`,
  `flip`), with a new `(derefs K OFF)` template form that refuses a held pointer of unknown provenance. `(uses K OFF)` may accompany a returned alias.
