/*
 * SPDX-FileCopyrightText: Copyright (c) 2019 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Derived from NVBit's tools/record_reg_vals/common.h (BSD-3-Clause, see the full notice
 * in LICENSE-header.txt). Changes for fpx-static: the record carries one exception.
 */
#ifndef FPX_COMMON_H
#define FPX_COMMON_H
#include <stdint.h>

/* Check bits, as in the flags file of `python3 -m fpxstatic analyze`, plus SUB. */
enum { FPX_NAN = 1, FPX_INF = 2, FPX_DIV0 = 4, FPX_SUB = 8 };
/* Exception kinds, GPU-FPX's numbering (E_NAN=1 ...). */
enum { E_NAN = 1, E_INF = 2, E_SUB = 3, E_DIV0 = 4, E_KINDS = 5 };

/* One newly seen (site, exception) pair, sent from the GPU to the host. cta_id_x == -1
 * marks the end of a kernel (pushed by flush_channel). */
typedef struct {
    int32_t cta_id_x;
    uint32_t site;
    uint32_t kind;
    uint32_t value_lo;
    uint32_t value_hi;
} reg_info_t;
#endif
