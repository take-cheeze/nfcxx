// A stand-in libcudart for tests/cuda/lto/run.sh: prints what the program loads and launches. A kernel that is not an entry of
// the PTX image it is looked up in is an error, so the names the link wrote are checked. No GPU, no driver.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct lib { const char *img; }; struct ker { struct lib *l; char name[200]; };
int cudaLibraryLoadData(void **l, const void *img, void *a, void **b, unsigned c, void *d, void **e, unsigned f) {
  struct lib *x = malloc(sizeof *x); x->img = img; *l = x; printf("load %s\n", !memcmp(img, "// Gen", 6) ? "ptx" : "cubin"); return 0; }
int cudaLibraryGetKernel(void **k, void *l, const char *n) {
  struct ker *x = malloc(sizeof *x); x->l = l; strcpy(x->name, n); *k = x;
  if (!memcmp(x->l->img, "// Gen", 6)) { char w[260]; snprintf(w, sizeof w, ".entry %s(", n); if (!strstr(x->l->img, w)) return 1; }
  return 0; }
int cudaLaunchKernelExC(const void *c, const void *k, void **a) { printf("launch %s\n", ((struct ker *)k)->name); return 0; }
int cudaMalloc(void **p, size_t n) { *p = calloc(1, n); return 0; }
// The device variables: cudaLibraryGetGlobal finds one that the PTX image declares, and gives it some host memory.
int cudaLibraryGetGlobal(void **p, size_t *n, void *l, const char *name) {
  char w[260]; snprintf(w, sizeof w, " %s[", name);
  const char *img = ((struct lib *)l)->img, *at = memcmp(img, "// Gen", 6) ? 0 : strstr(img, "\n.visible .");
  while (at) {
    const char *eol = strchr(at + 1, '\n'), *hit = strstr(at, w);
    if (hit && hit < eol) { *n = strtoul(hit + strlen(w), 0, 10); *p = calloc(1, *n); printf("global %s %zu\n", name, *n); return 0; }
    at = strstr(eol, "\n.visible .");
  }
  return 1; }
int cudaMemcpy(void *d, const void *s, size_t n, int k) { return 0; }
int cudaMemcpyAsync(void *d, const void *s, size_t n, int k, void *q) { return 0; }
int cudaMemset(void *d, int v, size_t n) { return 0; }
int cudaDeviceSynchronize(void) { return 0; }
int cudaGetLastError(void) { return 0; }
int cudaPeekAtLastError(void) { return 0; }
const char *cudaGetErrorString(int e) { return "error"; }
