/* cl_gemm: int8 GEMM throughput on OpenCL, C[M][N] = A[M][K] * B[K][N], int8 inputs, int32 outputs
 * (docs/notes/pvr-probe.md, section D10).
 *
 * Usage: cl_gemm [-lib PATH] [-m M] [-n N] [-k K] [-tm TM] [-tn TN] [-l LX,LY] [-pad P] [-t NAME,...]
 *                [-dump DIR] [-bin FILE] [-r REPS]
 *
 * A is row-major M x K, B is stored transposed (N x K), so both are read along K 16 bytes (a uint4) at a time.
 * -pad P (0..6) adds P differing integer copies of the loop behind `if (N == 0xffffffff)`, which never runs: only
 * to make the program larger, as room to splice other code into (the closed compiler re-rolls an unrolled K loop).
 * Work-item (x, y) computes the TM x TN block of C at row y*TM, column x*TN. Variants differ only in how 4
 * bytes of A are multiplied with 4 bytes of B and accumulated:
 *   f32   convert_float4(as_char4) both, acc += dot(fa, fb)  (float accumulator: exact while |acc| < 2^24)
 *   h16   the same in half precision: speed only, the products round (reported as max error)
 *   dot   acc += dot_4x8packed_ss_int(a, b)                   (cl_khr_integer_dot_product)
 *   i32   convert_int4(as_char4) both, integer multiply-adds
 *   u64   no unpacking in the loop: two int8 multiply-adds per 32x32->64-bit integer multiply-add (SWAR). The host
 *         offsets each value by 128 (to 0..255) and packs each pair of K values into one uint, A as a0 + a1*2^24
 *         and B as b1 + b0*2^24, so bits 24..47 of their 64-bit product are a0*b0 + a1*b1. Each work-item sums
 *         128 pairs in a 64-bit accumulator, adds those bits to a uint, and at the end takes the offsets back
 *         out with the host's row sums of A and Bt. The packed inputs are twice the size.
 * GMAC/s is M*N*K over the median of REPS runs (after a second of warm-up), on the CPU clock.
 * The result is checked against the CPU on 4096 sampled elements of C.
 * -dump DIR writes each variant's program binary to DIR/NAME.bin; -bin FILE runs FILE instead of the source
 * (with -t naming the one variant whose arguments it takes). */
#define CL_TARGET_OPENCL_VERSION 300
#define _POSIX_C_SOURCE 200809L
#include <CL/cl.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FN(name) static __typeof__(&name) p_##name
FN(clGetPlatformIDs); FN(clGetDeviceIDs); FN(clGetDeviceInfo); FN(clCreateContext); FN(clCreateCommandQueueWithProperties);
FN(clCreateProgramWithSource); FN(clBuildProgram); FN(clGetProgramBuildInfo); FN(clCreateKernel); FN(clSetKernelArg);
FN(clCreateBuffer); FN(clEnqueueNDRangeKernel); FN(clFinish); FN(clReleaseKernel); FN(clReleaseProgram);
FN(clGetProgramInfo); FN(clCreateProgramWithBinary); FN(clEnqueueReadBuffer); FN(clEnqueueWriteBuffer);

static double now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}
static int cmpd(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

#define CLC(call)                                                                          \
	do {                                                                               \
		cl_int e_ = (call);                                                        \
		if (e_ != CL_SUCCESS) {                                                    \
			printf("error: %s = %d (line %d)\n", #call, e_, __LINE__);         \
			exit(1);                                                           \
		}                                                                          \
	} while (0)

/* ACC: accumulator type; PREP(v, w): one 4-byte word w of a uint4 into the per-word operand v;
 * MAC(acc, x, y): acc += 4 products of two operands; OUTV(acc): to int. */
static const char *kernel_src =
	"#if defined(V_F32)\n"
	"#define ACC float\n#define OP float4\n#define PREP(w) convert_float4(as_char4(w))\n"
	"#define MAC(acc, x, y) acc += dot(x, y)\n#define OUTV(acc) convert_int_rte(acc)\n"
	"#elif defined(V_H16)\n"
	"#pragma OPENCL EXTENSION cl_khr_fp16 : enable\n"
	"#define ACC half\n#define OP half4\n#define PREP(w) convert_half4(as_char4(w))\n"
	"#define MAC(acc, x, y) acc += dot(x, y)\n#define OUTV(acc) convert_int_rte((float)acc)\n"
	"#elif defined(V_DOT)\n"
	"#define ACC int\n#define OP uint\n#define PREP(w) (w)\n"
	"#define MAC(acc, x, y) acc += dot_4x8packed_ss_int(x, y)\n#define OUTV(acc) (acc)\n"
	"#else\n"
	"#define ACC int\n#define OP int4\n#define PREP(w) convert_int4(as_char4(w))\n"
	"#define MAC(acc, p, q) acc += p.x * q.x + p.y * q.y + p.z * q.z + p.w * q.w\n#define OUTV(acc) (acc)\n"
	"#endif\n"
	"__kernel void gemm(__global const uint4 *A, __global const uint4 *Bt, __global int *C, uint K16, uint N)\n"
	"{\n"
	"  uint n0 = get_global_id(0) * TN, m0 = get_global_id(1) * TM;\n"
	"  ACC acc[TM][TN];\n"
	"#pragma unroll\n  for (int i = 0; i < TM; ++i)\n#pragma unroll\n    for (int j = 0; j < TN; ++j) acc[i][j] = 0;\n"
	"  __global const uint4 *pa = A + m0 * K16, *pb = Bt + n0 * K16;\n"
	"  for (uint kk = 0; kk < K16; ++kk) {\n"
	"    uint4 a[TM], b[TN];\n"
	"#pragma unroll\n    for (int i = 0; i < TM; ++i) a[i] = pa[i * K16 + kk];\n"
	"#pragma unroll\n    for (int j = 0; j < TN; ++j) b[j] = pb[j * K16 + kk];\n"
	"#define WORD(c) { OP x[TM], y[TN];\\\n"
	"    _Pragma(\"unroll\") for (int i = 0; i < TM; ++i) x[i] = PREP(a[i].c);\\\n"
	"    _Pragma(\"unroll\") for (int j = 0; j < TN; ++j) y[j] = PREP(b[j].c);\\\n"
	"    _Pragma(\"unroll\") for (int i = 0; i < TM; ++i)\\\n"
	"    _Pragma(\"unroll\") for (int j = 0; j < TN; ++j) MAC(acc[i][j], x[i], y[j]); }\n"
	"    WORD(x) WORD(y) WORD(z) WORD(w)\n"
	"  }\n"
	"#pragma unroll\n  for (int i = 0; i < TM; ++i)\n#pragma unroll\n"
	"    for (int j = 0; j < TN; ++j) C[(m0 + i) * N + n0 + j] = OUTV(acc[i][j]);\n"
	"#define PADCOPY(s) { int r[TM][TN];\\\n"
	"    _Pragma(\"unroll\") for (int i = 0; i < TM; ++i) _Pragma(\"unroll\") for (int j = 0; j < TN; ++j) r[i][j] = 0;\\\n"
	"    for (uint kk = 0; kk < K16; ++kk) {\\\n"
	"      _Pragma(\"unroll\") for (int i = 0; i < TM; ++i) _Pragma(\"unroll\") for (int j = 0; j < TN; ++j) {\\\n"
	"        int4 p = convert_int4(as_char4(pa[i * K16 + kk].x)), q = convert_int4(as_char4(pb[j * K16 + kk].y)) * s;\\\n"
	"        int4 p2 = convert_int4(as_char4(pa[i * K16 + kk].z)), q2 = convert_int4(as_char4(pb[j * K16 + kk].w)) ^ s;\\\n"
	"        r[i][j] = r[i][j] * (s | 1) + p.x * q.y + p.y * q.z + p.z * q.w + p.w * q.x + p2.x * q2.w + p2.w * q2.y; } }\\\n"
	"    _Pragma(\"unroll\") for (int i = 0; i < TM; ++i) _Pragma(\"unroll\") for (int j = 0; j < TN; ++j)\\\n"
	"      C[(m0 + j) * N + n0 + i + s] = r[i][j] + s; }\n"
	"  if (N == 0xffffffffu) {\n"
	"#if PAD >= 1\n    PADCOPY(3)\n#endif\n#if PAD >= 2\n    PADCOPY(5)\n#endif\n#if PAD >= 3\n    PADCOPY(7)\n#endif\n"
	"#if PAD >= 4\n    PADCOPY(11)\n#endif\n#if PAD >= 5\n    PADCOPY(13)\n#endif\n#if PAD >= 6\n    PADCOPY(17)\n#endif\n"
	"  }\n"
	"}\n";

/* u64: A and Bt hold one uint per pair of K values (K16 is still K/16, so a row is 2*K16 uint4); SA and SB are
 * the row sums of the original A and Bt. Chunks of 32 uint4 (128 pairs) keep both 24-bit lanes in range:
 * a0*b0 + a1*b1 <= 2*255^2 < 2^17 a pair, and the low lane a0*b1 < 2^16. Unsigned, so `(ulong)x * y` has no
 * sign-extension terms. */
static const char *kernel_u64_src =
	"__kernel void gemm(__global const uint4 *A, __global const uint4 *Bt, __global int *C, uint K16, uint N,\n"
	"                   __global const int *SA, __global const int *SB)\n"
	"{\n"
	"  uint n0 = get_global_id(0) * TN, m0 = get_global_id(1) * TM, K8 = 2 * K16;\n"
	"  uint acc[TM][TN];\n"
	"#pragma unroll\n  for (int i = 0; i < TM; ++i)\n#pragma unroll\n    for (int j = 0; j < TN; ++j) acc[i][j] = 0;\n"
	"  __global const uint4 *pa = A + m0 * K8, *pb = Bt + n0 * K8;\n"
	"  for (uint k0 = 0; k0 < K8; k0 += 32) {\n"
	"    ulong s[TM][TN];\n"
	"#pragma unroll\n    for (int i = 0; i < TM; ++i)\n#pragma unroll\n      for (int j = 0; j < TN; ++j) s[i][j] = 0;\n"
	"    uint ke = min(k0 + 32, K8);\n"
	"    for (uint kk = k0; kk < ke; ++kk) {\n"
	"      uint4 a[TM], b[TN];\n"
	"#pragma unroll\n      for (int i = 0; i < TM; ++i) a[i] = pa[i * K8 + kk];\n"
	"#pragma unroll\n      for (int j = 0; j < TN; ++j) b[j] = pb[j * K8 + kk];\n"
	"#pragma unroll\n      for (int i = 0; i < TM; ++i)\n#pragma unroll\n        for (int j = 0; j < TN; ++j)\n"
	"          s[i][j] += (ulong)a[i].x * b[j].x + (ulong)a[i].y * b[j].y + (ulong)a[i].z * b[j].z + (ulong)a[i].w * b[j].w;\n"
	"    }\n"
	"#pragma unroll\n    for (int i = 0; i < TM; ++i)\n#pragma unroll\n      for (int j = 0; j < TN; ++j)\n"
	"        acc[i][j] += (uint)(s[i][j] >> 24) & 0xffffffu;\n"
	"  }\n"
	"#pragma unroll\n  for (int i = 0; i < TM; ++i)\n#pragma unroll\n"
	"    for (int j = 0; j < TN; ++j)\n"
	"      C[(m0 + i) * N + n0 + j] = (int)acc[i][j] - 128 * (SA[m0 + i] + SB[n0 + j]) - (int)(16384 * 16 * K16);\n"
	"}\n";

struct var { const char *name, *def; int exact, packed; };
static const struct var vars[] = {
	{ "f32", "-DV_F32", 1, 0 }, { "h16", "-DV_H16", 0, 0 }, { "dot", "-DV_DOT", 1, 0 }, { "i32", "-DV_I32", 1, 0 },
	{ "u64", "", 1, 1 },
};

static uint32_t rng = 12345;
static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

int main(int argc, char **argv)
{
	const char *lib = "/vendor/lib64/libPVROCL.so", *tests = "all", *dump = NULL, *binfile = NULL;
	unsigned M = 1024, N = 1024, K = 1024, tm = 4, tn = 4, reps = 7, pad = 0;
	size_t lsz[2] = { 16, 4 };
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "-lib")) lib = argv[i + 1];
		else if (!strcmp(argv[i], "-m")) M = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-n")) N = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-k")) K = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-tm")) tm = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-tn")) tn = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-pad")) pad = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-r")) reps = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-l")) sscanf(argv[i + 1], "%zu,%zu", &lsz[0], &lsz[1]);
		else if (!strcmp(argv[i], "-t")) tests = argv[i + 1];
		else if (!strcmp(argv[i], "-dump")) dump = argv[i + 1];
		else if (!strcmp(argv[i], "-bin")) binfile = argv[i + 1];
		else {
			printf("usage: cl_gemm [-lib PATH] [-m M] [-n N] [-k K] [-tm TM] [-tn TN] [-l LX,LY] [-t NAME,...] "
			       "[-pad P] [-dump DIR] [-bin FILE] [-r REPS]\n");
			return 2;
		}
	}
	if (K % 16 || pad > 6 || N % tn || M % tm || (N / tn) % lsz[0] || (M / tm) % lsz[1] || reps < 1 || reps > 63) {
		printf("error: K must be a multiple of 16, N of TN*LX, M of TM*LY, PAD at most 6\n");
		return 2;
	}
	void *h = dlopen(lib, RTLD_NOW);
	if (!h) {
		printf("error: dlopen %s: %s\n", lib, dlerror());
		return 1;
	}
#define LOAD(name)                                                       \
	do {                                                             \
		p_##name = (__typeof__(p_##name))dlsym(h, #name);        \
		if (!p_##name) {                                         \
			printf("error: no %s in %s\n", #name, lib);      \
			return 1;                                        \
		}                                                        \
	} while (0)
	LOAD(clGetPlatformIDs); LOAD(clGetDeviceIDs); LOAD(clGetDeviceInfo); LOAD(clCreateContext);
	LOAD(clCreateCommandQueueWithProperties); LOAD(clCreateProgramWithSource); LOAD(clBuildProgram);
	LOAD(clGetProgramBuildInfo); LOAD(clCreateKernel); LOAD(clSetKernelArg); LOAD(clCreateBuffer);
	LOAD(clEnqueueNDRangeKernel); LOAD(clFinish); LOAD(clReleaseKernel); LOAD(clReleaseProgram); LOAD(clGetProgramInfo);
	LOAD(clCreateProgramWithBinary); LOAD(clEnqueueReadBuffer); LOAD(clEnqueueWriteBuffer);

	cl_platform_id plat;
	cl_device_id dev;
	CLC(p_clGetPlatformIDs(1, &plat, NULL));
	CLC(p_clGetDeviceIDs(plat, CL_DEVICE_TYPE_ALL, 1, &dev, NULL));
	char name[256], ver[256];
	p_clGetDeviceInfo(dev, CL_DEVICE_NAME, sizeof name, name, NULL);
	p_clGetDeviceInfo(dev, CL_DRIVER_VERSION, sizeof ver, ver, NULL);
	printf("info: %s, driver %s; M=%u N=%u K=%u tile %ux%u local %zux%zu pad %u\n", name, ver, M, N, K, tm, tn, lsz[0],
	       lsz[1], pad);

	int8_t *A = malloc((size_t)M * K), *Bt = malloc((size_t)N * K);
	int32_t *C = malloc((size_t)M * N * 4);
	for (size_t i = 0; i < (size_t)M * K; i++) A[i] = (int8_t)rnd();
	for (size_t i = 0; i < (size_t)N * K; i++) Bt[i] = (int8_t)rnd();

	cl_int err;
	cl_context ctx = p_clCreateContext(NULL, 1, &dev, NULL, NULL, &err);
	CLC(err);
	cl_command_queue q = p_clCreateCommandQueueWithProperties(ctx, dev, NULL, &err);
	CLC(err);
	cl_mem bA = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY, (size_t)M * K, NULL, &err);
	CLC(err);
	cl_mem bB = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY, (size_t)N * K, NULL, &err);
	CLC(err);
	cl_mem bC = p_clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, (size_t)M * N * 4, NULL, &err);
	CLC(err);
	CLC(p_clEnqueueWriteBuffer(q, bA, CL_TRUE, 0, (size_t)M * K, A, 0, NULL, NULL));
	CLC(p_clEnqueueWriteBuffer(q, bB, CL_TRUE, 0, (size_t)N * K, Bt, 0, NULL, NULL));
	/* u64's packed copies: one uint per pair of K values, offset to 0..255; and the row sums */
	uint32_t *A2 = malloc((size_t)M * K * 2), *B2 = malloc((size_t)N * K * 2);
	int32_t *SA = calloc(M, 4), *SB = calloc(N, 4);
	for (size_t r = 0; r < M; r++)
		for (size_t j = 0; j < K / 2; j++) {
			const int8_t *x = A + r * K + 2 * j;
			A2[r * K / 2 + j] = (uint32_t)(x[0] + 128) + ((uint32_t)(x[1] + 128) << 24);
			SA[r] += x[0] + x[1];
		}
	for (size_t r = 0; r < N; r++)
		for (size_t j = 0; j < K / 2; j++) {
			const int8_t *x = Bt + r * K + 2 * j;
			B2[r * K / 2 + j] = (uint32_t)(x[1] + 128) + ((uint32_t)(x[0] + 128) << 24);
			SB[r] += x[0] + x[1];
		}
	cl_mem bSA = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, (size_t)M * 4, SA, &err);
	CLC(err);
	cl_mem bSB = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, (size_t)N * 4, SB, &err);
	CLC(err);
	cl_mem bA2 = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY, (size_t)M * K * 2, NULL, &err);
	CLC(err);
	cl_mem bB2 = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY, (size_t)N * K * 2, NULL, &err);
	CLC(err);
	CLC(p_clEnqueueWriteBuffer(q, bA2, CL_TRUE, 0, (size_t)M * K * 2, A2, 0, NULL, NULL));
	CLC(p_clEnqueueWriteBuffer(q, bB2, CL_TRUE, 0, (size_t)N * K * 2, B2, 0, NULL, NULL));

	for (size_t t = 0; t < sizeof vars / sizeof vars[0]; t++) {
		const struct var *v = &vars[t];
		char list[256], tag[64];
		snprintf(list, sizeof list, ",%s,", tests);
		snprintf(tag, sizeof tag, ",%s,", v->name);
		if (strcmp(tests, "all") && !strstr(list, tag))
			continue;
		cl_program prog;
		char opts[256];
		if (binfile) {
			FILE *bf = fopen(binfile, "rb");
			if (!bf) {
				printf("error: open %s\n", binfile);
				return 1;
			}
			static unsigned char bbuf[1 << 20];
			size_t blen = fread(bbuf, 1, sizeof bbuf, bf);
			fclose(bf);
			const unsigned char *bptr = bbuf;
			cl_int bst = 0;
			prog = p_clCreateProgramWithBinary(ctx, 1, &dev, &blen, &bptr, &bst, &err);
			printf("info: binary %s (%zu bytes): create err %d status %d\n", binfile, blen, err, bst);
			CLC(err);
			opts[0] = 0;
		} else {
			prog = p_clCreateProgramWithSource(ctx, 1, v->packed ? &kernel_u64_src : &kernel_src, NULL, &err);
			CLC(err);
			snprintf(opts, sizeof opts, "-cl-std=CL3.0 %s -DTM=%u -DTN=%u -DPAD=%u", v->def, tm, tn, pad);
		}
		if (p_clBuildProgram(prog, 1, &dev, opts, NULL, NULL) != CL_SUCCESS) {
			static char log[16384];
			p_clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sizeof log, log, NULL);
			printf("result: %-5s build failed: %.600s\n", v->name, log);
			p_clReleaseProgram(prog);
			continue;
		}
		if (dump) {
			size_t bs = 0;
			p_clGetProgramInfo(prog, CL_PROGRAM_BINARY_SIZES, sizeof bs, &bs, NULL);
			unsigned char *bin = malloc(bs ? bs : 1), *bp = bin;
			p_clGetProgramInfo(prog, CL_PROGRAM_BINARIES, sizeof bp, &bp, NULL);
			char path[512];
			snprintf(path, sizeof path, "%s/%s.bin", dump, v->name);
			FILE *f = fopen(path, "wb");
			if (f) {
				fwrite(bin, 1, bs, f);
				fclose(f);
			}
			free(bin);
		}
		cl_kernel kern = p_clCreateKernel(prog, "gemm", &err);
		CLC(err);
		cl_uint k16 = K / 16, nn = N;
		CLC(p_clSetKernelArg(kern, 0, sizeof bA, v->packed ? &bA2 : &bA));
		CLC(p_clSetKernelArg(kern, 1, sizeof bB, v->packed ? &bB2 : &bB));
		CLC(p_clSetKernelArg(kern, 2, sizeof bC, &bC));
		CLC(p_clSetKernelArg(kern, 3, sizeof k16, &k16));
		CLC(p_clSetKernelArg(kern, 4, sizeof nn, &nn));
		if (v->packed) {
			CLC(p_clSetKernelArg(kern, 5, sizeof bSA, &bSA));
			CLC(p_clSetKernelArg(kern, 6, sizeof bSB, &bSB));
		}
		size_t gsz[2] = { N / tn, M / tm };
		memset(C, 0x55, (size_t)M * N * 4);
		CLC(p_clEnqueueWriteBuffer(q, bC, CL_TRUE, 0, (size_t)M * N * 4, C, 0, NULL, NULL));
		for (double w0 = now_us(); now_us() - w0 < 1000000;) {
			CLC(p_clEnqueueNDRangeKernel(q, kern, 2, NULL, gsz, lsz, 0, NULL, NULL));
			CLC(p_clFinish(q));
		}
		double s[64];
		for (unsigned r = 0; r < reps; r++) {
			double t0 = now_us();
			CLC(p_clEnqueueNDRangeKernel(q, kern, 2, NULL, gsz, lsz, 0, NULL, NULL));
			CLC(p_clFinish(q));
			s[r] = now_us() - t0;
		}
		qsort(s, reps, sizeof *s, cmpd);
		double med = s[reps / 2];
		CLC(p_clEnqueueReadBuffer(q, bC, CL_TRUE, 0, (size_t)M * N * 4, C, 0, NULL, NULL));
		unsigned bad = 0;
		long long maxerr = 0;
		uint32_t save = rng;
		rng = 777;
		for (int s_ = 0; s_ < 4096; s_++) {
			unsigned m = rnd() % M, n = rnd() % N;
			int32_t ref = 0;
			for (unsigned k = 0; k < K; k++)
				ref += (int32_t)A[(size_t)m * K + k] * Bt[(size_t)n * K + k];
			long long d = (long long)C[(size_t)m * N + n] - ref;
			if (d < 0)
				d = -d;
			if (d > maxerr)
				maxerr = d;
			if (d)
				bad++;
		}
		rng = save;
		double macs = (double)M * N * K;
		printf("result: %-5s %7.2f GMAC/s  %8.0f us  check: %s (%u/4096 differ, max |err| %lld)\n", v->name,
		       macs / (med * 1e3), med, bad == 0 ? "ok" : v->exact ? "FAIL" : "inexact", bad, maxerr);
		p_clReleaseKernel(kern);
		p_clReleaseProgram(prog);
	}
	printf("done\n");
	return 0;
}
