- The driver runs `nfcxx-eccp-plan`, `nfcxx-eccp-run`, `nfcxx-modules-plan` and `nfcxx-second-pass` as native executables
  (mrbbc) when `ruby scripts/setup-mrbbc-scripts.rb --all` built them and they are fresh, instead of starting CRuby for each
  (`NFCXX_<NAME>_BACKEND=ruby` keeps the scripts). The mrbbc libuv runtime gains `ENV` (a read-only snapshot),
  `File.realpath` and `rescue Errno::ENOENT` by name. `nfcxx-cu-records` and `nfcxx-cu-cpp2-prepare` stay Ruby
  (`docs/notes/mrbbc-pathb.md`, "The driver runs the compiled helpers").
