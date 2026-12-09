- The world dump (`docs/notes/mrbbc-world-dump.md`, `scripts/mrbbc-world-dump.rb`): a Ruby program runs in nfcast-rb
  until its entry method starts, and the runtime writes its classes, mixins, methods (aliases, `define_method` bodies,
  run-time accessors), constants and the methods the boot ran as JSON. That app layer is stacked on the core layer and
  one layer per gem of the build (`mrbbc_lower --dump-layer`), each cached and keyed by its digest, and merged into a
  `world.json` where every method and constant is tagged with its layer. bc2cpp's `BC2CPP_WORLD_DUMP` takes its roots
  from the dump: it compiles from the entry, and a reflective send of the boot no longer keeps every body.
