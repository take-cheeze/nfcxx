// kernel_rt.h: the scheduler's entry points (kernel_rt.c), which a module's table names.
#ifndef NFCXX_KERNEL_RT_H
#define NFCXX_KERNEL_RT_H
#include "nfcxx_kernel.h"
size_t nfc_work_size(const nfc_launch *l);
int nfc_run_blocks(const nfc_launch *l, u64 first, u64 last, void *work);
#endif
