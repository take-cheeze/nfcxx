/* cl_sem: run o[i] = a[i]*b[i] + c[i] on 4096 fixed pseudo-random inputs and write a, b, c and o to OUTFILE
 * (4 x 4096 little-endian uint32), to learn what a patched instruction computes (docs/notes/pvr-probe.md, D8).
 * Usage: cl_sem OUTFILE [-bin BIN] [-dump BIN] [-src "expr"]
 *   -dump BIN  save the compiled program binary (the input of usc_patch.py)
 *   -bin BIN   run a (patched) program binary instead of compiling
 *   -src EXPR  a different right-hand side for o[i] */
#define CL_TARGET_OPENCL_VERSION 300
#define _POSIX_C_SOURCE 200809L
#include <CL/cl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FN(name) static __typeof__(&name) p_##name
FN(clGetPlatformIDs); FN(clGetDeviceIDs); FN(clCreateContext); FN(clCreateCommandQueueWithProperties);
FN(clCreateProgramWithSource); FN(clCreateProgramWithBinary); FN(clBuildProgram); FN(clGetProgramBuildInfo);
FN(clCreateKernel); FN(clSetKernelArg); FN(clCreateBuffer); FN(clEnqueueNDRangeKernel); FN(clFinish);
FN(clEnqueueReadBuffer); FN(clGetProgramInfo);
#define CLC(x) do { cl_int e_ = (x); if (e_) { printf("error %s = %d\n", #x, e_); exit(1); } } while (0)
#define N 4096
int main(int argc, char **argv)
{
	if (argc < 2) {
		printf("usage: cl_sem OUTFILE [-bin BIN] [-dump BIN] [-src EXPR]\n");
		return 2;
	}
	const char *outf = argv[1], *bin = NULL, *dump = NULL, *expr = "a[i] * b[i] + c[i]";
	for (int i = 2; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "-bin")) bin = argv[i + 1];
		else if (!strcmp(argv[i], "-dump")) dump = argv[i + 1];
		else if (!strcmp(argv[i], "-src")) expr = argv[i + 1];
	}
	void *h = dlopen("/vendor/lib64/libPVROCL.so", RTLD_NOW);
#define L(n) p_##n = (__typeof__(p_##n))dlsym(h, #n)
	L(clGetPlatformIDs); L(clGetDeviceIDs); L(clCreateContext); L(clCreateCommandQueueWithProperties);
	L(clCreateProgramWithSource); L(clCreateProgramWithBinary); L(clBuildProgram); L(clGetProgramBuildInfo);
	L(clCreateKernel); L(clSetKernelArg); L(clCreateBuffer); L(clEnqueueNDRangeKernel); L(clFinish);
	L(clEnqueueReadBuffer); L(clGetProgramInfo);
	cl_platform_id pl; cl_device_id dev; cl_int err;
	CLC(p_clGetPlatformIDs(1, &pl, NULL));
	CLC(p_clGetDeviceIDs(pl, CL_DEVICE_TYPE_ALL, 1, &dev, NULL));
	cl_context ctx = p_clCreateContext(NULL, 1, &dev, NULL, NULL, &err); CLC(err);
	cl_command_queue q = p_clCreateCommandQueueWithProperties(ctx, dev, NULL, &err); CLC(err);
	cl_program prog;
	if (bin) {
		static unsigned char buf[1 << 20];
		FILE *f = fopen(bin, "rb"); size_t n = fread(buf, 1, sizeof buf, f); fclose(f);
		const unsigned char *bp = buf; cl_int st;
		prog = p_clCreateProgramWithBinary(ctx, 1, &dev, &n, &bp, &st, &err); CLC(err);
	} else {
		static char src[1024];
		snprintf(src, sizeof src, "__kernel void sem(__global const uint *a, __global const uint *b, __global const uint *c, __global uint *o)\n{ uint i = get_global_id(0); o[i] = %s; }\n", expr);
		const char *sp = src;
		prog = p_clCreateProgramWithSource(ctx, 1, &sp, NULL, &err); CLC(err);
	}
	if (p_clBuildProgram(prog, 1, &dev, "", NULL, NULL)) {
		static char log[8192]; p_clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sizeof log, log, NULL);
		printf("build failed: %s\n", log); return 1;
	}
	if (dump) {
		size_t bs; p_clGetProgramInfo(prog, CL_PROGRAM_BINARY_SIZES, sizeof bs, &bs, NULL);
		unsigned char *b = malloc(bs), *bp = b; p_clGetProgramInfo(prog, CL_PROGRAM_BINARIES, sizeof bp, &bp, NULL);
		FILE *f = fopen(dump, "wb"); fwrite(b, 1, bs, f); fclose(f);
	}
	static cl_uint in[3][N], o[N];
	unsigned long long s = 0x9e3779b97f4a7c15ull;
	for (int k = 0; k < 3; k++)
		for (int i = 0; i < N; i++) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; in[k][i] = (cl_uint)(s >> 11); }
	in[0][0] = 0x04030201; in[1][0] = 0x08070605; in[2][0] = 0;           /* easy cases first */
	in[0][1] = 0x04030201; in[1][1] = 0x08070605; in[2][1] = 0x1000;
	in[0][2] = 0xffffffff; in[1][2] = 0xffffffff; in[2][2] = 0;
	in[0][3] = 0x00000001; in[1][3] = 0x00000001; in[2][3] = 0;
	cl_mem m[4];
	for (int k = 0; k < 3; k++) { m[k] = p_clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof in[k], in[k], &err); CLC(err); }
	m[3] = p_clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, sizeof o, NULL, &err); CLC(err);
	cl_kernel kern = p_clCreateKernel(prog, "sem", &err); CLC(err);
	for (int k = 0; k < 4; k++) CLC(p_clSetKernelArg(kern, k, sizeof m[k], &m[k]));
	size_t g = N, l = 64;
	CLC(p_clEnqueueNDRangeKernel(q, kern, 1, NULL, &g, &l, 0, NULL, NULL));
	CLC(p_clFinish(q));
	CLC(p_clEnqueueReadBuffer(q, m[3], CL_TRUE, 0, sizeof o, o, 0, NULL, NULL));
	FILE *f = fopen(outf, "wb"); fwrite(in, 1, sizeof in, f); fwrite(o, 1, sizeof o, f); fclose(f);
	printf("ok: o[0..3] = %08x %08x %08x %08x\n", o[0], o[1], o[2], o[3]);
	return 0;
}
