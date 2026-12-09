- The driver's compiled helpers are now built by default and go stale with their compiler. `scripts/setup-qbe.sh` ends by running
  the new `scripts/setup-mrbbc-scripts.sh`, which builds them when bundler's gems, libuv-dev and Onigmo's submodule are there and
  otherwise prints one line saying why not (it never fails the setup; `--require` for CI). Each helper gets a stamp
  (`build/mrbbc-scripts/NAME.stamp`) listing every file its build read: its sources, the bc2cpp and mrbc_rb files the build
  loaded, `pathb-qbe-emit.rb`, the runtime's C files, the QBE and mrbbc_lower executables, `scripts/nfcxx-mrbbc.rb` and the
  setup script. Touching any of them makes the helper stale for the driver and for the launchers (which now share
  `scripts/nfcxx-mrbbc-fresh.sh`); the check stays about 0.1 ms per helper. A digest in the stamp lets the setup skip a rebuild
  whose inputs are the same bytes (`--check`, `--force`, `--cache-key`). CI's `build` job builds the helpers into the Actions
  cache and the cases and driver-options test entries run the driver with them. `docs/notes/mrbbc-pathb.md` ("Built by default",
  "Staleness: the stamp").
