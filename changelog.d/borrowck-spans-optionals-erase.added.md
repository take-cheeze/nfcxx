- `-fborrowck` finds more lifetime errors: a `std::span`, `std::optional<T *>` or `std::optional<std::string_view>` that outlives what it
  views, a class that keeps references or views of several constructor arguments, a reference to one of several objects that ended, and
  the use of a `list`, `set` or `map` iterator after `erase(it)`, also when `++it` in the `for` follows it on one path only.
