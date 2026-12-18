# Path B inliner: headroom of its caps, measured on code size

`scripts/pathb-inline-sweep.rb` runs `scripts/pathb-ir-opt.rb --inline` over a corpus of Path B IR with many settings of its caps, then the
SSA route (`scripts/pathb-ssa-build`, QBE) and the assembler, and records the `.text` of each object, the functions the SSA route could
not emit, and the time of each stage. It is the first step of using the learned-decision framework (`docs/notes/uop-decide.md`) on the
inliner: it says how much any tuning of the caps could gain before a policy is worth training.

    ruby scripts/pathb-inline-sweep.rb --out=sweep.json          # needs build/qbe/qbe (scripts/setup-qbe.sh); about 7 minutes on 4 cores
    ruby scripts/pathb-inline-sweep.rb --report=sweep.json       # the summary below

The result of the run of 2026-12-18 is `tests/bench/pathb-inline/sweep-2026-12-18.json.gz`.

## What was measured

- **Corpus**: the 53 IR files of `tests/pathb-ir` of 8000 bytes or more (the goldens of the front end: 46 small units and 7 of 1.7 to 2.4 MB
  that include libstdc++, exceptions and reflection). No front end is needed, so the sweep also runs where EDG is not built.
- **Settings** (31): `none` (the raw IR), `default` (the flags `pathb-cc` passes, `--max-callee=150 --max-growth=2.0 --tiers=16,40
  --max-tiny=16 --max-depth=4`, weighted cost), and one change at a time of each cap and of the cost, and eight pairs.
- **What counts**: `pathb-cc` takes status 3 of the SSA route (some functions not emitted) as a refusal and emits the *raw* IR of the
  unit. The sweep does the same: a setting's size for a unit is its own `.text` when the SSA route accepts it, else the raw IR's.
- **Objective: code size only.** No program is run (the units are test IR, and the benchmark kernels need the front end), so nothing here
  says what inlining does to speed, which is what it is for.

## Results

```
units: 53; settings: 31
units on which the default inlining is refused by the SSA route (pathb-cc then emits the raw IR): 12 of 53
raw IR text: 190285 bytes; default settings (effective): 212637 bytes (111.7% of raw)

setting                        text   vs def  refused   t_opt s   t_ssa s units better/worse than default
default                      212637  100.00%       12      15.3      23.5 0 / 0
callee20                     199670   93.90%       10      14.7      23.1 23 / 4
callee40                     203189   95.56%       11      14.3      23.4 15 / 2
callee80                     210082   98.80%       12      15.9      22.7 5 / 2
callee300                    213011  100.18%       12      16.1      24.2 0 / 1
callee600                    213011  100.18%       12      15.9      24.0 0 / 1
callee1500                   212807  100.08%       12      15.1      23.8 1 / 1
growth1.2                    206186   96.97%       12      13.9      22.1 13 / 2
growth1.5                    206954   97.33%       12      14.3      24.5 11 / 1
growth3                      222713  104.74%       12      16.9      28.6 0 / 7
tiny0                        212637  100.00%       12      14.4      21.0 0 / 0
growth5                      233488  109.81%       12      19.3      31.4 0 / 8
tiny8                        212637  100.00%       12      16.0      24.4 0 / 0
growth_off                   241104  113.39%       12      22.7      34.2 0 / 8
tiny32                       221160  104.01%       12      17.3      25.0 0 / 3
tiny64                       228749  107.58%       12      19.6      29.4 0 / 5
tiers_none                   222464  104.62%       12      15.7      26.0 5 / 5
tiers8_24                    214538  100.89%       12      16.5      25.0 4 / 5
tiers32_80                   215542  101.37%       12      16.7      27.5 1 / 5
depth1                       213429  100.37%       12      16.1      26.5 0 / 3
depth2                       212637  100.00%       12      16.7      25.1 0 / 0
depth6                       212637  100.00%       12      16.5      25.2 0 / 0
depth3                       212637  100.00%       12      16.5      24.5 0 / 0
nodes_cost                   209204   98.39%       12      14.5      23.1 13 / 5
callee80_growth1.5           204703   96.27%       12      15.2      23.4 15 / 3
callee40_growth1.2           200704   94.39%       11      14.3      22.4 22 / 4
callee300_growth4            236942  111.43%       12      19.4      32.7 0 / 9
tiny32_growth1.5             218402  102.71%       12      16.7      25.7 6 / 4
callee300_growth_off         223920  105.31%       13      26.5      43.5 1 / 8
tiny64_growth1.2             228445  107.43%       12      20.8      30.1 1 / 5
none                         190285   89.49%        0       0.0      19.1 24 / 12

per-unit best setting (an oracle over these settings): 184596 bytes = 86.81% of the default
```

Split by unit size (same run): the 7 large units total 105,960 bytes raw and 108,883 with the default (102.8%); the 46 small ones 84,325
raw and 103,754 with the default (123.0%).

## What it says

1. **The default inlining makes the code bigger than no inlining**: 111.7% of the raw IR's size over the corpus (123% on the small units).
   That is the cost of speed, but it is only a cost: the sweep has no speed to set against it.
2. **Lower caps save size, higher ones cost it.** `--max-callee=20` gives 93.9% of the default, `--max-callee=40 --max-growth=1.2` 94.4%;
   `--max-growth=0` (no growth cap) 113%, `--max-tiny=64` 107.6%. The growth cap and the tiny-callee allowance do most of the work;
   `--max-depth` above 1 changes nothing, and callee caps above 150 almost nothing.
3. **12 of the 53 units are refused by the SSA route after the default inlining** (5 of the 7 large ones) and then emit the raw IR: the
   inlining was done for nothing there, in time as well as size. This is the documented gap (`pathb-ir-passes.md`, "Known gap"); fixing
   it would matter more for those units than any cap.
4. **Headroom of per-unit tuning**: choosing the best of the 31 settings for each unit gives 86.8% of the default, which is 3.0% below the
   raw IR (184,596 against 190,285 bytes): almost all of the gain over the default is switching inlining off, per unit (`none` alone is
   89.5% of the default and is the smaller code for 24 of 53 units). The best *inlining* setting per unit, with the raw IR left out, is
   99.8% of the raw on the 7 large units and 105.9% on the 46 small ones. So on size no setting of the caps beats not inlining by more than
   about 3%, and where inlining helps the units are few; only a decision per call could find more.
5. **Time**: the passes cost 15 s (inline) and 23 s (SSA and QBE) over the corpus at the default; `--max-growth=0` costs 22.7 and 34.2 s.

## Limits and next steps

- Size is the only reward. The MLGO paper's inlining-for-size setting is this one; for speed, the benchmark kernels
  (`tests/bench/backend`) and the real programs need the front end (`scripts/setup-edg.sh`) and a timer, and the sign of the results may
  differ.
- The units are test programs, not the programs where inlining matters (the Lean and kernel units the caps were set on).
- Settings change the whole module; a policy decides each call. The sweep bounds only the first. The per-call hook now exists
  (`--inline-policy`, `pathb-ir-passes.md`, "A policy per call"): the sweep has two settings for it, `policy_never` (only the calls that are
  inlined whatever their size: 88.5% of the default's code) and `policy_always` (109.7%). A learned policy has to beat the first. What is
  still to do is the environment that runs the pass, the SSA route and the assembler for a policy and returns the size, so that BC-MAX and
  PPO can be tried on it.
