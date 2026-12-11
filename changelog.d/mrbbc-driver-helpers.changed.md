- The driver starts fewer Ruby processes per compile: `nfcxx-gcc-plan`, `nfcxx-pathb`, `nfcxx-run`, `pathb-cc`,
  `pathb-dump`, `gcc-cc`, `pathb-ldrt` and `ehshim` are compiled with mrbbc into executables (built by
  `scripts/setup-mrbbc-scripts.rb`, used when fresh, the script otherwise; `NFCXX_*_BACKEND=ruby` picks the script), and
  `nfcxx-modules-plan` scans module units in its own process instead of starting `nfcxx-modscan.rb`. A hello-world
  compile now starts only the driver and `pathb-ssa-build` in Ruby: it takes 22-32% less time on the default and
  `NFCXX_BACKEND=pathb` routes (default C++ link 270 -> 187 ms), 6-24% less on the gcc route, and
  `NFCXX_BACKEND=pathb tests/run.sh` 42.4 -> 36.6 s. The mrbbc runtime adds `Dir.mktmpdir` without a block,
  `File.symlink`, `File::NULL`, `exec`, `out:`/`err:` redirects to files, `err: [:child, :out]` and `at_exit`.
  `tests/driver-mrbbc/run.rb` compares each executable with its script (output, status and files),
  `tests/bc2cpp/mrbbc_uv.rb` the new runtime calls with CRuby; `docs/notes/mrbbc-pathb.md` lists the processes of a compile.
