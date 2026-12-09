/* gles_probe: OpenGL ES 3.0 probes for a PowerVR board (docs/notes/pvr-probe.md).
 *
 * Six tests, each printing one or more `result:` lines that the note's tables
 * are filled from:
 *
 *   dot      ALU cost per element of a dot product: fp32, unorm8 (RGBA8 sampled
 *            as floats), packed uint8 (four bytes in one uint, extracted and
 *            multiplied as integers) and uint32
 *   texsub   does glTexSubImage2D wait for the GPU when a queued draw still
 *            reads the texture? one texture against a ring of textures
 *   readback does glReadPixels into a pixel-pack buffer return before the GPU
 *            is done? and a two-deep pipelined readback
 *   unsync   does glMapBufferRange(GL_MAP_UNSYNCHRONIZED_BIT) skip the copy a
 *            busy buffer otherwise gets?
 *   attrib   CPU time of glDrawArrays with a GL_UNSIGNED_BYTE attribute against
 *            a GL_FLOAT one (a driver converting at draw time shows it here)
 *   fence    how long glClientWaitSync takes to notice a finished kick (a 1 ms
 *            poll shows as waits clustered on whole milliseconds)
 *
 * Usage: gles_probe [-t dot,texsub,...] [-w W] [-h H] [-k K] [-n N] [-r RING]
 *   -w/-h  render size (default 256x256)
 *   -k     shader loop count (default 64); raise it until a draw takes a few ms
 *   -n     iterations of the timed loops (default 20)
 *   -r     texture ring depth for `texsub` (default 5)
 *
 * Only GLES 3.0 and EGL 1.4 core calls are used. Build with -DPROBE_NO_EGL to
 * supply a current context yourself (call probe_main from your harness), and
 * define PROBE_NOW_US to replace the clock.
 */
#define _POSIX_C_SOURCE 200809L
#include <GLES3/gl3.h>
#ifndef PROBE_NO_EGL
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef PROBE_NOW_US
static double now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}
#define PROBE_NOW_US() now_us()
#endif

struct opts {
	int w, h, k, n, ring;
	const char *tests;
};

static int failures;

#define CHECK_GL(what)                                                          \
	do {                                                                    \
		GLenum e_ = glGetError();                                       \
		if (e_ != GL_NO_ERROR) {                                        \
			printf("error: %s: GL error 0x%04x\n", (what), e_);    \
			failures++;                                             \
		}                                                               \
	} while (0)

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

/* min / median / max of n samples (sorts them) */
static void stats(double *v, int n, double *mn, double *med, double *mx)
{
	qsort(v, (size_t)n, sizeof *v, cmp_double);
	*mn = v[0];
	*med = v[n / 2];
	*mx = v[n - 1];
}

/* ------------------------------------------------------------------ shaders */

static const char *vs_src =
	"#version 300 es\n"
	"void main() {\n"
	"  vec2 p = vec2(float((gl_VertexID & 1) << 2), float((gl_VertexID & 2) << 1)) - 1.0;\n"
	"  gl_Position = vec4(p, 0.0, 1.0);\n"
	"}\n";

/* The fragment shaders of `dot`. Each loads two 4-element vectors once, then
 * runs u_k iterations of "step the inputs, (dot)". The DOT=0 build is the
 * same loop without the dot product: the difference of the two is the dot
 * product's own cost. The step keeps the compiler from hoisting the dot out
 * of the loop. */
static const char *fs_fp32 =
	"precision highp float; precision highp int; precision highp sampler2D;\n"
	"uniform sampler2D ta; uniform sampler2D tb; uniform int u_k; uniform vec4 u_step;\n"
	"out highp uvec4 o;\n"
	"void main() {\n"
	"  ivec2 p = ivec2(gl_FragCoord.xy);\n"
	"  vec4 a = texelFetch(ta, p, 0); vec4 b = texelFetch(tb, p, 0); float acc = 0.0;\n"
	"  for (int i = 0; i < u_k; ++i) {\n"
	"    a += u_step;\n"
	"#if DOT\n"
	"    acc += dot(a, b);\n"
	"#endif\n"
	"  }\n"
	"  o = uvec4(floatBitsToUint(acc + a.x + a.y + a.z + a.w), 0u, 0u, 1u);\n"
	"}\n";

/* the same, for the packed variant: four bytes per uint, the dot product as
 * the four extract/multiply/add steps a driver without udot_4x8 emits */
static const char *fs_u8packed =
	"precision highp float; precision highp int; precision highp usampler2D;\n"
	"uniform usampler2D ta; uniform usampler2D tb; uniform int u_k; uniform uint u_stepu;\n"
	"out highp uvec4 o;\n"
	"void main() {\n"
	"  ivec2 p = ivec2(gl_FragCoord.xy);\n"
	"  uint a = texelFetch(ta, p, 0).r; uint b = texelFetch(tb, p, 0).r; uint acc = 0u;\n"
	"  for (int i = 0; i < u_k; ++i) {\n"
	"    a += u_stepu;\n"
	"#if DOT\n"
	"    acc += (a & 0xffu) * (b & 0xffu) + ((a >> 8u) & 0xffu) * ((b >> 8u) & 0xffu)\n"
	"         + ((a >> 16u) & 0xffu) * ((b >> 16u) & 0xffu) + (a >> 24u) * (b >> 24u);\n"
	"#endif\n"
	"  }\n"
	"  o = uvec4(acc + a, 0u, 0u, 1u);\n"
	"}\n";

static const char *fs_u32 =
	"precision highp float; precision highp int; precision highp usampler2D;\n"
	"uniform usampler2D ta; uniform usampler2D tb; uniform int u_k; uniform uint u_stepu;\n"
	"out highp uvec4 o;\n"
	"void main() {\n"
	"  ivec2 p = ivec2(gl_FragCoord.xy);\n"
	"  uvec4 a = texelFetch(ta, p, 0); uvec4 b = texelFetch(tb, p, 0); uint acc = 0u;\n"
	"  for (int i = 0; i < u_k; ++i) {\n"
	"    a += uvec4(u_stepu);\n"
	"#if DOT\n"
	"    acc += a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;\n"
	"#endif\n"
	"  }\n"
	"  o = uvec4(acc + a.x + a.y + a.z + a.w, 0u, 0u, 1u);\n"
	"}\n";

/* a GPU load for the latency tests: u_k iterations per pixel over an RGBA8
 * input */
static const char *fs_load =
	"precision highp float; precision highp int;\n"
	"uniform sampler2D ta; uniform int u_k;\n"
	"out highp uvec4 o;\n"
	"void main() {\n"
	"  vec4 a = texelFetch(ta, ivec2(gl_FragCoord.xy), 0); float acc = 0.0;\n"
	"  for (int i = 0; i < u_k; ++i) { a = a * 1.0001 + 0.0001; acc += dot(a, a); }\n"
	"  o = uvec4(floatBitsToUint(acc), 0u, 0u, 1u);\n"
	"}\n";

/* a vertex shader reading one vec4 attribute (attrib, unsync) */
static const char *vs_attr =
	"#version 300 es\n"
	"layout(location = 0) in vec4 a_v;\n"
	"out vec4 v;\n"
	"void main() { v = a_v; gl_Position = vec4(a_v.xy * 0.0, 0.0, 1.0); gl_PointSize = 1.0; }\n";
static const char *fs_attr =
	"#version 300 es\n"
	"precision highp float;\n"
	"in vec4 v; out highp uvec4 o;\n"
	"void main() { o = uvec4(floatBitsToUint(v.x + v.y + v.z + v.w), 0u, 0u, 1u); }\n";

static GLuint compile(GLenum type, const char *head, const char *body)
{
	const char *srcs[2] = { head, body };
	GLuint s = glCreateShader(type);
	glShaderSource(s, 2, srcs, NULL);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[2048];
		glGetShaderInfoLog(s, sizeof log, NULL, log);
		printf("error: shader compile: %s\n", log);
		failures++;
	}
	return s;
}

static GLuint program(const char *vs, const char *fs_head, const char *fs)
{
	GLuint p = glCreateProgram();
	GLuint v = compile(GL_VERTEX_SHADER, "", vs);
	GLuint f = compile(GL_FRAGMENT_SHADER, fs_head, fs);
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	GLint ok = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[2048];
		glGetProgramInfoLog(p, sizeof log, NULL, log);
		printf("error: link: %s\n", log);
		failures++;
	}
	glDeleteShader(v);
	glDeleteShader(f);
	return p;
}

/* ------------------------------------------------------------------ helpers */

/* an R32UI colour target of w x h and its framebuffer */
static GLuint target(int w, int h, GLuint *tex)
{
	GLuint fb;
	glGenTextures(1, tex);
	glBindTexture(GL_TEXTURE_2D, *tex);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, w, h);
	glGenFramebuffers(1, &fb);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("error: R32UI framebuffer incomplete\n");
		failures++;
	}
	glViewport(0, 0, w, h);
	return fb;
}

static GLuint input_tex(GLenum ifmt, GLenum fmt, GLenum type, int w, int h, const void *data)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexStorage2D(GL_TEXTURE_2D, 1, ifmt, w, h);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, type, data);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	return t;
}

static void bind_inputs(GLuint prog, GLuint ta, GLuint tb)
{
	glUseProgram(prog);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, ta);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, tb ? tb : ta);
	glUniform1i(glGetUniformLocation(prog, "ta"), 0);
	glUniform1i(glGetUniformLocation(prog, "tb"), 1);
}

static void draw_full(void)
{
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* first texel of the bound R32UI framebuffer: also forces completion */
static uint32_t read_first(void)
{
	GLuint px[4] = { 0 };
	glReadPixels(0, 0, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, px);
	return px[0];
}

/* microseconds of `reps` draws, waited for */
static double time_draws(int reps)
{
	glFinish();
	double t0 = PROBE_NOW_US();
	for (int i = 0; i < reps; i++)
		draw_full();
	glFinish();
	return PROBE_NOW_US() - t0;
}

/* ------------------------------------------------------------------ dot */

static void test_dot(const struct opts *o)
{
	const int w = o->w, h = o->h, n = (int)((size_t)w * h);
	float *f = malloc((size_t)n * 4 * sizeof *f);
	uint8_t *b8 = malloc((size_t)n * 4);
	uint32_t *u32 = malloc((size_t)n * 4 * sizeof *u32);
	for (int i = 0; i < n * 4; i++) {
		b8[i] = (uint8_t)(i * 37 + 11);
		f[i] = (float)b8[i] / 255.0f;
		u32[i] = b8[i];
	}
	GLuint out, fb = target(w, h, &out);
	struct variant {
		const char *name, *src;
		GLuint ta, tb;
		int is_uint;
	} v[] = {
		{ "fp32", fs_fp32, input_tex(GL_RGBA32F, GL_RGBA, GL_FLOAT, w, h, f),
		  input_tex(GL_RGBA32F, GL_RGBA, GL_FLOAT, w, h, f), 0 },
		{ "unorm8", fs_fp32, input_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, b8),
		  input_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, b8), 0 },
		{ "u8packed", fs_u8packed, input_tex(GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, w, h, b8),
		  input_tex(GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, w, h, b8), 1 },
		{ "u32", fs_u32, input_tex(GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, w, h, u32),
		  input_tex(GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, w, h, u32), 1 },
	};
	CHECK_GL("dot: inputs");
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	/* Each shader is timed at k and 2k loop iterations; the difference over k
	 * is the cost of one iteration with the fixed costs (raster, fetch,
	 * write) cancelled. The DOT=0 build gives the loop's own step, so the
	 * dot product's share is iteration(DOT=1) - iteration(DOT=0). The two
	 * k values and both builds are interleaved, and each figure is the
	 * median of 5 rounds. */
	for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
		GLuint p[2];
		for (int dot = 0; dot < 2; dot++) {
			p[dot] = program(vs_src, dot ? "#version 300 es\n#define DOT 1\n" : "#version 300 es\n#define DOT 0\n",
					 v[i].src);
			bind_inputs(p[dot], v[i].ta, v[i].tb);
			if (v[i].is_uint)
				glUniform1ui(glGetUniformLocation(p[dot], "u_stepu"), 0x01010101u);
			else
				glUniform4f(glGetUniformLocation(p[dot], "u_step"), 1e-6f, 2e-6f, 3e-6f, 4e-6f);
			glUniform1i(glGetUniformLocation(p[dot], "u_k"), o->k);
			time_draws(2); /* warm-up: compile, first-use allocations */
		}
		double t[2][2][5]; /* [dot][k or 2k][round] */
		for (int r = 0; r < 5; r++)
			for (int dot = 0; dot < 2; dot++)
				for (int kk = 0; kk < 2; kk++) {
					glUseProgram(p[dot]);
					glUniform1i(glGetUniformLocation(p[dot], "u_k"), o->k << kk);
					t[dot][kk][r] = time_draws(o->n) / o->n;
				}
		double med[2][2], mn, mx;
		for (int dot = 0; dot < 2; dot++)
			for (int kk = 0; kk < 2; kk++)
				stats(t[dot][kk], 5, &mn, &med[dot][kk], &mx);
		/* ns per pixel per iteration */
		double it1 = (med[1][1] - med[1][0]) * 1e3 / ((double)n * o->k);
		double it0 = (med[0][1] - med[0][0]) * 1e3 / ((double)n * o->k);
		glUseProgram(p[1]);
		glUniform1i(glGetUniformLocation(p[1], "u_k"), o->k);
		draw_full();
		uint32_t first = read_first();
		printf("result: dot %-9s iteration %8.4f ns/pixel (step alone %8.4f)  dot %8.4f ns/pixel = %8.4f ns/element  draw(k) %.1f us  (pixel0 %08x)\n",
		       v[i].name, it1, it0, it1 - it0, (it1 - it0) / 4.0, med[1][0], first);
		glDeleteProgram(p[0]);
		glDeleteProgram(p[1]);
		CHECK_GL(v[i].name);
	}
	printf("note: dot: %d x %d pixels, k=%d and %d iterations, 4 elements a dot; median of 5 rounds of %d draws\n", w, h,
	       o->k, o->k * 2, o->n);
	free(f);
	free(b8);
	free(u32);
}

/* ------------------------------------------------------------------ texsub */

static void test_texsub(const struct opts *o)
{
	const int w = o->w, h = o->h;
	const size_t bytes = (size_t)w * h * 4;
	uint8_t *data = malloc(bytes);
	memset(data, 0x40, bytes);
	GLuint out, fb = target(w, h, &out);
	GLuint p = program(vs_src, "#version 300 es\n", fs_load);
	glUseProgram(p);
	glUniform1i(glGetUniformLocation(p, "ta"), 0);
	glUniform1i(glGetUniformLocation(p, "u_k"), o->k);
	int ring = o->ring < 1 ? 1 : o->ring;
	GLuint *tex = malloc(sizeof *tex * (size_t)ring);
	for (int i = 0; i < ring; i++)
		tex[i] = input_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, data);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex[0]);
	time_draws(2);
	double draw_us = time_draws(o->n) / o->n;

	/* the copy alone: upload into a texture no draw has used */
	GLuint idle = input_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, data);
	glFinish();
	double t0 = PROBE_NOW_US();
	for (int i = 0; i < o->n; i++)
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data);
	double copy_us = (PROBE_NOW_US() - t0) / o->n;
	glDeleteTextures(1, &idle);
	printf("result: texsub draw %.1f us (GPU, waited), upload alone %.1f us (%zu bytes)\n", draw_us, copy_us, bytes);

	for (int mode = 0; mode < 2; mode++) {
		int depth = mode == 0 ? 1 : ring;
		double *sub = malloc(sizeof *sub * (size_t)o->n);
		glFinish();
		double start = PROBE_NOW_US();
		for (int i = 0; i < o->n; i++) {
			glBindTexture(GL_TEXTURE_2D, tex[i % depth]);
			data[0] = (uint8_t)i;
			double a = PROBE_NOW_US();
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data);
			sub[i] = PROBE_NOW_US() - a;
			draw_full();
			glFlush(); /* submit each batch, as a streaming application does */
		}
		glFinish();
		double total = (PROBE_NOW_US() - start) / o->n;
		double mn, med, mx;
		stats(sub, o->n, &mn, &med, &mx);
		printf("result: texsub %-6s depth %d: glTexSubImage2D min %.1f med %.1f max %.1f us; %.1f us per iteration (draw alone %.1f)\n",
		       mode == 0 ? "single" : "ring", depth, mn, med, mx, total, draw_us);
		free(sub);
	}
	printf("note: texsub: a median glTexSubImage2D near the draw time means the upload waited for the GPU\n");
	CHECK_GL("texsub");
	glDeleteTextures(ring, tex);
	free(tex);
	free(data);
	glDeleteProgram(p);
}

/* ------------------------------------------------------------------ readback */

static void test_readback(const struct opts *o)
{
	const int w = o->w, h = o->h;
	const size_t bytes = (size_t)w * h * 4 * sizeof(GLuint);
	uint8_t *data = malloc((size_t)w * h * 4);
	memset(data, 0x40, (size_t)w * h * 4);
	GLuint in = input_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, data);
	GLuint out[2], fb[2];
	fb[0] = target(w, h, &out[0]);
	fb[1] = target(w, h, &out[1]);
	GLuint p = program(vs_src, "#version 300 es\n", fs_load);
	glUseProgram(p);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, in);
	glUniform1i(glGetUniformLocation(p, "ta"), 0);
	glUniform1i(glGetUniformLocation(p, "u_k"), o->k);
	GLuint pbo[2];
	glGenBuffers(2, pbo);
	for (int i = 0; i < 2; i++) {
		glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[i]);
		glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)bytes, NULL, GL_STREAM_READ);
	}
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	GLuint *host = malloc(bytes);
	glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
	time_draws(2);
	double draw_us = time_draws(o->n) / o->n;

	/* (a) into client memory */
	double a_us = 0, b_call = 0, b_map = 0;
	for (int i = 0; i < o->n; i++) {
		draw_full();
		double t0 = PROBE_NOW_US();
		glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_INT, host);
		a_us += PROBE_NOW_US() - t0;
	}
	/* (b) into a pixel-pack buffer: the call, then the map */
	glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[0]);
	for (int i = 0; i < o->n; i++) {
		draw_full();
		double t0 = PROBE_NOW_US();
		glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 0);
		double t1 = PROBE_NOW_US();
		void *m = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)bytes, GL_MAP_READ_BIT);
		double t2 = PROBE_NOW_US();
		if (m)
			memcpy(host, m, 16);
		glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
		b_call += t1 - t0;
		b_map += t2 - t1;
	}
	/* (c) two deep: draw i and read it into pbo[i&1], map the previous one */
	glFinish();
	double c0 = PROBE_NOW_US();
	for (int i = 0; i <= o->n; i++) {
		if (i < o->n) {
			glBindFramebuffer(GL_FRAMEBUFFER, fb[i & 1]);
			draw_full();
			glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[i & 1]);
			glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 0);
			glFlush();
		}
		if (i > 0) {
			glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[(i - 1) & 1]);
			void *m = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)bytes, GL_MAP_READ_BIT);
			if (m)
				memcpy(host, m, bytes);
			glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
		}
	}
	double c_us = (PROBE_NOW_US() - c0) / o->n;
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	printf("result: readback draw %.1f us; (a) client glReadPixels %.1f us; (b) pack-buffer glReadPixels %.1f us, then map %.1f us; (c) two-deep %.1f us per batch\n",
	       draw_us, a_us / o->n, b_call / o->n, b_map / o->n, c_us);
	printf("note: readback: an asynchronous driver has (b) glReadPixels near 0 and the wait in the map; (c) near max(draw, copy) when the two overlap\n");
	CHECK_GL("readback");
	glDeleteBuffers(2, pbo);
	free(host);
	free(data);
	glDeleteProgram(p);
}

/* ------------------------------------------------------------------ unsync */

static void test_unsync(const struct opts *o)
{
	const GLsizeiptr size = 4 << 20; /* 4 MiB */
	const GLsizeiptr chunk = 4096;
	GLuint out, fb = target(16, 16, &out);
	GLuint p = program(vs_attr, "", fs_attr);
	glUseProgram(p);
	GLuint vbo;
	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, size, NULL, GL_STREAM_DRAW);
	glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);
	glEnableVertexAttribArray(0);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	for (int mode = 0; mode < 2; mode++) {
		GLbitfield access = GL_MAP_WRITE_BIT | (mode ? GL_MAP_UNSYNCHRONIZED_BIT : 0);
		double *t = malloc(sizeof *t * (size_t)o->n);
		glFinish();
		for (int i = 0; i < o->n; i++) {
			/* the buffer is in use by a submitted draw */
			glDrawArrays(GL_POINTS, (GLint)((i * chunk) / 16 % (size / 16 - 4)), 4);
			glFlush();
			GLintptr off = ((GLintptr)(i + 1) * chunk) % (size - chunk);
			double t0 = PROBE_NOW_US();
			void *m = glMapBufferRange(GL_ARRAY_BUFFER, off, chunk, access);
			t[i] = PROBE_NOW_US() - t0;
			if (m)
				memset(m, i, (size_t)chunk);
			glUnmapBuffer(GL_ARRAY_BUFFER);
		}
		glFinish();
		double mn, med, mx;
		stats(t, o->n, &mn, &med, &mx);
		printf("result: unsync %-13s map of 4 KiB in a busy 4 MiB buffer: min %.1f med %.1f max %.1f us\n",
		       mode ? "UNSYNCHRONIZED" : "plain", mn, med, mx);
		free(t);
	}
	printf("note: unsync: a driver honouring the flag maps in place (a few us); one copying the buffer pays for 4 MiB\n");
	CHECK_GL("unsync");
	glDeleteBuffers(1, &vbo);
	glDeleteProgram(p);
}

/* ------------------------------------------------------------------ attrib */

static void test_attrib(const struct opts *o)
{
	const int verts = 1 << 20;
	GLuint out, fb = target(16, 16, &out);
	GLuint p = program(vs_attr, "", fs_attr);
	glUseProgram(p);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	float *f = malloc((size_t)verts * 4 * sizeof *f);
	uint8_t *b = malloc((size_t)verts * 4);
	for (int i = 0; i < verts * 4; i++) {
		b[i] = (uint8_t)i;
		f[i] = (float)b[i] / 255.0f;
	}
	struct { const char *name; GLenum type; const void *data; size_t bytes; } v[] = {
		{ "float32", GL_FLOAT, f, (size_t)verts * 16 },
		{ "unorm8", GL_UNSIGNED_BYTE, b, (size_t)verts * 4 },
	};
	for (int i = 0; i < 2; i++) {
		GLuint vbo;
		glGenBuffers(1, &vbo);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)v[i].bytes, v[i].data, GL_STATIC_DRAW);
		glVertexAttribPointer(0, 4, v[i].type, v[i].type == GL_UNSIGNED_BYTE, 0, 0);
		glEnableVertexAttribArray(0);
		glDrawArrays(GL_POINTS, 0, verts);
		glFinish();
		double call = 0, total0 = PROBE_NOW_US();
		for (int r = 0; r < o->n; r++) {
			double t0 = PROBE_NOW_US();
			glDrawArrays(GL_POINTS, 0, verts); /* the buffer does not change */
			call += PROBE_NOW_US() - t0;
			glFlush();
		}
		glFinish();
		double total = (PROBE_NOW_US() - total0) / o->n;
		printf("result: attrib %-8s %d vertices, unchanged buffer: glDrawArrays CPU %.1f us, %.1f us per draw with the GPU\n",
		       v[i].name, verts, call / o->n, total);
		glDeleteBuffers(1, &vbo);
	}
	printf("note: attrib: a driver converting at draw time shows unorm8 CPU time growing with the vertex count\n");
	CHECK_GL("attrib");
	free(f);
	free(b);
	glDeleteProgram(p);
}

/* ------------------------------------------------------------------ fence */

static void test_fence(const struct opts *o)
{
	const int w = o->w, h = o->h;
	uint8_t *data = calloc((size_t)w * h, 4);
	GLuint in = input_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, data);
	GLuint out, fb = target(w, h, &out);
	GLuint p = program(vs_src, "#version 300 es\n", fs_load);
	glUseProgram(p);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, in);
	glUniform1i(glGetUniformLocation(p, "ta"), 0);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	int n = o->n < 50 ? 50 : o->n;
	for (int light = 1; light >= 0; light--) {
		glUniform1i(glGetUniformLocation(p, "u_k"), light ? 1 : o->k);
		double *t = malloc(sizeof *t * (size_t)n);
		int near_ms = 0;
		for (int i = 0; i < n; i++) {
			glFinish();
			draw_full();
			GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
			double t0 = PROBE_NOW_US();
			glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull);
			t[i] = PROBE_NOW_US() - t0;
			glDeleteSync(s);
			double frac = t[i] / 1000.0 - (double)(long)(t[i] / 1000.0);
			if (t[i] >= 900.0 && (frac < 0.1 || frac > 0.9))
				near_ms++;
		}
		double mn, med, mx;
		stats(t, n, &mn, &med, &mx);
		printf("result: fence %-5s draw+wait: min %.1f med %.1f max %.1f us; %d of %d within 100 us of a whole ms (>= 0.9 ms)\n",
		       light ? "light" : "heavy", mn, med, mx, near_ms, n);
		free(t);
	}
	printf("note: fence: a 1 ms poll shows as the light draw's wait near 1000 us and most waits on whole ms\n");
	CHECK_GL("fence");
	free(data);
	glDeleteProgram(p);
}

/* ------------------------------------------------------------------ main */

static int wants(const struct opts *o, const char *name)
{
	if (!o->tests)
		return 1;
	size_t l = strlen(name);
	for (const char *s = o->tests; (s = strstr(s, name)); s += l)
		if ((s == o->tests || s[-1] == ',') && (s[l] == ',' || s[l] == 0))
			return 1;
	return 0;
}

int probe_main(int argc, char **argv)
{
	struct opts o = { 256, 256, 64, 20, 5, NULL };
	for (int i = 1; i + 1 < argc; i += 2) {
		const char *a = argv[i], *v = argv[i + 1];
		if (!strcmp(a, "-t"))
			o.tests = v;
		else if (!strcmp(a, "-w"))
			o.w = atoi(v);
		else if (!strcmp(a, "-h"))
			o.h = atoi(v);
		else if (!strcmp(a, "-k"))
			o.k = atoi(v);
		else if (!strcmp(a, "-n"))
			o.n = atoi(v);
		else if (!strcmp(a, "-r"))
			o.ring = atoi(v);
		else {
			printf("usage: gles_probe [-t dot,texsub,readback,unsync,attrib,fence] [-w W] [-h H] [-k K] [-n N] [-r RING]\n");
			return 2;
		}
	}
	if (o.n < 1)
		o.n = 1;
	printf("info: GL_RENDERER %s\ninfo: GL_VERSION %s\n", (const char *)glGetString(GL_RENDERER),
	       (const char *)glGetString(GL_VERSION));
	printf("info: size %dx%d k=%d n=%d ring=%d\n", o.w, o.h, o.k, o.n, o.ring);
	if (wants(&o, "dot"))
		test_dot(&o);
	if (wants(&o, "texsub"))
		test_texsub(&o);
	if (wants(&o, "readback"))
		test_readback(&o);
	if (wants(&o, "unsync"))
		test_unsync(&o);
	if (wants(&o, "attrib"))
		test_attrib(&o);
	if (wants(&o, "fence"))
		test_fence(&o);
	printf("done: %d error(s)\n", failures);
	return failures ? 1 : 0;
}

#ifndef PROBE_NO_EGL
int main(int argc, char **argv)
{
	EGLDisplay d = EGL_NO_DISPLAY;
	/* a headless display where the platform offers one (Mesa), else the default */
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
		(PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	const char *exts = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
	if (gpd && exts && strstr(exts, "EGL_MESA_platform_surfaceless"))
		d = gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (d == EGL_NO_DISPLAY)
		d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (d == EGL_NO_DISPLAY || !eglInitialize(d, NULL, NULL)) {
		printf("error: no EGL display\n");
		return 1;
	}
	const EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
				    EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cfg;
	EGLint ncfg = 0;
	if (!eglChooseConfig(d, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
		printf("error: no ES 3.0 pbuffer config\n");
		return 1;
	}
	const EGLint pb_attr[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cfg, pb_attr);
	eglBindAPI(EGL_OPENGL_ES_API);
	const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, c)) {
		printf("error: no ES 3.0 context (EGL 0x%04x)\n", eglGetError());
		return 1;
	}
	int rc = probe_main(argc, argv);
	eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(d, c);
	eglDestroySurface(d, s);
	eglTerminate(d);
	return rc;
}
#endif
