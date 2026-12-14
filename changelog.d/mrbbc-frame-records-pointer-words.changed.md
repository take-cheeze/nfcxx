- mrbbc: the collector's frame record and a block's caller-frame record are sized in the target's pointer words (9 and 80),
  so a 32-bit target reserves 36 and 320 bytes of stack for them instead of 72 and 640.
