CI: the Path B suites (`pathb-test`) no longer wait for a `pathb-build` job. Each leg restores the Path B harness from the
cache and builds it on a miss, as the `test` job's Path B legs already did. The harness cache hit in every recent run, so the
extra job only added a second wait for a runner before every leg: 35 minutes in one busy run.
