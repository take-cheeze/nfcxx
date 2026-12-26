# Planning copies and local memory (`scripts/uopgen/stream_plan.rb`)

For chips whose cores compute out of a small local memory that explicit copies fill. It came out of the Metis backend
([uop-metis-gen.md](uop-metis-gen.md)). Nothing in it knows a chip.

- **`Machine`**: `memory` (bytes for buffers), `queues` (names of the copy queues, one copy under way on each), `align`, `rate` (bytes a queue brings in a
  cycle), `banks` (of a second memory the steps program with their weights, 0 for none).
- **A step**: `name`, `bufs` (what it touches), `loads` (`{ queue => [source, buffer, bytes] }`, needed before it runs) and `takes` (queues it
  copies with itself), `cycles` (an estimate), `banks` (how many it computes with), `fill` (cycles to program them, nil if the step does
  that itself) and `chain` (it can be queued behind a running step). Steps run one after another.
- **`StreamPlan.new(machine, steps)`** sets every buffer's `at` and `bank`, or raises `Overflow`. Everything starts as early as it can: a copy
  when its queue is free, a step's banks when its copies are there and the running step uses others. The estimates only decide what is
  worth waiting for while a step runs, so a wrong one costs time and nothing else.
- **Short memory**: at every step with too much in it, copies for later steps start after it instead. Six ways are tried (the copy needed
  last or the biggest one gives way; one, two or any number of copies ahead), and the plan with the lowest estimate is kept.
- **`#each`** yields `[:load, queue, step]`, `[:wait, queue]`, `[:fill, step]`, `[:run, step]` and `[:finish, step]`; the target turns them
  into its commands. A step that is queued behind another has its `:run` before that one's `:finish`, and must not start before it.

`Arena.place_apart` places buffers when all that is known is which two are never in use at the same time. `StreamPlan` knows that from its steps in a
row (`Arena.place`), Hexagon's `vtcm_plan.rb` from what its tasks, matrix jobs and copies, which overlap, wait for.

`Arena.first_fit` underneath is also what `axera.rb`, `dsp_graph.rb` (its scratch arena and VTCM) and `hmx_runner.rb` place with.
`render.rb` keeps its own: a best fit that has to agree with `nfcuop_arena.cpp`.

So the placement is shared, the schedule is not: Hexagon's order comes from its own tables. What a second chip would need for `StreamPlan`: its steps,
and a loop over the events. So far only the Metis uses it; its limits are what the Metis
did not need: one memory, steps that do not overlap, and no spilling.

`tests/uop/stream_plan/run.sh` replays random programs on made-up machines (0 to 2 queues, 0 to 8 banks, 3 alignments, less and less memory) and checks
that nothing is read before it is there or after something else took its place, and that no bank is programmed while a step uses it.
