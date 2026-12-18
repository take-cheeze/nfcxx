# uopgen: a learned fusion policy (after arXiv 2612.27620)

"Inlining MLIR with Machine Learning Guided Optimization" (Kallai and Chandrasekaran) learns, with PPO and with behavioral cloning of the best baseline (BC-MAX), whether to inline each call site, from features of the call site, the functions and the call graph, and deploys the policy in the compiler (LLVM's MLGO `MLInlineAdvisor`). `scripts/uopgen/mlgo.rb` and `mlgo_train.rb` do the same for the one decision of the C renderer that is an inlining decision.

## The decision

A UOp graph has no call sites. The renderer (`scripts/uopgen/render.rb`, the Ruby twin of `render_c`) stores an output, a reduction and "a node used twice that is more than an index change of a stored one"; every other node is an expression inside its consumer's loop nest. A node with several uses is therefore either **materialized** (written once into the arena, each consumer loads it) or **inlined** (recomputed in each consumer): the callee body copied into every caller, or one shared function. Until now the rule was fixed (store them all). It is now `MLGO.plan(graph, policy)`, which walks the graph in order and asks the policy once per *candidate*; the policy `Materialize` is the old rule, and the default program is byte for byte what it was (checked against the previous renderer on 900 fuzz programs).

| paper | here |
|---|---|
| call site | a candidate: a non-leaf, non-output, non-reduction node used more than once and not an index change of a stored one |
| inline / keep the call | inline (recompute) / materialize (store) |
| state: call graph, features | `MLGO::Decision`: the cost of the expression, fan-out, elements, depth, libm count, how much the consumers amplify it (a broadcast or reduction reads it many times), dtype, position in the graph, bytes already stored, loads |
| decisions change the state | what is stored so far changes the expression cost and `cheap?` of later nodes, so a trajectory is sequential |
| mandatory inlining | an expression above `TREE_CAP` (256 cost units) is stored whatever the policy says; it is not a decision and not in the trajectory (it also bounds the size of the C) |
| reward from compilation | `MLGO.reward`: the saving of the plan's cost relative to the default plan's (`MLGO.cost`: iterations x expression cost + elements x store + footprint) |

The cost is a static model, not a measurement: `LOAD 1`, `STORE 2`, `0.05` per temporary byte, ALU 1, division/shift 4, libm 16, so recomputing `x + 1` beats storing it and recomputing a `sin` does not. Replacing `MLGO.cost` by a timed run of the program is the follow-up that makes the reward the paper's.

## Policies and training

`mlgo.rb`: `Materialize` (default), `InlineAll`, `Threshold(limit, fanout)`, and `Net`, a one-hidden-layer tanh network on `Decision#vector` (materialize when the logit is positive), serialized as JSON (`version 1`, `features 10`).

`mlgo_train.rb` (pure Ruby, seeded, deterministic):

- **BC-MAX**: scores `MLGO.baselines` (materialize, inline-all, 144 thresholds) by cumulative reward over the training corpus, takes the best, and fits the network to its decisions by cross entropy (Adam).
- **PPO**: per iteration, `samples` stochastic trajectories per graph; reward minus the mean of the graph's samples (the baseline B), normalized; the clipped objective for a few epochs. `--algo=bc+ppo` starts PPO from the BC-MAX policy (the combination the paper studies); from random weights PPO settles on materializing everything (reward 0), the safe optimum.
- Corpus: `MLGO::Corpus.graph(seed)`, random float32 elementwise DAGs with shared nodes, libm and division, flips, reductions and a broadcasting matmul. Training seeds are 1..N, test seeds from 100000.

```
ruby scripts/uopgen/mlgo_train.rb --algo=bc+ppo --seed=1 --out=policy.json     # BC-MAX, then PPO; prints held-out rewards
ruby scripts/uopgen/mlgo_train.rb --eval=policy.json                           # a policy on the held-out graphs
ruby scripts/uopgen/uopgen.rb --fusion-policy=policy.json graph.json           # deploy it (also: materialize, inline-all)
```

Result on the 60 held-out graphs (seed 1, 120 training graphs): BC-MAX picks `threshold(tree<=6, fanout<=2)` and the network trained on it saves +0.35% of the cost on average, better on 24 graphs and worse on 13; BC-MAX then 40 PPO iterations +1.04%, better on 23 and worse on 13; inline-all loses 186%. Small numbers: the corpus is synthetic and the network is tiny. They show the loop works, not that real models gain.

## What is checked

`tests/uop/mlgo/run.sh` (CI: `hexagon.yml`, with the validator): the default plan is the old rule; a cheap shared node is recomputed (one temporary fewer); a 30-deep doubling chain stays small under inline-all; 24 corpus graphs under inline-all, a threshold and a random network are compiled with `cc` and give the default program's outputs; policy files round-trip and `uopgen.rb --fusion-policy` takes them; both trainers are deterministic and BC-MAX beats the default on held-out graphs.

## Limits

- **Host target only.** `--target=hexagon` with a policy is refused: the HVX vector paths, DMA and VTCM planners were written for the default plan and were not rerun with recomputed nodes.
- **NaN sign and payload** are not fixed by C: recomputing an expression in another loop nest lets the compiler order the operands of an addition differently, and which operand's NaN survives changes. Every non-NaN bit is the same; the test compares float outputs with all NaNs as one value. (The default renderer has the same freedom wherever it already inlines a node used once.)
- The policy is not given to `render_c` in `lib/uop/nfcuop_cgen.cpp` (the C++ renderer); it is a Ruby-side experiment like the other `uopgen` options until it is measured.
