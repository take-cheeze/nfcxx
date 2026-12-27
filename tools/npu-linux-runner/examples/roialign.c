/* RoiAlign (average, 7x7 bins, 2x2 samples a bin) of an fp16 map [SIDE][SIDE][32 V], on the two SHAVEs of a tile.
 * roialign.py injects SIDE, BOXES, V (vectors of 32 channels, what one instruction takes), HALF, SHAVES and REPEAT,
 * and packs the input:
 *   64 bytes that start with MAGIC, the map, then for each box
 *   short row[7][4]; __fp16 row_weight[7][4]; short column[7][4]; __fp16 column_weight[7][4]
 * (2 samples of 2 neighbours a bin). The output is [BOXES][7][7][32 V].
 *
 * The carrier starts the kernel twice. The second start gets pointers HALF bytes further on, in the middle of the
 * buffers; it sees no MAGIC there, steps back, and takes the second half of the boxes. */
typedef unsigned int u32;
typedef unsigned char u8;
typedef __fp16 half;
typedef half h32 __attribute__((ext_vector_type(32)));
#define MAGIC 0x3a7c5d21u

static u32 pword(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

void nr_probe_kernel(const u8 *params) {
    const u8 *in = (const u8 *)pword(params);
    u8 *to = (u8 *)pword(params + 80);
    const int first = *(const u32 *)in == MAGIC;
    int b, y, x, j, k, rep;
    if (!first) {
        if (SHAVES == 1) return;
        in -= HALF;
        to -= HALF;
    }
    const int begin = first ? 0 : BOXES / 2, end = first && SHAVES == 2 ? BOXES / 2 : BOXES;
    const h32 *map = (const h32 *)in + 1;
    const short *boxes = (const short *)(map + SIDE * SIDE * V);
    for (rep = 0; rep < REPEAT; ++rep) {
        __asm__ volatile("" ::: "memory"); /* keeps the repeats */
        for (b = begin; b < end; ++b) {
            const short *row = boxes + b * 112, *column = row + 56;
            const half *rw = (const half *)(row + 28), *cw = (const half *)(row + 84);
            h32 *restrict o = (h32 *)to + b * 49 * V;
            for (y = 0; y < 7; ++y, row += 4, rw += 4) {
                const h32 *restrict r0 = map + row[0] * SIDE * V, *restrict r1 = map + row[1] * SIDE * V;
                const h32 *restrict r2 = map + row[2] * SIDE * V, *restrict r3 = map + row[3] * SIDE * V;
                const h32 w0 = rw[0], w1 = rw[1], w2 = rw[2], w3 = rw[3];
                for (x = 0; x < 7; ++x, o += V) {
                    h32 sum[V];
#pragma clang loop unroll(full)
                    for (k = 0; k < V; ++k) sum[k] = 0;
#pragma clang loop unroll(full)
                    for (j = 0; j < 4; ++j) {
                        const int i = column[4 * x + j] * V;
                        const h32 w = cw[4 * x + j];
#pragma clang loop unroll(full)
                        for (k = 0; k < V; ++k)
                            sum[k] += (r0[i + k] * w0 + r1[i + k] * w1 + r2[i + k] * w2 + r3[i + k] * w3) * w;
                    }
#pragma clang loop unroll(full)
                    for (k = 0; k < V; ++k) o[k] = sum[k];
                }
            }
        }
    }
}
