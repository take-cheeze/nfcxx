- `scripts/lean-pathb-run.sh` names the cached `lean_lower` and runtime objects by a hash of their sources, flags
  and compiler. They were keyed by modification time in a directory shared by all checkouts, so a run could use the
  runtime built from another worktree.
