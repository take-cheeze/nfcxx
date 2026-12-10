- CUDA device checks: the check prover uses the branches before a check (`if (tid < D)`, `if (j >= ncols) break;`,
  `a && tid < ncols`) where no write of the tested register lies between (`NFCXX_CUDA_CHECK_BRANCH_FACTS=0` turns it
  off). A check that stays after a barrier, in straight code outside loops and before a shuffle, traps the warp (a vote
  of its test) instead of the thread, so ptxas does not wrap the later shuffles in divergence tests
  (`NFCXX_CUDA_CHECK_VOTE=0` keeps the thread's trap). An integer instruction that the range analysis shows always gives
  one value becomes a mov (`NFCXX_CUDA_RANGE_FOLD=0` turns it off). flash_attn_ext_vec keeps 3 of its 6 traps and
  mul_mat_vec_q's fused-gate kernel loses its 5 divergence branches (1456 -> 992 SASS instructions), and a kernel at half the SM's warps no longer gets an occupancy register cap.
