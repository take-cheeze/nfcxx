- The bc2cpp self build (`scripts/setup-bc2cpp-self.sh`, the `self-aot` CI job's slowest step) is faster, with the same
  generated C++ and image: the nfcxx driver no longer passes Bundler's `-r.../bundler/setup` (RUBYOPT under
  `bundle exec`) to its Ruby helpers, which cost about 5 s per compile; the generation starts Ruby's heaps at about
  their final size (GC time 60 s to 23 s); Onigmo's bundled make uses the build's job count instead of one job; and
  `BC2CPP_BUILD_JOBS` is the number of compiles that run at once (Rake's `-j N` ran N - 1). On a 4-core host the step
  went from 634 s to 479 s.
