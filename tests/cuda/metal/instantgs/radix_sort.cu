// InstantGS's radix_sort.h (common/radix_sort.cu of github.com/jonggul2/InstantGS at e2a14b9) without CUB's onesweep agents and
// without a lookback, for a GPU that promises no forward progress between blocks (docs/notes/cuda-metal.md). A stable LSD sort
// of 8-bit digits in three launches a pass: each block counts its tile, one block scans the counts, each block sorts its tile
// by digit and writes it out. The counts of a pass are where the header's layout has that pass's lookback words, one word per
// digit and tile, so the header's TempStorage, sizes and ClearPlan are used as they are (nothing here needs the clear).
#include "common/radix_sort.h"
#include <cuda_runtime.h>

#include "common/cuda.cuh"

namespace radix_sort {

constexpr int kThreads = kRadixDigits;
constexpr int kItems = kTileItems / kThreads;
static_assert(kThreads == 256 && kItems * kThreads == kTileItems, "a tile is 256 threads of 16 keys");

// the sum of the values of the threads before this one; total: of all of them
__device__ __forceinline__ int blockExclusive(const int value, int (&warp_total)[kThreads / 32], int& total)
{
	const int lane = threadIdx.x & 31, warp = threadIdx.x >> 5;
	const int inclusive = warpInclusiveSum(value, lane);
	__syncthreads();
	if (lane == 31)
		warp_total[warp] = inclusive;
	__syncthreads();
	const int mine = lane < kThreads / 32 ? warp_total[lane] : 0;
	const int through = warpInclusiveSum<int, kThreads / 32>(mine, lane);
	total = __shfl_sync(kFullMask, through, kThreads / 32 - 1);
	return __shfl_sync(kFullMask, through - mine, warp) + inclusive - value;
}

__global__ void __launch_bounds__(kThreads)
countKernel(unsigned int* d_table, const KeyT* d_keys, const unsigned int* d_count, unsigned int cap, int current_bit,
	int num_bits)
{
	__shared__ int hist[kRadixDigits];
	const unsigned int n = clampedCount(d_count, cap), first = blockIdx.x * kTileItems;
	const unsigned int mask = (1u << num_bits) - 1u;
	hist[threadIdx.x] = 0;
	__syncthreads();
	#pragma unroll
	for (int u = 0; u < kItems; ++u)
	{
		const unsigned int at = first + u * kThreads + threadIdx.x;
		if (at < n)
			atomicAdd(hist + ((unsigned int)(d_keys[at] >> current_bit) & mask), 1);
	}
	__syncthreads();
	d_table[threadIdx.x * gridDim.x + blockIdx.x] = (unsigned int)hist[threadIdx.x];
}

// one block; thread d has digit d: the counts of the tiles become where each tile's keys of that digit go
__global__ void __launch_bounds__(kThreads)
scanKernel(unsigned int* d_table, unsigned int blocks)
{
	__shared__ int warp_total[kThreads / 32];
	unsigned int* const row = d_table + (size_t)threadIdx.x * blocks;
	int sum = 0, all;
	for (unsigned int b = 0; b < blocks; ++b)
		sum += (int)row[b];
	unsigned int run = (unsigned int)blockExclusive(sum, warp_total, all);
	for (unsigned int b = 0; b < blocks; ++b)
	{
		const unsigned int count = row[b];
		row[b] = run;
		run += count;
	}
}

struct ScatterShared
{
	unsigned short order[2][kTileItems];
	unsigned char digit[kTileItems];
	int start[kRadixDigits];
	int warp_total[kThreads / 32];
};

__global__ void __launch_bounds__(kThreads)
scatterKernel(const unsigned int* d_table, KeyT* d_keys_out, const KeyT* d_keys_in, const unsigned int* d_count,
	unsigned int cap, int current_bit, int num_bits)
{
	__shared__ ScatterShared sh;
	const unsigned int n = clampedCount(d_count, cap), first = blockIdx.x * kTileItems;
	if (first >= n)
		return;
	const int members = (int)min(n - first, (unsigned int)kTileItems);
	const unsigned int mask = (1u << num_bits) - 1u;
	#pragma unroll
	for (int u = 0; u < kItems; ++u)
	{
		const int p = threadIdx.x * kItems + u;
		sh.order[0][p] = (unsigned short)p;
		if (p < members)
			sh.digit[p] = (unsigned char)((unsigned int)(d_keys_in[first + p] >> current_bit) & mask);
	}
	__syncthreads();
	// the tile's keys in the order of their digits: a stable split by each bit
	for (int b = 0; b < num_bits; ++b)
	{
		const unsigned short* const from = sh.order[b & 1];
		unsigned short* const to = sh.order[(b & 1) ^ 1];
		unsigned short item[kItems];
		unsigned int ones = 0u;
		int zeros = 0, all;
		#pragma unroll
		for (int u = 0; u < kItems; ++u)
		{
			const int p = threadIdx.x * kItems + u;
			if (p < members)
			{
				item[u] = from[p];
				const unsigned int one = (sh.digit[item[u]] >> b) & 1u;
				ones |= one << u;
				zeros += (int)(one ^ 1u);
			}
		}
		int before = blockExclusive(zeros, sh.warp_total, all);
		int total;
		__syncthreads();
		total = all;
		#pragma unroll
		for (int u = 0; u < kItems; ++u)
		{
			const int p = threadIdx.x * kItems + u;
			if (p < members)
			{
				if ((ones >> u) & 1u)
					to[total + p - before] = item[u];
				else
					to[before++] = item[u];
			}
		}
		__syncthreads();
	}
	const unsigned short* const order = sh.order[num_bits & 1];
	#pragma unroll
	for (int u = 0; u < kItems; ++u)
	{
		const int p = threadIdx.x * kItems + u;
		if (p < members && (p == 0 || sh.digit[order[p]] != sh.digit[order[p - 1]]))
			sh.start[sh.digit[order[p]]] = p;
	}
	__syncthreads();
	#pragma unroll
	for (int u = 0; u < kItems; ++u)
	{
		const int p = threadIdx.x * kItems + u;
		if (p < members)
		{
			const int at = order[p];
			const int d = sh.digit[at];
			d_keys_out[d_table[(size_t)d * gridDim.x + blockIdx.x] + (unsigned int)(p - sh.start[d])] = d_keys_in[first + at];
		}
	}
}

template <class Launch>
static void sortKeysWith(Launch&& launch, const SortScratch& scratch, const KeyT* d_keys_in, KeyT* d_keys_out,
	KeyT* d_keys_spare, unsigned int cap, const unsigned int* d_count, int begin_bit, int end_bit)
{
	const auto& [L, storage, num_passes] = scratch;
	const unsigned int blocks = (unsigned int)onesweepBlocks(cap);
	if (blocks == 0u)
		return;
	const KeyT* kin = d_keys_in;
	for (int pass = 0, bit = begin_bit; bit < end_bit; bit += kRadixBits, ++pass)
	{
		const int num_bits = end_bit - bit < kRadixBits ? end_bit - bit : kRadixBits;
		KeyT* const kout = ((num_passes - 1 - pass) % 2) == 0 ? d_keys_out : d_keys_spare;
		unsigned int* const table = reinterpret_cast<unsigned int*>(
			reinterpret_cast<char*>(storage.lookback) + (size_t)pass * L.lookback_bytes);
		launch(countKernel, dim3(blocks), dim3(kThreads), 0u, table, kin, d_count, cap, bit, num_bits);
		launch(scanKernel, dim3(1u), dim3(kThreads), 0u, table, blocks);
		launch(scatterKernel, dim3(blocks), dim3(kThreads), 0u, table, kout, kin, d_count, cap, bit, num_bits);
		kin = kout;
	}
}

void record(launch_graph::List& list, const SortScratch& scratch, const KeyT* d_keys_in, KeyT* d_keys_out,
	KeyT* d_keys_spare, unsigned int cap, const unsigned int* d_count, int begin_bit, int end_bit)
{
	sortKeysWith(launch_graph::Recorder{list}, scratch, d_keys_in, d_keys_out, d_keys_spare, cap, d_count, begin_bit,
		end_bit);
}

void sortKeys(void* d_temp, Scratch, const KeyT* d_keys_in, KeyT* d_keys_out, KeyT* d_keys_spare, unsigned int cap,
	const unsigned int* d_count, int begin_bit, int end_bit, cudaStream_t stream)
{
	sortKeysWith([stream](auto kernel, dim3 grid, dim3 block, unsigned int smem, auto... args)
		{ launch_graph::launchKernel(stream, kernel, grid, block, smem, args...); },
		bindScratch(d_temp, cap, begin_bit, end_bit), d_keys_in, d_keys_out, d_keys_spare, cap, d_count, begin_bit, end_bit);
}

void loadRecordKernels()
{
	loadKernels("radix sort kernel load", countKernel, scanKernel, scatterKernel);
}

void loadSortKeysKernels()
{
	loadKernels("radix sort kernel load", countKernel, scanKernel, scatterKernel);
}

}
