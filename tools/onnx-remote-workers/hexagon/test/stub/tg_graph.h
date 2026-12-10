// Declarations-only stand-in for the qaic-generated tg_graph.h (build.sh makes the real one from the tg_graph.idl that
// scripts/uopgen/targets/dsp_graph.rb emits), for syntax-checking remote_hexagon_worker.cpp without the SDK. check.sh checks
// that every method of that IDL is declared here.
#pragma once
#include <stdint.h>
#include "remote.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef uint8_t uint8;
typedef uint64_t uint64;
int tg_graph_open(const char* uri, remote_handle64* h);
int tg_graph_close(remote_handle64 h);
int tg_graph_load(remote_handle64 _h, int offset, int total, const uint8* chunk, int chunkLen);
int tg_graph_run(remote_handle64 _h, int start, int count, int threads, int flags, const uint8* input, int inputLen, uint8* output,
                 int outputLen, uint64* times, int timesLen);
#ifdef __cplusplus
}
#endif
