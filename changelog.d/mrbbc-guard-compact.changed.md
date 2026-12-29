- mrbbc: compact `RECV_GUARD_TABLE` (`mrbbc_garms`) rows with a 3-byte header and a shared `mrbbc_gmetas` meta palette (with an
  8-byte escape header for overflow), and index rows hot-first through `mrbbc_goffs` so frequent `mrbbc_find_and_call_guard`
  call sites pass 1-byte indices. On the Wio RPG2k world, sites with argument `< 256` rise from 944 (15.2%) to 4,848 (78.1%)
  and guard table data drops from 14,633 bytes to 12,563 bytes.
