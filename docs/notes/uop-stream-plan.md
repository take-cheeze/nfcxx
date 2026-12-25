# Planning copies and local memory (`scripts/uopgen/stream_plan.rb`)

For chips whose cores compute out of a small local memory that explicit copies fill. It came out of the Metis backend
([uop-metis-gen.md](uop-metis-gen.md)), whose streams are byte for byte what they were before (9 models). Nothing in it knows a chip.

- **`Machine`**: `memory` (bytes for buffers), `queues` (names of the copy queues, one copy under way on each), `align`.
- **A step**: `name`, `bufs` (what it touches), `loads` (`{ queue => [source, buffer, bytes] }`, needed before it runs) and `takes` (queues it
  copies with itself). Steps run one after another.
- **`StreamPlan.new(machine, steps)`** sets every buffer's `at`, or raises `Overflow`. A copy starts beside the last step that waited for its
  queue, so it hides behind that step's work. Where the memory is short, the biggest such copy at the worst step loses its head start.
- **`#each`** yields `[:load, queue, step]`, `[:wait, queue]` and `[:run, step]`; the target turns them into its commands.

`Arena.first_fit` underneath is also what `axera.rb`, `dsp_graph.rb` (its scratch arena and VTCM) and `hmx_runner.rb` place with.
`render.rb` keeps its own: a best fit that has to agree with `nfcuop_arena.cpp`.

What a second chip would need: its steps, and a loop over the events. So far only the Metis uses `StreamPlan`; its limits are what the Metis
did not need: one memory, steps that do not overlap, no spilling, and one load ahead on each queue.

`tests/uop/stream_plan/run.sh` replays random programs on made-up machines (0 to 2 queues, 3 alignments, less and less memory) and checks
that nothing is read before it is there or after something else took its place.
