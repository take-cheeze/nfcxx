- `-flto` on Path B dropped functions that only a dynamic list exports when the list was given with a directory
  (`-Wl,--dynamic-list=DIR/FILE`), so `dlsym` did not find them. The exported names are now read from the linker's own output,
  and definitions that a shared library's version script makes local can be made internal.
- `-flto`: a link that fails by itself (a missing object, an undefined name) reports it at once, not after the merged module
  was compiled.
