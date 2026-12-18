# uopgen: a learned fusion policy (after arXiv 2612.27620)

This is the first decision domain of the framework in [uop-decide.md](uop-decide.md): the policy is a `Decide` policy, trained by `Decide::Train` and deployed as an ONNX model that the UOp infrastructure runs.

"Inlining MLIR with Machine Learning Guided Optimization" (Kallai and Chandrasekaran) learns, with PPO and with behavioral cloning of the best baseline (BC-MAX), whether to inline each call site, from features of the call site, the functions and the call graph, and deploys the policy in the compiler (LLVM's MLGO `MLInlineAdvisor`). `scripts/uopgen/mlgo.rb` and `mlgo_train.rb` do the same for the one decision of the C renderer that is an inlining decision.

## The decision

A UOp graph has no call sites. The renderer (`scripts/uopgen/render.rb`, the Ruby twin of `render_c`) stores an output, a reduction and "a node used twice that is more than an index change of a stored one"; every other node is an expression inside its consumer's loop nest. A node with several uses is therefore either **materialized** (written once into the arena, each consumer loads it) or **inlined** (recomputed in each consumer): the callee body copied into every caller, or one shared function. Until now the rule was fixed (store them all). It is now `MLGO.plan(graph, policy)`, which walks the graph in order and asks the policy once per *candidate*; the policy `Materialize` is the old rule, and the default program is byte for byte what it was (checked against the previous renderer on 900 fuzz programs, also after canonical NaNs were added).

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

`mlgo.rb`: the domain `MLGO::FUSION` (actions `inline`, `materialize`), the baselines `Materialize` (default), `InlineAll` and `Threshold(limit, fanout)`, and `FusionEnv`, the reward of a policy on one graph. The trained policy is a `Decide::Net` on `Decision#vector` (10 features), written as an ONNX model (`--out=policy.onnx`) that `--fusion-policy` runs through nfcuop; `.json` keeps the network for Ruby.

`mlgo_train.rb` (training in pure Ruby, seeded, deterministic; the generic trainers are `Decide::Train`):

- **BC-MAX**: scores `MLGO.baselines` (materialize, inline-all, 144 thresholds) by cumulative reward over the training corpus, takes the best, and fits the network to its decisions by cross entropy (Adam).
- **PPO**: per iteration, `samples` stochastic trajectories per graph; reward minus the mean of the graph's samples (the baseline B), normalized; the clipped objective for a few epochs. `--algo=bc+ppo` starts PPO from the BC-MAX policy (the combination the paper studies); from random weights PPO settles on materializing everything (reward 0), the safe optimum.
- Corpus: `MLGO::Corpus.graph(seed)`, random float32 elementwise DAGs with shared nodes, libm and division, flips, reductions and a broadcasting matmul. Training seeds are 1..N, test seeds from 100000.

```
ruby scripts/uopgen/mlgo_train.rb --algo=bc+ppo --seed=1 --out=policy.onnx     # BC-MAX, then PPO; prints held-out rewards
ruby scripts/uopgen/mlgo_train.rb --eval=policy.onnx                           # a policy (run by uop) on the held-out graphs
ruby scripts/uopgen/uopgen.rb --fusion-policy=policy.onnx graph.json           # deploy it (also: materialize, inline-all)
```

Result on the 60 held-out graphs (seed 1, 120 training graphs): BC-MAX picks `threshold(tree<=6, fanout<=2)` and the network trained on it saves +0.35% of the cost on average, better on 24 graphs and worse on 13; BC-MAX then 40 PPO iterations +1.04%, better on 23 and worse on 13; inline-all loses 186%. Small numbers: the corpus is synthetic and the network is tiny. They show the loop works, not that real models gain.

## ONNX models as the corpus

`scripts/uopgen/mlgo_models.py` writes ONNX models the way exporters write them (decomposed GELU, LayerNorm, RMSNorm and Softmax, SwiGLU, Mish, GRU and LSTM cells, attention, a residual conv block, a Horner polynomial, a normalized exponential; 12 families, sizes drawn from a seeded generator). `scripts/uopgen/onnx2graph.cpp` (built by `build_onnx2graph.sh` with g++ from `lib/uop`) reads a model with `hir::Graph::from_onnx`, lowers it with `hir::Lowerer` and prints `graph_json`: the UOps the renderer sees, with the shared subexpressions the exporter's decomposition made. Weights that are not one repeated value are inputs named `_buf0`, ...

```
ruby scripts/uopgen/mlgo_train.rb --onnx=DIR --count=5 --algo=bc+ppo                 # estimated reward (MLGO.cost)
ruby scripts/uopgen/mlgo_train.rb --onnx=DIR --count=5 --algo=bc --reward=timed       # measured: each plan compiled with cc and timed
```

The test set is whole *families* the training never saw (`--holdout`, default attention, mish, poly), the paper's unseen programs. 60 models; 35 have at least one decision (a model whose shared nodes are all index changes or reductions has none), and `mlp_gelu` has over a hundred (erf lowers to a long polynomial).

What the ONNX corpus showed (seed 1):

- **Under the estimated cost, nothing beats storing everything.** BC-MAX's best baseline is `materialize` itself, PPO stays at it, and the learned policy equals the default (reward 0). Flipping any single decision of any of the 60 models to "recompute" raises the estimated cost: there is no headroom in that model.
- **The estimate is wrong, though.** Timing the default against inline-all (`-O2`), `gru_cell`, `swiglu`, `mish` and some `attention` and `ln_block` models run 14 to 41% faster with the shared nodes recomputed, where the estimate says 1 to 22% slower (`LOAD`/`STORE` are far cheaper than modelled on an in-cache working set). That is why `--reward=timed` exists (`mlgo_time.rb`: the plan's program with canonical NaNs, the least of 40 short runs; the same program times within about 1% twice, a 30 ms x 5 timer was off by up to 26% on a shared machine, so do not lengthen the runs).
- **Measured, BC-MAX learns a small gain.** Best baseline `threshold(tree<=3, fanout<=2)` (cumulative +0.19 over 35 models; inline-all -19.5); on the 15 held-out models the network saves 1.25% on average, is faster on 2 and slower on 3; inline-all loses 9%. This is within what a noisy policy on 35 training graphs can do: it is not evidence that the learned policy helps real models, only that the loop trains and deploys on them. PPO is not offered with the timed reward (it needs thousands of compiled programs per iteration); calibrating `MLGO.cost` to the measurements would let PPO train on them.

## What is checked

`tests/uop/mlgo/run.sh` (CI: `hexagon.yml`, with the validator): the default plan is the old rule; a cheap shared node is recomputed (one temporary fewer); a 30-deep doubling chain stays small under inline-all; 24 corpus graphs under inline-all, a threshold and a random network are compiled with `cc` and give the default program's outputs; an ONNX policy gives the network's logits and actions and `uopgen.rb --fusion-policy` takes it (and `.json`); both trainers are deterministic and BC-MAX beats the default on held-out graphs; with python3 + onnx and g++, one ONNX model of each family is converted and every policy's program equals the default's outputs.

## Limits

- **Host target only.** `--target=hexagon` with a policy is refused: the HVX vector paths, DMA and VTCM planners were written for the default plan and were not rerun with recomputed nodes.
- **NaN bits** are not fixed by C: which operand's NaN an addition returns is the compiler's choice, so recomputing an expression in another loop nest can change a NaN's sign. A non-default policy therefore renders with **canonical NaNs** (`canon_nan`, `--[no-]canonical-nan`): every float operation, reduction step and cast returns `0x7fc00000` for a NaN (`nfc_cnan_f32/f64`), and the program equals the default plan's with canonical NaNs bit for bit, NaNs included (the test compares bytes, no normalization). The cost is a compare per float operation; the default program has none, and its bytes are unchanged. Host target only.
- The policy is not given to `render_c` in `lib/uop/nfcuop_cgen.cpp` (the C++ renderer); it is a Ruby-side experiment like the other `uopgen` options until it is measured.
