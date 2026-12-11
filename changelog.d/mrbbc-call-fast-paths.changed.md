- mrbbc's calls are cheaper, which speeds up optcarrot's PPU loop (about 350,000 sends a frame): 15% fewer instructions
  over a 40-frame run (`docs/notes/mrbbc-pathb.md`).
  - A send site's cache keeps the argument count it last checked, so a hit of the same count skips the arity check, and
    the hit is tested in a small function that saves no registers.
  - A method's entry with only required parameters binds them in place, with no `memset` call.
  - In the word layouts an `@ivar` write checks its cache in the lowered code. Freezing an object that has instance
    variables now bumps the ivar epoch, so a cached write can't reach a frozen object.
  - `Integer#[]` of an Integer and `Array#<<` with room take fast paths.
