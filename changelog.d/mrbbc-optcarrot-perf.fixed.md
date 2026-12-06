- mrbbc's `send(*a)`, `__send__(*a)` and `public_send(*a)` no longer copy the splatted Array before the call, and String
  appends grow the buffer by doubling and count only the added bytes towards the collector. optcarrot's CPU allocated
  about 10,000 Arrays a frame (one per instruction, `send(*DISPATCH[@opcode])`); since the collector's larger threshold
  (16 MiB, 3 times the live bytes) a 40-50 ms collection of them fell in the last 10 frames the run measures, and the
  native hot-path figure read about 46 frames per second against CRuby's 60. Now no collection runs after start-up and it
  reads about 65, about 1.1 times CRuby (checksum 59662 as before).
