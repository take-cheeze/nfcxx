CI: drop the `build` and `arm build` stages. The `test` and `arm-test` legs now start right after the selection job: the toolchain
action already restores EDG and QBE (and builds them on a miss), and the legs with `mrbbc: true` build and save the driver's
compiled helpers themselves on a cache miss. The upstream harness syntax checks and self-test moved into the cases leg. Each run
waits for one runner slot less before its test legs.
