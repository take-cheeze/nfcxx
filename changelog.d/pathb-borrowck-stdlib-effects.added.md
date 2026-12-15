- Path B borrow checker: `scripts/pathb-stdlib.effects` (loaded by the gate and the tally) gives trusted contracts to
  `std::map`, `std::set`, `std::unordered_map` and `std::unordered_set` (constructors, destructor, assignment, `size`,
  `empty`, `clear`, `count`, `contains`, `erase` of a key, and `operator[]` and `at`, which return memory the
  container owns), `std::_Rb_tree_header`, `char_traits<char>::length`/`compare`, and the `<stdexcept>` classes'
  constructors and destructors. A mapped-value pointer used after `clear()` or after its map's scope fails the build.
- `system-effects` templates take three more argument modes: `peek` (read, nothing kept: a looked-up key), and `copy`
  and `move` (a kept copy, described only for a non-pointer scalar, a `std::string` or the class itself).
- An `--effects` file may hold several contracts of one function; the first the module can state is used. An
  `external` argument accepts the exception object of a throw.
