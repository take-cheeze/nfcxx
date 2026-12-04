# Lossless semantic pruning of e-graphs before extraction

`scripts/egraph-prune.rb` implements the pruning of arXiv:2612.04180 (Sun, Ye, Li, "Not All E-Graph Cycles Are Equal:
Identifying Removable Cycles for Extraction"). It is a standalone module over the paper's e-graph model: classes,
e-nodes with an owner and child classes, and a designated root. Regression: `tests/egraph-prune/run.sh`.

    ruby scripts/egraph-prune.rb GRAPH.json     # {"root": 0, "nodes": [[owner, [children...]], ...]}; prints JSON

## What it computes

A legal extraction for the root (Def. 1) selects one e-node per used class, has all children used, reaches every used
class from the root, and has an acyclic dependency graph. Three kinds of e-node are removed, and removing them keeps
the set of legal extractions for the root unchanged (Sec. 3.2):

- **Local-dead (LD)**: the node is in no legal extraction for its own class. `local_prune` keeps a node of class A iff
  its children are all productive when A is forbidden (Prop. 1). Each forbidden-class visit is a linear B-visit with
  one counter per node, so the pass is O(|C| L).
- **Root-context-dead (RCD)**: the node is locally live but in no legal extraction for the root.
  - Acyclic dependency graph after LD removal: `root_prune_acyclic`, the linear algorithm (productive children, then
    owners reachable from the root).
  - Cyclic: the exact question is NP-hard in general. `exact_root_liveness` answers "is there a legal extraction for
    the root containing n" by backtracking, cutting a partial choice as soon as its dependency graph has a cycle.
    Each query has its own step budget (`budget:`, default 10000). A node whose query runs out of budget is reported
    as **unknown** and is kept, which is still lossless: keeping a node never removes a legal extraction.

Residual cycles (those that survive, the topological choice freedom of the paper) are not touched. Breaking one of them
by deleting nodes would lose a legal extraction, so `prune` does not do it.

`prune(nodes, root)` returns `kept` (root-live or unknown), `local_dead`, `root_dead`, `unknown` and `acyclic` (whether
the graph after LD removal is acyclic).

## Checks

`tests/egraph-prune/check.rb` generates random e-graphs of up to 9 e-nodes and compares every result with brute force:
every subset of the e-nodes is tested against Definition 1 directly (the checker shares no code with the module).
For each graph it checks:

1. LocalPrune keeps exactly the local-live nodes.
2. The pruned graph keeps exactly the root-live nodes, and its legal extractions for the root are the same as the
   original's.
3. The exact search agrees with brute force on every node (no unknowns at this size).
4. On acyclic graphs, the linear RootPrune agrees with brute force.
5. With a budget of 1 step, root-live nodes are never removed and the legal extractions are unchanged.

`tests/egraph-prune/run.sh` runs 400 graphs by default (seed 20261204). The same checks pass on five other runs of 3000
graphs each (seeds 1 to 5; about 190 cyclic graphs per run). Mutation check: making the acyclic RootPrune skip its
reachability step, or making LocalPrune keep every node, makes the checker fail (1614 and 1792 failures on 3000 graphs).

The paper's Figure 1 examples give the expected results through the CLI: (a) removes the local-dead `f(B)`; (b)
removes the root-context-dead `f(B)` in a cyclic graph; (c) keeps every node, since its cycle is residual.

## Not done

- **Not wired into `scripts/pathb-egraph.rb`.** The Path B pass extracts greedily per `let`, with block-local
  availability and cost ties going to the input form. It does not compute a whole-graph legal extraction, so the
  root-liveness notion here has no direct place there yet. Deciding how to map a block's e-graph and its roots onto
  this model is a separate design step.
- **No benchmark.** The paper's XEG experiments (87 real e-graphs) are not reproduced; the paper's code is at
  github.com/ZenuSunB/Eclear and was not used.
- **The cyclic RootPrune is exact but exponential in the worst case.** The paper's witness-sampling procedure for large
  cyclic graphs is not implemented; its place is taken by the budget, which only makes the result more conservative.
