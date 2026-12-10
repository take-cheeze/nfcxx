CI: the bc2cpp `checks` job's three shards now carry equal work. `checks.list` is ordered from fitted per-check CI
timings (heaviest first, dealt round-robin) instead of by when each check was added, which left shard 0 about a third
heavier than shard 2 (modelled ~17.5 / 14 / 12 min, now ~14 min each). `scripts/ci/rebalance_checks.rb` regenerates the
order from checks-job logs.
