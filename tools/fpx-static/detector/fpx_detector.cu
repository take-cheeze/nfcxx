/*
 * SPDX-FileCopyrightText: Copyright (c) 2019 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Derived from NVBit's tools/record_reg_vals/record_reg_vals.cu (BSD-3-Clause, see the
 * full notice in LICENSE-header.txt).
 *
 * fpx_detector: a GPU-FPX-style floating-point exception detector whose checks are chosen
 * per instruction by the static analysis of arXiv:2612.06994 (tools/fpx-static).
 *
 *   python3 -m fpxstatic analyze PROG --mode dfg -o flags.tsv
 *   FPX_FLAGS=flags.tsv LD_PRELOAD=.../fpx_detector.so PROG
 *
 * Environment:
 *   FPX_FLAGS  flags file (function, offset, mask). Functions it lists get the listed
 *              checks only; functions it does not list, or no file, get GPU-FPX's
 *              default: every check on every FP instruction.
 *   FPX_SUB    1 (default): also check FP32 subnormals wherever an FP32 instruction is
 *              checkable, as the paper keeps them ("FP32 subnormal ... remain fully
 *              instrumented"). 0: only where the flags put another check.
 *   FPX_REPORT file to write one line per exception site (tab separated), for scripts.
 */

#include <assert.h>
#include <mutex>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/* every tool needs to include this once */
#include "nvbit_tool.h"

/* nvbit interface file */
#include "nvbit.h"

/* for channel */
#include "utils/channel.hpp"

#include "common.h"

#define CHANNEL_SIZE (1l << 20)
#define MAX_SITES (1u << 20)

enum class RecvThreadState {
    INIT,
    WORKING,
    STOP,
    FINISHED,
};

struct CTXstate {
    ChannelDev *channel_dev = nullptr;
    ChannelHost channel_host;
    CUmodule tool_module;
    CUfunction flush_channel_func;
    uint32_t *table = nullptr; /* MAX_SITES * E_KINDS counters */
    volatile RecvThreadState recv_thread_done = RecvThreadState::INIT;
    bool need_sync = false;
};

#include "tool_func/flush_channel.c"

std::recursive_mutex mutex;
std::recursive_mutex cuda_event_mutex;
/* Guards sites and seen. Not `mutex`: nvbit_at_ctx_term holds that while it waits for the
 * receiving thread, which takes this one for each record. */
std::mutex report_mutex;
std::unordered_map<CUcontext, CTXstate *> ctx_state_map;
bool skip_callback_flag = false;

int verbose = 0;
int check_sub = 1;
std::string flags_path;
std::string report_path;

/* function name -> (offset -> mask) */
std::unordered_map<std::string, std::unordered_map<uint32_t, uint32_t>> flags;

struct Site {
    std::string func, sass, loc;
    uint32_t offset;
    bool fp64;
};
std::vector<Site> sites;
std::set<std::pair<uint32_t, uint32_t>> seen; /* (site, kind) */
std::map<std::string, uint64_t> checks;       /* inserted checks by kind */
uint64_t instrumented = 0, skipped = 0;

static const char *kind_name[E_KINDS] = {"-", "NaN", "INF", "SUB", "DIV0"};

static void load_flags(const std::string &path) {
    std::ifstream in(path);
    if (!in) {
        fprintf(stderr, "#FPX: cannot read FPX_FLAGS=%s\n", path.c_str());
        exit(1);
    }
    std::string line;
    size_t n = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string func, off, mask;
        if (!std::getline(ss, func, '\t') || !std::getline(ss, off, '\t') ||
            !std::getline(ss, mask, '\t'))
            continue;
        flags[func][(uint32_t)strtoul(off.c_str(), nullptr, 0)] =
            (uint32_t)strtoul(mask.c_str(), nullptr, 0);
        n++;
    }
    printf("#FPX: %zu instruction decisions for %zu functions from %s\n", n, flags.size(),
           path.c_str());
}

void nvbit_at_init() {
    setenv("CUDA_MANAGED_FORCE_DEVICE_ALLOC", "1", 1);
    GET_VAR_INT(verbose, "TOOL_VERBOSE", 0, "Enable verbosity inside the tool");
    GET_VAR_INT(check_sub, "FPX_SUB", 1, "Check FP32 subnormals at every checkable instruction");
    GET_VAR_STR(flags_path, "FPX_FLAGS", "Per-instruction checks from fpxstatic analyze");
    GET_VAR_STR(report_path, "FPX_REPORT", "Write exception sites to this file");
    if (!flags_path.empty()) load_flags(flags_path);
}

/* The instruction classes of GPU-FPX's detector (utility/hostutil.h): which instructions
 * get a check, and whether the value is FP64. */
static bool has(const std::string &s, const char *p) { return s.find(p) != std::string::npos; }

static int fp_class(const std::string &sass) { /* 0 none, 1 FP32, 2 FP64 */
    if (has(sass, "64H") || has(sass, "DADD") || has(sass, "DMUL") || has(sass, "DFMA"))
        return 2;
    static const char *fp32[] = {"FADD", "FFMA", "FMUL", "MUFU", "FMNMX", "FSEL", "FSET"};
    for (const char *p : fp32)
        if (has(sass, p)) return 1;
    return 0;
}

static bool is_div(const std::string &sass) {
    return has(sass, "MUFU.RCP") || has(sass, "MUFU.RSQ");
}

std::unordered_set<CUfunction> already_instrumented;

static void add_args(Instr *instr, CTXstate *ctx_state, uint32_t site, uint32_t mask, bool is64) {
    nvbit_add_call_arg_guard_pred_val(instr);
    nvbit_add_call_arg_const_val32(instr, site);
    nvbit_add_call_arg_const_val32(instr, mask);
    nvbit_add_call_arg_const_val32(instr, is64);
    nvbit_add_call_arg_const_val64(instr, (uint64_t)ctx_state->table);
    nvbit_add_call_arg_const_val64(instr, (uint64_t)ctx_state->channel_dev);
}

static void add_operand_arg(Instr *instr, const InstrType::operand_t *src) {
    if (src->type == InstrType::OperandType::REG)
        nvbit_add_call_arg_reg_val(instr, src->u.reg.num);
    else if (src->type == InstrType::OperandType::UREG)
        nvbit_add_call_arg_ureg_val(instr, src->u.reg.num);
    else
        nvbit_add_call_arg_cbank_val(instr, src->u.cbank.id, src->u.cbank.imm_offset);
}

void instrument_function_if_needed(CUcontext ctx, CUfunction func) {
    CTXstate *ctx_state = ctx_state_map[ctx];
    std::vector<CUfunction> related_functions = nvbit_get_related_functions(ctx, func);
    related_functions.push_back(func);

    for (auto f : related_functions) {
        if (!already_instrumented.insert(f).second) continue;
        std::string fname = nvbit_get_func_name(ctx, f, true); /* mangled, as cuobjdump */
        auto fl = flags.find(fname);
        const std::vector<Instr *> &instrs = nvbit_get_instrs(ctx, f);
        if (verbose)
            printf("#FPX: %s %s (%zu instructions)\n", fname.c_str(),
                   fl == flags.end() ? "all checks" : "flagged checks", instrs.size());

        for (auto instr : instrs) {
            std::string sass = instr->getSass();
            int cls = fp_class(sass);
            if (cls == 0 || instr->getNumOperands() == 0) continue;
            const InstrType::operand_t *op = instr->getOperand(0);
            if (op->type != InstrType::OperandType::REG) continue; /* FSETP, FCHK */

            uint32_t mask = FPX_NAN | FPX_INF | (is_div(sass) ? FPX_DIV0 : 0);
            if (fl != flags.end() && cls == 1) {
                auto it = fl->second.find(instr->getOffset());
                mask = it == fl->second.end() ? 0 : it->second;
            }
            if (cls == 2 || check_sub || mask) mask |= FPX_SUB;
            if (cls == 1 && !check_sub && !(mask & ~FPX_SUB)) mask = 0;
            if (mask == 0) {
                skipped++;
                continue;
            }
            if (sites.size() >= MAX_SITES) {
                fprintf(stderr, "#FPX: more than %u sites\n", MAX_SITES);
                exit(1);
            }
            /* FP32 checks are "NaN" ...; FP64 ones "NaN64" ..., kept apart like the paper's
             * FP32-only Table IV. */
            for (uint32_t k = FPX_NAN; k <= FPX_SUB; k <<= 1)
                if (mask & k)
                    checks[std::string(k == FPX_NAN ? "NaN" : k == FPX_INF ? "INF" : k == FPX_DIV0 ? "DIV0" : "SUB") +
                           (cls == 2 ? "64" : "")]++;
            checks[cls == 2 ? "FP64 instrs" : "FP32 instrs"]++;

            /* Buffers as GPU-FPX passes them; NVBit may also point the pointers elsewhere. */
            static char file_buf[256], dir_buf[5000];
            char *file = file_buf, *dir = dir_buf;
            file_buf[0] = dir_buf[0] = '\0';
            uint32_t line = 0;
            std::string loc = "?";
            bool got = nvbit_get_line_info(ctx, f, instr->getOffset(), &file, &dir, &line);
            if (got && file)
                loc = std::string(file) + ":" + std::to_string(line);
            if (verbose > 1)
                printf("#FPX: line info +0x%x: %d %s %s %u\n", instr->getOffset(), got,
                       file ? file : "(null)", dir ? dir : "(null)", line);
            uint32_t site;
            {
                std::lock_guard<std::mutex> g(report_mutex);
                site = sites.size();
                sites.push_back({fname, sass, loc, instr->getOffset(), cls == 2});
            }
            instrumented++;

            if (mask & FPX_DIV0 && instr->getNumOperands() > 1) {
                /* Before: is the operand +-0? */
                const InstrType::operand_t *src = instr->getOperand(1);
                bool can = src->type == InstrType::OperandType::REG ||
                           src->type == InstrType::OperandType::UREG ||
                           src->type == InstrType::OperandType::CBANK;
                if (can) {
                    nvbit_insert_call(instr, "fpx_check", IPOINT_BEFORE);
                    add_args(instr, ctx_state, site, FPX_DIV0, cls == 2);
                    for (int i = 0; i < 2; i++) add_operand_arg(instr, src);
                }
            }
            uint32_t after = mask & ~FPX_DIV0;
            if (after) {
                int r = op->u.reg.num;
                nvbit_insert_call(instr, "fpx_check", IPOINT_AFTER);
                add_args(instr, ctx_state, site, after, cls == 2);
                /* MUFU.RCP64H/RSQ64H write the high word: the value is (r-1, r). */
                bool hi_only = cls == 2 && has(sass, "64H");
                nvbit_add_call_arg_reg_val(instr, hi_only ? r - 1 : r);
                nvbit_add_call_arg_reg_val(instr, cls == 2 ? (hi_only ? r : r + 1) : r);
            }
        }
    }
}

void *recv_thread_fun(void *args);

void init_context_state(CUcontext ctx) {
    CTXstate *ctx_state = ctx_state_map[ctx];
    ctx_state->recv_thread_done = RecvThreadState::WORKING;
    CUDA_SAFECALL(cudaMallocManaged(&ctx_state->channel_dev, sizeof(ChannelDev)));
    CUDA_SAFECALL(cudaMalloc(&ctx_state->table, sizeof(uint32_t) * MAX_SITES * E_KINDS));
    CUDA_SAFECALL(cudaMemset(ctx_state->table, 0, sizeof(uint32_t) * MAX_SITES * E_KINDS));
    ctx_state->channel_host.init((int)ctx_state_map.size() - 1, CHANNEL_SIZE,
                                 ctx_state->channel_dev, recv_thread_fun, ctx);
    nvbit_set_tool_thread(ctx_state->channel_host.get_thread_id());
}

void nvbit_at_cuda_event(CUcontext ctx, int is_exit, nvbit_api_cuda_t cbid, const char *name,
                         void *params, CUresult *pStatus) {
    cuda_event_mutex.lock();
    if (skip_callback_flag || ctx_state_map.find(ctx) == ctx_state_map.end()) {
        cuda_event_mutex.unlock();
        return;
    }
    skip_callback_flag = true;
    CTXstate *ctx_state = ctx_state_map[ctx];

    if (cbid == API_CUDA_cuLaunch || cbid == API_CUDA_cuLaunchKernel_ptsz ||
        cbid == API_CUDA_cuLaunchGrid || cbid == API_CUDA_cuLaunchGridAsync ||
        cbid == API_CUDA_cuLaunchKernel || cbid == API_CUDA_cuLaunchKernelEx ||
        cbid == API_CUDA_cuLaunchKernelEx_ptsz || cbid == API_CUDA_cuLaunchCooperativeKernel ||
        cbid == API_CUDA_cuLaunchCooperativeKernel_ptsz) {
        CUfunction func;
        if (cbid == API_CUDA_cuLaunchKernelEx_ptsz || cbid == API_CUDA_cuLaunchKernelEx)
            func = ((cuLaunchKernelEx_params *)params)->f;
        else
            func = ((cuLaunchKernel_params *)params)->f;
        if (!is_exit) {
            ctx_state->need_sync = true;
            instrument_function_if_needed(ctx, func);
            nvbit_enable_instrumented(ctx, func, true);
        }
    }
    skip_callback_flag = false;
    cuda_event_mutex.unlock();
}

void *recv_thread_fun(void *args) {
    CUcontext ctx = (CUcontext)args;
    mutex.lock();
    CTXstate *ctx_state = ctx_state_map[ctx];
    ChannelHost *ch_host = &ctx_state->channel_host;
    mutex.unlock();
    char *recv_buffer = (char *)malloc(CHANNEL_SIZE);

    while (ctx_state->recv_thread_done == RecvThreadState::WORKING) {
        uint32_t num_recv_bytes = ch_host->recv(recv_buffer, CHANNEL_SIZE);
        uint32_t done = 0;
        while (done < num_recv_bytes) {
            reg_info_t *ri = (reg_info_t *)&recv_buffer[done];
            done += sizeof(reg_info_t);
            if (ri->cta_id_x == -1) continue;
            std::lock_guard<std::mutex> g(report_mutex);
            if (ri->site < sites.size() && seen.insert({ri->site, ri->kind}).second) {
                const Site &s = sites[ri->site];
                printf("#FPX LOC-EXCEP INFO: %s found @ %s [%s] in %s +0x%x: %s\n",
                       kind_name[ri->kind], s.loc.c_str(), s.fp64 ? "FP64" : "FP32",
                       s.func.c_str(), s.offset, s.sass.c_str());
            }
        }
    }
    free(recv_buffer);
    ctx_state->recv_thread_done = RecvThreadState::FINISHED;
    return NULL;
}

void nvbit_at_ctx_init(CUcontext ctx) {
    mutex.lock();
    CTXstate *ctx_state = new CTXstate;
    ctx_state_map[ctx] = ctx_state;
    nvbit_load_tool_module(ctx, (const void *)flush_channel_bin, &ctx_state->tool_module);
    nvbit_find_function_by_name(ctx, ctx_state->tool_module, "flush_channel",
                                &ctx_state->flush_channel_func);
    mutex.unlock();
}

void nvbit_tool_init(CUcontext ctx) {
    mutex.lock();
    init_context_state(ctx);
    mutex.unlock();
}

static void report() {
    std::lock_guard<std::mutex> g(report_mutex);
    uint64_t n[2][E_KINDS] = {};
    for (auto &p : seen) n[sites[p.first].fp64][p.second]++;
    printf("------------ fpx_detector report (%s) -----------\n",
           flags_path.empty() ? "all checks" : flags_path.c_str());
    for (int w = 0; w < 2; w++) {
        printf("--- %s Operations ---\n", w ? "FP64" : "FP32");
        printf("Total NaN found:              %lu\n", n[w][E_NAN]);
        printf("Total INF found:              %lu\n", n[w][E_INF]);
        printf("Total underflow (subnormal):  %lu\n", n[w][E_SUB]);
        printf("Total Division by 0:          %lu\n", n[w][E_DIV0]);
    }
    printf("--- Checks inserted ---\n");
    printf("Instrumented: %lu  skipped: %lu\n", instrumented, skipped);
    for (auto &c : checks) printf("%-12s %lu\n", c.first.c_str(), c.second);
    if (!report_path.empty()) {
        FILE *fp = fopen(report_path.c_str(), "w");
        if (fp) {
            fprintf(fp, "# kind\tprecision\tfunction\toffset\tlocation\tsass\n");
            for (auto &p : seen) {
                const Site &s = sites[p.first];
                fprintf(fp, "%s\t%s\t%s\t0x%x\t%s\t%s\n", kind_name[p.second],
                        s.fp64 ? "FP64" : "FP32", s.func.c_str(), s.offset, s.loc.c_str(),
                        s.sass.c_str());
            }
            fprintf(fp, "# checks");
            for (auto &c : checks) fprintf(fp, "\t%s=%lu", c.first.c_str(), c.second);
            fprintf(fp, "\tskipped=%lu\n", skipped);
            fclose(fp);
        }
    }
}

void nvbit_at_ctx_term(CUcontext ctx) {
    mutex.lock();
    skip_callback_flag = true;
    CTXstate *ctx_state = ctx_state_map[ctx];
    if (ctx_state->need_sync) {
        void *args[] = {&ctx_state->channel_dev};
        nvbit_launch_kernel(ctx, ctx_state->flush_channel_func, 1, 1, 1, 1, 1, 1, 0, nullptr,
                            args, nullptr);
        CUDA_SAFECALL(cudaDeviceSynchronize());
    }
    if (ctx_state->recv_thread_done != RecvThreadState::INIT) {
        ctx_state->recv_thread_done = RecvThreadState::STOP;
        while (ctx_state->recv_thread_done != RecvThreadState::FINISHED);
    }
    ctx_state->channel_host.destroy(false);
    cudaFree(ctx_state->channel_dev);
    cudaFree(ctx_state->table);
    skip_callback_flag = false;
    delete ctx_state;
    ctx_state_map.erase(ctx);
    report();
    mutex.unlock();
}
