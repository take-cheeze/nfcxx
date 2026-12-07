- nfcasbind (`lib/asbind`): more containers. `std::deque`, `std::list`, `std::set`, `std::multiset`,
  `std::unordered_set` and `std::unordered_multiset` are `array<T>` as `std::vector` is (in, written back through `&`,
  results, data members, callbacks; a set collapses an array's duplicates), a fixed-extent `std::span<T, N>` parameter is
  checked for its length as a `std::array`, and `std::vector<const T *>` is `array<const T@>`. Containers of containers
  convert recursively: `std::vector<std::vector<int>>` is `array<array<int>@>`, a vector of maps `array<dictionary@>`,
  `std::map<std::string, std::vector<int>>` a dictionary of `array<int>@`. `std::pair<A, B>` is the value type
  `pair<A, B>` (`first`, `second`) and `std::map<K, V>` / `std::unordered_map<K, V>` with other keys than `std::string`
  the value types `map<K, V>` / `unordered_map<K, V>` (`opIndex`, `exists`, `delete`, `size`, `keys`, `values`, ...),
  script template specializations registered as `optional<T>`'s are (`tests/angelscript/containers2.cpp`).
