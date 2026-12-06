// Pointers into __shared__ arrays that reach their loads and stores through device functions' by-value pointer
// parameters, a choice of two shared arrays, a loop-carried pointer, a by-reference lambda capture, and a choice of a
// shared and a global pointer (the emitter accesses the first ones with ld.shared/st.shared, the last one generically;
// see Fn::addr_space in tools/pathb-ptx-emit). Two launches, one per side of the shared-or-global choice.
#include <cuda_runtime.h>
#include <stdio.h>

__device__ int sum4(const int *p) {
    int s = 0;
    for (int i = 0; i < 4; i++) s += p[i];
    return s;
}

__device__ void put(int *p, int i, int v) { p[i] = v; }

static __global__ void k(int *out, const int *g, int sel) {
    __shared__ int a[128];
    __shared__ int b[128];
    const int t = threadIdx.x;
    put(a, t, t);
    put(b, t, 1000 + t);
    __syncthreads();
    const int *p = (t & 1) ? a : b;        // both shared
    const int *q = sel ? a + t : g + t;    // shared or global: generic
    const int *r = a;
    for (int i = 0; i < t % 4; i++) r += 4;  // loop-carried
    auto f = [&](int i) { return p[i] + r[0]; };
    out[t] = sum4(p + (t & ~3)) + q[0] + f(t);
}

static int expect(int t, int sel) {
    const int base = (t & 1) ? 0 : 1000;
    const int s4 = 4 * (base + (t & ~3)) + 6;
    const int q = sel ? t : 7 * t;
    return s4 + q + base + t + 4 * (t % 4);
}

int main() {
    int *d, *g, h[128], bad = 0;
    for (int i = 0; i < 128; i++) h[i] = 7 * i;
    cudaMalloc((void **)&d, sizeof h);
    cudaMalloc((void **)&g, sizeof h);
    cudaMemcpy(g, h, sizeof h, cudaMemcpyHostToDevice);
    for (int sel = 0; sel < 2; sel++) {
        k<<<1, 128>>>(d, g, sel);
        cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
        for (int i = 0; i < 128; i++) bad += h[i] != expect(i, sel);
    }
    printf("shared ptr arg: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
    return bad != 0;
}
