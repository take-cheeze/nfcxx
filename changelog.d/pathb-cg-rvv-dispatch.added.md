- pathb-cg `-t rv64 -V -Yd`: the loops that `-V -Y` vectorizes with the V extension test `__pathb_rvv` when they are
  entered and are the scalar loops where it is 0, so one program runs on processors with and without the extension.
  mrbbc's runtime sets the flag from `AT_HWCAP` (`MRBBC_NO_RVV` leaves it 0), and `scripts/mrbbc-codegen`'s default
  flags give it. `tests/pathb-cg/cross.sh rv64` has a round of random loops for it.
