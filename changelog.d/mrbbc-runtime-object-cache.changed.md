- The mrbbc native tests compile the runtime (`tests/mrbbc/runtime/mrbrt.c`, about 25,000 lines) once per compiler, flag set
  and source contents, and link that object into every program (`bc2cpp/tools/script_world/mrbbc_runtime_cache.rb`,
  `build/mrbbc/rt-cache`), instead of compiling it again for each program. `mrbbc_uv.rb` goes from 823 s to 156 s,
  `mrbbc_backend.rb` from 304 s to 106 s and `mrbbc_call.rb` from 91 s to 51 s on four cores; the CI job keeps the objects
  between runs.
