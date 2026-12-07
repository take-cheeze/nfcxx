- mrbbc lowers `prepend M` in a class or module body and `C.prepend(M)`: the modules go in front of the class's own methods
  (several in one call in their order, a later prepend first), `super` in them goes on to the class's method and up its
  superclasses, and `ancestors`, `is_a?`, `include?` and `===` see them. A prepend of a module the ancestors already have
  through an include is a run-time NotImplementedError.
- With the libuv runtime, `File.stat`, `File.lstat`, `File.mtime`, `File.atime` and `File.utime` are lowered, and a
  File::Stat answers `size`, `mtime`, `atime`, `ctime`, `file?`, `directory?` and `symlink?`; the times are Time values.
