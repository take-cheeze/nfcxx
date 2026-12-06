- nfcasbind (`lib/asbind`): more containers. A `std::vector`, `std::array`, map or `std::optional<T *>` data member is a pair
  of property accessors converting a copy; `std::array<T, N>` is `array<T>` (a parameter, written back through a non-`const`
  reference, a result; another length is a script exception); a `std::span<const T>` parameter is `const array<T> &in` and a
  `std::span<T>` one `array<T> &inout`, written back; `std::map` and `std::unordered_map<std::string, V>` are the dictionary
  add-on's `dictionary` (numbers, `bool`, `string`, value classes and handles as values), which
  `scripts/setup-angelscript.sh` now builds; `std::optional<T *>` is a handle (`tests/angelscript/containers.cpp`).
