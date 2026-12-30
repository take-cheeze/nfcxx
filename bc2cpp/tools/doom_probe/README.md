# doom_probe

DOOM Ruby's headless render benchmark ([khasinski/doom](https://github.com/khasinski/doom), `bin/doom --bench`:
`lib/doom/benchmark.rb`) as a closed program of the native route (mrbbc), next to `optcarrot_probe`.

- `build_bundle.rb DOOM_DIR OUT`: one Ruby source of the eleven engine files the benchmark requires (unpatched, in its
  order, their `require` statements left out) and `runner_tail.rb`.
- `runner_tail.rb`: the benchmark's `load_game` and `bench_render` without the download, the options and the JSON:
  `BUNDLE WAD [FRAMES [WARMUP [MAP]]]`. It prints `fps:`, `steady fps:` (the second half of the frames) and `checksum:`
  (of the pictures drawn), so any Ruby runs the same work and two runtimes can be compared for what they drew.
- `mrbbc_run.rb BUNDLE WAD FRAMES [WARMUP]`: builds the bundle with mrbbc, runs it and CRuby, and compares the checksums.
- `tests/bc2cpp/run_doom.sh` fetches the engine (GPL-2.0, at the commit monoruby's `samples/web` pins) and Freedoom's
  levels (BSD) into `build/bc2cpp/doom` and runs the above. Neither is in this repository, and the script is not in CI
  (a 24 MB download).

Two things are particular to the closed world:

- The renderer names methods of objects the benchmark never hands it (the animations, the combat, the monsters, the
  optional native kernel `SpinelNativeRenderer`). mrbbc refuses a call of a name the program defines nowhere;
  `MRBBC_LOWER_UNKNOWN_SENDS=1` (set by `mrbbc_run.rb`) has such a name looked up at run time instead, where it is a
  NoMethodError as in any Ruby. The renderer's `send(:require_relative, 'spinel_native_renderer')` (for `DOOM_NATIVE=1`)
  is left out of the bundle with the other requires.
- The program is built without the closed world prelude (`tests/mrbbc/runtime/closed_world_prelude.rb`): with it the
  rebinding in the prelude turns the lowering's static rules off. The one method the engine needed from it, `File#seek`,
  is the runtime's own (`mrbbc_host_send`).

Type flow is off for the bundle (the renderer's literal `send(:load_sprite_frame, ...)` counts as a rebinding, and the Structs'
accessors are methods defined at run time), so much of a frame is the runtime's lookups of Struct members; see
`docs/notes/mrbbc-pathb.md`, "DOOM Ruby's render benchmark".
