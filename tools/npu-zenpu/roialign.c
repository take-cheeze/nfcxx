/* RoiAlign (average) on the host, for split.py. The channels of a pixel are laid side by side first, so that a sample of all
 * channels is one run of vector instructions; only the rows that the boxes touch are. Built by host_roi.py. */
#include <stdlib.h>
#include <string.h>

typedef struct {
    int near, far;
    float w0, w1;
} Tap;

/* the samples along one axis of a box: two neighbours each */
static void axis(float low, float high, int bins, int samples, int side, int half_pixel, Tap *t) {
    float size = high - low, at = low, step;
    if (half_pixel)
        at -= 0.5f;
    else if (size < 1)
        size = 1; /* the standard: at least one pixel */
    step = size / bins / samples;
    for (int i = 0; i < bins * samples; i++) {
        float p = at + (i + 0.5f) * step, share = p < -1 || p > side ? 0 : 1.0f / samples;
        p = p < 0 ? 0 : p > side - 1 ? side - 1 : p;
        t[i].near = (int)p;
        t[i].far = t[i].near + 1 < side ? t[i].near + 1 : side - 1;
        t[i].w1 = (p - t[i].near) * share;
        t[i].w0 = share - t[i].w1;
    }
}

/* map [N][C][H][W], boxes [B][x0 y0 x1 y1] in pixels of the map, index [B] of the map; out [B][C][OH][OW].
 * 0, or 1 without memory. */
int roi_align(const float *map, int N, int C, int H, int W, const float *boxes, const long long *index, int B, int OH, int OW,
              int samples, int half_pixel, float *out, int threads) {
    const int ny = OH * samples, nx = OW * samples;
    const size_t pixels = (size_t)N * H * W;
    float *turned = aligned_alloc(64, (pixels * C * sizeof(float) + 63) / 64 * 64);
    Tap *taps = malloc((size_t)B * (ny + nx) * sizeof(Tap));
    char *used = calloc((size_t)N * H, 1);
    int failed = !turned || !taps || !used;
    if (!failed) {
        for (int b = 0; b < B; b++) {
            Tap *y = taps + (size_t)b * (ny + nx);
            axis(boxes[4 * b + 1], boxes[4 * b + 3], OH, samples, H, half_pixel, y);
            axis(boxes[4 * b], boxes[4 * b + 2], OW, samples, W, half_pixel, y + ny);
            for (int i = 0; i < ny; i++) used[index[b] * H + y[i].near] = used[index[b] * H + y[i].far] = 1;
        }
#pragma omp parallel num_threads(threads) reduction(| : failed)
        {
            float *sum = aligned_alloc(64, ((size_t)OH * OW * C * sizeof(float) + 63) / 64 * 64);
            failed |= !sum;
#pragma omp for schedule(dynamic, 1)
            for (int r = 0; r < N * H; r++) {
                if (!used[r]) continue;
                const float *from = map + ((size_t)(r / H) * C * H + r % H) * W;
                float *to = turned + (size_t)r * W * C;
                for (int c = 0; c < C; c += 16) {
                    const int n = C - c < 16 ? C - c : 16;
                    for (int x = 0; x < W; x++)
                        for (int k = 0; k < n; k++) to[(size_t)x * C + c + k] = from[(size_t)(c + k) * H * W + x];
                }
            }
#pragma omp for schedule(dynamic, 8)
            for (int b = 0; b < B; b++) {
                const Tap *ty = taps + (size_t)b * (ny + nx), *tx = ty + ny;
                const float *m = turned + (size_t)index[b] * H * W * C;
                float *o = out + (size_t)b * C * OH * OW;
                if (!sum) continue;
                memset(sum, 0, (size_t)OH * OW * C * sizeof(float));
                for (int j = 0; j < ny; j++)
                    for (int i = 0; i < nx; i++) {
                        const Tap y = ty[j], x = tx[i];
                        const float *top = m + (size_t)y.near * W * C, *low = m + (size_t)y.far * W * C;
                        const float *p = top + (size_t)x.near * C, *q = top + (size_t)x.far * C;
                        const float *r = low + (size_t)x.near * C, *s = low + (size_t)x.far * C;
                        const float wp = y.w0 * x.w0, wq = y.w0 * x.w1, wr = y.w1 * x.w0, ws = y.w1 * x.w1;
                        float *restrict to = sum + (size_t)(j / samples * OW + i / samples) * C;
                        for (int c = 0; c < C; c++) to[c] += p[c] * wp + q[c] * wq + r[c] * wr + s[c] * ws;
                    }
                for (int c = 0; c < C; c++)
                    for (int k = 0; k < OH * OW; k++) o[c * OH * OW + k] = sum[(size_t)k * C + c];
            }
            free(sum);
        }
    }
    free(turned);
    free(taps);
    free(used);
    return failed;
}
