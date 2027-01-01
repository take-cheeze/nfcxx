mrbbc: a literal block is also a record of its caller's frame at a site inside a block body (with compact sends) and at a
site in a body with `rescue` or `ensure` (BLK_REC_WIDE; `--no-blk-rec-wide` turns it off). A region's function now holds
the record, and the block register is made nil after the region's protect call.
