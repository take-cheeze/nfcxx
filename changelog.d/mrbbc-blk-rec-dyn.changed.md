mrbbc: with compact sends a literal block given to a call whose callee is found at run time stays a record of the caller's
frame when that callee only yields it: a program method the lowering marked in the new `mrbbc_yield_only` table, `Integer#times`,
`fetch`'s block, or an iterator of a plain Array or a Hash (BLK_REC_DYN; `--no-blk-rec-dyn` turns it off). Any other callee
gets a closure of the heap as before. In the pinned Discourse world a round of 32 pages makes about a third fewer closures
and a quarter fewer heap frames.
