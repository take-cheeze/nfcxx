- mrbbc: the one-argument builtins of a `send(name, *args, &block)` with a name known only at run time answer from a runtime
  table (`mrbbc_send1_dyn`) instead of a lowered branch each, and an Array's `sort_by`, `group_by`, `min_by` and `max_by` run
  in the runtime too. 41 such sites: 53,350 to 9,249 IR lines, 3.2 s to 1.6 s to build (70,859 and 4.3 s before the tables).
