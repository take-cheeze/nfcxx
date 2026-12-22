- mrbbc runtime: a host error (`Errno::ENOENT` of `File.read`, `File.size`, `Dir.children`, ...) is rescued under GC stress too; the new
  `Errno::X` class was freed by a collection before it was registered.
