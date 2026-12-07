/*
 * SPDX-FileCopyrightText: Copyright (c) 2019 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Derived from NVBit's tools/record_reg_vals/inject_funcs.cu (BSD-3-Clause, see the full
 * notice in LICENSE-header.txt). The checks follow GPU-FPX's detector (LLNL/GPU-FPX:
 * NaN, INF and subnormal on the destination register after the instruction, a device-side
 * table so that each (site, exception) pair is sent to the host once). DIV0 is checked on
 * the source operand of MUFU.RCP/RSQ before it runs, so that a subnormal operand the
 * hardware flushes to zero gives INF, not DIV0, as in the paper's Table V (histo).
 * Changes for fpx-static: the checks done at a site are a mask chosen per instruction by
 * the static analysis.
 */

#include <stdint.h>
#include <stdio.h>

#include "utils/utils.h"

/* for channel */
#include "utils/channel.hpp"

#include "common.h"

__device__ __forceinline__ uint32_t fpx_kind32(uint32_t v, uint32_t mask) {
    uint32_t e = (v >> 23) & 0xff, m = v & 0x7fffff;
    if (e == 0xff && m != 0) return (mask & FPX_NAN) ? E_NAN : 0;
    if (e == 0xff) return (mask & FPX_INF) ? E_INF : 0;
    if (e == 0 && m != 0) return (mask & FPX_SUB) ? E_SUB : 0;
    return 0;
}

__device__ __forceinline__ uint32_t fpx_kind64(uint64_t v, uint32_t mask) {
    uint64_t e = (v >> 52) & 0x7ff, m = v & 0xfffffffffffffull;
    if (e == 0x7ff && m != 0) return (mask & FPX_NAN) ? E_NAN : 0;
    if (e == 0x7ff) return (mask & FPX_INF) ? E_INF : 0;
    if (e == 0 && m != 0) return (mask & FPX_SUB) ? E_SUB : 0;
    return 0;
}

/* After the instruction: NaN, INF, SUB of the destination (lo, hi for FP64), as GPU-FPX.
 * Before a MUFU.RCP/RSQ (mask == FPX_DIV0): DIV0 when the source operand is +-0, the
 * IEEE 754 divideByZero case. For RCP64H/RSQ64H the operand is the high word only. */
extern "C" __device__ __noinline__ void fpx_check(int pred, uint32_t site, uint32_t mask,
                                                  uint32_t is64, uint64_t ptable,
                                                  uint64_t pchannel_dev, uint32_t lo,
                                                  uint32_t hi) {
    if (!pred) {
        return;
    }
    uint32_t kind;
    if (mask == FPX_DIV0)
        kind = (lo & 0x7fffffff) == 0 ? E_DIV0 : 0;
    else
        kind = is64 ? fpx_kind64(((uint64_t)hi << 32) | lo, mask) : fpx_kind32(lo, mask);

    const int active_mask = __ballot_sync(__activemask(), 1);
    const int laneid = get_laneid();
    const int first_laneid = __ffs(active_mask) - 1;
    if (__ballot_sync(active_mask, kind != 0) == 0) {
        return; /* the common case: nothing to report */
    }

    /* Each lane claims its (site, kind) slot; only the first claim is reported. */
    uint32_t *table = (uint32_t *)ptable;
    bool first = kind != 0 && atomicAdd(&table[site * E_KINDS + kind], 1u) == 0;
    uint32_t report = __ballot_sync(active_mask, first);
    while (report) {
        int lane = __ffs(report) - 1;
        report &= report - 1;
        uint32_t k = __shfl_sync(active_mask, kind, lane);
        uint32_t vlo = __shfl_sync(active_mask, lo, lane);
        uint32_t vhi = __shfl_sync(active_mask, hi, lane);
        if (laneid == first_laneid) {
            reg_info_t ri;
            ri.cta_id_x = get_ctaid().x;
            ri.site = site;
            ri.kind = k;
            ri.value_lo = vlo;
            ri.value_hi = vhi;
            ChannelDev *channel_dev = (ChannelDev *)pchannel_dev;
            channel_dev->push(&ri, sizeof(reg_info_t));
        }
    }
}
