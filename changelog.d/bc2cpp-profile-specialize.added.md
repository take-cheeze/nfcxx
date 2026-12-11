- bc2cpp: the optcarrot probe gives exact instruction counts of the generated code. With `OPTCARROT_PROFILE_IR=FILE`,
  `compiled_run.rb` builds the compiled gem again with `nfcxx --profile-ir`, its shards in parallel, in front of the
  gcc-built mruby, and writes the 180-frame run's counts in callgrind format. `scripts/bc2cpp/specialize_plan.rb` uses
  those counts and a `BC2CPP_TRACE_TYPES` dump to write a `BC2CPP_SPECIALIZE` plan: the costliest methods, each with
  its monomorphic parameters. On optcarrot, bc2cpp specializes 23 methods, which cuts their own instruction count by
  17.5% but saves only 0.04% of the total, and frames per second do not change (docs/notes/bc2cpp-profile-specialize.md).
