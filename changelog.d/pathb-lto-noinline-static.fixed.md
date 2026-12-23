- Path B `-flto`: a static function with another attribute before its linkage in the IR (`(noinline) (static)`) was read as
  external by `scripts/pathb-lto-merge.rb`: it was not renamed where another unit spells its name, and a link whose code is
  generated in parts without internal definitions failed with undefined references. Found by building SQLite with `-flto`;
  `docs/notes/pathb-lto.md` has the measurements of Lua and SQLite.
