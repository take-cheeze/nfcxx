#line 1 "rewrite/member_linkage.cu"
// A class member that is __device__ keeps its linkage on the host (no static on a const member or a constructor), and a
// namespace-scope __device__ function gets static (internal linkage, as nvcc gives the host copy).
struct Helper {
   Helper(int v) : x(v) {}
   int get() const { __builtin_trap(); }
   static int twice(int v) { __builtin_trap(); }
  int x;
};
static int plain(int v) { __builtin_trap(); }
static void k(int *p) {}
