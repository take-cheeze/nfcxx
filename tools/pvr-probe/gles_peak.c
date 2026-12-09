/* gles_peak: fragment-shader ALU peak on OpenGL ES 3.2 (docs/notes/pvr-probe.md, section D).
 *
 * Usage: gles_peak [-w W] [-h H] [-k K] [-c CHAINS] [-u UNROLL]
 *
 * Each variant runs CHAINS independent vec4 (or ivec4) dependency chains, the block repeated UNROLL times per loop
 * iteration. Throughput is the slope between k and 2k, timed with glFinish after a second of warm-up draws.
 * highp against mediump shows whether the compiler uses the 16-bit float rate; mediump needs independent ops
 * (unroll) to pair them. MACs: fma or mad = 1 per component; "f16 dot" counts the dot's 4 MACs. */
#define _POSIX_C_SOURCE 200809L
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static const char *vs = "#version 320 es\nvoid main(){ vec2 p = vec2(float((gl_VertexID & 1) << 2), float((gl_VertexID & 2) << 1)) - 1.0; gl_Position = vec4(p, 0.0, 1.0); }\n";

struct var { const char *name, *prec, *type, *init, *step, *out; int macs; };
static const struct var vars[] = {
	{ "f32 fma", "highp", "vec4", "vec4(gl_FragCoord.xyxy * 1e-3 + float(Q))", "X = fma(X, m, c);", "s", 1 },
	{ "f32 mad", "highp", "vec4", "vec4(gl_FragCoord.xyxy * 1e-3 + float(Q))", "X = X * m + c;", "s", 1 },
	{ "f16 mad", "mediump", "vec4", "vec4(gl_FragCoord.xyxy * 1e-3 + float(Q))", "X = X * m + c;", "s", 1 },
	{ "f16 fma", "mediump", "vec4", "vec4(gl_FragCoord.xyxy * 1e-3 + float(Q))", "X = fma(X, m, c);", "s", 1 },
	{ "i32 mad", "highp", "ivec4", "ivec4(gl_FragCoord.xyxy) + Q", "X = X * mi + ci;", "vec4(s)", 1 },
	{ "i16 mad", "mediump", "ivec4", "ivec4(gl_FragCoord.xyxy) + Q", "X = X * mi + ci;", "vec4(s)", 1 },
	{ "f16 dot", "mediump", "vec4", "vec4(gl_FragCoord.xyxy * 1e-3 + float(Q))", "X = vec4(dot(X, m)) + c;", "s", 1 },
};

static GLuint sh(GLenum t, const char *s)
{
	GLuint o = glCreateShader(t);
	glShaderSource(o, 1, &s, NULL);
	glCompileShader(o);
	GLint ok;
	glGetShaderiv(o, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[2048];
		glGetShaderInfoLog(o, sizeof log, NULL, log);
		printf("error: compile: %s\n%s\n", log, s);
		exit(1);
	}
	return o;
}

int main(int argc, char **argv)
{
	int W = 1024, H = 1024, K = 64, NCH = 8, reps = 7, U = 1;
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "-w")) W = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-h")) H = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-k")) K = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-c")) NCH = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-u")) U = atoi(argv[i + 1]);
	}
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(d, NULL, NULL);
	EGLint ca[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cfg;
	EGLint nc;
	eglChooseConfig(d, ca, &cfg, 1, &nc);
	EGLint pa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cfg, pa);
	EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = eglCreateContext(d, cfg, EGL_NO_CONTEXT, xa);
	eglMakeCurrent(d, s, s, ctx);
	printf("info: %s / %s, %dx%d k=%d/%d chains=%d\n", glGetString(GL_RENDERER), glGetString(GL_VERSION), W, H, K,
	       2 * K, NCH);
	GLuint tex, fbo;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	glViewport(0, 0, W, H);
	GLuint vao;
	glGenVertexArrays(1, &vao);
	glBindVertexArray(vao);
	GLuint v = sh(GL_VERTEX_SHADER, vs);

	for (size_t t = 0; t < sizeof vars / sizeof vars[0]; t++) {
		const struct var *x = &vars[t];
		static char src[65536];
		int o = snprintf(src, sizeof src,
				 "#version 320 es\nprecision highp float; precision highp int;\n"
				 "uniform int u_k; uniform %s vec4 m; uniform %s vec4 c; uniform %s ivec4 mi; uniform %s ivec4 ci;\n"
				 "out highp vec4 fragc;\nvoid main(){\n",
				 x->prec, x->prec, x->prec, x->prec);
		for (int q = 0; q < NCH; q++) {
			const char *qp = strchr(x->init, 'Q'); /* the chain index goes where the template has Q */
			o += snprintf(src + o, sizeof src - o, "  %s %s x%d = %.*s%d%s;\n", x->prec, x->type, q,
				      (int)(qp - x->init), x->init, q, qp + 1);
		}
		o += snprintf(src + o, sizeof src - o, "  for (int j = 0; j < u_k; ++j) {\n");
		for (int uu = 0; uu < U; uu++)
		for (int q = 0; q < NCH; q++) {
			char st[256], nm[16];
			snprintf(nm, sizeof nm, "x%d", q);
			const char *a = x->step;
			int so = 0;
			for (; *a; a++)
				so += (*a == 'X') ? snprintf(st + so, sizeof st - so, "%s", nm) : snprintf(st + so, sizeof st - so, "%c", *a);
			o += snprintf(src + o, sizeof src - o, "    %s\n", st);
		}
		o += snprintf(src + o, sizeof src - o, "  }\n  %s %s s = x0", x->prec, x->type);
		for (int q = 1; q < NCH; q++)
			o += snprintf(src + o, sizeof src - o, " + x%d", q);
		snprintf(src + o, sizeof src - o, ";\n  fragc = %s;\n}\n", x->out);
		GLuint prog = glCreateProgram();
		glAttachShader(prog, v);
		glAttachShader(prog, sh(GL_FRAGMENT_SHADER, src));
		glLinkProgram(prog); { GLint lk_; glGetProgramiv(prog, GL_LINK_STATUS, &lk_); if (!lk_) { char lg[1024]; glGetProgramInfoLog(prog, sizeof lg, NULL, lg); printf("error: link %s\n", lg); } }
		glUseProgram(prog);
		glUniform4f(glGetUniformLocation(prog, "m"), 0.999f, 0.998f, 0.997f, 0.996f);
		glUniform4f(glGetUniformLocation(prog, "c"), 1e-4f, 2e-4f, 3e-4f, 4e-4f);
		glUniform4i(glGetUniformLocation(prog, "mi"), 3, 5, 7, 9);
		glUniform4i(glGetUniformLocation(prog, "ci"), 1, 2, 3, 4);
		GLint lk = glGetUniformLocation(prog, "u_k");
		double tk[2][32];
		for (int kk = 0; kk < 2; kk++) {
			glUniform1i(lk, K << kk);
			for (double w0 = now_us(); now_us() - w0 < 1000000;) {
				glDrawArrays(GL_TRIANGLES, 0, 3);
				glFinish();
			}
			for (int r = 0; r < reps; r++) {
				double t0 = now_us();
				glDrawArrays(GL_TRIANGLES, 0, 3);
				glFinish();
				tk[kk][r] = now_us() - t0;
			}
			qsort(tk[kk], (size_t)reps, sizeof(double), cmpd);
		}
		double t1 = tk[0][reps / 2], t2 = tk[1][reps / 2];
		double ops = 4.0 * NCH * U * (double)W * H * K;
		double g = ops / ((t2 - t1) * 1e3);
		printf("result: %-8s %8.2f Gop/s = %8.2f GMAC/s (%.0f / %.0f us; err 0x%x)\n", x->name, g, g * x->macs, t1, t2,
		       glGetError());
		glDeleteProgram(prog);
	}
	return 0;
}
