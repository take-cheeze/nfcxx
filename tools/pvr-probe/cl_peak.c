/* cl_peak: OpenCL peak ALU throughput, focused on 8-bit dot products (docs/notes/pvr-probe.md, section D).
 *
 * Usage: cl_peak [-lib PATH] [-n GLOBAL] [-l LOCAL] [-k K] [-u UNROLL] [-c CHAINS] [-t NAME,...] [-dump DIR]
 *
 * libOpenCL is loaded with dlopen (default /vendor/lib64/libPVROCL.so; Android ships no ICD loader), so the
 * program builds without an OpenCL library. Each variant runs CHAINS independent dependency chains of a 128-bit
 * vector op, repeated UNROLL times per loop iteration; throughput is the slope between k and 2k iterations, on
 * the CPU clock after a second of warm-up. Integer chains square (x*x + c): with a uniform multiplier the
 * compiler composes unrolled x*m + c steps into one (wrap-around arithmetic is affine). MACs per chain-op: float4 4, half8 8, uint4 4, ushort8 8, uchar16 16,
 * a packed 4x8 dot on each of 4 lanes 16.
 * -dump DIR writes each variant's program binary (CL_PROGRAM_BINARIES) to DIR/NAME.bin. */
#define CL_TARGET_OPENCL_VERSION 300
#define _POSIX_C_SOURCE 200809L
#include <CL/cl.h>
#include <CL/cl_ext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FN(name) static __typeof__(&name) p_##name
FN(clGetPlatformIDs); FN(clGetDeviceIDs); FN(clGetDeviceInfo); FN(clCreateContext); FN(clCreateCommandQueueWithProperties);
FN(clCreateProgramWithSource); FN(clBuildProgram); FN(clGetProgramBuildInfo); FN(clCreateKernel); FN(clSetKernelArg);
FN(clCreateBuffer); FN(clEnqueueNDRangeKernel); FN(clFinish); FN(clReleaseKernel); FN(clReleaseProgram);
FN(clGetProgramInfo); FN(clCreateProgramWithBinary); FN(clEnqueueReadBuffer);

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

/* T: chain type; INIT(q): its initial value; STEP(x): one op; OUT(x): fold to uint4 */
static const char *kernel_src =
	"#ifdef NEED_HALF\n#pragma OPENCL EXTENSION cl_khr_fp16 : enable\n#endif\n"
	"#if defined(V_F32)\n"
	"#define T float4\n#define INIT(q) ((float4)(gid + q) * 1e-3f)\n#define STEP(x) x = fma(x, fm, fc)\n#define OUT(x) as_uint4(x)\n"
	"#elif defined(V_F32MAD)\n"
	"#define T float4\n#define INIT(q) ((float4)(gid + q) * 1e-3f)\n#define STEP(x) x = mad(x, fm, fc)\n#define OUT(x) as_uint4(x)\n"
	"#elif defined(V_HALF)\n"
	"#define T half8\n#define INIT(q) convert_half8((float8)((gid + q) & 255) * 1e-3f)\n#define STEP(x) x = x * hm + hc\n#define OUT(x) as_uint4(x)\n"
	"#elif defined(V_I32)\n"
	"#define T uint4\n#define INIT(q) ((uint4)(gid + q))\n#define STEP(x) x = x * x + uc\n#define OUT(x) (x)\n"
	"#elif defined(V_MAD24)\n"
	"#define T uint4\n#define INIT(q) ((uint4)(gid + q))\n#define STEP(x) x = mad24(x, x, uc)\n#define OUT(x) (x)\n"
	"#elif defined(V_U16)\n"
	"#define T ushort8\n#define INIT(q) ((ushort8)(gid + q))\n#define STEP(x) x = x * x + (ushort8)(ushort)uc\n#define OUT(x) as_uint4(x)\n"
	"#elif defined(V_U8)\n"
	"#define T uchar16\n#define INIT(q) ((uchar16)(gid + q))\n#define STEP(x) x = x * x + (uchar16)(uchar)uc\n#define OUT(x) as_uint4(x)\n"
	"#elif defined(V_U8MADSAT)\n"
	"#define T uchar16\n#define INIT(q) ((uchar16)(gid + q))\n#define STEP(x) x = mad_sat(x, (uchar16)(uchar)um, (uchar16)(uchar)uc)\n#define OUT(x) as_uint4(x)\n"
	"#elif defined(V_PK) || defined(V_PKSAT) || defined(V_UC4) || defined(V_EMU)\n"
	"#define T uint4\n#define INIT(q) ((uint4)(gid + q, gid * 3 + q, gid * 5 + q, gid * 7 + q))\n"
	"#if defined(V_PK)\n#define D(v) (dot_4x8packed_uu_uint(v, um) + uc)\n"
	"#elif defined(V_PKSAT)\n#define D(v) dot_acc_sat_4x8packed_uu_uint(v, um, uc)\n"
	"#elif defined(V_UC4)\n#define D(v) (dot(as_uchar4(v), as_uchar4(um)) + uc)\n"
	"#else\n#define D(v) ((v & 255u) * (um & 255u) + ((v >> 8) & 255u) * ((um >> 8) & 255u) + ((v >> 16) & 255u) * ((um >> 16) & 255u) + (v >> 24) * (um >> 24) + uc)\n#endif\n"
	"#define STEP(x) x = (uint4)(D(x.s0), D(x.s1), D(x.s2), D(x.s3))\n#define OUT(x) (x)\n"
	"#endif\n"
	"#if CH == 2\n#define CHAINS(S) S(0) S(1)\n#define SUM x0 + x1\n"
	"#elif CH == 4\n#define CHAINS(S) S(0) S(1) S(2) S(3)\n#define SUM x0 + x1 + x2 + x3\n"
	"#else\n#define CHAINS(S) S(0) S(1) S(2) S(3) S(4) S(5) S(6) S(7)\n#define SUM x0 + x1 + x2 + x3 + x4 + x5 + x6 + x7\n#endif\n"
	"#define DECL(q) T x##q = INIT(q);\n#define DO(q) STEP(x##q);\n"
	"__kernel void peak(__global uint4 *o, uint k, float fmv, float fcv, uint um, uint uc)\n{\n"
	"  uint gid = get_global_id(0);\n"
	"  float4 fm = (float4)(fmv), fc = (float4)(fcv);\n"
	"#ifdef NEED_HALF\n  half8 hm = (half8)((half)fmv), hc = (half8)((half)fcv);\n#endif\n"
	"  CHAINS(DECL)\n"
	"  for (uint j = 0; j < k; ++j) {\n"
	"#pragma unroll\n"
	"    for (int r = 0; r < REP; ++r) { CHAINS(DO) }\n"
	"  }\n"
	"  T s = SUM;\n  o[gid] = OUT(s);\n}\n";

struct var { const char *name, *def; int macs; int half; };
static const struct var vars[] = {
	{ "f32", "-DV_F32", 4, 0 },        { "f32mad", "-DV_F32MAD", 4, 0 }, { "half", "-DV_HALF -DNEED_HALF", 8, 1 },
	{ "i32", "-DV_I32", 4, 0 },        { "mad24", "-DV_MAD24", 4, 0 },   { "u16", "-DV_U16", 8, 0 },
	{ "u8", "-DV_U8", 16, 0 },         { "u8madsat", "-DV_U8MADSAT", 16, 0 },
	{ "dot4x8pk", "-DV_PK", 16, 0 },   { "dot4x8pksat", "-DV_PKSAT", 16, 0 },
	{ "dotuchar4", "-DV_UC4", 16, 0 }, { "emu8", "-DV_EMU", 16, 0 },
};

int main(int argc, char **argv)
{
	const char *lib = "/vendor/lib64/libPVROCL.so", *tests = "all", *dump = NULL, *binfile = NULL;
	size_t gsz = 1u << 18, lsz = 64;
	unsigned k = 64, rep = 8, ch = 4;
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "-lib")) lib = argv[i + 1];
		else if (!strcmp(argv[i], "-n")) gsz = (size_t)atol(argv[i + 1]);
		else if (!strcmp(argv[i], "-l")) lsz = (size_t)atol(argv[i + 1]);
		else if (!strcmp(argv[i], "-k")) k = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-u")) rep = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-c")) ch = (unsigned)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-t")) tests = argv[i + 1];
		else if (!strcmp(argv[i], "-dump")) dump = argv[i + 1];
		else if (!strcmp(argv[i], "-bin")) binfile = argv[i + 1];
		else {
			printf("usage: cl_peak [-lib PATH] [-n N] [-l L] [-k K] [-u UNROLL] [-c 2|4|8] [-t NAME,...] [-dump DIR]\n");
			return 2;
		}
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
	LOAD(clEnqueueNDRangeKernel); LOAD(clFinish); LOAD(clReleaseKernel); LOAD(clReleaseProgram); LOAD(clGetProgramInfo); LOAD(clCreateProgramWithBinary); LOAD(clEnqueueReadBuffer);

	cl_platform_id plat;
	cl_device_id dev;
	CLC(p_clGetPlatformIDs(1, &plat, NULL));
	CLC(p_clGetDeviceIDs(plat, CL_DEVICE_TYPE_ALL, 1, &dev, NULL));
	char name[256], ver[256];
	p_clGetDeviceInfo(dev, CL_DEVICE_NAME, sizeof name, name, NULL);
	p_clGetDeviceInfo(dev, CL_DRIVER_VERSION, sizeof ver, ver, NULL);
	cl_uint cus = 0, mhz = 0;
	p_clGetDeviceInfo(dev, CL_DEVICE_MAX_COMPUTE_UNITS, sizeof cus, &cus, NULL);
	p_clGetDeviceInfo(dev, CL_DEVICE_MAX_CLOCK_FREQUENCY, sizeof mhz, &mhz, NULL);
	printf("info: %s, driver %s, %u compute units, max clock %u MHz\n", name, ver, cus, mhz);
	cl_device_integer_dot_product_capabilities_khr caps = 0;
	cl_device_integer_dot_product_acceleration_properties_khr a8 = { 0 }, a4x8 = { 0 };
	cl_int e1 = p_clGetDeviceInfo(dev, CL_DEVICE_INTEGER_DOT_PRODUCT_CAPABILITIES_KHR, sizeof caps, &caps, NULL);
	cl_int e2 = p_clGetDeviceInfo(dev, CL_DEVICE_INTEGER_DOT_PRODUCT_ACCELERATION_PROPERTIES_8BIT_KHR, sizeof a8, &a8, NULL);
	cl_int e3 = p_clGetDeviceInfo(dev, CL_DEVICE_INTEGER_DOT_PRODUCT_ACCELERATION_PROPERTIES_4x8BIT_PACKED_KHR, sizeof a4x8,
				      &a4x8, NULL);
	printf("info: integer dot caps 0x%llx (err %d); accelerated 8bit u=%u s=%u mixed=%u acc_sat u=%u (err %d); "
	       "4x8packed u=%u s=%u mixed=%u acc_sat u=%u (err %d)\n",
	       (unsigned long long)caps, e1, a8.unsigned_accelerated, a8.signed_accelerated,
	       a8.mixed_signedness_accelerated, a8.accumulating_saturating_unsigned_accelerated, e2,
	       a4x8.unsigned_accelerated, a4x8.signed_accelerated, a4x8.mixed_signedness_accelerated,
	       a4x8.accumulating_saturating_unsigned_accelerated, e3);
	printf("info: global %zu local %zu k=%u/%u chains=%u unroll=%u\n", gsz, lsz, k, 2 * k, ch, rep);

	cl_int err;
	cl_context ctx = p_clCreateContext(NULL, 1, &dev, NULL, NULL, &err);
	CLC(err);
	cl_command_queue q = p_clCreateCommandQueueWithProperties(ctx, dev, NULL, &err);
	CLC(err);
	cl_mem out = p_clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, gsz * 16, NULL, &err);
	CLC(err);

	for (size_t t = 0; t < sizeof vars / sizeof vars[0]; t++) {
		const struct var *v = &vars[t];
		char list[256], tag[64];
		snprintf(list, sizeof list, ",%s,", tests);
		snprintf(tag, sizeof tag, ",%s,", v->name);
		if (strcmp(tests, "all") && !strstr(list, tag))
			continue;
		cl_program prog;
		char opts[256];
		if (binfile) { /* -bin: a (patched) program binary of this variant instead of the source */
			FILE *bf = fopen(binfile, "rb");
			if (!bf) { printf("error: open %s\n", binfile); return 1; }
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
			prog = p_clCreateProgramWithSource(ctx, 1, &kernel_src, NULL, &err);
			CLC(err);
			snprintf(opts, sizeof opts, "-cl-std=CL3.0 %s -DCH=%u -DREP=%u", v->def, ch, rep);
		}
		if (p_clBuildProgram(prog, 1, &dev, opts, NULL, NULL) != CL_SUCCESS) {
			static char log[16384];
			p_clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sizeof log, log, NULL);
			printf("result: %-12s build failed: %.400s\n", v->name, log);
			p_clReleaseProgram(prog);
			continue;
		}
		if (dump) {
			size_t bs = 0;
			p_clGetProgramInfo(prog, CL_PROGRAM_BINARY_SIZES, sizeof bs, &bs, NULL);
			unsigned char *bin = malloc(bs ? bs : 1);
			unsigned char *bp = bin;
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
		cl_kernel kern = p_clCreateKernel(prog, "peak", &err);
		CLC(err);
		float fm = 0.999f, fc = 1e-4f;
		cl_uint um = 0x01030507u, uc = 3u;
		CLC(p_clSetKernelArg(kern, 0, sizeof out, &out));
		CLC(p_clSetKernelArg(kern, 2, sizeof fm, &fm));
		CLC(p_clSetKernelArg(kern, 3, sizeof fc, &fc));
		CLC(p_clSetKernelArg(kern, 4, sizeof um, &um));
		CLC(p_clSetKernelArg(kern, 5, sizeof uc, &uc));
		double med[2];
		for (int kk = 0; kk < 2; kk++) {
			cl_uint kv = k << kk;
			CLC(p_clSetKernelArg(kern, 1, sizeof kv, &kv));
			for (double w0 = now_us(); now_us() - w0 < 1000000;) {
				CLC(p_clEnqueueNDRangeKernel(q, kern, 1, NULL, &gsz, &lsz, 0, NULL, NULL));
				CLC(p_clFinish(q));
			}
			double s[7];
			for (int r = 0; r < 7; r++) {
				double t0 = now_us();
				CLC(p_clEnqueueNDRangeKernel(q, kern, 1, NULL, &gsz, &lsz, 0, NULL, NULL));
				CLC(p_clFinish(q));
				s[r] = now_us() - t0;
			}
			qsort(s, 7, sizeof *s, cmpd);
			med[kk] = s[3];
		}
		{ /* output checksum at the last k, to compare a patched binary with the CPU model */
			static cl_uint ob[4 * (1 << 20)];
			size_t on = gsz * 4 < sizeof ob / 4 ? gsz * 4 : sizeof ob / 4;
			CLC(p_clEnqueueReadBuffer(q, out, CL_TRUE, 0, on * 4, ob, 0, NULL, NULL));
			unsigned long long sum = 0;
			for (size_t i = 0; i < on; i++)
				sum = sum * 31 + ob[i];
			printf("info: %s out[0..3] = %08x %08x %08x %08x, hash %016llx (k=%u)\n", v->name, ob[0], ob[1], ob[2],
			       ob[3], sum, k * 2);
		}
		double macs = (double)v->macs * ch * rep * gsz * k;
		printf("result: %-12s %7.2f GMAC/s  (%.0f / %.0f us at k=%u / %u)\n", v->name,
		       macs / ((med[1] - med[0]) * 1e3), med[0], med[1], k, 2 * k);
		p_clReleaseKernel(kern);
		p_clReleaseProgram(prog);
	}
	printf("done\n");
	return 0;
}
