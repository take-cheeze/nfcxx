/* The few helpers of the CUDA SDK's old cutil.h that ISPASS-2009 LPS uses. */
#ifndef FPX_CUTIL_H
#define FPX_CUTIL_H
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cuda_runtime.h>

typedef int CUTBoolean;
#define CUTTrue 1
#define CUTFalse 0
#define CUT_SAFE_CALL(x) (x)
#define CUDA_SAFE_CALL(x) do { cudaError_t e_ = (x); if (e_ != cudaSuccess) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, cudaGetErrorString(e_)); exit(1); } } while (0)
#define CUDA_SAFE_CALL_NO_SYNC(x) CUDA_SAFE_CALL(x)
#define CUT_CHECK_ERROR(msg) CUDA_SAFE_CALL(cudaGetLastError())
#define CUT_EXIT(argc, argv) exit(0)

static inline CUTBoolean cutCheckCmdLineFlag(int argc, const char **argv, const char *flag) {
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    while (*a == '-') a++;
    if (strcmp(a, flag) == 0) return CUTTrue;
  }
  return CUTFalse;
}
static inline CUTBoolean cutGetCmdLineArgumenti(int argc, const char **argv, const char *name, int *val) {
  size_t n = strlen(name);
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    while (*a == '-') a++;
    if (strncmp(a, name, n) == 0 && a[n] == '=') { *val = atoi(a + n + 1); return CUTTrue; }
  }
  return CUTFalse;
}

struct fpx_cut_timer { std::chrono::steady_clock::time_point t0; double ms; bool on; };
static fpx_cut_timer fpx_cut_timers[16];
static inline CUTBoolean cutCreateTimer(unsigned *t) { static unsigned n; *t = n++ % 16; fpx_cut_timers[*t] = {}; return CUTTrue; }
static inline CUTBoolean cutDeleteTimer(unsigned) { return CUTTrue; }
static inline CUTBoolean cutStartTimer(unsigned t) { fpx_cut_timers[t].t0 = std::chrono::steady_clock::now(); fpx_cut_timers[t].on = true; return CUTTrue; }
static inline CUTBoolean cutStopTimer(unsigned t) {
  auto &x = fpx_cut_timers[t];
  if (x.on) x.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - x.t0).count();
  x.on = false; return CUTTrue;
}
static inline CUTBoolean cutResetTimer(unsigned t) { fpx_cut_timers[t] = {}; return CUTTrue; }
static inline float cutGetTimerValue(unsigned t) { return (float)fpx_cut_timers[t].ms; }
#endif
