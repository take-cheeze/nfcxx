- The Rust route's SSA function cache (`scripts/pathb-function-cache.rb`) works again: its `convert` took three arguments and the driver
  passes four, so a build with the cache stopped with an ArgumentError.
