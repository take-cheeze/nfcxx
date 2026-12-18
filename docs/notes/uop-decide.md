# uopgen: learned decisions (a framework, after arXiv 2612.27620)

Compilers are full of small decisions that a fixed rule answers (store or recompute, tile or not, prefetch or copy). The paper's MLGO answers them with a policy trained offline from rewards (PPO) or by cloning the best baseline (BC-MAX) and consulted by the compiler at each decision point. `scripts/uopgen/decide.rb` is that loop for uopgen, written once for every decision, with the policy network **run by the UOp infrastructure**.

## The pieces

| piece | where | what it is |
|---|---|---|
| `Decide::Domain` | `decide.rb` | a kind of decision: name, action names, feature names |
| decision | the caller | an object with `vector` (the features, about 0..1) and whatever raw fields its baselines read |
| policy | `decide.rb`, `decide_onnx.rb` | anything with `act(domain, decision) -> action index`: `Fixed`, `Fn` (a baseline), `Net` (the network being trained), `OnnxPolicy` (the trained model, run by uop) |
| environment | the domain's file | one thing to optimize; `reward(policy)` runs the decision process with the policy and returns the saving over the default |
| `Decide::Train` | `decide.rb` | `bc_max` (best baseline by cumulative reward, cloned by cross entropy), `ppo` (Algorithm 1: sampled trajectories, reward minus the environment's mean, clipped objective), `evaluate`, `report`; same code for every domain |

A new decision needs: a `Domain`; the place in the code that builds a decision and calls `policy.act` (the way `MLGO.plan` and `Renderer#kernel` do); an environment with a reward (an estimate, or a measurement); baselines; and a corpus. Nothing in the trainers knows what is being decided: `tests/uop/decide/test_decide.rb` trains a three-action domain made up in the test.

## Training runs on uop too

The epochs are not Ruby loops. `scripts/uopgen/decide_train.cpp` (built by `build_tool.sh` with g++ against `lib/uop`; `decide_uop.rb` is its Ruby side) is a persistent process: the policy network and its loss are a numpy-like graph (`matmul`, `tanh`, `softmax`, `log`), the gradients are **onnxsim's** (`np::grad`, `docs/notes/uop-autodiff.md`: `pip install onnxsim==0.8.1`, or `scripts/setup-onnxsim.sh` for the C++ library), the graph and gradients are rendered to C and compiled once per (loss, sizes, batch capacity), and each epoch is one run of that program on the whole batch (rows above the real count have weight 0). Adam is applied in the process and its state is kept by the caller between requests, so PPO's iterations resume it. `bc_max` and `ppo` use it when it is available (`engine: :ruby` or `DECIDE_ENGINE=ruby` force the Ruby loops, the reference; a machine without g++ or onnxsim falls back to them on its own). `tests/uop/decide` checks that both engines give the same parameters after BC epochs and after PPO epochs (to 1e-7) and the same network from a whole PPO run.

Measured here (120 training graphs of the fusion domain): BC-MAX 8.7 s in Ruby, 2.5 s on uop (the same held-out reward); 40 PPO iterations 23.1 s in Ruby, 7.2 s on uop (the same). What stays in Ruby is the decision process itself: `MLGO.plan` (0.13 ms a graph) and the sampler's forward pass per decision (6.6 us, after tightening its loops from 27 us); a PPO run is dominated by those now. Replacing Ruby there needs a C++ port of the renderer's planning, which the library does not have yet.

## The model runs on uop

A trained `Net` is written as an ONNX model (`Decide::Onnx.write`, no dependency: the protobuf is written in Ruby): `x[1,F] -> MatMul, Add, Tanh, MatMul, Add -> logits[1,A]`, opset 17. Deploying it is the path of any ONNX model through nfcuop: `build/onnx2graph --weights` (`scripts/uopgen/onnx2graph.cpp`: `hir::Graph::from_onnx`, `hir::Lowerer`, `graph_json`, plus the weights) -> the host C renderer of `render.rb` -> `cc -shared` -> `dlopen` (Fiddle) -> `nfcuop_run`. The compiled model is cached by the hash of its C in `build/decide-policies`. `onnx.checker` and onnxruntime accept the file and give the same logits as uop (checked in the test, to 1e-5). `OnnxPolicy#logits` is the model's output, `act` its argmax. The Ruby `Net` is only the trainable twin (and `.json` checkpoint); training stays in Ruby, since gradients through uop need onnxsim (`docs/notes/uop-autodiff.md`) and a few hundred parameters do not need them.

## The domains

- **fusion** (`mlgo.rb`, `docs/notes/uop-mlgo.md`): store or recompute a node with several uses; the host renderer; reward from a static cost or a timed run; corpus of random graphs or ONNX models.
- **hexagon-schedule** (`hexagon_schedule.rb`, `hexagon_schedule_train.rb`): for each kernel that can run in HVX vectors, one of `plain`, `tile2`, `prefetch`, `dma`, `scalar`, instead of the global `--tile`, `--prefetch`, `--overlap=dma`, `--no-vector` (the renderer's `--auto` is the baseline `auto`). The renderer asks the policy in `Renderer#kernel` and applies the action's settings to that kernel only; every program of every baseline passes the translation validator (`docs/notes/uop-validate.md`). Features: reduction or not, elements, lanes, outer iterations, reduced extent, vector loads, bytes per iteration, tileable. Reward: the fraction of packets saved under qemu-hexagon (`docs/notes/uop-hexagon-measure.md`; outputs checked equal), corpus the validator fuzzer's graphs.

```
ruby scripts/uopgen/mlgo_train.rb --algo=bc+ppo --out=fusion.onnx                       # train; --onnx=DIR for ONNX models; --reward=timed
ruby scripts/uopgen/uopgen.rb --fusion-policy=fusion.onnx graph.json                    # deploy (host)
ruby scripts/uopgen/hexagon_schedule_train.rb --algo=bc --out=sched.onnx                # needs the qemu-hexagon toolchain
ruby scripts/uopgen/uopgen.rb --target=hexagon --schedule-policy=sched.onnx --validate graph.json
```

What the schedule domain learned (60 fuzz graphs, 29 with decisions to train on, 15 held out): under qemu `plain` is the best baseline (cumulative reward 0 against -0.06 for `tile2`, -2.1 for `prefetch`, -3.9 for `dma`), so BC-MAX clones it and the learned policy equals the default; `tile2` alone is +0.17% on the held-out graphs. That is what qemu can see: it has no cache, so `l2fetch` and the copies only cost packets (`scalar` loses 116%). A reward from a device would be needed for them to be chosen; the framework needs nothing else.

## Limits

- Policies are small (one hidden layer, 8 units) and trained on a few dozen graphs; the numbers in `uop-mlgo.md` and above show that the loop works, not that real models gain much.
- The schedule policy decides only kernels that already run in vectors (int32, 32 or more lanes); int8 matmuls (vrmpy) and the VTCM staging options are not decisions yet.
- Both domains are Ruby-side (`scripts/uopgen`); the C++ renderers of `lib/uop` are unchanged.
- Hexagon programs were run only under qemu-hexagon (no device).
