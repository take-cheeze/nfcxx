- The world image (`docs/notes/mrbbc-world-image.md`, `scripts/mrbbc-world-image.rb`): a Ruby program runs its boot once
  in nfcast-rb, until its entry method starts. The runtime then writes the object model and heap the boot built as a
  binary image: classes, methods, constants, globals, objects, strings, arrays, hashes, blocks and procs with their heap
  frames, and the entry's call. The compiled program (`MRBBC_WORLD_RESTORE=FILE`, or the image linked in with `--embed`)
  restores it and calls the entry directly, so it never runs the boot. The output from the entry on is the booted run's,
  in every value layout (`mrbbc_lower --world-enter` takes layouts 4 and 16). A world the image cannot hold is refused at
  build time: native handles, Time, MatchData, IO, the default random generator, fibers and keyword entries.
