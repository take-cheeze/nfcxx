- `-flto` on Path B inlined small header functions only in the first unit that had them, and last in all others: tinyxml2 ran
  slower than without `-flto`. It now executes 4% fewer instructions than the plain build, 7% fewer than before.
