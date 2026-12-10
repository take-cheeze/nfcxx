- bc2cpp's script world compiles from the entry: `compiled_run.rb --world-dump` takes the world dump of the script's boot
  (`scripts/mrbbc-world-dump.rb`, up to `ScriptWorld.run`) and gives it to bc2cpp as `BC2CPP_WORLD_DUMP`. The script
  world keeps every method's bytecode (`BC2CPP_BYTECODE_KEPT=1`), so main-root reachability may leave any body nothing
  reaches uncompiled, not only the unregistered ones. On `llvm-to-pathb.rb` it keeps 303 of 530 instruction sequences
  and 150 of 263 compiled methods, and the executable's `.text` shrinks by 19%. CI builds it
  (`LLVM_PATHB_WORLD_DUMP=1 tests/bc2cpp/run_llvm_to_pathb.sh`); docs/notes/mrbbc-world-dump.md has the numbers.
