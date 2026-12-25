// Device variables in one file (no -flto): each kind of declaration, written and read by the host through its symbol.
#include <cuda_runtime.h>
#include <stdio.h>
#define ASM_TEXT(x) asm("{ static %0; \"" : "+r"(x))   // (a ';' and a word of a string are not a declaration's)
struct Params { float scale; int add; };
__device__ int counter;
__device__ int table[4] = {10, 20, 30, 40};
__constant__ Params params = {1.5f, 2};   /* a comment; with a static word */
static __device__ int hidden[2];
namespace cfg { __constant__ double factor = 0.5; __device__ float tenth = 0.1f; }
namespace { __device__ int unnamed = 7; }
__device__ int *pointer, spare_word = 3;
__device__ __align__(16) int aligned_word = 11;
__device__ char text[4] = "abc";
__device__ int unused_by_kernels = 5;

__global__ void step(int *out) {
  if (threadIdx.x != 0) return;
  out[0] = table[2];
  out[1] = (int)(params.scale * 10.0f) + params.add;
  out[2] = hidden[1];
  out[3] = (int)(cfg::factor * 8.0) + unnamed;
  out[4] = (int)(cfg::tenth * 1000.0f + 0.5f);
  out[5] = spare_word + aligned_word + text[1];
  counter = counter + 1;
  table[3] = counter;
}
// a second kernel with the same variables: both are in one image
__global__ void again(int *out) {
  if (threadIdx.x == 0) out[0] = counter * 100 + (pointer != nullptr);
}

int bad = 0;
void check(const char *what, int got, int want) {
  if (got != want) { printf("%s: got %d, want %d\n", what, got, want); bad++; }
}
void ok(const char *what, cudaError_t e) { if (e != cudaSuccess) { printf("%s: %s\n", what, cudaGetErrorString(e)); bad++; } }

int main() {
  int *d = nullptr, h[6];
  ok("malloc", cudaMalloc((void **)&d, sizeof h));
  auto run = [&](void (*k)(int *)) { k<<<1, 1>>>(d); ok("sync", cudaDeviceSynchronize()); ok("copy", cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost)); };
  run(step);
  int first[6] = {30, 17, 0, 11, 100, 3 + 11 + 'b'};
  for (int i = 0; i < 6; i++) check("initial", h[i], first[i]);
  Params p = {2.0f, 1};
  int two[2] = {5, 6}, word = 90;
  double f = 2.0;
  ok("to params", cudaMemcpyToSymbol(params, &p, sizeof p));
  ok("to hidden", cudaMemcpyToSymbol(hidden, two, sizeof two));
  ok("to table[2]", cudaMemcpyToSymbol(table, &word, sizeof word, 2 * sizeof(int)));
  ok("to factor", cudaMemcpyToSymbolAsync(cfg::factor, &f, sizeof f));
  ok("to unnamed", cudaMemcpyToSymbol(unnamed, &two[0], sizeof(int)));
  ok("to pointer", cudaMemcpyToSymbol(pointer, &d, sizeof d));
  ok("sync", cudaDeviceSynchronize());
  run(step);
  int second[6] = {90, 21, 6, 21, 100, 3 + 11 + 'b'};
  for (int i = 0; i < 6; i++) check("written", h[i], second[i]);
  run(again);
  check("two kernels, one counter", h[0], 201);
  int back[4];
  ok("from table", cudaMemcpyFromSymbol(back, table, sizeof back));
  check("table[0]", back[0], 10);
  check("table[3]", back[3], 2);
  ok("from unused", cudaMemcpyFromSymbol(back, unused_by_kernels, sizeof(int)));
  check("unused", back[0], 5);
  size_t size = 0;
  ok("size", cudaGetSymbolSize(&size, table));
  check("sizeof table", (int)size, 16);
  void *address = nullptr;
  ok("address", cudaGetSymbolAddress(&address, counter));
  ok("memset", cudaMemset(address, 0, sizeof(int)));
  run(again);
  check("memset", h[0], 1);
  check("a copy past the end is refused", cudaMemcpyToSymbol(table, back, 16, 4) != cudaSuccess, 1);
  puts(bad ? "vars: FAILED" : "vars: ok");
  return bad != 0;
}
