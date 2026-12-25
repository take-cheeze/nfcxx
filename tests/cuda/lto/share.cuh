// The declarations that share_main.cu and share_lib.cu have in common
#pragma once
extern __device__ int total;                       // share_lib.cu
extern __constant__ int weights[4];                // share_lib.cu
__device__ void add_total(int x);                  // share_lib.cu
__host__ __device__ int both_sides(int x);         // share_lib.cu
inline __device__ int shared_inline = 1000;        // one object for the program
